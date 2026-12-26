/*
PT_CONFIG.C

Single-source declarative table for all Path Tracing and LT2 environment
overrides (strict C89 / gnu89). Parsed once per settings generation and
logged once at startup.
*/

#include "pt_config.h"
#include "host.h"

#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern unsigned xgpu_vulkan_lt_settings_generation(void);

enum pt_cfg_kind
{
	PT_CFG_BOOL_DEFAULT_ON,    /* !(v && !strcmp(v, "0")) */
	PT_CFG_BOOL_DEFAULT_OFF,   /* v && !strcmp(v, "1") */
	PT_CFG_BOOL_ATOI_ON,       /* !v || atoi(v) != 0 */
	PT_CFG_BOOL_FIRST_ZERO_ON, /* !(v && v[0] == '0') */
	PT_CFG_TRISTATE_NONZERO,   /* (!v || !*v) ? -1 : (strcmp(v, "0") != 0 ? 1 : 0) */
	PT_CFG_TRISTATE_ATOI,      /* v ? (atoi(v) != 0 ? 1 : 0) : -1 */
	PT_CFG_INT_CLAMPED,        /* strict base-10 strtol clamped to [low, high] */
	PT_CFG_UINT_CLAMPED,       /* strict base-10 strtol clamped to [low, high] -> uint32_t */
	PT_CFG_INT_ATOI_CLAMPED,   /* (v && *v) ? clamp(atoi(v), low, high) : def */
	PT_CFG_INT_ATOI,           /* (v && *v) ? atoi(v) : def */
	PT_CFG_FLOAT_POS,          /* (v && (float)atof(v) > 0.0f) ? (float)atof(v) : def_f */
	PT_CFG_DOUBLE_POS,         /* (v && atof(v) > 0.0) ? atof(v) : def_f */
	PT_CFG_CUSTOM_SPP,         /* HALO_PT_SPP */
	PT_CFG_CUSTOM_SECONDARY,   /* HALO_PT_SECONDARY */
	PT_CFG_CUSTOM_WF_STRIPE,   /* HALO_PT_WAVEFRONT_STRIPE */
	PT_CFG_CUSTOM_PROBE,       /* HALO_PT_PROBE */
	PT_CFG_CUSTOM_LT2_VIEW,    /* HALO_LT2_VIEW */
	PT_CFG_CUSTOM_STILL_SHINE  /* HALO_LT2_STILL_SHINE */
};

struct pt_cfg_entry
{
	const char *env;
	const char *alias;
	enum pt_cfg_kind kind;
	size_t offset;
	int def_i;
	int low_i;
	int high_i;
	double def_f;
};

#define PT_CFG_OFF(field) offsetof(struct pt_config, field)

static const struct pt_cfg_entry pt_cfg_table[] =
{
	/* Core PT switches */
	{ "HALO_PT", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(pt_enabled), 1, 0, 1, 0.0 },
	{ "HALO_PT_REFERENCE", NULL, PT_CFG_BOOL_DEFAULT_OFF, PT_CFG_OFF(reference), 0, 0, 1, 0.0 },
	{ "HALO_PT_RR", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(rr), 1, 0, 1, 0.0 },
	{ "HALO_PT_BOUNCES", NULL, PT_CFG_INT_CLAMPED, PT_CFG_OFF(bounces), 1, 1, 8, 0.0 },
	{ "HALO_PT_SPP", NULL, PT_CFG_CUSTOM_SPP, 0, 1, 1, 16, 0.0 },

	/* Secondary emitter guiding */
	{ "HALO_PT_SECONDARY", NULL, PT_CFG_CUSTOM_SECONDARY, 0, PT_CFG_SECONDARY_GUIDED, 0, 3, 0.0 },
	{ "HALO_PT_SECONDARY_CANDIDATES", NULL, PT_CFG_INT_CLAMPED, PT_CFG_OFF(secondary_candidates), 4, 1, 8, 0.0 },

	/* Wavefront PT feature toggles */
	{ "HALO_PT_SHARC", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(sharc), 1, 0, 1, 0.0 },
	{ "HALO_PT_RESTIR_GI", NULL, PT_CFG_TRISTATE_NONZERO, PT_CFG_OFF(restir_gi), -1, -1, 1, 0.0 },
	{ "HALO_PT_RESTIR_SPEC", NULL, PT_CFG_TRISTATE_NONZERO, PT_CFG_OFF(restir_spec), -1, -1, 1, 0.0 },
	{ "HALO_PT_RESTIR_PT", NULL, PT_CFG_TRISTATE_NONZERO, PT_CFG_OFF(restir_pt), -1, -1, 1, 0.0 },
	{ "HALO_PT_SECONDARY_REGIR", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(secondary_regir), 1, 0, 1, 0.0 },
	{ "HALO_PT_REGIR", NULL, PT_CFG_BOOL_ATOI_ON, PT_CFG_OFF(regir), 1, 0, 1, 0.0 },
	{ "HALO_PT_LAMP_BVH", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(lamp_bvh), 1, 0, 1, 0.0 },
	{ "HALO_LT2_LIGHT_CDF", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(light_cdf), 1, 0, 1, 0.0 },
	{ "HALO_PT_RAY_SORT", NULL, PT_CFG_BOOL_DEFAULT_OFF, PT_CFG_OFF(ray_sort), 0, 0, 1, 0.0 },
	{ "HALO_PT_ROUGH_SPEC_FOLD", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(rough_spec_fold), 1, 0, 1, 0.0 },
	{ "HALO_PT_FUSED_RESOLVE", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(fused_resolve), 1, 0, 1, 0.0 },
	{ "HALO_PT_FUSED_COMPOSE", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(fused_compose), 1, 0, 1, 0.0 },
	{ "HALO_PT_DI_FUSED", "HALO_PT_FUSED_DECOUPLED", PT_CFG_TRISTATE_NONZERO, PT_CFG_OFF(di_fused), -1, -1, 1, 0.0 },
	{ "HALO_PT_AMD_INLINE_DI_VIS", NULL, PT_CFG_TRISTATE_NONZERO, PT_CFG_OFF(amd_inline_di_vis), -1, -1, 1, 0.0 },
	{ "HALO_PT_CHECKER_DI", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(checker_di), 1, 0, 1, 0.0 },
	{ "HALO_PT_RR_CHECKER_DI", NULL, PT_CFG_TRISTATE_NONZERO, PT_CFG_OFF(rr_checker_di), -1, -1, 1, 0.0 },
	{ "HALO_PT_QUAD_DI", NULL, PT_CFG_TRISTATE_NONZERO, PT_CFG_OFF(quad_di), -1, -1, 1, 0.0 },
	{ "HALO_PT_RR_CLEAN_GUIDES", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(clean_guides), 1, 0, 1, 0.0 },
	{ "HALO_PT_SPEC_MULTIBOUNCE", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(spec_multibounce), 1, 0, 1, 0.0 },
	{ "HALO_PT_SER_BOUNCE2", NULL, PT_CFG_BOOL_DEFAULT_OFF, PT_CFG_OFF(ser_bounce2), 0, 0, 1, 0.0 },
	{ "HALO_PT_SER_DI_UNIFIED", NULL, PT_CFG_BOOL_DEFAULT_OFF, PT_CFG_OFF(ser_di_unified), 0, 0, 1, 0.0 },
	{ "HALO_PT_SER_SPLIT_SBT", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(ser_split_sbt), 1, 0, 1, 0.0 },
	{ "HALO_PT_SER_NO_INLINE_MB", NULL, PT_CFG_BOOL_DEFAULT_OFF, PT_CFG_OFF(ser_no_inline_mb), 0, 0, 1, 0.0 },
	{ "HALO_PT_SER_WATER", NULL, PT_CFG_BOOL_ATOI_ON, PT_CFG_OFF(ser_water), 1, 0, 1, 0.0 },
	{ "HALO_PT_SER_GLASS", NULL, PT_CFG_INT_ATOI, PT_CFG_OFF(ser_glass), 2, 0, 0, 0.0 },
	{ "HALO_PT_ADAPTIVE_RATE", NULL, PT_CFG_INT_ATOI_CLAMPED, PT_CFG_OFF(adaptive_rate), -1, -1, 2, 0.0 },
	{ "HALO_PT_REBLUR", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(reblur), 1, 0, 1, 0.0 },
	{ "HALO_REBLUR_PASSES", "HALO_PT_REBLUR_PASSES", PT_CFG_INT_ATOI, PT_CFG_OFF(reblur_passes), 0, 0, 0, 0.0 },
	{ "HALO_PT_INTEGRATED_TIER", NULL, PT_CFG_TRISTATE_ATOI, PT_CFG_OFF(integrated_tier), -1, -1, 1, 0.0 },
	{ "HALO_PT_STATS", NULL, PT_CFG_BOOL_DEFAULT_OFF, PT_CFG_OFF(stats), 0, 0, 1, 0.0 },
	{ "HALO_PT_MATERIAL_MODE", NULL, PT_CFG_INT_ATOI_CLAMPED, PT_CFG_OFF(material_mode), 0, 0, 2, 0.0 },
	{ "HALO_PT_SPEC_MAX_M", NULL, PT_CFG_UINT_CLAMPED, PT_CFG_OFF(spec_max_m), 12, 1, 30, 0.0 },
	{ "HALO_PT_WAVEFRONT_STRIPE", NULL, PT_CFG_CUSTOM_WF_STRIPE, 0, 360, 64, 2160, 0.0 },
	{ "HALO_PT_PROBE", NULL, PT_CFG_CUSTOM_PROBE, 0, 0, 0, 0, 0.0 },

	/* Shared LT2 / Vulkan host overrides */
	{ "HALO_LT2_SCALE", NULL, PT_CFG_INT_ATOI_CLAMPED, PT_CFG_OFF(lt2_scale), 0, 0, 4, 0.0 },
	{ "HALO_LT2_VIEW", NULL, PT_CFG_CUSTOM_LT2_VIEW, 0, 0, 0, 9, 0.0 },
	{ "HALO_LT2_VIEWS", NULL, PT_CFG_INT_CLAMPED, PT_CFG_OFF(replay_views), 0, 0, 1, 0.0 },
	{ "HALO_LT2_WF_REFLECT", NULL, PT_CFG_BOOL_ATOI_ON, PT_CFG_OFF(wf_reflect), 1, 0, 1, 0.0 },
	{ "HALO_LT2_GLASS_BLOCK", NULL, PT_CFG_INT_ATOI, PT_CFG_OFF(glass_block), 0, 0, 0, 0.0 },
	{ "HALO_LT2_PERSISTENT_DESC", NULL, PT_CFG_BOOL_DEFAULT_ON, PT_CFG_OFF(persistent_desc), 1, 0, 1, 0.0 },
	{ "HALO_VULKAN_COMPILE_THREADS", NULL, PT_CFG_INT_ATOI, PT_CFG_OFF(compile_threads), 0, 0, 0, 0.0 },
	{ "HALO_LT2_HIGHLIGHT_VIEW", NULL, PT_CFG_INT_ATOI, PT_CFG_OFF(highlight_view), 0, 0, 0, 0.0 },
	{ "HALO_RT_VISOR_DROPS", NULL, PT_CFG_BOOL_FIRST_ZERO_ON, PT_CFG_OFF(visor_drops), 1, 0, 1, 0.0 },
	{ "HALO_LT2_REFLECT_PREVIEW", NULL, PT_CFG_FLOAT_POS, PT_CFG_OFF(reflect_preview), 0, 0, 0, 1.0 },
	{ "HALO_LT2_STILL_SHINE", NULL, PT_CFG_CUSTOM_STILL_SHINE, 0, 0, 0, 0, 0.0 },
	{ "HALO_LT2_REFERENCE_FLASHLIGHT_BOUNCE", NULL, PT_CFG_BOOL_DEFAULT_OFF,
		PT_CFG_OFF(reference_flashlight_bounce), 0, 0, 1, 0.0 },
	{ "HALO_LT2_REFERENCE", NULL, PT_CFG_INT_ATOI, PT_CFG_OFF(lt2_reference_bounces), 0, 0, 0, 0.0 },
	{ "HALO_LT2_FRAME_SECONDS", NULL, PT_CFG_DOUBLE_POS, PT_CFG_OFF(frame_seconds), 0, 0, 0, 0.0 }
};

static struct pt_config g_pt_config;
static unsigned g_pt_config_gen;
static int g_pt_config_logged;
static pthread_mutex_t g_pt_config_lock = PTHREAD_MUTEX_INITIALIZER;

static int pt_cfg_parse_clamped(const char *value, int fallback, int low, int high)
{
	char *end;
	long parsed;

	if (!value || !*value)
		return fallback;
	parsed = strtol(value, &end, 10);
	if (*end)
		return fallback;
	return parsed < low ? low : parsed > high ? high : (int)parsed;
}

static const char *pt_cfg_lookup(const struct pt_cfg_entry *e, const char **used_name)
{
	const char *v = getenv(e->env);

	if (used_name)
		*used_name = e->env;
	if ((!v || !*v) && e->alias)
	{
		const char *av = getenv(e->alias);

		if (av && *av)
		{
			v = av;
			if (used_name)
				*used_name = e->alias;
		}
	}
	return v;
}

static int pt_cfg_apply_entry(struct pt_config *cfg, const struct pt_cfg_entry *e, const char **used_name,
	const char **raw_val)
{
	const char *v = pt_cfg_lookup(e, used_name);
	unsigned char *base = (unsigned char *)cfg;
	int non_default = 0;

	if (raw_val)
		*raw_val = v;

	switch (e->kind)
	{
	case PT_CFG_BOOL_DEFAULT_ON:
	{
		int val = !(v && !strcmp(v, "0"));

		*(int *)(base + e->offset) = val;
		non_default = (val != e->def_i);
		break;
	}
	case PT_CFG_BOOL_DEFAULT_OFF:
	{
		int val = (v && !strcmp(v, "1")) ? 1 : 0;

		*(int *)(base + e->offset) = val;
		non_default = (val != e->def_i);
		break;
	}
	case PT_CFG_BOOL_ATOI_ON:
	{
		int val = (!v || atoi(v) != 0) ? 1 : 0;

		*(int *)(base + e->offset) = val;
		non_default = (val != e->def_i);
		break;
	}
	case PT_CFG_BOOL_FIRST_ZERO_ON:
	{
		int val = !(v && v[0] == '0');

		*(int *)(base + e->offset) = val;
		non_default = (val != e->def_i);
		break;
	}
	case PT_CFG_TRISTATE_NONZERO:
	{
		int val = (!v || !*v) ? -1 : (strcmp(v, "0") != 0 ? 1 : 0);

		*(int *)(base + e->offset) = val;
		non_default = (val != e->def_i);
		break;
	}
	case PT_CFG_TRISTATE_ATOI:
	{
		int val = v ? (atoi(v) != 0 ? 1 : 0) : -1;

		*(int *)(base + e->offset) = val;
		non_default = (val != e->def_i);
		break;
	}
	case PT_CFG_INT_CLAMPED:
	{
		int val = pt_cfg_parse_clamped(v, e->def_i, e->low_i, e->high_i);

		*(int *)(base + e->offset) = val;
		non_default = (val != e->def_i);
		break;
	}
	case PT_CFG_UINT_CLAMPED:
	{
		uint32_t val = (uint32_t)pt_cfg_parse_clamped(v, e->def_i, e->low_i, e->high_i);

		*(uint32_t *)(base + e->offset) = val;
		non_default = (val != (uint32_t)e->def_i);
		break;
	}
	case PT_CFG_INT_ATOI_CLAMPED:
	{
		int val = (v && *v) ? atoi(v) : e->def_i;

		val = val < e->low_i ? e->low_i : val > e->high_i ? e->high_i : val;
		*(int *)(base + e->offset) = val;
		non_default = (val != e->def_i);
		break;
	}
	case PT_CFG_INT_ATOI:
	{
		int val = (v && *v) ? atoi(v) : e->def_i;

		*(int *)(base + e->offset) = val;
		non_default = (val != e->def_i);
		break;
	}
	case PT_CFG_FLOAT_POS:
	{
		float parsed = v ? (float)atof(v) : (float)e->def_f;
		float val = parsed > 0.0f ? parsed : (float)e->def_f;

		*(float *)(base + e->offset) = val;
		non_default = (val != (float)e->def_f);
		break;
	}
	case PT_CFG_DOUBLE_POS:
	{
		double parsed = v ? atof(v) : e->def_f;
		double val = parsed > 0.0 ? parsed : e->def_f;

		*(double *)(base + e->offset) = val;
		non_default = (val != e->def_f);
		break;
	}
	case PT_CFG_CUSTOM_SPP:
	{
		cfg->spp_auto = (!v || !strcmp(v, "auto")) ? 1 : 0;
		cfg->spp = pt_cfg_parse_clamped(v, e->def_i, e->low_i, e->high_i);
		non_default = (!cfg->spp_auto || cfg->spp != e->def_i);
		break;
	}
	case PT_CFG_CUSTOM_SECONDARY:
	{
		cfg->secondary_mode = PT_CFG_SECONDARY_OFF;
		cfg->secondary_force = 0;
		if (!v || !*v || !strcmp(v, "1"))
			cfg->secondary_mode = PT_CFG_SECONDARY_GUIDED;
		else if (!strcmp(v, "force"))
		{
			cfg->secondary_mode = PT_CFG_SECONDARY_GUIDED;
			cfg->secondary_force = 1;
		}
		else if (!strcmp(v, "control"))
			cfg->secondary_mode = PT_CFG_SECONDARY_CONTROL;
		else if (!strcmp(v, "budget"))
			cfg->secondary_mode = PT_CFG_SECONDARY_BUDGET;
		non_default = (cfg->secondary_mode != PT_CFG_SECONDARY_GUIDED || cfg->secondary_force != 0);
		break;
	}
	case PT_CFG_CUSTOM_WF_STRIPE:
	{
		int rows = pt_cfg_parse_clamped(v, e->def_i, e->low_i, e->high_i);

		cfg->wf_stripe_explicit = (v && *v) ? 1 : 0;
		cfg->wf_stripe_rows = (uint32_t)((rows + 7) & ~7);
		non_default = cfg->wf_stripe_explicit;
		break;
	}
	case PT_CFG_CUSTOM_PROBE:
	{
		unsigned probe_x, probe_y;

		cfg->probe_xy = 0u;
		if (v && sscanf(v, "%5u,%5u", &probe_x, &probe_y) == 2 && probe_x < 16384u && probe_y < 16384u)
			cfg->probe_xy = 0x80000000u | (probe_y << 16) | probe_x;
		non_default = (cfg->probe_xy != 0u);
		break;
	}
	case PT_CFG_CUSTOM_LT2_VIEW:
	{
		static const char *const views[] = { "none", "vis", "still", "direct", "movers", "reflect",
			"lights", "volume", "upsample", "pose" };
		int k;

		cfg->lt2_view = 0;
		cfg->lt2_cycle_hold = 0u;
		for (k = 0; v && k < (int)(sizeof(views) / sizeof(views[0])); k++)
		{
			if (!strcmp(v, views[k]))
				cfg->lt2_view = k;
		}
		if (v && !strncmp(v, "cycle", 5))
			cfg->lt2_cycle_hold = (v[5] == ':' && atoi(v + 6) > 0) ? (unsigned)atoi(v + 6) : 32u;
		non_default = (cfg->lt2_view != 0 || cfg->lt2_cycle_hold != 0u);
		break;
	}
	case PT_CFG_CUSTOM_STILL_SHINE:
	{
		cfg->still_shine = (v && !strcmp(v, "white")) ? 1.0f :
			(v && !strcmp(v, "all")) ? 2.0f : 0.0f;
		non_default = (cfg->still_shine != 0.0f);
		break;
	}
	}

	return non_default;
}

static void pt_cfg_parse_locked(struct pt_config *cfg)
{
	size_t i;

	memset(cfg, 0, sizeof(*cfg));
	for (i = 0; i < sizeof(pt_cfg_table) / sizeof(pt_cfg_table[0]); i++)
		(void)pt_cfg_apply_entry(cfg, &pt_cfg_table[i], NULL, NULL);
}

const struct pt_config *pt_config_get(void)
{
	unsigned gen = xgpu_vulkan_lt_settings_generation();

	if (__atomic_load_n(&g_pt_config_gen, __ATOMIC_ACQUIRE) != gen)
	{
		pthread_mutex_lock(&g_pt_config_lock);
		if (g_pt_config_gen != gen)
		{
			pt_cfg_parse_locked(&g_pt_config);
			__atomic_store_n(&g_pt_config_gen, gen, __ATOMIC_RELEASE);
		}
		pthread_mutex_unlock(&g_pt_config_lock);
	}
	return &g_pt_config;
}

void pt_config_log_once(void)
{
	struct pt_config scratch;
	char buf[1024];
	size_t i, used = 0;
	int count = 0;

	(void)pt_config_get();
	pthread_mutex_lock(&g_pt_config_lock);
	if (g_pt_config_logged)
	{
		pthread_mutex_unlock(&g_pt_config_lock);
		return;
	}
	g_pt_config_logged = 1;
	memset(&scratch, 0, sizeof(scratch));
	buf[0] = '\0';
	for (i = 0; i < sizeof(pt_cfg_table) / sizeof(pt_cfg_table[0]); i++)
	{
		const char *name = NULL;
		const char *raw = NULL;

		if (pt_cfg_apply_entry(&scratch, &pt_cfg_table[i], &name, &raw))
		{
			int n = snprintf(buf + used, sizeof(buf) - used, "%s%s=%s",
				count ? " " : "", name, raw ? raw : "");

			if (n > 0 && (size_t)n < sizeof(buf) - used)
				used += (size_t)n;
			count++;
		}
	}
	pthread_mutex_unlock(&g_pt_config_lock);

	if (count > 0)
		host_logf(HOST_LOG_INFO, "vulkan: pt_config: active overrides (%d): %s", count, buf);
}

void pt_config_init(void)
{
	(void)pt_config_get();
	pt_config_log_once();
}
