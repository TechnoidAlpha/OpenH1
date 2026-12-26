/*
XGPU_VULKAN_STREAM_PT.C

Vulkan stream path-tracing & light-transport pre-pass: material G-buffer pass,
PT fast-path / HALO_PT_SKIP_D3D8_MODELS predicates, deferred & primary VisBuf
PT flushes, sky planet baking, and PT linear transparent pipeline cache.
*/

#include "xgpu_vulkan_stream_internal.h"

extern void xgpu_vulkan_clear_color_image_direct(struct xgpu_vulkan_image *image, const float color[4]);
extern void xgpu_vulkan_clear_depth_image_direct(struct xgpu_vulkan_image *image, int clear_depth, float depth,
	int clear_stencil, uint32_t stencil);
extern void vkstream_hud_batch_flush(void);
extern void vkstream_hud_batch_frame_reset(void);
extern int vkstream_post_3d_view;

/* Wave 21C: HALO_PT_COLLAPSE_D3D8 (default ON = 1; 0 restores exact prior
   D3D8 pass/draw/clear behavior for instant A/B verification). */
int vkstream_pt_collapse_d3d8(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *env = getenv("HALO_PT_COLLAPSE_D3D8");

		enabled = (!env || !*env || atoi(env) != 0) ? 1 : 0;
	}
	return enabled;
}

/* Deferred Mode 2 VisBuf prepass depth+stencil and prepass.inputs clears:
   - Depth+stencil clear is discarded cleanly when VisBuf owns the fullscreen
     LOAD_OP_CLEAR (fp_active && full_rect).
   - Wave 73A: prepass.inputs clear is discarded cleanly when Mode 2 VisBuf
     overwrites 100% of prepass.inputs (!fp_d3d8_drawn && full_rect: sky in
     lt2_visbuf_classify.comp, geometry in lt2_pt_primary_shade_*), avoiding a
     132 MB 4K clear + 2x ALL_COMMANDS_BIT stalls; any fallback consumer flushes
     lazily via vkCmdClearColorImage / vkCmdClearDepthStencilImage. */
static struct
{
	int pending;
	struct xgpu_vulkan_image *image;
	int clear_depth;
	int clear_stencil;
	float depth_value;
	uint32_t stencil_value;
} prepass_depth_clear;

static struct
{
	int pending;
	struct xgpu_vulkan_image *image;
} prepass_inputs_clear;

static void pt_prepass_depth_only_clear_flush(int needed)
{
	if (!prepass_depth_clear.pending)
		return;
	if (needed && prepass_depth_clear.image)
	{
		xgpu_vulkan_clear_depth_image_direct(prepass_depth_clear.image,
			prepass_depth_clear.clear_depth, prepass_depth_clear.depth_value,
			prepass_depth_clear.clear_stencil, prepass_depth_clear.stencil_value);
	}
	prepass_depth_clear.pending = 0;
	prepass_depth_clear.image = NULL;
	prepass_depth_clear.clear_depth = 0;
	prepass_depth_clear.clear_stencil = 0;
}

static void pt_prepass_inputs_only_clear_flush(int needed)
{
	static const float zero[4];

	if (!prepass_inputs_clear.pending)
		return;
	if (needed && prepass_inputs_clear.image && prepass_inputs_clear.image == vkstream_prepass.inputs)
		xgpu_vulkan_clear_color_image_direct(prepass_inputs_clear.image, zero);
	prepass_inputs_clear.pending = 0;
	prepass_inputs_clear.image = NULL;
}

void vkstream_pt_prepass_depth_clear_flush(int needed)
{
	pt_prepass_depth_only_clear_flush(needed);
	pt_prepass_inputs_only_clear_flush(needed);
}


int vkstream_pt_linear_tables(void)
{
	if (vkstream_pt_linear.entries)
		return 1;
	vkstream_pt_linear.entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*vkstream_pt_linear.entries));
	vkstream_pt_linear.definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*vkstream_pt_linear.definitions));
	if (vkstream_pt_linear.entries && vkstream_pt_linear.definitions)
		return 1;
	free(vkstream_pt_linear.entries);
	free(vkstream_pt_linear.definitions);
	vkstream_pt_linear.entries = NULL;
	vkstream_pt_linear.definitions = NULL;
	return 0;
}


int vkstream_pt_native_transparents_setting(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *env = getenv("HALO_PT_NATIVE_TRANSPARENTS");

		enabled = (!env || !*env || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return enabled;
}

int vkstream_pt_native_transparents_on(void)
{
	return vkstream_pt_native_transparents_setting() &&
		!vkstream_s->preparing &&
		xgpu_vulkan_lt_mode() &&
		xgpu_vulkan_pt_on() &&
		vkstream_s->pt_linear_3d &&
		vkstream_s->samples <= 1 &&
		vkstream_s->views <= 1;
}

void vkstream_sky_planet_cache_clear(void)
{
	int i;

	for (i = 0; i < SKY_PLANET_CACHE_SIZE; i++)
	{
		if (vkstream_sky.planet_cache[i].baked)
		{
			xgpu_vulkan_image_destroy(vkstream_sky.planet_cache[i].baked);
			vkstream_sky.planet_cache[i].baked = NULL;
		}
		vkstream_sky.planet_cache[i].src_image = NULL;
		vkstream_sky.planet_cache[i].code_key = 0;
		vkstream_sky.planet_cache[i].used_frame = 0;
	}
}

int vkstream_sky_planet_ready(void)
{
	unsigned gen = xgpu_vulkan_lt_kernels_generation();
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();

	if (vkstream_sky.planet_entries && (vkstream_sky.planet_generation != gen || vkstream_sky.planet_reloads != reloads))
	{
		memset(vkstream_sky.planet_entries, 0, XGPU_STREAM_PIPELINES * sizeof(*vkstream_sky.planet_entries));
		vkstream_sky.planet_fragment = VK_NULL_HANDLE;
		vkstream_sky.planet_bake_fragment = VK_NULL_HANDLE;
		vkstream_sky.planet_sample_fragment = VK_NULL_HANDLE;
		vkstream_sky.planet_bake_vertex = VK_NULL_HANDLE;
		vkstream_sky.planet_sampler = VK_NULL_HANDLE;
		vkstream_sky_planet_cache_clear();
		vkstream_sky.planet_failed = 0;
	}
	if (vkstream_sky.planet_failed)
		return 0;
	if (!vkstream_sky.planet_entries)
		vkstream_sky.planet_entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*vkstream_sky.planet_entries));
	if (!vkstream_sky.planet_fragment)
	{
		vkstream_sky.planet_fragment = xgpu_vulkan_lt_kernel("sky_planet.frag");
		vkstream_sky.planet_bake_fragment = xgpu_vulkan_lt_kernel("sky_planet_bake.frag");
		vkstream_sky.planet_sample_fragment = xgpu_vulkan_lt_kernel("sky_planet_sample.frag");
		vkstream_sky.planet_bake_vertex = xgpu_vulkan_lt_kernel("e1.vert");
		vkstream_sky.planet_generation = gen;
		vkstream_sky.planet_reloads = reloads;
	}
	if (!vkstream_sky.planet_entries || !vkstream_sky.planet_fragment)
	{
		free(vkstream_sky.planet_entries);
		vkstream_sky.planet_entries = NULL;
		vkstream_sky.planet_failed = 1;
		return 0;
	}
	return 1;
}


int vkstream_pt_fast_path_on(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *fast = getenv("HALO_PT_FAST_PATH");
		const char *skip = getenv("HALO_LT2_SKIP_CLASSIC_PASSES");

		enabled = !(fast && *fast && atoi(fast) == 0) &&
			!(skip && *skip && atoi(skip) == 0);
	}
	return enabled;
}

int vkstream_skip_model_motion_replay(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *skip = getenv("HALO_LT2_SKIP_MODEL_MOTION_REPLAY");

		enabled = !(skip && *skip && atoi(skip) == 0);
	}
	return enabled;
}

int vkstream_skip_fp_motion_replay(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *skip = getenv("HALO_LT2_SKIP_FP_MOTION_REPLAY");

		enabled = !(skip && *skip && atoi(skip) == 0);
	}
	return enabled;
}

int vkstream_skip_d3d8_models(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *skip = getenv("HALO_PT_SKIP_D3D8_MODELS");

		enabled = !(skip && *skip && atoi(skip) == 0);
	}
	return enabled;
}


/* (M7) the light pass's material draws in their twins' place: the light
pass on and not checking (HALO_LT_MATERIAL_CHECK=1), read again with the
pass's settings (a replay's setting applies); the pre-pass's, and a map's
preparation's, which makes the pipelines of that pass alone */
int vkstream_material_replacing(void)
{
	if (!xgpu_vulkan_lt_mode())
		return 0;
	if (vkstream_material->check < 0 || vkstream_material->check_generation != xgpu_vulkan_lt_settings_generation())
	{
		vkstream_material->check_generation = xgpu_vulkan_lt_settings_generation();
		vkstream_material->check = getenv("HALO_LT_MATERIAL_CHECK") && atoi(getenv("HALO_LT_MATERIAL_CHECK")) == 1;
	}
	return vkstream_material->check <= 0;
}

int vkstream_material_fog_needed(void)
{
	(void)vkstream_material_replacing();
	return !xgpu_vulkan_pt_on() || !vkstream_pt_fast_path_on() || vkstream_material->check > 0 || !xgpu_vulkan_rt_has_structure();
}

/* Material diffuse target (LT2_IMAGE_FULL_DIFFUSE_ALBEDO) packs continuous
 * per-pixel aux_weight into .a (Wave 12A foliage_trans in [0.51..0.75] and
 * Wave 12B skin_sss in [130..188]/255, with ordinary = 0.75, sky < 0.5, and
 * emissive > 0.875). RGB10A2 only has a 2-bit alpha {0, 1/3, 2/3, 1} which
 * quantizes ordinary 0.75 -> 2/3 (0.6667), falsely triggering skin SSS on
 * every non-skin dynamic model/weapon and crushing all foliage_trans species
 * to 0.1736. RGBA8 keeps the exact same 4 B/px footprint with 8-bit alpha. */
uint8_t vkstream_material_diffuse_format(void)
{
	(void)vkstream_material_replacing();
	if (vkstream_material->check > 0)
		return XGPU_VULKAN_FORMAT_RGBA16F;
	if (vkstream_s->capabilities.rgba8_material)
		return XGPU_VULKAN_FORMAT_RGBA8;
	return XGPU_VULKAN_FORMAT_RGBA16F;
}

uint8_t vkstream_material_specular_format(void)
{
	(void)vkstream_material_replacing();
	if (vkstream_material->check > 0)
		return XGPU_VULKAN_FORMAT_RGBA16F;
	if (vkstream_s->capabilities.rgba8_material)
		return XGPU_VULKAN_FORMAT_RGBA8;
	return XGPU_VULKAN_FORMAT_RGBA16F;
}

uint8_t vkstream_material_emission_format(void)
{
	if (!vkstream_material_fog_needed() && vkstream_s->capabilities.r11g11b10f_material)
		return XGPU_VULKAN_FORMAT_R11G11B10F;
	return XGPU_VULKAN_FORMAT_RGBA16F;
}

static int pt_prep_all_pipelines(void)
{
	static int all = -1;

	if (all < 0)
	{
		const char *env = getenv("HALO_PT_PREP_ALL_PIPELINES");

		all = env && *env && strcmp(env, "0") != 0;
	}
	return all;
}

/* Whether the engine is configured and capable of running Mode 1/2 PT primary
 * ownership (VisBuf / primary-ray native G-buffer), independent of whether
 * the incoming map's BSP BLAS has been uploaded yet. */
static int pt_primary_configured(void)
{
	return xgpu_vulkan_lt_mode() && xgpu_vulkan_lt2_primary_mode() > 0 &&
		xgpu_vulkan_pt_on() && vkstream_pt_fast_path_on() &&
		xgpu_vulkan_rt_ready() && vkstream_s->capabilities.ray_queries &&
		xgpu_vulkan_lt2_pt_native_gbuffer_wanted() &&
		vkstream_material->replaces && !(vkstream_material->check > 0);
}

int vkstream_pt_primary_wanted(void)
{
	return pt_primary_configured() && xgpu_vulkan_rt_has_structure();
}

/* Map preparation runs before Frame 1 uploads the incoming map's BSP BLAS, so
 * xgpu_vulkan_rt_has_structure() is false here. Gate preparation pruning on
 * PT configuration + RT device capability instead of an already-built BSP.
 * If the loaded map has no BSP structure (e.g. ui.map) or the user toggles
 * PT -> Classic/Hybrid at runtime, vkstream_pt_primary_wanted() is false and
 * any skipped pipeline compiles lazily via xgpu_vulkan_pipeline_ready() with
 * miss warnings suppressed by (pt_lean_prepared && !vkstream_pt_primary_wanted()). */
int vkstream_pt_primary_preparing(void)
{
	return vkstream_s->preparing && !pt_prep_all_pipelines() && pt_primary_configured();
}

int vkstream_pt_primary_active(void)
{
	return pt_primary_configured() && xgpu_vulkan_rt_has_structure() &&
		xgpu_vulkan_lt2_pt_native_gbuffer();
}

/* (M7) a map prepared with the material pass in the twins' place: a draw
of the view the pre-pass finds (prepass.twins: the primary view's span,
whose structure the compose lights in play) */
int vkstream_material_preparing(void)
{
	return vkstream_s->preparing && vkstream_prepass.twins && vkstream_material_replacing();
}

/* a model's draw whose surface the material pass draws as one opaque
surface (M3): a model's or the first-person weapon's tagged draw, its
material a model's (the evaluation the material pass makes:
lt/material_draw.frag), opaque (nothing blended: a blended draw is drawn
over the surface behind it, its own pass, R5), with a twin in the pre-pass
(the material draw in its place). Its colour is then the compose's */
int vkstream_material_blended(const struct xgpu_stream_pipeline_define *definition)
{
	return definition->key.blend || definition->key.pixel.source_blend || !definition->key.color_mask ||
		XGPU_HDR_SHADER_BLENDS(definition->key.pixel.hdr);
}

int vkstream_material_model_drawn(const struct xgpu_stream_pipeline_define *definition)
{
	struct xgpu_stream_pipeline_define twin;
	uint32_t index = (uint32_t)(vkstream_s->uniforms.material[0] + 0.5f);

	if (!definition || !MATERIAL_TAGGED() || (MATERIAL_KIND() != MATERIAL_KIND_MODEL &&
		MATERIAL_KIND() != MATERIAL_KIND_FIRST_PERSON) || vkstream_material_blended(definition) ||
		(xgpu_vulkan_rt_material_class(index - 1u) & XGPU_WORLD_RT_EVAL_CLASS_MASK) != XGPU_WORLD_RT_EVAL_CLASS_MODEL)
		return 0;
	twin = *definition;
	return xgpu_stream_world_ao_twin(&twin);
}


/* ---------- display.ambient_occlusion "world" found once a pixel

xgpu_stream.h's WORLD_AO_PREPASS: the window's opaque surfaces drawn first
as their twins (prepass_draw) into the pre-pass's inputs and depth, the
others skipped, the clears and the game's targets with them; then the
occlusion found from them at each 2x2 block's nearest pixel (or each
pixel's: the pass's camera[3].w), one draw of xgpu_spirv_world_ao_pass's
shaders, which the surfaces then read and upsample (the occlusion set's
pixels: xgpu_vulkan_world_ao_set_pixels) until the window is done. The
pass's pipeline is made as a map's are (prepass_prepare);
a twin's on the compilers, never waited for, its shaders a few a frame as
first drawn: until they are, its pixels have no inputs (an occlusion of
1). */

_Static_assert(XGPU_STREAM_FORMAT_WORLD_AO_INPUTS == XGPU_FORMAT_WORLD_AO_INPUTS &&
	XGPU_STREAM_WORLD_AO_SAMPLED == (XGPU_AMBIENT_OCCLUSION_WORLD | XGPU_AMBIENT_OCCLUSION_WORLD_SAMPLED) &&
	XGPU_STREAM_WORLD_AO_INPUTS == (XGPU_AMBIENT_OCCLUSION_WORLD | XGPU_AMBIENT_OCCLUSION_WORLD_INPUTS),
	"the pre-pass's twins (xgpu_stream.h)");

/* the passes' shaders and pipelines' descriptions; 0 if they cannot be made */
static int prepass_shaders(void)
{
	struct xgpu_spirv_options options;
	struct xgpu_spirv_module module;
	int index;

	if (vkstream_prepass.failed)
		return 0;
	if (vkstream_prepass.shaders[0] && vkstream_prepass.shaders[1])
		return 1;
	memset(&options, 0, sizeof(options));
	options.subgroups = vkstream_s->capabilities.subgroups;
	options.reversed_depth = XGPU_VULKAN_REVERSED_DEPTH;
	for (index = 0; index < 2; index++)
	{
		if (vkstream_prepass.shaders[index])
			continue;
		if (!xgpu_spirv_world_ao_pass(index, &options, &module))
			break;
		vkstream_shader_dump(index == XGPU_SPIRV_WORLD_AO_VERTEX ? "world_ao_vertex" : "world_ao_occlusion", &module);
		vkstream_prepass.shaders[index] = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
		if (!vkstream_prepass.shaders[index])
			break;
	}
	if (!vkstream_prepass.sampler)
	{
		struct xgpu_vulkan_sampler_description sampler;

		memset(&sampler, 0, sizeof(sampler));
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
		sampler.mip = XGPU_VULKAN_MIP_NONE;
		sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
		sampler.anisotropy = 1;
		vkstream_prepass.sampler = xgpu_vulkan_sampler(&sampler);
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_LINEAR;
		vkstream_prepass.linear = xgpu_vulkan_sampler(&sampler);
	}
	if (index < 2 || !vkstream_prepass.sampler || !vkstream_prepass.linear)
	{
		host_logf(HOST_LOG_WARN, "vulkan: display.ambient_occlusion \"world\"'s pass cannot be made: its surfaces read 1");
		vkstream_prepass.failed = 1;
		return 0;
	}
	memset(&vkstream_prepass.pass, 0, sizeof(vkstream_prepass.pass));
	vkstream_prepass.pass.vertex_shader = vkstream_prepass.shaders[XGPU_SPIRV_WORLD_AO_VERTEX];
	vkstream_prepass.pass.pixel_shader = vkstream_prepass.shaders[XGPU_SPIRV_WORLD_AO_OCCLUSION];
	vkstream_prepass.pass.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	vkstream_prepass.pass.color_mask = 15;
	vkstream_prepass.pass.color_format = XGPU_VULKAN_FORMAT_RGBA32F;
	vkstream_prepass.pass.samples = 1;
	/* (and with ray queries, where the device has them) */
	if (vkstream_s->capabilities.ray_queries && !vkstream_prepass.rays_shader)
	{
		options.ray_queries = TRUE;
		if (xgpu_spirv_world_ao_pass(XGPU_SPIRV_WORLD_AO_OCCLUSION, &options, &module))
		{
			vkstream_shader_dump("world_ao_rays", &module);
			vkstream_prepass.rays_shader = xgpu_vulkan_shader(module.words, module.count);
			free(module.words);
		}
		if (!vkstream_prepass.rays_shader)
			host_logf(HOST_LOG_WARN, "vulkan: display.ambient_occlusion \"ray_traced\"'s pass cannot be made: drawn as "
				"\"world\"");
		vkstream_s->capabilities.ray_queries = vkstream_prepass.rays_shader != VK_NULL_HANDLE;
	}
	vkstream_prepass.rays = vkstream_prepass.pass;
	vkstream_prepass.rays.pixel_shader = vkstream_prepass.rays_shader;
	/* (the rays' filter; without it the surfaces read the rays' texels as
	they are) */
	if (vkstream_prepass.rays_shader && !vkstream_prepass.filter_shader)
	{
		options.ray_queries = FALSE;
		if (xgpu_spirv_world_ao_pass(XGPU_SPIRV_WORLD_AO_FILTER, &options, &module))
		{
			vkstream_shader_dump("world_ao_filter", &module);
			vkstream_prepass.filter_shader = xgpu_vulkan_shader(module.words, module.count);
			free(module.words);
		}
	}
	vkstream_prepass.filter = vkstream_prepass.pass;
	vkstream_prepass.filter.pixel_shader = vkstream_prepass.filter_shader;
	return 1;
}

void vkstream_prepass_prepare(void)
{
	if (xgpu_vulkan_lt_mode() && xgpu_vulkan_pt_on() && vkstream_pt_native_transparents_setting())
	{
		xgpu_vulkan_lt2_kernel_prepare("lt2_pt_transparents.comp");
		(void)xgpu_vulkan_lt2_kernel("lt2_pt_camo_layer.frag");
		(void)xgpu_vulkan_lt2_kernel("lt2_pt_shield.frag");
	}
	if (xgpu_vulkan_lt_mode() || !prepass_shaders())
		return;
	(void)xgpu_vulkan_pipeline_prepare(&vkstream_prepass.pass);
	if (vkstream_prepass.rays_shader)
		(void)xgpu_vulkan_pipeline_prepare(&vkstream_prepass.rays);
	if (vkstream_prepass.filter_shader)
		(void)xgpu_vulkan_pipeline_prepare(&vkstream_prepass.filter);
}

struct xgpu_vulkan_image *vkstream_prepass_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height, int storage)
{
	struct xgpu_vulkan_image_description description;
	int want_storage = (format != XGPU_VULKAN_FORMAT_D24S8 && storage) ? 1 : 0;

	if (image && xgpu_vulkan_image_description(image)->width == width &&
		xgpu_vulkan_image_description(image)->height == height &&
		xgpu_vulkan_image_description(image)->format == format &&
		(xgpu_vulkan_image_storage(image) != 0) == want_storage)
		return image;
	xgpu_vulkan_image_destroy(image);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET |
		(want_storage ? XGPU_VULKAN_USAGE_COMPUTE : 0);
	description.width = width;
	description.height = height;
	description.depth_or_layers = 1;
	description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

static void prepass_release_image(struct xgpu_vulkan_image **image)
{
	xgpu_vulkan_image_destroy(*image);
	*image = NULL;
}

/* Free the 72 MiB sky cubemap capture atlas + depth (3072x2048 RGBA16F + D24S8)
 * once xgpu_vulkan_lt_draw() -> xgpu_vulkan_lt_sky_frame() has consumed it into
 * sky_env_raw / sky_map. xgpu_vulkan_image_destroy() defers vkDestroyImage and
 * memory release until vk.serial completes, and vkstream_sky_capture() recreates
 * them lazily on any new map/BSP load or re-capture. */
static void stream_sky_atlas_release_idle(void)
{
	if (!vkstream_sky.atlas && !vkstream_sky.depth)
		return;
	if (!xgpu_vulkan_pt_sources_only())
		return;
	if (!xgpu_vulkan_lt_sky_atmo_active() && xgpu_vulkan_lt_sky_image() &&
		(vkstream_sky.frame & 127u) == 127u)
		return;
	xgpu_vulkan_lt_sky_atlas(NULL, NULL);
	if (vkstream_s->bound_color == vkstream_sky.atlas || vkstream_s->bound_depth == vkstream_sky.depth)
	{
		vkstream_s->bound_mode = -1;
		vkstream_s->bound_color = NULL;
		vkstream_s->bound_depth = NULL;
	}
	xgpu_vulkan_image_destroy(vkstream_sky.atlas);
	xgpu_vulkan_image_destroy(vkstream_sky.depth);
	vkstream_sky.atlas = NULL;
	vkstream_sky.depth = NULL;
	vkstream_sky.cleared_frame = 0;
}

/* Drop any stale-resolution vkstream_decal->light without eagerly reallocating;
 * vkstream_decal_draw() lazily allocates it only when a deferred decal is drawn. */
static void stream_decal_light_drop_stale(void)
{
	if (vkstream_decal->light &&
		(xgpu_vulkan_image_description(vkstream_decal->light)->width != vkstream_prepass.width ||
		 xgpu_vulkan_image_description(vkstream_decal->light)->height != vkstream_prepass.height))
		prepass_release_image(&vkstream_decal->light);
}

/* the twins' definitions and entries, made once (0: none can be) */
static int prepass_tables(void)
{
	if (vkstream_prepass.definitions)
		return 1;
	vkstream_prepass.definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*vkstream_prepass.definitions));
	vkstream_prepass.entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*vkstream_prepass.entries));
	if (vkstream_prepass.definitions && vkstream_prepass.entries)
		return 1;
	free(vkstream_prepass.definitions);
	free(vkstream_prepass.entries);
	vkstream_prepass.definitions = NULL;
	vkstream_prepass.entries = NULL;
	return 0;
}

/* an occluder's twin (xgpu_stream_world_ao_twin) of a lit model (a
surface lighting itself, the first-person weapon's among them: the pass
lights its pixels as any model's, by its own projection, the old light pass), made
one that writes its pixel's inputs as a model with the world's light would
(its light the model's, or the vertices' where it is lit for each), its
depth test the draw's own; nonzero where it was */
static int lt_model_twin(struct xgpu_stream_pipeline_define *twin, const struct xgpu_stream_pipeline_define *definition)
{
	const struct xgpu_stream_pipeline_key *key = &definition->key;
	uint8_t light;

	if (twin->pixel_program.ambient_occlusion != XGPU_STREAM_WORLD_AO_OCCLUDER ||
		(key->lighting != _lighting_model && key->lighting != _lighting_model_point &&
		key->lighting != _lighting_model_split))
		return 0;
	light = key->lighting == _lighting_model_split ? XGPU_AMBIENT_OCCLUSION_LIGHT_VERTEX :
		XGPU_AMBIENT_OCCLUSION_LIGHT_MODEL;
	twin->key.pixel.ambient_occlusion = twin->pixel_program.ambient_occlusion =
		(uint8_t)(XGPU_STREAM_WORLD_AO_INPUTS | light);
	twin->key.depth_function = key->depth_function;
	return 1;
}

/* HALO_LT_TWINS_LOG=1 (checking): each pipeline the pre-pass draws, once,
what its twin is (inputs, an occluder, none) and why */
static void prepass_twin_log(uint32_t id, const struct xgpu_stream_pipeline_define *definition, uint8_t twin)
{
	static int on = -1;
	static uint8_t *said;
	const struct xgpu_stream_pipeline_key *key = &definition->key;

	if (on < 0)
		on = getenv("HALO_LT_TWINS_LOG") && atoi(getenv("HALO_LT_TWINS_LOG")) > 0;
	if (!on || (!said && !(said = calloc(XGPU_STREAM_PIPELINES, 1))) || said[id])
		return;
	said[id] = 1;
	host_logf(HOST_LOG_WARN, "vulkan: twin: pipeline %u: %s (occlusion %02x, lighting %u, depth test %u write %u "
		"function %u, blend %u source %u, colour mask %x)", id, !twin ? "none" : (twin & 0x10u) ?
		"inputs" : "occluder", definition->pixel_program.ambient_occlusion, key->lighting, key->depth_test,
		key->depth_write, key->depth_function, key->blend, key->pixel.source_blend, key->color_mask);
}

/* a draw of the pre-pass: its pipeline's twin's (xgpu_stream_world_ao_twin:
where it has the world's light read from its pixels, or is an occluder; its
shaders made now, a few a frame); else none */
/* the material pass's targets bound: the material's (into, then cleared
where first bound this frame) or the pre-pass's own again */
void vkstream_material_bind(int into)
{
	static const float zero[4];
	int32_t whole[1][4];
	int k, fog_needed;

	if (into)
		vkstream_pt_prepass_depth_clear_flush(1);
	if (into == vkstream_material->bound)
		return;
	fog_needed = vkstream_material_fog_needed();
	vkstream_coalesced_draw_flush();
	vkstream_s->bound_mode = -1;
	whole[0][0] = whole[0][1] = 0;
	whole[0][2] = (int32_t)vkstream_prepass.width;
	whole[0][3] = (int32_t)vkstream_prepass.height;
	xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
	if (into && !vkstream_material->cleared)
	{
		if (vkstream_prepass.pt_native)
		{
			struct xgpu_vulkan_image *clear_extras[1] = { vkstream_material->targets[2] };

			xgpu_vulkan_set_extra_targets(clear_extras, 1, vkstream_material->targets[0]);
			xgpu_vulkan_set_target_views(vkstream_material->targets[0], NULL, 0, 1);
			xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
				XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS | XGPU_VULKAN_CLEAR_EXTRAS, zero, 1.0f, 0);
			xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
		}
		else
		{
			/* Collapse the material.targets[0..2] (or [0..3] when fog MRT is needed) clear passes
			 * into a single LOAD_OP_CLEAR multi-attachment pass. */
			struct xgpu_vulkan_image *clear_extras[3] = {
				vkstream_material->targets[1], vkstream_material->targets[2], vkstream_material->targets[3]
			};

			xgpu_vulkan_set_extra_targets(clear_extras, fog_needed ? 3 : 2, vkstream_material->targets[0]);
			xgpu_vulkan_set_target_views(vkstream_material->targets[0], NULL, 0, 1);
			xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
				XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS | XGPU_VULKAN_CLEAR_EXTRAS, zero, 1.0f, 0);
			xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
			for (k = 4; k < 6 + (vkstream_material->check > 0 ? 4 : 0); k++)
			{
				/* (the pre-pass's own inputs and guides as they are: cleared with
				it) */
				if ((k == 4 || k == 5) && vkstream_material->replaces)
					continue;
				xgpu_vulkan_set_target_views(k < 6 ? vkstream_material->words[k - 4] :
					vkstream_material->check_images[k - 6], NULL, 0, 1);
				xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS, zero,
					1.0f, 0);
			}
		}
		vkstream_material->cleared = 1;
	}
	vkstream_material->bound = into;
	if (into)
	{
		if (vkstream_prepass.pt_native)
		{
			struct xgpu_vulkan_image *extras[3] = { vkstream_material->targets[2], vkstream_prepass.inputs, vkstream_prepass.guides };

			xgpu_vulkan_set_extra_targets(extras, 3, vkstream_material->targets[0]);
			xgpu_vulkan_set_target_views(vkstream_material->targets[0], vkstream_prepass_depth_image(), 0, 1);
		}
		else
		{
			struct xgpu_vulkan_image *extras[7] = { vkstream_material->targets[1], vkstream_material->targets[2],
				vkstream_material->replaces ? vkstream_prepass.inputs : vkstream_material->words[0], vkstream_material->replaces ? vkstream_prepass.guides : vkstream_material->words[1],
				vkstream_material->targets[3], vkstream_material->check_images[0], vkstream_material->check_images[2] };

			xgpu_vulkan_set_extra_targets(extras, vkstream_material->check > 0 ? 7 : fog_needed ? 5 : 4, vkstream_material->targets[0]);
			xgpu_vulkan_set_target_views(vkstream_material->targets[0], vkstream_prepass_depth_image(), 0, 1);
		}
	}
	else
	{
		if (xgpu_vulkan_lt_mode() && vkstream_prepass.guides)
			xgpu_vulkan_set_motion_target(vkstream_prepass.guides, vkstream_prepass.inputs);
		xgpu_vulkan_set_target_views(vkstream_prepass.inputs, vkstream_prepass_depth_image(), 0, 1);
	}
}

/* the flags of the light pass's words a material draw writes, as its
twin's (lt/material_draw.frag's MATERIAL_FLAG_*): the structure's the
lightmap pass's twin's (its inputs, its stage 3 the incident direction's
cube: rasterizer_xbox_environment.c's texture modes 0x00018401); a model's
its own twin's (prepass_draw: inputs, an occluder or none; its per-pixel
shading and material maps, its reflection's cube) */
static float material_flags(const struct xgpu_stream_pipeline_define *definition, int model)
{
	struct xgpu_stream_pipeline_define twin;
	struct xgpu_pixel_program pixel;
	unsigned flags = 0, maps;

	/* (the lightmap pass's depth test: rasterizer_xbox_environment.c's
	D3DCMP_LESSEQUAL) */
	vkstream_material->depth_function = XGPU_COMPARE_LESS_EQUAL;
	vkstream_material->depth_write = 1;
	if (!model)
		return (float)(MATERIAL_FLAG_INPUTS | MATERIAL_FLAG_CUBE);
	twin = *definition;
	if (!xgpu_stream_world_ao_twin(&twin))
		return 0.0f;
	if (xgpu_vulkan_lt_mode())
		(void)lt_model_twin(&twin, definition);
	/* (its twin's depth test: an occluder's strictly nearer; and the
	draw's alpha test, its program's D3DCMP_* function (the Xbox's, from
	D3DCMP_NEVER 0x200) as 1 to 8: MATERIAL_ALPHA_SHIFT) */
	vkstream_material->depth_function = twin.key.depth_function;
	vkstream_material->depth_write = twin.key.depth_write;
	flags = definition->pixel_program.alpha_test >= D3DCMP_NEVER && definition->pixel_program.alpha_test <= D3DCMP_ALWAYS ?
		(unsigned)(definition->pixel_program.alpha_test - D3DCMP_NEVER + 1) << MATERIAL_ALPHA_SHIFT : 0u;
	if (!(twin.pixel_program.ambient_occlusion & 0x10u))
		return (float)(flags | MATERIAL_FLAG_OCCLUDER);
	flags |= MATERIAL_FLAG_INPUTS;
	/* (its shading the dynamic lights' as a model's: prepass_draw) */
	twin.pixel_program.dynamic_lights = XGPU_DYNAMIC_LIGHTS_MODEL;
	vkstream_pixel_program_convert(&twin.pixel_program, &pixel);
	if (pixel.per_pixel_lighting)
	{
		flags |= MATERIAL_FLAG_PER_PIXEL;
		maps = (unsigned)xgpu_pixel_program_material_maps(&pixel, twin.key.pixel.texture_modes);
		if (maps & XGPU_TEXTURE_MODES_NORMAL_MAP)
			flags |= MATERIAL_FLAG_NORMAL_MAP;
		if (maps & XGPU_TEXTURE_MODES_ORM_MAP)
			flags |= MATERIAL_FLAG_ORM_MAP;
	}
	if (pixel.stages[3].mode == XGPU_TEXTURE_CUBEMAP)
		flags |= MATERIAL_FLAG_CUBE;
	return (float)flags;
}

/* a draw of the material pass's (its uniforms' material[0]: the game's
structure_render_materials) drawn as its material's evaluation; nonzero
where it was one (drawn or not) */
int vkstream_material_draw(const struct draw_input *input)
{
	uint32_t id = vkstream_s->pipeline_id;
	const struct xgpu_stream_pipeline_define *definition = vkstream_s->definition;
	struct xgpu_vulkan_pipeline_description pipeline = vkstream_s->pipeline;
	struct stream_pipeline *entry;
	uint32_t gen;
	int model;

	if (!MATERIAL_TAGGED() || MATERIAL_KIND() == MATERIAL_KIND_LIGHTMAP)
		return 0;
	if (!xgpu_vulkan_lt_mode() || !id || id >= XGPU_STREAM_PIPELINES || !definition || vkstream_material->failed ||
		(!vkstream_s->preparing && vkstream_prepass.pt_native))
		return 1;
	if (!vkstream_material->definitions)
	{
		vkstream_material->definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*vkstream_material->definitions));
		vkstream_material->entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*vkstream_material->entries));
		vkstream_material->check_entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*vkstream_material->check_entries));
		vkstream_material->check_definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*vkstream_material->check_definitions));
		vkstream_material->fragment = xgpu_vulkan_lt_kernel("material_draw.frag");
		vkstream_material->fragment_model = xgpu_vulkan_lt_kernel("material_draw_model.frag");
		vkstream_material->fragment_opaque = xgpu_vulkan_lt_kernel("material_draw_opaque.frag");
		vkstream_material->fragment_model_opaque = xgpu_vulkan_lt_kernel("material_draw_model_opaque.frag");
		vkstream_material->fragment_check = xgpu_vulkan_lt_kernel("material_draw_check.frag");
		vkstream_material->fragment_model_check = xgpu_vulkan_lt_kernel("material_draw_model_check.frag");
		vkstream_material->check_made = vkstream_material->check > 0;
		if (!vkstream_material->definitions || !vkstream_material->entries || !vkstream_material->check_entries || !vkstream_material->check_definitions ||
			!vkstream_material->fragment || !vkstream_material->fragment_model || !vkstream_material->fragment_check || !vkstream_material->fragment_model_check)
		{
			vkstream_material->failed = 1;
			return 1;
		}
	}
	if (!vkstream_s->preparing && (!vkstream_material->targets[0] || !vkstream_material->targets[1] || !vkstream_material->targets[2] ||
		(vkstream_material_fog_needed() && !vkstream_material->targets[3]) ||
		(vkstream_material->replaces ? !vkstream_prepass.inputs || !vkstream_prepass.guides : !vkstream_material->words[0] || !vkstream_material->words[1])))
		return 1;
	/* (the structure's lit as the structure's: its vertex shader hands on
	the world's normal, binormal, tangent and position; a model's lit as
	it is, its light and reflection's tint its vertex colours) */
	model = MATERIAL_KIND() == MATERIAL_KIND_MODEL || MATERIAL_KIND() == MATERIAL_KIND_FIRST_PERSON;
	/* (the check toggled: every pipeline made again) */
	if (vkstream_material->check_made != (vkstream_material->check > 0))
	{
		vkstream_material->check_made = vkstream_material->check > 0;
		memset(vkstream_material->entries, 0, XGPU_STREAM_PIPELINES * sizeof(*vkstream_material->entries));
		memset(vkstream_material->check_entries, 0, XGPU_STREAM_PIPELINES * sizeof(*vkstream_material->check_entries));
		memset(vkstream_material->definitions, 0, XGPU_STREAM_PIPELINES * sizeof(*vkstream_material->definitions));
	}
	gen = vkstream_s->pipeline_gen[id];
	if (!gen)
		gen = vkstream_s->pipeline_gen[id] = 1;
	entry = &vkstream_material->entries[id];
	if (entry->defined_gen != gen || entry->defined_model != (uint8_t)model)
	{
		struct xgpu_stream_pipeline_define lit = *definition;

		if (!model)
			lit.key.lighting = XGPU_LIGHTING_ENVIRONMENT;
		/* (its vertex colours the whole vertex light, as the check's classic
		takes it: no light left to its pixels; the evaluation reads none of it
		but the check's reproduction) */
		lit.key.pixel.per_pixel_lighting = lit.pixel_program.per_pixel_lighting = 0;
		vkstream_material->definitions[id] = lit;
		memset(entry, 0, sizeof(*entry));
		entry->defined_gen = gen;
		entry->defined_model = (uint8_t)model;
		memset(&vkstream_material->check_entries[id], 0, sizeof(vkstream_material->check_entries[id]));
		/* (the check's classic: the game's own pixel shader as the
		classic renderer makes it, without the enhanced dynamic lights,
		display.hdr's tags or a traced reflection; its variant without the
		light transport: draw_pipeline) */
		vkstream_material->check_definitions[id] = *definition;
		vkstream_material->check_definitions[id].key.pixel.dynamic_lights = 0;
		vkstream_material->check_definitions[id].pixel_program.dynamic_lights = 0;
		/* (the program's too, which the translation reads: a key's alone
		left display.hdr's self-illumination past white in the classic) */
		vkstream_material->check_definitions[id].key.pixel.hdr = 0;
		vkstream_material->check_definitions[id].pixel_program.hdr = 0;
		/* (and its light the vertices', as the evaluation's v0: no light
		found again at each pixel) */
		vkstream_material->check_definitions[id].key.pixel.per_pixel_lighting = 0;
		vkstream_material->check_definitions[id].pixel_program.per_pixel_lighting = 0;
		vkstream_material->check_definitions[id].key.pixel.texture_modes &= ~XGPU_TEXTURE_MODES_RT_REFLECTION;
	}
	vkstream_material->flags = material_flags(definition, model);
	if (vkstream_material->replaces && xgpu_vulkan_pt_on())
		vkstream_material->flags = (float)((unsigned)vkstream_material->flags | MATERIAL_FLAG_PT);
	if (!vkstream_material_fog_needed())
		vkstream_material->flags = (float)((unsigned)vkstream_material->flags | MATERIAL_FLAG_NO_FOG);
	{
		int alpha_tested;

		if (model)
			alpha_tested = ((((unsigned)vkstream_material->flags) >> MATERIAL_ALPHA_SHIFT) & 15u) != 0u;
		else
		{
			uint32_t midx = vkstream_s->uniforms.material[0] >= 0.5f ? (uint32_t)(vkstream_s->uniforms.material[0] + 0.5f) - 1u : UINT32_MAX;
			alpha_tested = midx == UINT32_MAX || xgpu_vulkan_rt_material_alpha_tested(midx);
		}
		vkstream_material->fragment_drawn = vkstream_material->check > 0 ? (model ? vkstream_material->fragment_model_check : vkstream_material->fragment_check) :
			(!alpha_tested && (model ? vkstream_material->fragment_model_opaque : vkstream_material->fragment_opaque)) ?
				(model ? vkstream_material->fragment_model_opaque : vkstream_material->fragment_opaque) :
				(model ? vkstream_material->fragment_model : vkstream_material->fragment);
	}
	if (!vkstream_s->preparing)
		vkstream_material_bind(1);
	if (!vkstream_material->logged && !vkstream_s->preparing)
	{
		vkstream_material->logged = 1;
		host_logf(HOST_LOG_WARN, "vulkan: material pass: its first draw (material %u)",
			(unsigned)(vkstream_s->uniforms.material[0] + 0.5f) - 1u);
	}
	vkstream_material->is_model = model;
	vkstream_material->relief[0] = vkstream_material->relief[1] = vkstream_material->relief[2] = 0.0f;
	if (model && vkstream_s->uniforms.material[0] >= 0.5f)
	{
		uint32_t mat_index = (uint32_t)(vkstream_s->uniforms.material[0] + 0.5f) - 1u;

		(void)xgpu_vulkan_lt2_material_relief(mat_index, &vkstream_material->relief[0], &vkstream_material->relief[1],
			&vkstream_material->relief[2]);
	}
	if (vkstream_material->check > 0 && !model && vkstream_material->counted &&
		(uint32_t)(vkstream_s->uniforms.material[0] + 0.5f) - 1u < XGPU_WORLD_RT_MATERIALS)
		vkstream_material->counted[(uint32_t)(vkstream_s->uniforms.material[0] + 0.5f) - 1u][3]++;
	/* (the evaluation record's bump map: its map 4) */
	vkstream_material->bump = model ? NULL : xgpu_vulkan_rt_material_map((uint32_t)(vkstream_s->uniforms.material[0] + 0.5f) - 1u, 4);
	vkstream_material->illumination = model ? NULL :
		xgpu_vulkan_rt_material_map((uint32_t)(vkstream_s->uniforms.material[0] + 0.5f) - 1u, 5);
	vkstream_material->illumination_point = !model && (xgpu_vulkan_rt_material_class((uint32_t)(vkstream_s->uniforms.material[0] +
		0.5f) - 1u) & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION_UNFILTERED) != 0;
	/* (in the twins' place, a model whose twin is none, or a blended one,
	drawn over the surface behind it, whose material it then keeps (R5;
	material_blended): none) */
	if (vkstream_material->replaces && model && (!((unsigned)vkstream_material->flags & (MATERIAL_FLAG_INPUTS | MATERIAL_FLAG_OCCLUDER)) ||
		vkstream_material_blended(definition)))
	{
		vkstream_material->flags = 0.0f;
		vkstream_material->is_model = 0;
		vkstream_material->relief[0] = vkstream_material->relief[1] = vkstream_material->relief[2] = 0.0f;
		return 1;
	}
	vkstream_material->drawing = entry;
	vkstream_material->making = 1;
	if (!vkstream_s->preparing)
		vkstream_material->drawn = 1;
	vkstream_s->definition = &vkstream_material->definitions[id];
	/* (the map's preparation makes its pipeline first, as the rest; one it
	did not (a model first lit by a variant of the dynamic lights in play)
	made on the compilers and the draw left out until it is, a frame or
	two: a frame of other guides for that model costs less than the frame
	a compile on the render thread stops (80 ms each, a burst of them a
	second on b30). Waited for only where frames are fixed: a replay's,
	exact) */
	(void)vkstream_draw_pipeline(input, 0);
	vkstream_material->drawing = NULL;
	vkstream_material->making = 0;
	vkstream_material->flags = 0.0f;
	vkstream_material->is_model = 0;
	vkstream_material->relief[0] = vkstream_material->relief[1] = vkstream_material->relief[2] = 0.0f;
	vkstream_material->bump = NULL;
	vkstream_material->illumination = NULL;
	vkstream_material->synth_sampler = VK_NULL_HANDLE;
	vkstream_s->definition = definition;
	vkstream_s->pipeline = pipeline;
	vkstream_s->pipeline_id = id;
	/* (HALO_LT_MATERIAL_CHECK: the game's own texture pass of it, into the
	check's classic image, then the material's targets again) */
	if (vkstream_material->check > 0 && !vkstream_s->preparing && vkstream_material->check_images[1])
	{
		vkstream_coalesced_draw_flush();
		vkstream_s->bound_mode = -1;
		xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
		xgpu_vulkan_set_target_views(vkstream_material->check_images[1], vkstream_prepass.depth, 0, 1);
		vkstream_material->check_drawing = &vkstream_material->check_entries[id];
		vkstream_s->definition = &vkstream_material->check_definitions[id];
		(void)vkstream_draw_pipeline(input, 0);
		vkstream_coalesced_draw_flush();
		vkstream_material->check_drawing = NULL;
		vkstream_s->definition = definition;
		vkstream_s->pipeline = pipeline;
		vkstream_s->pipeline_id = id;
		vkstream_material->bound = 0;
		vkstream_material_bind(1);
	}
	vkstream_s->world_now = 0;
	return 1;
}

/* HALO_LT_MATERIAL_CHECK (M3's classic reproduction of S): a structure's
lightmap pass drawn as the game's own (its pixel shader as the classic
renderer makes it: no enhanced dynamic lights, occlusion or display.hdr
tags), unblended into check_images[3] over the twins' depth, equal, with its
lightmap (stage 2) black: its final combiner, L b material_color + r0
(rasterizer_xbox_environment.c's lightmap pass), is then r0 alone, the
self-illumination S, beside the evaluation's (lt/material_draw.frag's
class image's gba: Material's illumination); compared in
material_words_check */
void vkstream_material_illumination_check(const struct draw_input *input)
{
	static const float zero[4];
	uint32_t id = vkstream_s->pipeline_id;
	const struct xgpu_stream_pipeline_define *definition = vkstream_s->definition;
	struct xgpu_vulkan_pipeline_description pipeline = vkstream_s->pipeline;
	struct xgpu_stream_pipeline_define classic;

	if (vkstream_s->preparing || !id || id >= XGPU_STREAM_PIPELINES || !definition || !vkstream_material->check_images[3] ||
		!vkstream_material->check_entries || !vkstream_material->check_definitions)
		return;
	if (!vkstream_material->black)
	{
		int32_t one[1][4] = { { 0, 0, 1, 1 } };

		vkstream_material->black = vkstream_prepass_image(NULL, XGPU_VULKAN_FORMAT_RGBA16F, 1, 1, 0);
		if (!vkstream_material->black)
			return;
		vkstream_coalesced_draw_flush();
		vkstream_s->bound_mode = -1;
		xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
		xgpu_vulkan_set_target_views(vkstream_material->black, NULL, 0, 1);
		xgpu_vulkan_clear((const int32_t (*)[4])one, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS, zero,
			1.0f, 0);
	}
	classic = *definition;
	classic.key.pixel.dynamic_lights = classic.pixel_program.dynamic_lights = 0;
	classic.key.pixel.hdr = classic.pixel_program.hdr = 0;
	classic.key.pixel.per_pixel_lighting = classic.pixel_program.per_pixel_lighting = 0;
	classic.key.pixel.ambient_occlusion = classic.pixel_program.ambient_occlusion = 0;
	classic.key.pixel.texture_modes &= ~XGPU_TEXTURE_MODES_RT_REFLECTION;
	if (memcmp(&classic, &vkstream_material->check_definitions[id], sizeof(classic)))
	{
		vkstream_material->check_definitions[id] = classic;
		memset(&vkstream_material->check_entries[id], 0, sizeof(vkstream_material->check_entries[id]));
	}
	vkstream_coalesced_draw_flush();
	vkstream_s->bound_mode = -1;
	xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
	xgpu_vulkan_set_target_views(vkstream_material->check_images[3], vkstream_prepass.depth, 0, 1);
	vkstream_material->check_drawing = &vkstream_material->check_entries[id];
	vkstream_material->check_black = 1;
	vkstream_s->definition = &vkstream_material->check_definitions[id];
	vkstream_s->world_now = 1;
	(void)vkstream_draw_pipeline(input, 0);
	vkstream_coalesced_draw_flush();
	vkstream_s->bound_mode = -1;
	vkstream_s->world_now = 0;
	vkstream_material->check_black = 0;
	vkstream_material->check_drawing = NULL;
	vkstream_s->definition = definition;
	vkstream_s->pipeline = pipeline;
	vkstream_s->pipeline_id = id;
	/* (the pre-pass's own targets again: material_bind's) */
	if (xgpu_vulkan_lt_mode() && vkstream_prepass.guides)
		xgpu_vulkan_set_motion_target(vkstream_prepass.guides, vkstream_prepass.inputs);
	xgpu_vulkan_set_target_views(vkstream_prepass.inputs, vkstream_prepass.depth, 0, 1);
}

/* the material pass's targets this frame, where it drew (lt's guides:
xgpu_vulkan_lt.h); 0 none */
int xgpu_vulkan_stream_material_targets(struct xgpu_vulkan_image *out[3])
{
	vkstream_coalesced_draw_flush();
	if (!vkstream_material->drawn)
		return 0;
	out[0] = vkstream_material->targets[0];
	out[1] = vkstream_material->targets[1] ? vkstream_material->targets[1] : vkstream_material->targets[0];
	out[2] = vkstream_material->targets[2];
	return 1;
}

/* a model's fog the material pass wrote this frame (lt/material_draw.frag's
fog: the compose's); NULL none */
struct xgpu_vulkan_image *xgpu_vulkan_stream_material_fog(void)
{
	return vkstream_material->drawn ? (vkstream_material->targets[3] ? vkstream_material->targets[3] : vkstream_material->targets[0]) : NULL;
}

void vkstream_prepass_draw(const struct draw_input *input)
{
	uint32_t id = vkstream_s->pipeline_id;
	const struct xgpu_stream_pipeline_define *definition = vkstream_s->definition;
	struct xgpu_stream_pipeline_define twin;
	struct xgpu_vulkan_pipeline_description pipeline = vkstream_s->pipeline;
	struct stream_pipeline *entry;
	struct variant variant;
	int made, motion;

	/* (the structure's material draws its own; a twin after them into the
	pre-pass's targets again; a model's draw its twin first, draw_input) */
	if (MATERIAL_KIND() == MATERIAL_KIND_STRUCTURE && vkstream_material_draw(input))
		return;
	if (!id || id >= XGPU_STREAM_PIPELINES || !definition || !prepass_tables())
		return;
	twin = *definition;
	made = xgpu_stream_world_ao_twin(&twin);
	/* (the ray-traced lighting: a lit model drawn as an occluder, a character or a
	moving object without the world's light (the Flood), its inputs and
	guides written all the same, so that the pass and its denoiser see it:
	its normal, owner, distance and motion; the first-person weapon's too) */
	if (made && xgpu_vulkan_lt_mode())
		(void)lt_model_twin(&twin, definition);
	prepass_twin_log(id, definition, made ? twin.pixel_program.ambient_occlusion : 0);
	/* (checking: each structure material's lightmap passes' twins) */
	if (vkstream_material->check > 0 && MATERIAL_TAGGED() && MATERIAL_KIND() == MATERIAL_KIND_LIGHTMAP &&
		(vkstream_material->counted || (vkstream_material->counted = calloc(XGPU_WORLD_RT_MATERIALS, sizeof(*vkstream_material->counted)))))
	{
		uint32_t at = (uint32_t)(vkstream_s->uniforms.material[0] + 0.5f) - 1u;

		if (at < XGPU_WORLD_RT_MATERIALS)
			vkstream_material->counted[at][!made ? 2 : (twin.pixel_program.ambient_occlusion & 0x10u) ? 0 : 1]++;
	}
	/* (checking: a twin with inputs of a draw without a material) */
	if (made && (twin.pixel_program.ambient_occlusion & 0x10u) && vkstream_material->check > 0 && !MATERIAL_TAGGED() &&
		(vkstream_material->untagged || (vkstream_material->untagged = calloc(XGPU_STREAM_PIPELINES, sizeof(uint32_t)))))
		vkstream_material->untagged[id]++;
	if (!made)
		return;
	/* Only switch out of the 6-MRT material pass when a draw actually emits a
	 * pre-pass twin (prevents non-twin draws from splitting the 6-MRT pass). */
	if (vkstream_material->bound)
		vkstream_material_bind(0);
	/* (the ray-traced lighting: a twin with the world's light is drawn with the dynamic
	lights' shading, so it shades its bump or normal map's normal for the
	guides: the structure's as the structure's, the rest as a model's,
	whether or not lights reach the draw now, so that one twin serves both
	and the map's preparation makes it) */
	if (xgpu_vulkan_lt_mode() && (twin.pixel_program.ambient_occlusion & 0x10u))
		twin.key.pixel.dynamic_lights = twin.pixel_program.dynamic_lights = twin.key.lighting ==
			XGPU_LIGHTING_ENVIRONMENT ? XGPU_DYNAMIC_LIGHTS_ENVIRONMENT : XGPU_DYNAMIC_LIGHTS_MODEL;
	/* (the ray-traced lighting: a twin with inputs writes its motion into the guides) */
	motion = xgpu_vulkan_lt_mode() && (twin.pixel_program.ambient_occlusion & 0x10u);
	entry = &vkstream_prepass.entries[id];
	if (memcmp(&twin, &vkstream_prepass.definitions[id], sizeof(twin)))
	{
		vkstream_prepass.definitions[id] = twin;
		memset(entry, 0, sizeof(*entry));
	}
	vkstream_variant_current(&twin.key, &variant);
	variant.integer_attributes = twin.key.immediate ? 0 : input->integers;
	if (entry->state != XGPU_STREAM_PIPELINE_MADE || memcmp(&entry->variant, &variant, sizeof(variant)))
	{
		/* (the replay, the ray-traced lighting: every twin made as it is first drawn,
		its pipeline waited for: a pixel without its inputs has none of the
		pass's light) */
		if (entry->state == XGPU_STREAM_PIPELINE_FAILED ||
			(!vkstream_s->preparing && vkstream_prepass.twins_made >= WORLD_AO_TWINS_A_FRAME &&
			!vkstream_world_waited()))
			return;
		/* (not made as the map was prepared: a miss, as a pipeline's; none
		limited while it is) */
		if (!vkstream_s->preparing)
		{
			if (vkstream_s->prepared && !(vkstream_s->pt_lean_prepared && !vkstream_pt_primary_wanted()))
				vkstream_shaders_missed("a twin's", &twin);
			vkstream_prepass.twins_made++;
		}
		if (entry->state == XGPU_STREAM_PIPELINE_MADE)
			entry->state = XGPU_STREAM_PIPELINE_UNKNOWN;
		vkstream_prepass.motion_making = motion;
		made = vkstream_pipeline_shaders(entry, &vkstream_prepass.definitions[id], &variant);
		vkstream_prepass.motion_making = 0;
		if (!made)
			return;
	}
	vkstream_pt_prepass_depth_clear_flush(1);
	vkstream_prepass.motion_drawing = motion;
	vkstream_s->definition = &vkstream_prepass.definitions[id];
	/* (an occluder's: strictly nearer) */
	vkstream_s->pipeline.depth_function = twin.key.depth_function;
	vkstream_prepass.drawing = entry;
	vkstream_s->world_now = vkstream_world_waited() && !vkstream_s->preparing;
	(void)vkstream_draw_pipeline(input, 1);
	vkstream_s->world_now = 0;
	vkstream_prepass.drawing = NULL;
	vkstream_prepass.motion_drawing = 0;
	vkstream_s->definition = definition;
	vkstream_s->pipeline = pipeline;
	vkstream_s->pipeline_id = id;
}

/* the pass's triangle over a rectangle of the occlusion's image, reading
the inputs, the history (the last pass's occlusion; the filter's, this
one's) and the occlusion's set */
/* (the rays' pass's changes after the struct: xgpu_spirv.c's
WORLD_AO_PASS_CHANGES_OFFSET, within the uniforms' range) */
_Static_assert(sizeof(struct xgpu_world_ao_pass) == 176 + 16 * XGPU_WORLD_CASCADES, "the AO pass's changes' offset");
_Static_assert(sizeof(struct xgpu_world_ao_pass) + 16 * (1 + XGPU_WORLD_AO_CHANGES) <= 192 * 16,
	"the AO pass's changes within its uniforms");

static void prepass_pass_draw(struct xgpu_vulkan_image *into, const int32_t rectangle[4],
	const struct xgpu_world_ao_pass *uniforms, const struct xgpu_vulkan_pipeline_description *pass,
	struct xgpu_vulkan_image *history)
{
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	void *bytes;
	int stage;

	memset(&draw, 0, sizeof(draw));
	draw.pipeline = xgpu_vulkan_pipeline_ready(pass);
	if (!draw.pipeline)
		return;
	for (stage = 0; stage < 4; stage++)
	{
		draw.textures[stage].image = stage == XGPU_SPIRV_WORLD_AO_PASS_INPUTS ? vkstream_prepass.inputs : NULL;
		draw.textures[stage].kind = XGPU_VULKAN_IMAGE_2D;
		draw.textures[stage].sampler = vkstream_prepass.sampler;
	}
	/* (the history; the distance-field scene's cascades, linear) */
	draw.textures[XGPU_SPIRV_WORLD_AO_PASS_HISTORY].image = history;
	draw.textures[XGPU_SPIRV_WORLD_AO_PASS_CASCADES].image = xgpu_vulkan_world_ao_cascades_image();
	draw.textures[XGPU_SPIRV_WORLD_AO_PASS_CASCADES].kind = XGPU_VULKAN_IMAGE_3D;
	draw.textures[XGPU_SPIRV_WORLD_AO_PASS_CASCADES].sampler = vkstream_prepass.linear;
	/* (the draw set's uniforms' range, which the constants' share) */
	bytes = vkstream_stream_upload(192 * 16, 256, &draw.uniforms);
	if (!bytes)
		return;
	memset(bytes, 0, 192 * 16);
	memcpy(bytes, uniforms, sizeof(*uniforms));
	/* (the rays' pass's: after them, the objects changed, their count and
	spheres: xgpu_spirv.c's WORLD_AO_PASS_CHANGES) */
	if (pass == &vkstream_prepass.rays)
	{
		float *changes = (float *)((unsigned char *)bytes + sizeof(*uniforms));

		changes[0] = (float)vkstream_prepass.change_count;
		if (vkstream_prepass.change_count > 0)
			memcpy(changes + 4, vkstream_prepass.changes, (size_t)vkstream_prepass.change_count * 4u * sizeof(float));
	}
	draw.constants = draw.uniforms;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.viewport[0] = dynamic.scissor[0] = rectangle[0];
	dynamic.viewport[1] = dynamic.scissor[1] = rectangle[1];
	dynamic.viewport[2] = dynamic.scissor[2] = rectangle[2] - rectangle[0];
	dynamic.viewport[3] = dynamic.scissor[3] = rectangle[3] - rectangle[1];
	dynamic.depth_range[1] = 1.0f;
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	draw.ambient_occlusion = 1;
	/* (HALO_VULKAN_DRAW_TIMES: the pass's own kind, "aofe") */
	draw.kind[0] = 0xfe;
	vkstream_coalesced_draw_flush();
	vkstream_s->bound_mode = -1;
	xgpu_vulkan_set_target_views(into, NULL, 0, 1);
	xgpu_vulkan_draw(&draw);
}


/* HALO_LT_MATERIAL_CHECK=1 with HALO_LT_MATERIAL_CHECK_REPORT=<file>
(checking; M2b's gate): at the pre-pass's end, the inputs and guides the
material draws wrote (material.words) against the twins' (the pre-pass's
own), word for word, by each pixel's class (the check's class image: the
structure's, a model's, the first-person weapon's; none, a pixel no
material draw drew), into the file: each class's pixels, the twins'
pixels with inputs (PRESENT) and the material draws', the mismatches of
each word (the guides where the twin's inputs are PRESENT alone: an
occluder writes none), their largest difference (the normals' in snorm
steps, the distance's relative), and the first mismatches' words */
/* a half float's value (the check's images: read as halves) */
static double check_half(uint16_t h)
{
	int exponent = (h >> 10) & 31;
	double mantissa = (double)(h & 1023), value;

	value = !exponent ? ldexp(mantissa, -24) : exponent == 31 ? (mantissa ? NAN : INFINITY) :
		ldexp(1.0 + mantissa / 1024.0, exponent - 15);
	return (h & 0x8000) ? -value : value;
}

static void material_words_check(void)
{
	static const char *const class_names[4] = { "none", "structure", "model", "first-person weapon" };
	static const char *const word_names[8] = { "inputs.normal", "inputs.flags", "inputs.distance", "inputs.owner",
		"guides.shaded", "guides.normal", "guides.material", "guides.motion" };
	const char *path = getenv("HALO_LT_MATERIAL_CHECK_REPORT");
	uint32_t *twin_inputs = NULL, *twin_guides = NULL, *mine_inputs = NULL, *mine_guides = NULL;
	uint16_t *classes = NULL, *illumination = NULL;
	unsigned long pixels[4] = { 0 }, present[4] = { 0 }, mine_present[4] = { 0 }, wrong[4][8] = { { 0 } };
	/* (the structure's S: its pixels with classic's, those whose 8-bit
	operand differs, the most it differs by, in steps) */
	unsigned long lit_pixels = 0, lit_wrong = 0, lit_none = 0, lit_by[4] = { 0 };
	int lit_largest = 0, lit_shown = 0;
	/* (a model's reflection tint v1, a ray's hit's from the record against
	the draw's own: the pixels, those apart by an 8-bit step or more, the
	most, in steps; the class's green, lt/material_draw.frag) */
	unsigned long tint_pixels = 0, tint_wrong = 0;
	int tint_largest = 0;
	double largest[4][8] = { { 0 } };
	uint32_t width = vkstream_prepass.width, height = vkstream_prepass.height, x, y;
	int shown[4][8] = { { 0 } }, c, w;
	FILE *out = NULL;

	if (!path || !*path || vkstream_material->check <= 0 || !vkstream_material->drawn || !vkstream_prepass.guides || !vkstream_material->check_images[2])
		return;
	vkstream_coalesced_draw_flush();
	if (xgpu_vulkan_read_words(vkstream_prepass.inputs, 0, &twin_inputs) != 1 ||
		xgpu_vulkan_read_words(vkstream_prepass.guides, 0, &twin_guides) != 1 ||
		xgpu_vulkan_read_words(vkstream_material->words[0], 0, &mine_inputs) != 1 ||
		xgpu_vulkan_read_words(vkstream_material->words[1], 0, &mine_guides) != 1 ||
		xgpu_vulkan_read_halves(vkstream_material->check_images[2], 0, &classes) != 1 || !(out = fopen(path, "w")))
		goto done;
	/* (classic's S, where it was drawn this frame) */
	if (vkstream_material->check_images[3] && xgpu_vulkan_read_halves(vkstream_material->check_images[3], 0, &illumination) != 1)
	{
		free(illumination);
		illumination = NULL;
	}
	for (y = 0; y < height; y++)
	{
		for (x = 0; x < width; x++)
		{
			size_t at = ((size_t)y * width + x) * 4;
			/* (the class's half: 0.25 0x3400, 0.5 0x3800, 0.75 0x3A00) */
			uint16_t half = classes[at];
			int is = half == 0x3400 ? 1 : half == 0x3800 ? 2 : half == 0x3A00 ? 3 : 0;
			int twin_present = (twin_inputs[at + 1] & XGPU_WORLD_AO_INPUT_PRESENT) != 0;

			pixels[is]++;
			present[is] += twin_present;
			if (is == 2 || is == 3)
			{
				int steps = (int)floor(check_half(classes[at + 1]) * 255.0 + 0.5);

				tint_pixels++;
				tint_wrong += steps > 0;
				if (steps > tint_largest)
					tint_largest = steps;
			}
			/* (the structure's S, the evaluation's (the class's gba) against
			classic's: each channel the 8-bit operand the combiners hold) */
			if (is == 1 && illumination)
			{
				int k, most = 0;

				lit_pixels++;
				for (k = 0; k < 3; k++)
				{
					int a = (int)floor(check_half(classes[at + 1 + k]) * 255.0 + 0.5);
					int b = (int)floor(check_half(illumination[at + k]) * 255.0 + 0.5);

					if (abs(a - b) > most)
						most = abs(a - b);
				}
				if (most)
				{
					lit_wrong++;
					/* (by how much: 1 step, 2-3, 4-15, more; and where classic
					drew none there, its draw not the surface's at that pixel) */
					lit_by[most <= 1 ? 0 : most <= 3 ? 1 : most <= 15 ? 2 : 3]++;
					lit_none += illumination[at + 3] == 0;
					if (most > lit_largest)
						lit_largest = most;
					if (lit_shown < 24)
					{
						lit_shown++;
						fprintf(out, "mismatch illumination at %u,%u: material %.4f %.4f %.4f, classic %.4f %.4f "
							"%.4f\n", x, y, check_half(classes[at + 1]), check_half(classes[at + 2]),
							check_half(classes[at + 3]), check_half(illumination[at]),
							check_half(illumination[at + 1]), check_half(illumination[at + 2]));
					}
				}
			}
			mine_present[is] += (mine_inputs[at + 1] & XGPU_WORLD_AO_INPUT_PRESENT) != 0;
			for (w = 0; w < 8; w++)
			{
				uint32_t a = w < 4 ? twin_inputs[at + w] : twin_guides[at + w - 4];
				uint32_t b = w < 4 ? mine_inputs[at + w] : mine_guides[at + w - 4];
				double difference = 1.0;

				if (a == b || (w >= 4 && !twin_present))
					continue;
				wrong[is][w]++;
				if (w == 0 || w == 4 || w == 5 || w == 7)
				{
					int da = abs((int)(int16_t)(a & 0xFFFF) - (int)(int16_t)(b & 0xFFFF));
					int db = abs((int)(int16_t)(a >> 16) - (int)(int16_t)(b >> 16));

					difference = da > db ? da : db;
				}
				else if (w == 2)
				{
					float fa, fb;

					memcpy(&fa, &a, 4);
					memcpy(&fb, &b, 4);
					difference = fabs((double)fa - fb) / (fabs((double)fa) > 1.0e-20 ? fabs((double)fa) : 1.0);
				}
				if (difference > largest[is][w])
					largest[is][w] = difference;
				if (shown[is][w] < 3)
				{
					shown[is][w]++;
					fprintf(out, "mismatch %s at %u,%u (%s): twin %08x, material %08x (twin inputs %08x; guides "
						"twin %08x %08x %08x, material %08x %08x %08x)\n", word_names[w], x, y, class_names[is], a, b,
						twin_inputs[at + 1], twin_guides[at], twin_guides[at + 1], twin_guides[at + 2], mine_guides[at],
						mine_guides[at + 1], mine_guides[at + 2]);
				}
			}
		}
	}
	for (x = 0; vkstream_material->untagged && x < XGPU_STREAM_PIPELINES; x++)
	{
		const struct xgpu_stream_pipeline_define *untagged = vkstream_s->definitions[x];
		struct xgpu_pixel_program program;

		if (!vkstream_material->untagged[x] || !untagged)
			continue;
		vkstream_pixel_program_convert(&untagged->pixel_program, &program);
		fprintf(out, "no material: pipeline %u, %u draws, lighting %u, occlusion %02x, stage modes %u %u %u %u, "
			"vertex program %08x%08x\n", x, vkstream_material->untagged[x], untagged->key.lighting,
			untagged->pixel_program.ambient_occlusion, program.stages[0].mode, program.stages[1].mode,
			program.stages[2].mode, program.stages[3].mode, untagged->key.vertex_program[1], untagged->key.vertex_program[0]);
	}
	for (x = 0; vkstream_material->counted && x < XGPU_WORLD_RT_MATERIALS; x++)
	{
		if (vkstream_material->counted[x][3] && vkstream_material->counted[x][3] != vkstream_material->counted[x][0])
			fprintf(out, "structure material %u: %u material draws, its lightmap passes' twins: %u inputs, %u "
				"occluders, %u none\n", x, vkstream_material->counted[x][3], vkstream_material->counted[x][0], vkstream_material->counted[x][1],
				vkstream_material->counted[x][2]);
	}
	for (c = 0; c < 4; c++)
	{
		fprintf(out, "class %s: %lu px, twin inputs %lu px, material inputs %lu px\n", class_names[c], pixels[c],
			present[c], mine_present[c]);
		for (w = 0; w < 8; w++)
			fprintf(out, "    %s: %lu wrong (largest %.6g)\n", word_names[w], wrong[c][w], largest[c][w]);
	}
	fprintf(out, "model reflection tint (a hit's v1, f = N.V, against the draw's): %lu px, %lu apart (largest %d "
		"steps of 255)\n", tint_pixels, tint_wrong, tint_largest);
	if (illumination)
		fprintf(out, "structure illumination: %lu px, %lu wrong (largest %d steps of 255; 1 step %lu, 2-3 %lu, "
			"4-15 %lu, more %lu; classic none drawn %lu)\n", lit_pixels, lit_wrong, lit_largest, lit_by[0], lit_by[1],
			lit_by[2], lit_by[3], lit_none);
done:
	if (out)
		fclose(out);
	free(twin_inputs);
	free(twin_guides);
	free(mine_inputs);
	free(mine_guides);
	free(classes);
	free(illumination);
}

/* Only the classic world AO mode consumes these history images. The material
   pre-pass also feeds LT2 and its fallback, which read the surface inputs directly. */
static void prepass_draw_occlusion(const struct xgpu_world_ao_pass *given)
{
	const int32_t *corners = given->corners;
	int32_t scale = given->camera[3][3] >= 2.0f ? 2 : 1;
	int32_t rectangle[4];
	struct xgpu_world_ao_pass uniforms = *given;
	uint32_t width = (vkstream_prepass.width + (uint32_t)scale - 1) / (uint32_t)scale;
	uint32_t height = (vkstream_prepass.height + (uint32_t)scale - 1) / (uint32_t)scale;
	int axis;

	for (axis = 0; axis < 2; axis++)
	{
		int32_t size = (int32_t)(axis ? vkstream_prepass.height : vkstream_prepass.width);
		int32_t low = corners[axis] < 0 ? 0 : corners[axis] > size ? size : corners[axis];
		int32_t high = corners[axis + 2] < low ? low : corners[axis + 2] > size ? size : corners[axis + 2];

		rectangle[axis] = low / scale;
		rectangle[axis + 2] = (high + scale - 1) / scale;
	}
	/* (the last pass's occlusion kept as the history, this one's drawn
	into the other: two in turn) */
	{
		struct xgpu_vulkan_image *last = vkstream_prepass.pixels;

		vkstream_prepass.pixels = vkstream_prepass.history;
		vkstream_prepass.history = last;
	}
	vkstream_prepass.pixels = vkstream_prepass_image(vkstream_prepass.pixels, XGPU_VULKAN_FORMAT_RGBA32F, width, height, 1);
	if (!vkstream_prepass.history || xgpu_vulkan_image_description(vkstream_prepass.history)->width != width ||
		xgpu_vulkan_image_description(vkstream_prepass.history)->height != height)
		uniforms.history[0] = 0.0f;
	/* ("ray_traced": its scene built first, then the pass with ray
	queries; without them, or before the scene or the pipeline is made,
	the distance-field scene's rays) */
	{
		const struct xgpu_vulkan_pipeline_description *pass = &vkstream_prepass.pass;

		if (uniforms.history[3] == 2.0f)
		{
			/* (with its filter, which reads its texels for the surfaces) */
			if (vkstream_prepass.rays_shader && xgpu_vulkan_pipeline_ready(&vkstream_prepass.rays) && vkstream_prepass.filter_shader &&
				xgpu_vulkan_pipeline_ready(&vkstream_prepass.filter) && xgpu_vulkan_rt_build())
			{
				pass = &vkstream_prepass.rays;
				vkstream_prepass.change_count = xgpu_vulkan_rt_ao_changes(&vkstream_prepass.changes);
			}
			else
				uniforms.history[3] = 1.0f;
			/* (said as it begins and stops) */
			if ((pass == &vkstream_prepass.rays) != vkstream_prepass.rays_drawn)
			{
				vkstream_prepass.rays_drawn = pass == &vkstream_prepass.rays;
				host_logf(HOST_LOG_INFO, "vulkan: display.ambient_occlusion \"ray_traced\": the pass's rays %s",
					vkstream_prepass.rays_drawn ? "traced by ray queries" : "stepped through the distance-field scene");
			}
		}
		if (vkstream_prepass.pixels && rectangle[2] > rectangle[0] && rectangle[3] > rectangle[1] &&
			xgpu_vulkan_pipeline_ready(pass))
		{
			/* (the history, read where it is this window's and the same
			pass's) */
			if ((pass == &vkstream_prepass.rays) != vkstream_prepass.history_rays)
				uniforms.history[0] = 0.0f;
			vkstream_prepass.history_rays = pass == &vkstream_prepass.rays;
			prepass_pass_draw(vkstream_prepass.pixels, rectangle, &uniforms, pass, uniforms.history[0] != 0.0f ?
				vkstream_prepass.history : NULL);
			/* ("ray_traced": the surfaces read its filter's, where it is
			made; the pass's texels stay the next one's history) */
			if (pass == &vkstream_prepass.rays && !(vkstream_prepass.filtered = vkstream_prepass_image(vkstream_prepass.filtered,
				XGPU_VULKAN_FORMAT_RGBA32F, width, height, 1)))
				xgpu_vulkan_world_ao_set_pixels(NULL);
			else if (pass == &vkstream_prepass.rays)
			{
				prepass_pass_draw(vkstream_prepass.filtered, rectangle, &uniforms, &vkstream_prepass.filter, vkstream_prepass.pixels);
				xgpu_vulkan_world_ao_set_pixels(vkstream_prepass.filtered);
				if (!vkstream_prepass.filter_said)
				{
					vkstream_prepass.filter_said = 1;
					host_logf(HOST_LOG_INFO, "vulkan: display.ambient_occlusion \"ray_traced\": its occlusion "
						"filtered (the 3x3 texels of the same surface)");
				}
			}
			else
				xgpu_vulkan_world_ao_set_pixels(vkstream_prepass.pixels);
		}
	}
}

void vkstream_pt_deferred_flush(void)
{
	static unsigned char *no_lights;
	struct stream_target *color;
	struct xgpu_vulkan_image *decal_light;
	const unsigned char *cells;
	int can_fuse;

	if (!vkstream_material->pt_deferred)
		return;
	vkstream_coalesced_draw_flush();
	vkstream_decal_run_end();
	vkstream_material->pt_deferred = 0;
	decal_light = vkstream_decal->pending ? vkstream_decal->light : NULL;
	cells = vkstream_lights_cells;
	if (!cells)
	{
		if (!no_lights)
			no_lights = calloc(1, DYNAMIC_LIGHTS_CELLS_SIZE);
		cells = no_lights;
	}
	xgpu_vulkan_pass_owner("PT");
	color = vkstream_target_get(vkstream_material->pt_snap.color_id);
	can_fuse = vkstream_material->pt_snap.color_image &&
		xgpu_vulkan_image_storage(vkstream_material->pt_snap.color_image);
	if (vkstream_pending_clear.active)
	{
		int can_discard = vkstream_pending_clear.has_color && !vkstream_pending_clear.has_depth &&
			vkstream_material->pt_snap.color_image == vkstream_pending_clear.color_image && can_fuse &&
			xgpu_vulkan_lt_sky_atmo_active() && !vkstream_material->pt_snap.clear_sky &&
			!xgpu_vulkan_lt2_bake_holding() && xgpu_vulkan_lt2_bake_lattice() && vkstream_sky.frame > 0 &&
			vkstream_material->pt_snap.full[0] <= 0 && vkstream_material->pt_snap.full[1] <= 0 &&
			vkstream_material->pt_snap.full[2] >= (int32_t)vkstream_pending_clear.width &&
			vkstream_material->pt_snap.full[3] >= (int32_t)vkstream_pending_clear.height;

		if (can_discard)
		{
			vkstream_pending_clear.has_color = 0;
			vkstream_pending_clear.color_id = 0;
			vkstream_pending_clear.color_image = NULL;
			vkstream_pending_clear.active = 0;
			vkstream_pass_trace.discarded_clears++;
		}
		else
		{
			vkstream_pending_clear_flush(1, 1, 0);
		}
	}
	xgpu_vulkan_lt2_set_decal_light(decal_light);
	xgpu_vulkan_lt2_keep_spec_half(0);
	xgpu_vulkan_lt_compose_target(can_fuse ? vkstream_material->pt_snap.color_image : NULL,
		vkstream_material->pt_snap.clear_sky);
	if (!xgpu_vulkan_lt_draw(vkstream_prepass.inputs, &vkstream_material->pt_snap.lt_pass, cells, &vkstream_lights_block))
		xgpu_vulkan_rt_bounce_draw(vkstream_prepass.inputs, &vkstream_material->pt_snap.lt_pass);
	else
		stream_sky_atlas_release_idle();
	if (xgpu_vulkan_lt2_held())
		vkstream_lt2_held_frame = 1;
	if (!xgpu_vulkan_lt2_held())
	{
		xgpu_vulkan_lt_compose_clear(vkstream_material->pt_snap.clear_sky);
		if (xgpu_vulkan_lt_composed_inline())
		{
			vkstream_material->composed = 1;
			if (color && color->image == vkstream_material->pt_snap.color_image)
				color->written++;
		}
		else
		{
			vkstream_material->composed = xgpu_vulkan_lt_compose(vkstream_material->pt_snap.color_image,
				vkstream_material->pt_snap.color_format, vkstream_material->pt_snap.full, &vkstream_material->pt_snap.lt_pass,
				vkstream_prepass.inputs, decal_light, 0);
			if (vkstream_material->composed && color && color->image == vkstream_material->pt_snap.color_image)
				color->written++;
		}
		if (vkstream_material->composed && xgpu_vulkan_lt2_pt_linear_hdr() && color &&
			color->image == vkstream_material->pt_snap.color_image && color->format == XGPU_VULKAN_FORMAT_RGBA16F)
		{
			color->pt_linear = 1;
			vkstream_s->pt_linear_3d = 1;
		}
		vkstream_refraction.copied_from = NULL;
	}
	xgpu_vulkan_lt2_set_decal_light(NULL);
	vkstream_decal->pending = 0;
	vkstream_decal->cleared = 0;
	if (!vkstream_material->composed && !xgpu_vulkan_lt2_held())
		xgpu_vulkan_fail("material pass: the light not composed (%s%s): the structure left out",
			!vkstream_material->pt_snap.color_image ? "no window colour" : !xgpu_vulkan_rt_bounce_image() ?
			"no light: " : "the compose's targets or pipeline",
			!vkstream_material->pt_snap.color_image || xgpu_vulkan_rt_bounce_image() ? "" : "lt2 drew none");
	if (vkstream_material->pt_vis_count)
	{
		uint32_t i;

		for (i = 0; i < vkstream_material->pt_vis_count; i++)
			(void)xgpu_vulkan_lt2_visibility_rays(&vkstream_material->pt_vis[i].record, vkstream_material->pt_vis[i].counter);
		vkstream_material->pt_vis_count = 0;
	}
	if (vkstream_material->pt_window_ended)
	{
		vkstream_material->pt_window_ended = 0;
		vkstream_sky.deferred_drawn = 0;
		vkstream_prepass.primed_depth = 0;
		vkstream_prepass.direct_depth = 0;
		vkstream_prepass.primary_drawn = 0;
		vkstream_prepass.motion_depth_snapshotted = 0;
		vkstream_prepass.replay_needed = 0;
		xgpu_vulkan_light_shadows_end();
		xgpu_vulkan_rt_bounce_end();
		if (vkstream_prepass.active)
		{
			vkstream_sky_deferred_end();
			vkstream_prepass.active = 0;
		}
		xgpu_vulkan_world_ao_set_pixels(NULL);
	}
	xgpu_vulkan_pass_owner(NULL);
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("pt_deferred_flush", vkstream_material->pt_snap.color_image, NULL, vkstream_sky.category);
	vkstream_targets_bind();
}

static void stream_pt_build_fp_camera(float out[4][4], const float world_cam[4][4],
	const float world_clip[4][4], const float fp_clip[4][4])
{
	float t = world_cam[2][3];
	float r2, d2, mr, md;
	int k;

	if (!(t > 0.0f))
	{
		/* Derive FP tangent scale t_fp = tan(fp_fov/2) / tan(world_fov/2) = ||world_row1_perp|| / ||fp_row1_perp||
		 * so Mode 2 early flush (before PREPASS_END delivers viewmodel_projection_tangent_scale) is exact. */
		float w3_2 = world_clip[3][0] * world_clip[3][0] + world_clip[3][1] * world_clip[3][1] +
			world_clip[3][2] * world_clip[3][2];
		float f3_2 = fp_clip[3][0] * fp_clip[3][0] + fp_clip[3][1] * fp_clip[3][1] +
			fp_clip[3][2] * fp_clip[3][2];
		float w13 = w3_2 > 1.0e-12f ? (world_clip[1][0] * world_clip[3][0] + world_clip[1][1] * world_clip[3][1] +
			world_clip[1][2] * world_clip[3][2]) / w3_2 : 0.0f;
		float f13 = f3_2 > 1.0e-12f ? (fp_clip[1][0] * fp_clip[3][0] + fp_clip[1][1] * fp_clip[3][1] +
			fp_clip[1][2] * fp_clip[3][2]) / f3_2 : 0.0f;
		float wp2 = 0.0f, fp2 = 0.0f;

		for (k = 0; k < 3; k++)
		{
			float wp = world_clip[1][k] - w13 * world_clip[3][k];
			float fp = fp_clip[1][k] - f13 * fp_clip[3][k];
			wp2 += wp * wp;
			fp2 += fp * fp;
		}
		t = (wp2 > 1.0e-12f && fp2 > 1.0e-12f) ? sqrtf(wp2 / fp2) : 1.0f;
		if (!(t > 0.05f && t < 10.0f))
			t = 1.0f;
	}
	memcpy(out, world_cam, sizeof(float[4][4]));
	r2 = world_cam[2][0] * world_cam[2][0] + world_cam[2][1] * world_cam[2][1] + world_cam[2][2] * world_cam[2][2];
	d2 = world_cam[3][0] * world_cam[3][0] + world_cam[3][1] * world_cam[3][1] + world_cam[3][2] * world_cam[3][2];
	mr = r2 > 1.0e-12f ? (world_cam[1][0] * world_cam[2][0] + world_cam[1][1] * world_cam[2][1] +
		world_cam[1][2] * world_cam[2][2]) / r2 : 0.0f;
	md = d2 > 1.0e-12f ? (world_cam[1][0] * world_cam[3][0] + world_cam[1][1] * world_cam[3][1] +
		world_cam[1][2] * world_cam[3][2]) / d2 : 0.0f;
	for (k = 0; k < 3; k++)
	{
		float off = world_cam[2][k] * mr + world_cam[3][k] * md;
		out[1][k] = world_cam[1][k] - off + off * t;
		out[2][k] = world_cam[2][k] * t;
		out[3][k] = world_cam[3][k] * t;
	}
	out[2][3] = t;
}

/* Defensive viewport invariant for Mode 2 VisBuf / pre-pass capture: every valid
 * full-screen or split-screen viewport lies within [0, width] x [0, height] of the
 * pre-pass target. A stale display-scale viewport on a render-scale target (e.g.
 * 1920x1080 on a 1280x720 target) fails this check and must never feed vkCmdSetViewport
 * or xgpu_vulkan_lt_drawn(). */
static int prepass_viewport_within_target(const int32_t viewport[4], uint32_t width, uint32_t height)
{
	if (!viewport || width == 0 || height == 0)
		return 0;
	return viewport[0] >= 0 && viewport[1] >= 0 && viewport[2] > 0 && viewport[3] > 0 &&
		(int64_t)viewport[0] + (int64_t)viewport[2] <= (int64_t)width &&
		(int64_t)viewport[1] + (int64_t)viewport[3] <= (int64_t)height;
}

void vkstream_pt_primary_flush(const struct xgpu_world_ao_pass *end_pass)
{
	struct xgpu_world_ao_pass pass_use;
	struct xgpu_vulkan_image *depth_img;
	struct xgpu_vulkan_lt2_primary_params p;
	int32_t active_viewport[4];
	int drawn_valid, prev_same_viewport, fp_valid, fp_prev_same;
	int axis;

	if (vkstream_prepass.primary_drawn || !vkstream_pt_primary_active() || !vkstream_prepass.world_camera_captured)
		return;
	drawn_valid = vkstream_prepass.drawn_set &&
		prepass_viewport_within_target(vkstream_prepass.drawn_viewport, vkstream_prepass.width, vkstream_prepass.height);
	if (vkstream_prepass.drawn_set && !drawn_valid)
	{
		static int warned;

		if (!warned)
		{
			warned = 1;
			host_logf(HOST_LOG_WARN,
				"vulkan: pt_primary_flush drawn_viewport (%d,%d %dx%d) exceeds prepass target (%ux%u); falling back to pass corners",
				vkstream_prepass.drawn_viewport[0], vkstream_prepass.drawn_viewport[1],
				vkstream_prepass.drawn_viewport[2], vkstream_prepass.drawn_viewport[3],
				vkstream_prepass.width, vkstream_prepass.height);
		}
	}
	if (end_pass)
	{
		pass_use = *end_pass;
	}
	else
	{
		if (!vkstream_prepass.begin_camera_valid)
			return;
		memset(&pass_use, 0, sizeof(pass_use));
		memcpy(pass_use.camera, vkstream_prepass.begin_camera, sizeof(pass_use.camera));
		if (drawn_valid)
		{
			pass_use.corners[0] = vkstream_prepass.drawn_viewport[0];
			pass_use.corners[1] = vkstream_prepass.drawn_viewport[1];
			pass_use.corners[2] = vkstream_prepass.drawn_viewport[0] + vkstream_prepass.drawn_viewport[2];
			pass_use.corners[3] = vkstream_prepass.drawn_viewport[1] + vkstream_prepass.drawn_viewport[3];
		}
		else
		{
			pass_use.corners[0] = 0;
			pass_use.corners[1] = 0;
			pass_use.corners[2] = (int32_t)vkstream_prepass.width;
			pass_use.corners[3] = (int32_t)vkstream_prepass.height;
		}
		if (drawn_valid)
		{
			float drawn[4];

			xgpu_vulkan_lt_drawn(pass_use.corners, (const float (*)[4])vkstream_prepass.drawn_conversion,
				vkstream_prepass.drawn_scale, vkstream_prepass.drawn_offset, vkstream_prepass.drawn_screen_offset,
				vkstream_prepass.drawn_viewport, drawn);
			/* Use xgpu_vulkan_lt_drawn_camera (NOT xgpu_vulkan_lt_drawn_pass) so PREPASS_END's
			 * lt_drawn_before history state is never double-advanced! */
			xgpu_vulkan_lt_drawn_camera(pass_use.camera, drawn);
		}
		xgpu_vulkan_rt_set_camera(pass_use.camera);
	}
	if (drawn_valid)
	{
		memcpy(active_viewport, vkstream_prepass.drawn_viewport, sizeof(active_viewport));
	}
	else
	{
		active_viewport[0] = pass_use.corners[0];
		active_viewport[1] = pass_use.corners[1];
		active_viewport[2] = pass_use.corners[2] - pass_use.corners[0];
		active_viewport[3] = pass_use.corners[3] - pass_use.corners[1];
	}

	depth_img = vkstream_prepass_depth_image();
	if (end_pass)
		vkstream_targets_bind();
	if (!depth_img || !vkstream_material->targets[0] || !vkstream_material->targets[2] ||
		!vkstream_prepass.inputs || !vkstream_prepass.guides)
		return;

	prev_same_viewport = vkstream_prepass.prev_world_camera_valid &&
		!memcmp(vkstream_prepass.prev_world_viewport, active_viewport, sizeof(vkstream_prepass.prev_world_viewport));
	{
		/* Wave 24A (Window 1: Prepass/VisBuf overlap): in Mode 2 VisBuf, none of the raster/shade
		 * shaders read the TLAS, light grid, glow summaries, or weather roof. Batch AS scene +
		 * lt2_lights_grid + lt2_lights_glow + lt2_weather_roof into ONE vk.async_queue submission
		 * before Mode 2 VisBuf starts on vk.queue, and wait right before PT compute in lt2_draw(). */
		int prepass_async = (xgpu_vulkan_lt2_primary_mode() == 2) && xgpu_vulkan_async_sched_enabled();

		if (prepass_async)
			prepass_async = xgpu_vulkan_async_stage_arm(XGPU_VULKAN_ASYNC_STAGE_PREPASS);
		if (!xgpu_vulkan_rt_build())
		{
			if (prepass_async)
				xgpu_vulkan_lt2_prepass_async_cancel();
			return;
		}
		if (prepass_async)
		{
			if (prev_same_viewport && vkstream_lights_cells)
				xgpu_vulkan_lt2_prepass_async_prepare(&pass_use, vkstream_lights_cells, &vkstream_lights_block);
			(void)xgpu_vulkan_async_stage_kick(XGPU_VULKAN_ASYNC_STAGE_PREPASS,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
				VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR);
		}
	}
	fp_valid = (xgpu_vulkan_lt2_primary_mode() == 2) && vkstream_prepass.fp_camera_captured && !vkstream_prepass.fp_d3d8_drawn;
	fp_prev_same = fp_valid && vkstream_prepass.fp_prev_camera_valid &&
		!memcmp(vkstream_prepass.prev_fp_viewport, active_viewport, sizeof(vkstream_prepass.prev_fp_viewport));

	memset(&p, 0, sizeof(p));
	p.pass = &pass_use;
	p.depth = depth_img;
	p.diffuse = vkstream_material->targets[0];
	p.specular = vkstream_material->targets[1];
	p.emission = vkstream_material->targets[2];
	p.inputs = vkstream_prepass.inputs;
	p.guides = vkstream_prepass.guides;
	memcpy(p.world_depth_line, vkstream_prepass.world_depth_line, sizeof(p.world_depth_line));
	memcpy(p.world_depth_range, vkstream_prepass.world_depth_range, sizeof(p.world_depth_range));
	memcpy(p.world_to_clip, vkstream_prepass.world_to_clip, sizeof(p.world_to_clip));
	memcpy(p.prev_world_to_clip, prev_same_viewport ? vkstream_prepass.prev_world_to_clip : vkstream_prepass.world_to_clip,
		sizeof(p.prev_world_to_clip));
	if (fp_valid)
	{
		stream_pt_build_fp_camera(p.fp_camera, pass_use.camera, vkstream_prepass.world_to_clip, vkstream_prepass.fp_world_to_clip);
		memcpy(p.fp_world_to_clip, vkstream_prepass.fp_world_to_clip, sizeof(p.fp_world_to_clip));
		memcpy(p.fp_prev_world_to_clip, fp_prev_same ? vkstream_prepass.fp_prev_world_to_clip : vkstream_prepass.fp_world_to_clip,
			sizeof(p.fp_prev_world_to_clip));
		memcpy(p.fp_depth_range, vkstream_prepass.fp_depth_range, sizeof(p.fp_depth_range));
		p.fp_valid = 1;
		p.fp_prev_valid = fp_prev_same;
	}
	for (axis = 0; axis < 4; axis++)
		p.viewport[axis] = (float)active_viewport[axis];
	memcpy(p.rectangle, pass_use.corners, sizeof(p.rectangle));
	p.structure_mesh = vkstream_prepass.structure_mesh;
	p.prev_valid = prev_same_viewport;
	p.fp_d3d8_drawn = vkstream_prepass.fp_d3d8_drawn;

	{
		int full_rect = pass_use.corners[0] <= 0 && pass_use.corners[1] <= 0 &&
			pass_use.corners[2] >= (int32_t)vkstream_prepass.width &&
			pass_use.corners[3] >= (int32_t)vkstream_prepass.height;
		int visbuf_clears_inputs = (xgpu_vulkan_lt2_primary_mode() == 2) &&
			!vkstream_prepass.fp_d3d8_drawn && full_rect;
		int visbuf_clears_depth = visbuf_clears_inputs && fp_valid;

		if (!visbuf_clears_depth)
			pt_prepass_depth_only_clear_flush(1);
		if (!visbuf_clears_inputs)
			pt_prepass_inputs_only_clear_flush(1);
		if (xgpu_vulkan_lt2_primary_draw(&p))
		{
			vkstream_pt_prepass_depth_clear_flush(0);
			vkstream_material->drawn = 1;
			vkstream_material->cleared = 1;
			vkstream_prepass.primary_drawn = 1;
		}
		else
		{
			vkstream_pt_prepass_depth_clear_flush(1);
		}
	}
	memcpy(vkstream_prepass.prev_world_to_clip, vkstream_prepass.world_to_clip, sizeof(vkstream_prepass.prev_world_to_clip));
	memcpy(vkstream_prepass.prev_world_viewport, active_viewport, sizeof(vkstream_prepass.prev_world_viewport));
	vkstream_prepass.prev_world_camera_valid = 1;
	if (fp_valid)
	{
		memcpy(vkstream_prepass.fp_prev_world_to_clip, vkstream_prepass.fp_world_to_clip, sizeof(vkstream_prepass.fp_prev_world_to_clip));
		memcpy(vkstream_prepass.prev_fp_viewport, active_viewport, sizeof(vkstream_prepass.prev_fp_viewport));
		vkstream_prepass.fp_prev_camera_valid = 1;
	}
	else
	{
		vkstream_prepass.fp_prev_camera_valid = 0;
	}
}

void vkstream_world_ao_prepass(void *context, const struct xgpu_stream_world_ao_prepass *record)
{
	struct stream_target *target = vkstream_target_get(record->target);

	(void)context;
	vkstream_glass_batch_flush();
	vkstream_coalesced_draw_flush();
	vkstream_s->bound_mode = -1;
	vkstream_lights_restart();
	/* (a map prepared: whether its draws are the pre-pass's in play, their
	twins made with them, prepass_twin_prepare) */
	if (vkstream_s->preparing)
	{
		vkstream_prepass.twins = record->phase == XGPU_WORLD_AO_PREPASS_TWINS;
		return;
	}
	if (record->phase == XGPU_WORLD_AO_PREPASS_TWINS)
		return;
	if (record->phase == XGPU_WORLD_AO_PREPASS_BEGIN)
	{
		static const float zero[4];
		int32_t whole[1][4];

		vkstream_post_3d_view = 0;
		vkstream_sky.deferred_drawn = 0;
		vkstream_hud_batch_flush();
		vkstream_hud_batch_frame_reset();
		vkstream_pt_prepass_depth_clear_flush(0);

		/* Cancel any un-kicked prepass/post snapshots (e.g. menu/native transition) and wait for
		 * prior frame's async volumetric air pass (or any lingering prepass async batch) before
		 * clearing prepass.inputs or rebuilding TLAS. */
		xgpu_vulkan_lt2_prepass_async_cancel();
		xgpu_vulkan_lt2_prepass_async_wait();
		xgpu_vulkan_lt2_air_async_cancel();
		xgpu_vulkan_lt2_air_async_wait_prepass();

		vkstream_material->walk_depth = 0;
		vkstream_material->walk_depth_image = NULL;
		vkstream_s->pt_linear_3d = 0;
		vkstream_material->models_seen = 0;
		vkstream_material->prepass_motion_ready = vkstream_motion.on;
		vkstream_material->models_motion_skipped = 0;
		vkstream_prepass.direct_depth = 0;
		vkstream_prepass.end_depth_writes = 0;
		vkstream_prepass.motion_direct_frame = 0;
		vkstream_prepass.motion_direct_depth_image = NULL;
		vkstream_prepass.motion_depth_snapshotted = 0;
		vkstream_prepass.replay_needed = 0;
		vkstream_prepass.pt_wait_lattice = 0;
		vkstream_material->pt_wait_lattice = 0;
		/* (the decals of the view before composed, before this one's light) */
		vkstream_pt_deferred_flush();
		vkstream_decal_compose_again();

		/* (what the surfaces read: 1, until the pass finds it) */
		xgpu_vulkan_world_ao_set_pixels(NULL);
		xgpu_vulkan_light_shadows_end();
		xgpu_vulkan_rt_bounce_end();
		if (!target || (!xgpu_vulkan_lt_mode() && !prepass_shaders()) || !prepass_tables())
			return;
		/* (debug.pass_times: the pre-pass's draws and its pass, to the END) */
		xgpu_vulkan_pass_owner(xgpu_vulkan_lt_mode() ? "G-BUFFER" : PASS_OWNER_AO);
		{
			struct xgpu_vulkan_image *pt_surf = NULL, *pt_mat = NULL;
			int prim_needs_storage = xgpu_vulkan_lt2_primary_mode() > 0 && xgpu_vulkan_pt_on() &&
				vkstream_pt_fast_path_on();
			int want_pt_native = xgpu_vulkan_lt_mode() && vkstream_material_replacing() && !(vkstream_material->check > 0) &&
				xgpu_vulkan_rt_has_structure() && xgpu_vulkan_lt2_pt_native_gbuffer() &&
				xgpu_vulkan_lt2_primary_mode() > 0 && vkstream_pt_fast_path_on();

			if (want_pt_native && xgpu_vulkan_lt2_pt_native_targets(target->width, target->height, &pt_surf, &pt_mat) &&
				(!prim_needs_storage || (xgpu_vulkan_image_storage(pt_surf) && xgpu_vulkan_image_storage(pt_mat))))
			{
				if (!vkstream_prepass.inputs_aliased)
				{
					prepass_release_image(&vkstream_prepass.inputs);
					if (vkstream_prepass.guides)
					{
						xgpu_vulkan_lt_guides(NULL);
						prepass_release_image(&vkstream_prepass.guides);
					}
				}
				vkstream_prepass.inputs = pt_surf;
				vkstream_prepass.guides = pt_mat;
				vkstream_prepass.inputs_aliased = 1;
				vkstream_prepass.pt_native = 1;
			}
			else
			{
				if (vkstream_prepass.inputs_aliased)
				{
					xgpu_vulkan_lt_guides(NULL);
					vkstream_prepass.inputs = NULL;
					vkstream_prepass.guides = NULL;
					vkstream_prepass.inputs_aliased = 0;
				}
				vkstream_prepass.pt_native = 0;
				xgpu_vulkan_image_async_hint(1);
				vkstream_prepass.inputs = vkstream_prepass_image(vkstream_prepass.inputs, XGPU_VULKAN_FORMAT_RGBA32_UINT, target->width, target->height, 1);
				xgpu_vulkan_image_async_hint(0);
			}
			if (!vkstream_prepass.pt_native && vkstream_s->pt_lean_prepared && vkstream_pt_primary_wanted() &&
				!xgpu_vulkan_lt2_bake_lattice() && vkstream_s->pt_wait_lattice_frames == 0)
			{
				vkstream_prepass.pt_wait_lattice = 1;
				vkstream_s->pt_wait_lattice_frames++;
			}
		}
		/* (the ray-traced lighting: the twins' guides beside their inputs, the second
		colour attachment: xgpu_spirv.h's C1) */
		if (xgpu_vulkan_lt_mode())
		{
			int k, rain_storage = xgpu_vulkan_lt2_rain_active(), blood_storage = xgpu_vulkan_lt2_blood_active(), prim_storage;

			prepass_release_image(&vkstream_prepass.pixels);
			prepass_release_image(&vkstream_prepass.history);
			prepass_release_image(&vkstream_prepass.filtered);
			vkstream_prepass.rays_drawn = 0;
			if (!vkstream_prepass.pt_native)
				vkstream_prepass.guides = vkstream_prepass_image(vkstream_prepass.guides, XGPU_VULKAN_FORMAT_RGBA32_UINT, target->width,
					target->height, 1);
			xgpu_vulkan_lt_guides(vkstream_prepass.guides);
			vkstream_material->replaces = vkstream_material_replacing();
			prim_storage = vkstream_pt_primary_active();
			/* (the material pass's targets: material_draw; and the check's.
			Wave 67: omit STORAGE_BIT on raster-only MRTs to restore hardware DCC/FBC.) */
			vkstream_material->targets[0] = vkstream_prepass_image(vkstream_material->targets[0], vkstream_material_diffuse_format(), target->width,
				target->height, rain_storage || blood_storage || prim_storage);
			if (vkstream_prepass.pt_native)
				prepass_release_image(&vkstream_material->targets[1]);
			else
				vkstream_material->targets[1] = vkstream_prepass_image(vkstream_material->targets[1], vkstream_material_specular_format(), target->width,
					target->height, prim_storage);
			vkstream_material->targets[2] = vkstream_prepass_image(vkstream_material->targets[2], vkstream_material_emission_format(), target->width,
				target->height, blood_storage || prim_storage);
			if (vkstream_material_fog_needed())
				vkstream_material->targets[3] = vkstream_prepass_image(vkstream_material->targets[3], XGPU_VULKAN_FORMAT_RGBA16F, target->width,
					target->height, 0);
			else
				prepass_release_image(&vkstream_material->targets[3]);
			/* The material writer uses prepass.inputs and prepass.guides directly
			   in play. Only the twin comparison needs a second pair of surfaces. */
			for (k = 0; k < 2; k++)
				if (vkstream_material->replaces)
					prepass_release_image(&vkstream_material->words[k]);
				else
					vkstream_material->words[k] = vkstream_prepass_image(vkstream_material->words[k], XGPU_VULKAN_FORMAT_RGBA32_UINT,
						target->width, target->height, 1);
			if (vkstream_material->untagged)
				memset(vkstream_material->untagged, 0, XGPU_STREAM_PIPELINES * sizeof(uint32_t));
			if (vkstream_material->counted)
				memset(vkstream_material->counted, 0, XGPU_WORLD_RT_MATERIALS * sizeof(*vkstream_material->counted));
			for (k = 0; k < 4; k++)
				if (vkstream_material->check > 0)
					vkstream_material->check_images[k] = vkstream_prepass_image(vkstream_material->check_images[k], XGPU_VULKAN_FORMAT_RGBA16F,
						target->width, target->height, 0);
				else
					prepass_release_image(&vkstream_material->check_images[k]);
		}
		vkstream_material->drawn = vkstream_material->bound = vkstream_material->cleared = 0;
		if (!vkstream_prepass.inputs)
			return;
		/* (a walk played twice: the pre-pass begun from the window's depth,
		its own handed to the surfaces' walk at the END; when replacing twins
		under LT/PT, bind the window's depth+stencil directly in Pass 1 to
		avoid depth copies and write FP weapon stencil directly) */
		{
			static int unshared = -1;
			struct stream_target *depth = vkstream_target_get(vkstream_s->depth);
			int cleared = 0;
			float value = 1.0f;
			int fog_needed = vkstream_material_fog_needed();
			int collapsed = xgpu_vulkan_lt_mode() && vkstream_material->replaces && !(vkstream_material->check > 0) &&
				vkstream_material->targets[0] && (vkstream_prepass.pt_native || vkstream_material->targets[1]) && vkstream_material->targets[2] &&
				(!fog_needed || vkstream_material->targets[3]) && vkstream_prepass.guides;
			int want_direct_depth = collapsed && record->replay &&
				!vkstream_debug_switch("HALO_WORLD_AO_DEPTH_UNSHARED", &unshared) &&
				depth && depth->depth && !depth->multisampled && depth->layers <= 1 && depth->image &&
				vkstream_s->views <= 1 && vkstream_s->samples <= 1 &&
				depth->width == target->width && depth->height == target->height &&
				xgpu_vulkan_image_description(depth->image)->format == XGPU_VULKAN_FORMAT_D24S8 &&
				xgpu_vulkan_image_description(depth->image)->samples <= 1;

			if (want_direct_depth)
			{
				/* Direct window depth: prepass.depth is unused unless a post-prepass
				 * depth write snapshots it under motion.on (allocated lazily in
				 * prepass_motion_depth_snapshot). Release any stale/unused copy. */
				if (vkstream_prepass.depth && (!vkstream_motion.on ||
					xgpu_vulkan_image_description(vkstream_prepass.depth)->width != target->width ||
					xgpu_vulkan_image_description(vkstream_prepass.depth)->height != target->height))
					prepass_release_image(&vkstream_prepass.depth);
			}
			else
			{
				vkstream_prepass.depth = vkstream_prepass_image(vkstream_prepass.depth, XGPU_VULKAN_FORMAT_D24S8, target->width, target->height, 0);
				if (!vkstream_prepass.depth)
					return;
			}
			if (vkstream_prepass.width != target->width || vkstream_prepass.height != target->height || !vkstream_pt_primary_active())
			{
				vkstream_prepass.prev_world_camera_valid = 0;
				vkstream_prepass.fp_prev_camera_valid = 0;
			}
			if (record->pass.camera[1][0] != 0.0f || record->pass.camera[1][1] != 0.0f ||
				record->pass.camera[1][2] != 0.0f)
			{
				memcpy(vkstream_prepass.begin_camera, record->pass.camera, sizeof(vkstream_prepass.begin_camera));
				vkstream_prepass.begin_camera_valid = 1;
			}
			else
			{
				vkstream_prepass.begin_camera_valid = 0;
			}
			vkstream_prepass.world_camera_captured = 0;
			vkstream_prepass.fp_camera_captured = 0;
			vkstream_prepass.fp_d3d8_drawn = 0;
			vkstream_prepass.primary_drawn = 0;
			vkstream_prepass.width = target->width;
			vkstream_prepass.height = target->height;
			vkstream_prepass.begin_color = vkstream_s->color;
			vkstream_prepass.begin_depth = vkstream_s->depth;
			vkstream_prepass.begin_samples = vkstream_s->samples;
			vkstream_prepass.begin_views = vkstream_s->views;
			vkstream_prepass.begin_base = vkstream_s->base;
			vkstream_prepass.begin_hud_group = vkstream_s->hud_group;
			vkstream_prepass.active = 1;
			vkstream_prepass.drawn_set = 0;
			vkstream_sky.celestial_cleared_frame = 0;
			vkstream_sky.scenery_cleared_frame = 0;
			vkstream_sky.layer_has_celestial = 0;
			vkstream_sky.layer_has_scenery = 0;
			vkstream_material->composed = vkstream_material->owned = 0;
			vkstream_material->away = 0;
			if (want_direct_depth)
			{
				vkstream_prepass.direct_depth = 1;
				vkstream_prepass.primed_depth = vkstream_s->depth;
				if (depth->depth_cleared == depth->image && depth->depth_cleared_writes == depth->depth_writes)
				{
					cleared = 1;
					value = depth->depth_cleared_value;
				}
			}
			else
			{
				if (vkstream_pending_clear.active && vkstream_pending_clear.has_depth)
					vkstream_pending_clear_flush(0, 1, 0);
				vkstream_prepass.primed_depth = record->replay ? vkstream_prepass_prime_begin(&cleared, &value) : 0;
			}
			whole[0][0] = whole[0][1] = 0;
			whole[0][2] = (int32_t)target->width;
			whole[0][3] = (int32_t)target->height;
			/* Collapse 5- or 6-MRT G-buffer + depth clear into one LOAD_OP_CLEAR pass when replacing twins */
			if (collapsed)
			{
				struct xgpu_vulkan_image *depth_img = vkstream_prepass.direct_depth ? depth->image : vkstream_prepass.depth;

				/* If window-begin deferred a full depth+stencil clear on this exact direct depth
				   target, this pass's depth+stencil LOAD_OP_CLEAR absorbs it cleanly (saves 1 pass + 1 clear). */
				if (vkstream_pending_clear.active && vkstream_pending_clear.has_depth &&
					vkstream_prepass.direct_depth && cleared && depth &&
					vkstream_pending_clear.depth_id == vkstream_prepass.primed_depth &&
					vkstream_pending_clear.depth_image == depth->image)
				{
					vkstream_pending_clear.has_depth = 0;
					vkstream_pending_clear.depth_id = 0;
					vkstream_pending_clear.depth_image = NULL;
					if (!vkstream_pending_clear.has_color)
						vkstream_pending_clear.active = 0;
				}
				else if (vkstream_pending_clear.active && vkstream_pending_clear.has_depth)
				{
					vkstream_pending_clear_flush(0, 1, 0);
				}

				xgpu_vulkan_set_motion_target(NULL, NULL);
				if (vkstream_prepass.pt_native && vkstream_pt_primary_active() && xgpu_vulkan_lt2_primary_mode() == 2)
				{
					/* Mode 2 VisBuf PT: VisBuf compute shade overwrites diffuse, emission,
					 * inputs, and guides for every hit pixel (vis.x != 0) and every downstream
					 * shader guards sky pixels with prepass.inputs.z != 0. Clear ONLY
					 * prepass.inputs + depth/stencil here (saves 99 MB/frame 4K VRAM clears on
					 * diffuse + emission); any rare fallback D3D8 material_draw lazily clears
					 * diffuse + emission on demand in material_bind(1). */
					xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
					xgpu_vulkan_set_target_views(vkstream_prepass.inputs, depth_img, 0, 1);
					if (vkstream_pt_collapse_d3d8())
					{
						int clear_d = !(vkstream_prepass.primed_depth && !cleared);
						int clear_s = !(vkstream_prepass.direct_depth && !cleared);

						/* Capture the world camera & viewport right at PREPASS_BEGIN from the
						 * window-begin constants & draw_state so Mode 2 VisBuf PT runs cleanly
						 * even when the guest skips all D3D8 structure_render_materials() draws. */
						if (vkstream_s->uniforms_set && vkstream_s->dynamic.viewport[2] > 0 &&
							vkstream_s->dynamic.viewport[3] > 0 &&
							vkstream_draw_depth_line(vkstream_prepass.world_depth_line))
						{
							if (prepass_viewport_within_target(vkstream_s->dynamic.viewport, target->width, target->height))
							{
								memcpy(vkstream_prepass.drawn_conversion, vkstream_s->constants[SCREEN_CONVERSION],
									sizeof(vkstream_prepass.drawn_conversion));
								memcpy(vkstream_prepass.drawn_scale, vkstream_s->uniforms.viewport_scale,
									sizeof(vkstream_prepass.drawn_scale));
								memcpy(vkstream_prepass.drawn_offset, vkstream_s->uniforms.viewport_offset,
									sizeof(vkstream_prepass.drawn_offset));
								vkstream_prepass.drawn_screen_offset = vkstream_s->uniforms.screen_offset;
								memcpy(vkstream_prepass.drawn_viewport, vkstream_s->dynamic.viewport,
									sizeof(vkstream_prepass.drawn_viewport));
								vkstream_prepass.drawn_set = 1;
							}
							else
							{
								static int warned;

								if (!warned)
								{
									warned = 1;
									host_logf(HOST_LOG_WARN,
										"vulkan: prepass_begin viewport (%d,%d %dx%d) exceeds target (%ux%u); ignoring stale viewport",
										vkstream_s->dynamic.viewport[0], vkstream_s->dynamic.viewport[1],
										vkstream_s->dynamic.viewport[2], vkstream_s->dynamic.viewport[3],
										target->width, target->height);
								}
								vkstream_prepass.drawn_set = 0;
								memset(vkstream_prepass.drawn_viewport, 0, sizeof(vkstream_prepass.drawn_viewport));
							}
							memcpy(vkstream_prepass.world_to_clip, vkstream_s->constants[XGPU_VERTEX_CONSTANT_BIAS - 96],
								sizeof(vkstream_prepass.world_to_clip));
							vkstream_prepass.world_depth_range[0] = vkstream_s->dynamic.depth_range[0];
							vkstream_prepass.world_depth_range[1] = vkstream_s->dynamic.depth_range[1];
							vkstream_prepass.world_camera_captured = 1;
						}
						/* Wave 73A: Defer both prepass.inputs and depth+stencil clears until VisBuf
						 * (which overwrites 100% of prepass.inputs via classify+shade when
						 * !fp_d3d8_drawn && full_rect and clears depth via LOAD_OP_CLEAR when
						 * fp_active && full_rect) or the first fallback consumer. */
						if (vkstream_prepass.inputs)
						{
							prepass_inputs_clear.pending = 1;
							prepass_inputs_clear.image = vkstream_prepass.inputs;
						}
						if ((clear_d || clear_s) && depth_img)
						{
							prepass_depth_clear.pending = 1;
							prepass_depth_clear.image = depth_img;
							prepass_depth_clear.clear_depth = clear_d;
							prepass_depth_clear.clear_stencil = clear_s;
							prepass_depth_clear.depth_value = value;
							prepass_depth_clear.stencil_value = 0u;
						}
					}
					else
					{
						xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
							XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS |
							(vkstream_prepass.primed_depth && !cleared ? 0 : XGPU_VULKAN_CLEAR_DEPTH) |
							(vkstream_prepass.direct_depth && !cleared ? 0 : XGPU_VULKAN_CLEAR_STENCIL),
							zero, value, 0);
					}
					vkstream_material->bound = 0;
					vkstream_material->cleared = 0;
					vkstream_pass_trace.prepass_mrt_clears_saved += 2u;
				}
				else if (vkstream_prepass.pt_native)
				{
					/* Wave 64: 4-MRT PT-native clear — LOAD_OP_CLEAR on diffuse, emission, DI_SURF;
					 * LOAD_OP_DONT_CARE on PT_MAT (saves 132 MB/frame at 4K!). */
					struct xgpu_vulkan_image *extras[3] = {
						vkstream_material->targets[2], vkstream_prepass.inputs, vkstream_prepass.guides
					};

					xgpu_vulkan_set_extra_targets(extras, 3, vkstream_material->targets[0]);
					xgpu_vulkan_set_target_views(vkstream_material->targets[0], depth_img, 0, 1);
					xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
						XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS |
						XGPU_VULKAN_CLEAR_EXTRAS | XGPU_VULKAN_CLEAR_SKIP_LAST_EXTRA |
						(vkstream_prepass.primed_depth && !cleared ? 0 : XGPU_VULKAN_CLEAR_DEPTH) |
						(vkstream_prepass.direct_depth && !cleared ? 0 : XGPU_VULKAN_CLEAR_STENCIL),
						zero, value, 0);
					vkstream_material->bound = 1;
					vkstream_material->cleared = 1;
				}
				else
				{
					struct xgpu_vulkan_image *extras[5] = {
						vkstream_material->targets[1], vkstream_material->targets[2], vkstream_prepass.inputs, vkstream_prepass.guides, vkstream_material->targets[3]
					};

					xgpu_vulkan_set_extra_targets(extras, fog_needed ? 5 : 4, vkstream_material->targets[0]);
					xgpu_vulkan_set_target_views(vkstream_material->targets[0], depth_img, 0, 1);
					xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
						XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS | XGPU_VULKAN_CLEAR_EXTRAS |
						(vkstream_prepass.primed_depth && !cleared ? 0 : XGPU_VULKAN_CLEAR_DEPTH) |
						(vkstream_prepass.direct_depth && !cleared ? 0 : XGPU_VULKAN_CLEAR_STENCIL),
						zero, value, 0);
					vkstream_material->bound = 1;
					vkstream_material->cleared = 1;
				}
				if (vkstream_pass_trace.active)
					vkstream_pt_pass_trace_mark("prepass_begin_clear",
						vkstream_material->bound ? vkstream_material->targets[0] : vkstream_prepass.inputs, depth_img, vkstream_sky.category);
			}
			else
			{
				if (vkstream_pending_clear.active && vkstream_pending_clear.has_depth)
					vkstream_pending_clear_flush(0, 1, 0);
				if (xgpu_vulkan_lt_mode() && vkstream_prepass.guides)
					xgpu_vulkan_set_motion_target(vkstream_prepass.guides, vkstream_prepass.inputs);
				xgpu_vulkan_set_target_views(vkstream_prepass.inputs, vkstream_prepass.depth, 0, 1);
				/* (the depth cleared where it is not the window's copy: to 1, or
				to the window's clear's depth, prepass_prime_begin) */
				xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS |
					(vkstream_prepass.primed_depth && !cleared ? 0 : XGPU_VULKAN_CLEAR_DEPTH) | XGPU_VULKAN_CLEAR_STENCIL, zero,
					value, 0);
				if (vkstream_pass_trace.active)
					vkstream_pt_pass_trace_mark("prepass_begin_clear", vkstream_prepass.inputs, vkstream_prepass.depth, vkstream_sky.category);
			}
		}
		return;
	}
	if (record->phase == XGPU_WORLD_AO_PREPASS_END && vkstream_prepass.active)
	{
		vkstream_sky_deferred_end();
		/* (the material pass's targets, where they are bound, let go of) */
		if (vkstream_material->bound)
		{
			xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
			vkstream_material->bound = 0;
		}
		/* (the ray-traced lighting: the guides' attachment let go of) */
		if (xgpu_vulkan_lt_mode())
			xgpu_vulkan_set_motion_target(NULL, NULL);
		/* (HALO_LT_MATERIAL_CHECK_REPORT: the material draws' words against
		the twins') */
		material_words_check();
		const int32_t *corners = record->pass.corners;
		/* (the window's corners, forward glass's rays': glass_trace) */
		memcpy(vkstream_glass.corners, corners, sizeof(vkstream_glass.corners));
		int axis;

		vkstream_prepass.active = 0;
		/* (the ray-traced lighting: the light pass's cameras the raster's, this frame's
		by its draws' conversion, the frame before's by that frame's: each
		pixel's ray the one its drawn sample was found along. No draw, no
		pixel with a surface: the cameras as given) */
		struct xgpu_world_ao_pass lt_pass = record->pass;

		if (vkstream_prepass.drawn_set &&
			prepass_viewport_within_target(vkstream_prepass.drawn_viewport, vkstream_prepass.width, vkstream_prepass.height))
		{
			float drawn[4];

			xgpu_vulkan_lt_drawn(corners, (const float (*)[4])vkstream_prepass.drawn_conversion, vkstream_prepass.drawn_scale,
				vkstream_prepass.drawn_offset, vkstream_prepass.drawn_screen_offset, vkstream_prepass.drawn_viewport, drawn);
			xgpu_vulkan_lt_drawn_pass(&lt_pass, drawn);
		}
		xgpu_vulkan_rt_set_camera(xgpu_vulkan_lt_mode() ? lt_pass.camera : record->pass.camera);

		if (vkstream_pt_primary_active() && vkstream_prepass.world_camera_captured && !vkstream_prepass.primary_drawn)
			vkstream_pt_primary_flush(&lt_pass);
		vkstream_pt_prepass_depth_clear_flush(1);

		if (!xgpu_vulkan_lt_mode())
			prepass_draw_occlusion(&record->pass);
		/* (display.shadows "ray_traced": the dynamic lights' shadows, from
		the pre-pass's inputs, for the lights the cells name:
		xgpu_vulkan_light_shadows.c) */
		/* (the ray-traced lighting: none, the experiment's own flashlight alone traced) */
		if (xgpu_vulkan_lt_mode())
			xgpu_vulkan_light_shadows_end();
		else
		{
			const uint32_t (*shadowed)[4] = vkstream_lights_cells ? (const uint32_t (*)[4])(vkstream_lights_cells +
				(XGPU_DYNAMIC_LIGHTS_GRID_X * XGPU_DYNAMIC_LIGHTS_GRID_Y * XGPU_DYNAMIC_LIGHTS_GRID_Z +
				XGPU_DYNAMIC_LIGHTS_SHADOWED) * 16) : NULL;

			/* If map prep skipped RT shadows under PT lean-prepare and the user
			 * toggled to Classic at runtime, initialize dynamic light shadow shaders
			 * and pipelines lazily before drawing. */
			if (shadowed && shadowed[0][0] && vkstream_s->pt_lean_prepared && vkstream_s->capabilities.ray_queries)
				xgpu_vulkan_light_shadows_prepare(vkstream_s->capabilities.ray_queries);
			xgpu_vulkan_light_shadows_draw(vkstream_prepass.inputs, &record->pass, shadowed);
		}
		/* (display.rt_bounce: the dynamic lights' bounced light, from the
		pre-pass's inputs: xgpu_vulkan_gi.c; the ray-traced lighting, the flashlight's
		traced direct light in its place: xgpu_vulkan_lt.c) */
		{
			/* (M7: no lights' cells yet (a stream's first frames, before the
			game's lights first came): the frame has no dynamic lights, its
			cells as at the stream's start (zero, as lights_restart uploads
			them), so that the pass still draws this frame's light (the suns,
			the sky, the level's emitters, the bounce) and the compose has it,
			never a frame without its structure) */
			static unsigned char *no_lights;
			const unsigned char *cells = vkstream_lights_cells;
			struct stream_target *color_now = vkstream_target_get(vkstream_s->color);
			int32_t defer_full[4];
			int can_defer_pt = 0;

			if (!cells && xgpu_vulkan_lt_mode())
			{
				if (!no_lights)
					no_lights = calloc(1, DYNAMIC_LIGHTS_CELLS_SIZE);
				cells = no_lights;
			}
			/* (the window's fog, the light pass's medium: its fog
			constants as the game set them for the window, the vertex
			constants -88 to -85, rasterizer_xbox.c's _rasterizer_window_fog) */
			xgpu_vulkan_lt_fog_given((const float (*)[4])vkstream_s->constants[XGPU_VERTEX_CONSTANT_BIAS - 88]);
			/* (and the fog screen its last frame drew: fog_screen_give) */
			if (xgpu_vulkan_lt_mode())
				vkstream_fog_screen_give();
			for (axis = 0; axis < 2; axis++)
			{
				int32_t size = (int32_t)(axis ? vkstream_prepass.height : vkstream_prepass.width);

				defer_full[axis] = corners[axis] < 0 ? 0 : corners[axis] > size ? size : corners[axis];
				defer_full[axis + 2] = corners[axis + 2] < defer_full[axis] ? defer_full[axis] :
					corners[axis + 2] > size ? size : corners[axis + 2];
			}
			if (xgpu_vulkan_pt_on() && vkstream_prepass.direct_depth && vkstream_material->replaces && !(vkstream_material->check > 0) &&
				!vkstream_prepass.replay_needed && vkstream_material->drawn && !xgpu_vulkan_lt2_bake_holding() &&
				vkstream_s->views <= 1 && vkstream_material->prepass_motion_ready == vkstream_motion.on &&
				color_now && color_now->image && !(vkstream_s->samples > 1 && color_now->multisampled) &&
				defer_full[2] > defer_full[0] && defer_full[3] > defer_full[1])
			{
				struct stream_target *depth_now = vkstream_target_get(vkstream_prepass.primed_depth);

				if (record->replay && depth_now && depth_now->image && depth_now == vkstream_target_get(vkstream_s->depth))
					can_defer_pt = 1;
			}
			if (can_defer_pt)
			{
				struct stream_target *depth_now = vkstream_target_get(vkstream_prepass.primed_depth);

				depth_now->written++;
				depth_now->depth_writes++;
				vkstream_prepass.end_depth_writes = depth_now->depth_writes;
				vkstream_prepass.motion_direct_frame = xgpu_vulkan_frame_number();
				vkstream_prepass.motion_direct_depth_image = depth_now->image;
				vkstream_prepass.motion_depth_snapshotted = 0;
				vkstream_material->walk_depth = vkstream_prepass.primed_depth;
				vkstream_material->walk_depth_image = depth_now->image;
				vkstream_material->models_walked = 0;
				vkstream_prepass.primed_depth = 0;
				vkstream_material->owned = 1;
				vkstream_material->composed = 0;
				stream_decal_light_drop_stale();
				vkstream_decal->cleared = 0;
				vkstream_decal->pending = 0;
				vkstream_decal->color = color_now->image;
				vkstream_decal->format = color_now->format;
				memcpy(vkstream_decal->rectangle, defer_full, sizeof(vkstream_decal->rectangle));
				vkstream_decal->pass = lt_pass;
				vkstream_material->pt_snap.lt_pass = lt_pass;
				vkstream_material->pt_snap.color_id = vkstream_s->color;
				vkstream_material->pt_snap.color_image = color_now->image;
				vkstream_material->pt_snap.color_format = color_now->format;
				memcpy(vkstream_material->pt_snap.full, defer_full, sizeof(vkstream_material->pt_snap.full));
				vkstream_material->pt_snap.clear_sky = !(vkstream_sky.window_drawn && vkstream_sky.window_color == vkstream_s->color);
				vkstream_material->pt_vis_count = 0;
				vkstream_material->pt_deferred = 1;
				vkstream_material->pt_window_ended = 0;
				xgpu_vulkan_pass_owner(NULL);
				vkstream_targets_bind();
				return;
			}
			if (xgpu_vulkan_lt_mode())
			{
				int clear_sky = !(vkstream_sky.window_drawn && vkstream_sky.window_color == vkstream_s->color);
				int can_fuse = vkstream_material->replaces && !(vkstream_material->check > 0) && vkstream_material->drawn &&
					color_now && color_now->image && !(vkstream_s->samples > 1 && color_now->multisampled) &&
					xgpu_vulkan_image_storage(color_now->image);

				if (vkstream_pending_clear.active)
				{
					int can_discard = vkstream_pending_clear.has_color && !vkstream_pending_clear.has_depth &&
						color_now && color_now->image == vkstream_pending_clear.color_image && can_fuse &&
						xgpu_vulkan_lt_sky_atmo_active() && !clear_sky &&
						!xgpu_vulkan_lt2_bake_holding() && xgpu_vulkan_lt2_bake_lattice() && vkstream_sky.frame > 0 &&
						defer_full[0] <= 0 && defer_full[1] <= 0 &&
						defer_full[2] >= (int32_t)vkstream_pending_clear.width &&
						defer_full[3] >= (int32_t)vkstream_pending_clear.height;

					if (can_discard)
					{
						vkstream_pending_clear.has_color = 0;
						vkstream_pending_clear.color_id = 0;
						vkstream_pending_clear.color_image = NULL;
						vkstream_pending_clear.active = 0;
						vkstream_pass_trace.discarded_clears++;
					}
					else
					{
						vkstream_pending_clear_flush(1, 1, 0);
					}
				}
				xgpu_vulkan_lt2_set_decal_light(NULL);
				/* PT runs before decals on non-deferred frames (e.g. blended model parts
				 * forcing prepass replay): keep LT2_IMAGE_FINAL's right-half specular so
				 * post-compose decals re-compose through compose_pt.frag with full specular
				 * and volumetric/planar/atmospheric fog instead of punching through fog. */
				xgpu_vulkan_lt2_keep_spec_half(1);
				xgpu_vulkan_lt_compose_target(can_fuse ? color_now->image : NULL, clear_sky);
			}
			else if (vkstream_pending_clear.active)
			{
				vkstream_pending_clear_flush(1, 1, 0);
			}
			if (!xgpu_vulkan_lt_draw(vkstream_prepass.inputs, xgpu_vulkan_lt_mode() ? &lt_pass : &record->pass, cells,
				&vkstream_lights_block))
				xgpu_vulkan_rt_bounce_draw(vkstream_prepass.inputs, &record->pass);
			else
				stream_sky_atlas_release_idle();
			if (xgpu_vulkan_lt2_held())
				vkstream_lt2_held_frame = 1;
		}
		/* (the surfaces' walk, played next, from the pre-pass's depth) */
		if (vkstream_prepass.direct_depth)
		{
			struct stream_target *depth = vkstream_target_get(vkstream_prepass.primed_depth);
			int keep_direct = record->replay ||
				(vkstream_skip_d3d8_models() && vkstream_pt_primary_active() &&
				 xgpu_vulkan_lt2_primary_mode() == 2 && vkstream_prepass.primary_drawn);

			if (keep_direct && depth && depth->image && depth == vkstream_target_get(vkstream_s->depth))
			{
				depth->written++;
				depth->depth_writes++;
				vkstream_prepass.end_depth_writes = depth->depth_writes;
				vkstream_prepass.motion_direct_frame = xgpu_vulkan_frame_number();
				vkstream_prepass.motion_direct_depth_image = depth->image;
				vkstream_prepass.motion_depth_snapshotted = 0;
				vkstream_material->walk_depth = vkstream_prepass.primed_depth;
				vkstream_material->walk_depth_image = depth->image;
				vkstream_material->models_walked = 0;
			}
			else
			{
				vkstream_prepass.direct_depth = 0;
				vkstream_prepass.motion_depth_snapshotted = 0;
			}
			vkstream_prepass.primed_depth = 0;
		}
		else if (vkstream_prepass.primed_depth)
			vkstream_prepass_prime_end(record->replay);
		/* (the light applied once, M3: the structure's lit colour composed
		into the window from the material pass's targets and the light,
		whose passes the walk then leaves out: compose_skips) */
		vkstream_material->composed = 0;
		vkstream_material->pt_wait_lattice = vkstream_prepass.pt_wait_lattice;
		vkstream_prepass.pt_wait_lattice = 0;
		vkstream_material->owned = xgpu_vulkan_lt_mode() && vkstream_material->replaces && !(vkstream_material->check > 0);
		if (vkstream_material->owned)
		{
			struct stream_target *color = vkstream_target_get(vkstream_s->color);
			int32_t full[4];

			for (axis = 0; axis < 2; axis++)
			{
				int32_t size = (int32_t)(axis ? vkstream_prepass.height : vkstream_prepass.width);

				full[axis] = corners[axis] < 0 ? 0 : corners[axis] > size ? size : corners[axis];
				full[axis + 2] = corners[axis + 2] < full[axis] ? full[axis] : corners[axis + 2] > size ? size :
					corners[axis + 2];
			}
			/* (no material draw this pre-pass, or an empty window: nothing
			for it to light, so nothing it leaves out) */
			if (!vkstream_material->drawn || full[2] <= full[0] || full[3] <= full[1])
				vkstream_material->composed = 1;
			/* (a multisampled window: never one with the ray-traced lighting,
			whose setting turns multisampling off (d3d8_device.c's
			anti_aliasing_read). A frame of the loading screen's hold for
			lt2's bake, whose lanes and light lt2 left out to give the bake
			the GPU, has no light to compose, nor the decals' (decal_draw):
			it is never shown, the hold letting go only after lt2's frames
			are whole again (xgpu_vulkan_lt2_bake.c's lt2_bake_hold_light),
			and one shown is a failure, stream_frame_end's) */
			else if (color && color->image && !(vkstream_s->samples > 1 && color->multisampled) &&
				!xgpu_vulkan_lt2_held())
			{
				/* Lazy decal.light allocation: allocated on demand in vkstream_decal_draw() only
				 * on frames that actually draw deferred decals (compose pass 0 skips sampling it). */
				stream_decal_light_drop_stale();
				vkstream_decal->cleared = 0;
				vkstream_decal->pending = 0;
				vkstream_decal->color = color->image;
				vkstream_decal->format = color->format;
				memcpy(vkstream_decal->rectangle, full, sizeof(vkstream_decal->rectangle));
				vkstream_decal->pass = lt_pass;
				xgpu_vulkan_lt_compose_clear(!(vkstream_sky.window_drawn && vkstream_sky.window_color == vkstream_s->color));
				if (xgpu_vulkan_lt_composed_inline())
				{
					vkstream_material->composed = 1;
					color->written++;
				}
				else
					vkstream_material->composed = xgpu_vulkan_lt_compose(color->image, color->format, full, &lt_pass,
						vkstream_prepass.inputs, NULL, 0);
				if (vkstream_material->composed && xgpu_vulkan_lt2_pt_linear_hdr() &&
					color->format == XGPU_VULKAN_FORMAT_RGBA16F)
				{
					color->pt_linear = 1;
					vkstream_s->pt_linear_3d = 1;
				}
				vkstream_refraction.copied_from = NULL;
			}
			/* (M7: the light is this frame's, drawn above with its pipelines
			waited for (xgpu_vulkan_lt_draw), so the compose has it from the
			first frame; one not composed still is a failure, the structure
			left out of the picture: an error that fails the run (goat-rig's
			failed_signs), never the classic passes in its place, whose
			pipelines the map's preparation no longer makes) */
			if (!vkstream_material->composed && !xgpu_vulkan_lt2_held())
				xgpu_vulkan_fail("material pass: the light not composed (%s%s): the structure left out",
					vkstream_s->samples > 1 ? "a multisampled window, which the ray-traced lighting turns off" :
					!color || !color->image ? "no window colour" : !xgpu_vulkan_rt_bounce_image() ?
					"no light: " : "the compose's targets or pipeline",
					vkstream_s->samples > 1 || !color || !color->image || xgpu_vulkan_rt_bounce_image() ? "" :
					"lt2 drew none");
		}
		xgpu_vulkan_pass_owner(NULL);
		vkstream_targets_bind();
		return;
	}
	/* (_NONE: the surfaces read 1) */
	vkstream_pt_prepass_depth_clear_flush(0);
	if (vkstream_material->pt_deferred)
	{
		/* render.c calls world_ao_window_end() BEFORE rasterizer_decals_begin(_light /
		 * _alpha_tested / _primary): defer teardown until pt_deferred_flush() runs right
		 * after DECAL_CATEGORY_* so bullet holes and scorch marks blend into the material
		 * G-buffer BEFORE PT lighting and volumetric fog. */
		vkstream_material->pt_window_ended = 1;
		return;
	}
	vkstream_pt_deferred_flush();
	vkstream_sky.deferred_drawn = 0;
	vkstream_prepass.primed_depth = 0;
	vkstream_prepass.direct_depth = 0;
	vkstream_prepass.primary_drawn = 0;
	vkstream_prepass.motion_depth_snapshotted = 0;
	vkstream_prepass.replay_needed = 0;
	xgpu_vulkan_light_shadows_end();
	xgpu_vulkan_rt_bounce_end();
	if (vkstream_prepass.active)
	{
		vkstream_sky_deferred_end();
		vkstream_prepass.active = 0;
		xgpu_vulkan_pass_owner(NULL);
		vkstream_targets_bind();
	}
	xgpu_vulkan_world_ao_set_pixels(NULL);
}

/* called by host_render_stream.c at WORLD_AO_PREPASS_END (with replay): returns
1 when Pass 1 wrote the window's depth+stencil directly, compose owns and drew
all opaque lighting, and no draw/event in Pass 1 requires Pass-2 replay */
int vkstream_world_ao_walk_skip(void *context)
{
	(void)context;
	if (!vkstream_prepass.direct_depth || !vkstream_material->owned || !(vkstream_material->composed || vkstream_material->pt_deferred) ||
		vkstream_prepass.replay_needed || xgpu_vulkan_lt2_held() || vkstream_s->views > 1 ||
		vkstream_material->prepass_motion_ready != vkstream_motion.on)
		return 0;
	if (vkstream_motion.on && vkstream_material->models_seen > 0)
	{
		if (!vkstream_skip_model_motion_replay() || !vkstream_prepass.inputs || !vkstream_prepass.guides ||
			vkstream_motion_resolve_lt2_shader() == VK_NULL_HANDLE)
			return 0;
		vkstream_material->models_motion_skipped = vkstream_material->models_seen;
	}
	return 1;
}

