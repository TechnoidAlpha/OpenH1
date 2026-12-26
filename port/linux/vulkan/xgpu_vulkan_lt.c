/*
XGPU_VULKAN_LT.C

The ray-traced lighting's shared base (xgpu_vulkan_lt.h; docs/lt2.md):
whether it is on (xgpu_vulkan_lt_mode: the game's light lists say), the
frame's light drawn by lt2 (xgpu_vulkan_lt2.c) at the pre-pass's end
(xgpu_vulkan_stream.c), its kernels (the build's SPIR-V,
lt/xgpu_vulkan_lt_shaders.inc, or a folder's: HALO_LT_SHADER_DIR, the
replay's reload, debug.agent_link's), the raster's camera for its kernels
(xgpu_vulkan_lt_drawn), the pre-pass's guides, and the compose (M3:
lt/compose.frag): the light applied once to the material pass's albedos,
with the fog and the fog screen. The sky map is xgpu_vulkan_lt_sky.c's, the
fog's state xgpu_vulkan_lt_fog.c's, the light lists xgpu_vulkan_lt_lights.c's.
Render thread alone, but the reloads and settings (any thread, between
frames).
*/

#include "host.h"
#include "xgpu.h"
#include "xgpu_backend.h"
#include "xgpu_spirv.h"
#include "xgpu_stream.h"
#include "xgpu_vulkan.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_pt_mean.h"
#include "xgpu_vulkan_lt_lights.h"

extern struct xgpu_vulkan_image *xgpu_vulkan_lt2_pt_rr_diffuse(void);
extern struct xgpu_vulkan_image *xgpu_vulkan_lt2_pt_rr_specular(void);

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lt/xgpu_vulkan_lt_shaders.inc"

/* (HALO_VULKAN_DRAW_TIMES' kind of the compose's draw) */
#define LT_KIND 0xfa
/* where the compose's parameters start in the draw's uniforms (lt/compose.frag's) */
#define LT_PARAMS_OFFSET 1024

_Static_assert(sizeof(struct xgpu_world_ao_pass) <= LT_PARAMS_OFFSET, "the pass's uniforms before the parameters");

static struct
{
	/* the compose's kernels made (or failed to be), e1.vert's triangle, the
	point sampler its textures are read with */
	int made, failed;
	VkShaderModule vertex;
	VkSampler sampler;
	/* the pre-pass's twins' guides (xgpu_vulkan_stream.c; xgpu_spirv.h's C1) */
	struct xgpu_vulkan_image *guides;
	/* (the compose, M3: its pipeline for the window's colour format last drawn,
	and the lean Pure-PT scale-1 compose_pt.frag for PT decals & non-fog_screen frames) */
	struct xgpu_vulkan_pipeline_description compose, compose_pt;
	/* (the fog screen the compose applies: xgpu_vulkan_lt_fog_screen) */
	struct xgpu_vulkan_lt_fog_screen fog_screen;
	/* (the compose's next: its undrawn pixels the window's clear) */
	int undrawn_clear;
} lt;

void xgpu_vulkan_lt_guides(struct xgpu_vulkan_image *guides)
{
	lt.guides = guides;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt_guides_image(void)
{
	return lt.guides;
}

int xgpu_vulkan_lt_live(void)
{
	/* (lt lights the level live always: no lightmap) */
	return xgpu_vulkan_lt_mode() != 0;
}

int xgpu_vulkan_lt_mode(void)
{
	/* (display.ray_traced_lighting's, as the game's light lists say) */
	return xgpu_vulkan_lt_lights_on() ? XGPU_VULKAN_LT_ON : XGPU_VULKAN_LT_OFF;
}

/* ---------- debug: the kernels from files (HALO_LT_SHADER_DIR; the replay's
"reload", docs/replay_protocol.md). Off unless the folder is given: a
kernel's SPIR-V is read from <folder>/<source>.spv (tools/vulkan_lt_shaders.py
--spv <folder>) where that file is there, else the built-in words; a reload
(any thread, between frames) makes them again from them at their next
use. */

static char lt_shader_folder[1024];
static int lt_shader_folder_read, lt_reload_asked;
/* (the reloads that named a folder, or the built-in kernels: lt2's kernels
made again from them, xgpu_vulkan_lt_shaders_reloads) */
static unsigned lt_kernels_reloads;
/* (the settings' generation: a reload's, so that lt2 reads its HALO_LT2_*
settings again; the replay's "rt_set") */
static unsigned lt_settings_generation = 1;
/* (the replay's reloads alone: the stream's lights let go of as at its
start, xgpu_vulkan_lt_restart_generation; never a live tuning's) */
static unsigned lt_restart_generation = 1;

unsigned xgpu_vulkan_lt_restart_generation(void)
{
	return __atomic_load_n(&lt_restart_generation, __ATOMIC_ACQUIRE);
}

void xgpu_vulkan_lt_settings_set(void)
{
	__atomic_add_fetch(&lt_settings_generation, 1, __ATOMIC_ACQ_REL);
}

void xgpu_vulkan_lt_kernels_reload(const char *folder)
{
	snprintf(lt_shader_folder, sizeof(lt_shader_folder), "%s", folder ? folder : "");
	lt_shader_folder_read = 1;
	/* (lt2's kernels and the compose's made again where their words
	changed, their pipelines made apart while the ones before draw) */
	__atomic_add_fetch(&lt_kernels_reloads, 1, __ATOMIC_ACQ_REL);
}

unsigned xgpu_vulkan_lt_settings_generation(void)
{
	return __atomic_load_n(&lt_settings_generation, __ATOMIC_ACQUIRE);
}

void xgpu_vulkan_lt_shaders_reload(const char *folder)
{
	if (folder)
	{
		snprintf(lt_shader_folder, sizeof(lt_shader_folder), "%s", folder);
		lt_shader_folder_read = 1;
		__atomic_add_fetch(&lt_kernels_reloads, 1, __ATOMIC_ACQ_REL);
	}
	__atomic_add_fetch(&lt_settings_generation, 1, __ATOMIC_ACQ_REL);
	__atomic_add_fetch(&lt_restart_generation, 1, __ATOMIC_ACQ_REL);
	/* (the game's light lists let go too: until the stream's first list
	comes again the lighting is off, as it was at the start; otherwise the
	frames before it, a menu's, are lit, and what lt2 starts with is
	theirs) */
	xgpu_vulkan_lt_lights_reset();
	__atomic_store_n(&lt_reload_asked, 1, __ATOMIC_RELEASE);
}

const char *xgpu_vulkan_lt_shader_folder(void)
{
	if (!lt_shader_folder_read)
	{
		const char *given = getenv("HALO_LT_SHADER_DIR");

		snprintf(lt_shader_folder, sizeof(lt_shader_folder), "%s", given ? given : "");
		lt_shader_folder_read = 1;
	}
	return lt_shader_folder;
}

unsigned xgpu_vulkan_lt_shaders_reloads(void)
{
	return __atomic_load_n(&lt_kernels_reloads, __ATOMIC_ACQUIRE);
}

/* the kernels made and their sources' names (string constants), for
xgpu_vulkan_lt_kernel_name: a source's latest module (a reload's, which is
the module before where its words are the same). One entry a source, so a
reload from HALO_LT_SHADER_DIR never runs out of room, and a module no
longer any source's has no name */
#define LT_NAMED 256
static struct
{
	VkShaderModule module;
	const char *source;
} lt_named[LT_NAMED];

static VkShaderModule lt_shader_from(const char *source, const uint32_t *words, size_t count, int folder);
static int lt_rq_proceed_first(void);

/* (lt2's kernels, built in: tools/vulkan_lt_shaders.py's LT2_KERNELS,
lt2_kernels[]; HALO_LT_SHADER_DIR's as the others') */
int xgpu_vulkan_lt2_kernel_words(const char *source, const uint32_t **words, size_t *count)
{
	int k;

	for (k = 0; lt2_kernels[k].source; k++)
		if (!strcmp(lt2_kernels[k].source, source))
		{
			*words = lt2_kernels[k].words;
			*count = lt2_kernels[k].count;
			return 1;
		}
	*words = NULL;
	*count = 0;
	return 0;
}

int xgpu_vulkan_lt2_kernel_spirv(const char *source, const uint32_t **words, size_t *count)
{
	int k, radv = lt_rq_proceed_first();

	for (k = 0; lt2_kernels[k].source; k++)
		if (!strcmp(lt2_kernels[k].source, source))
		{
			*words = radv ? lt2_kernels[k].radv : lt2_kernels[k].words;
			*count = radv ? lt2_kernels[k].radv_count : lt2_kernels[k].count;
			return 1;
		}
	*words = NULL;
	*count = 0;
	return 0;
}

static VkShaderModule lt2_kernel_from(const char *source, int folder)
{
	int k;

	for (k = 0; lt2_kernels[k].source; k++)
		if (!strcmp(lt2_kernels[k].source, source))
			return lt_rq_proceed_first() ? lt_shader_from(lt2_kernels[k].source, lt2_kernels[k].radv,
				lt2_kernels[k].radv_count, folder) :
				lt_shader_from(lt2_kernels[k].source, lt2_kernels[k].words, lt2_kernels[k].count, folder);
	return VK_NULL_HANDLE;
}

VkShaderModule xgpu_vulkan_lt2_kernel(const char *source)
{
	return lt2_kernel_from(source, 1);
}

VkShaderModule xgpu_vulkan_lt2_kernel_built_in(const char *source)
{
	return lt2_kernel_from(source, 0);
}

/* the kernels a reload's folder holds, said in one line (debug.agent_link's
"reload"): lt2's and the compose's, each whose
<source>.spv is there read and made into a module, or not (its built-in
one kept); the rest built in */
void xgpu_vulkan_lt_shaders_report(void)
{
	static const char *const own[] = { "compose.frag", "compose_pt.frag", "e1.vert" };
	char loaded[1024], failed[512];
	int k, files = 0, failures = 0, total = 0;

	loaded[0] = failed[0] = 0;
	for (k = -(int)(sizeof(own) / sizeof(own[0])); k < 0 || lt2_kernels[k].source; k++)
	{
		const char *source = k < 0 ? own[k + (int)(sizeof(own) / sizeof(own[0]))] : lt2_kernels[k].source;
		char path[1100];
		uint32_t *words = NULL;
		FILE *file;
		long size;
		VkShaderModule module = VK_NULL_HANDLE;

		total++;
		if (!*lt_shader_folder)
			continue;
		snprintf(path, sizeof(path), "%s/%s.spv", lt_shader_folder, source);
		file = fopen(path, "rb");
		if (!file)
			continue;
		if (!fseek(file, 0, SEEK_END) && (size = ftell(file)) >= 20 && !(size & 3) && !fseek(file, 0, SEEK_SET) &&
			(words = malloc((size_t)size)) && fread(words, 1, (size_t)size, file) == (size_t)size &&
			words[0] == 0x07230203u)
			module = xgpu_vulkan_shader(words, (size_t)size / 4);
		fclose(file);
		free(words);
		if (module)
		{
			files++;
			snprintf(loaded + strlen(loaded), sizeof(loaded) - strlen(loaded), "%s%s", files > 1 ? ", " : "", source);
		}
		else
		{
			failures++;
			snprintf(failed + strlen(failed), sizeof(failed) - strlen(failed), "%s%s", failures > 1 ? ", " : "", source);
		}
	}
	host_logf(HOST_LOG_INFO, "vulkan: kernels reloaded from %s: %d of %d from files%s%s%s; %d failed to load%s%s%s "
		"(their built-in kernels kept); the rest built in", *lt_shader_folder ? lt_shader_folder : "(the build's own)",
		files, total, files ? " (" : "", loaded, files ? ")" : "", failures, failures ? " (" : "", failed,
		failures ? ")" : "");
}

static VkShaderModule lt_shader_from(const char *source, const uint32_t *words, size_t count, int folder)
{
	VkShaderModule module;
	const uint32_t *built_in = words;
	size_t built_in_count = count;
	uint32_t *read = NULL;
	char path[1100];
	FILE *file;
	long size;
	size_t named;

	if (!lt_shader_folder_read)
	{
		const char *given = getenv("HALO_LT_SHADER_DIR");

		snprintf(lt_shader_folder, sizeof(lt_shader_folder), "%s", given ? given : "");
		lt_shader_folder_read = 1;
	}
	snprintf(path, sizeof(path), "%s/%s.spv", lt_shader_folder, source);
	file = folder && *lt_shader_folder ? fopen(path, "rb") : NULL;
	if (file && !fseek(file, 0, SEEK_END) && (size = ftell(file)) >= 20 && !(size & 3) && !fseek(file, 0, SEEK_SET) &&
		(read = malloc((size_t)size)) && fread(read, 1, (size_t)size, file) == (size_t)size && read[0] == 0x07230203u)
	{
		words = read;
		count = (size_t)size / 4;
		host_logf(HOST_LOG_WARN, "vulkan: kernels: %s from %s (%zu words)", source, path, count);
	}
	else if (folder && *lt_shader_folder)
		host_logf(HOST_LOG_WARN, "vulkan: kernels: %s built in (no SPIR-V at %s)", source, path);
	if (file)
		fclose(file);
	module = xgpu_vulkan_shader(words, count);
	/* (a file's that cannot be made: the built-in one kept) */
	if (!module && read)
	{
		host_logf(HOST_LOG_WARN, "vulkan: kernels: %s from %s failed to load: built in", source, path);
		module = xgpu_vulkan_shader(built_in, built_in_count);
	}
	free(read);
	/* (its name kept: xgpu_vulkan_lt_kernel_name) */
	for (named = 0; module && named < LT_NAMED; named++)
		if (!lt_named[named].source || !strcmp(lt_named[named].source, source))
		{
			lt_named[named].module = module;
			lt_named[named].source = source;
			break;
		}
	return module;
}

/* the made kernels' generation: a reload's next */
static unsigned lt_generation = 1;

unsigned xgpu_vulkan_lt_kernels_generation(void)
{
	return lt_generation;
}

/* whether a ray-query kernel's words are its RADV/Mesa proceed-first set's
(tools/vulkan_lt_shaders.py's LT2_RADV_KERNELS, <name>_radv: lt2_common.glsl's
LT2_RAY_WALK with its proceed ahead of its initialize): where the device's
driver is Mesa RADV or Turnip (the capabilities' ray_query_proceed_first), as
RADV (Mesa 26.3.1) reads a query's freed initialize in lower_rq_proceed and
Turnip (Mesa 26.3.1) dereferences NULL dsts in IR3 CSE on the plain walk,
crashing the pipeline compilers; the plain set's elsewhere (NVIDIA's 4090 faults
on the proceed-first walks, Xid 13) */
static int lt_rq_proceed_first(void)
{
	struct xgpu_vulkan_capabilities capabilities;

	xgpu_vulkan_capabilities(&capabilities);
	return capabilities.ray_query_proceed_first;
}

VkShaderModule xgpu_vulkan_lt_kernel(const char *source)
{
	static const struct
	{
		const char *source;
		const uint32_t *words;
		size_t count;
	} kernels[] = {
		/* (the compose's and the sky map's triangle over the window) */
		{ "e1.vert", lt_e1_vertex_spirv, sizeof(lt_e1_vertex_spirv) / sizeof(uint32_t) },
		/* (the engine's material pass: xgpu_vulkan_stream.c's material_draw) */
		{ "material_draw.frag", lt_material_draw_spirv, sizeof(lt_material_draw_spirv) / sizeof(uint32_t) },
		{ "material_draw_model.frag", lt_material_draw_model_spirv,
			sizeof(lt_material_draw_model_spirv) / sizeof(uint32_t) },
		{ "material_draw_opaque.frag", lt_material_draw_opaque_spirv,
			sizeof(lt_material_draw_opaque_spirv) / sizeof(uint32_t) },
		{ "material_draw_model_opaque.frag", lt_material_draw_model_opaque_spirv,
			sizeof(lt_material_draw_model_opaque_spirv) / sizeof(uint32_t) },
		/* (the same with the check's outputs: HALO_LT_MATERIAL_CHECK) */
		{ "material_draw_check.frag", lt_material_draw_check_spirv,
			sizeof(lt_material_draw_check_spirv) / sizeof(uint32_t) },
		{ "material_draw_model_check.frag", lt_material_draw_model_check_spirv,
			sizeof(lt_material_draw_model_check_spirv) / sizeof(uint32_t) },
		/* (the light applied once: xgpu_vulkan_lt_compose) */
		{ "compose.frag", lt_compose_spirv, sizeof(lt_compose_spirv) / sizeof(uint32_t) },
		{ "compose_pt.frag", lt_compose_pt_spirv, sizeof(lt_compose_pt_spirv) / sizeof(uint32_t) },
		/* (the sky map: xgpu_vulkan_lt_sky.c) */
		{ "sky.frag", lt_sky_spirv, sizeof(lt_sky_spirv) / sizeof(uint32_t) },
		/* (4K procedural atmospheric sky planets & moons: xgpu_vulkan_stream.c) */
		{ "sky_planet.frag", lt_sky_planet_spirv, sizeof(lt_sky_planet_spirv) / sizeof(uint32_t) },
		{ "sky_planet_bake.frag", lt_sky_planet_bake_spirv, sizeof(lt_sky_planet_bake_spirv) / sizeof(uint32_t) },
		{ "sky_planet_sample.frag", lt_sky_planet_sample_spirv, sizeof(lt_sky_planet_sample_spirv) / sizeof(uint32_t) },
		/* (4K procedural path-traced wet blood puddles: xgpu_vulkan_stream.c) */
		{ "decal_blood.frag", lt_decal_blood_spirv, sizeof(lt_decal_blood_spirv) / sizeof(uint32_t) },
		{ "surface_bake.frag", lt_surface_bake_spirv, sizeof(lt_surface_bake_spirv) / sizeof(uint32_t) },
		/* (the alpha-tested triangles' opacity micromaps: xgpu_vulkan_rt.c's rt_omm_*) */
		{ "omm.comp", lt_omm_spirv, sizeof(lt_omm_spirv) / sizeof(uint32_t) },
		{ "omm_windows.comp", lt_omm_windows_spirv, sizeof(lt_omm_windows_spirv) / sizeof(uint32_t) },
		/* (the ray-traced scene's instances written on the GPU: xgpu_vulkan_rt.c's rt_instances_*) */
		{ "instances.comp", lt_instances_spirv, sizeof(lt_instances_spirv) / sizeof(uint32_t) },
		/* (the emitters' list: xgpu_vulkan_rt.c's rt_emitters_gpu_make) */
		{ "emitters.comp", lt_emitters_spirv, sizeof(lt_emitters_spirv) / sizeof(uint32_t) },
		/* (GPU bone interpolation for skinned meshes: xgpu_vulkan_rt.c's rt_skin) */
		{ "rt_bone_interp.comp", lt_rt_bone_interp_spirv, sizeof(lt_rt_bone_interp_spirv) / sizeof(uint32_t) },
	};
	size_t index;

	for (index = 0; index < sizeof(kernels) / sizeof(kernels[0]); index++)
		if (!strcmp(kernels[index].source, source))
			return lt_shader_from(kernels[index].source, kernels[index].words, kernels[index].count, 1);
	return VK_NULL_HANDLE;
}

const char *xgpu_vulkan_lt_kernel_name(VkShaderModule module)
{
	size_t named;

	for (named = 0; module && named < LT_NAMED && lt_named[named].source; named++)
		if (lt_named[named].module == module)
			return lt_named[named].source;
	return NULL;
}

/* the compose's kernels and sampler made (again after the replay's reload,
the kernels' generation raised), once; FALSE where they cannot be */
static int lt_shaders(void)
{
	struct xgpu_vulkan_sampler_description sampler;

	if (__atomic_exchange_n(&lt_reload_asked, 0, __ATOMIC_ACQ_REL))
	{
		lt.made = lt.failed = 0;
		lt_generation++;
	}
	if (lt.made)
		return 1;
	if (lt.failed)
		return 0;
	lt.vertex = xgpu_vulkan_lt_kernel("e1.vert");
	memset(&sampler, 0, sizeof(sampler));
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
	sampler.mip = XGPU_VULKAN_MIP_NONE;
	sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
	sampler.anisotropy = 1;
	lt.sampler = xgpu_vulkan_sampler(&sampler);
	if (!lt.vertex || !lt.sampler)
	{
		host_logf(HOST_LOG_WARN, "vulkan: ray-traced lighting: the compose cannot be made");
		lt.failed = 1;
		return 0;
	}
	lt.made = 1;
	return 1;
}

void xgpu_vulkan_lt_prepare(void)
{
	/* (lt2's kernels, the sky map's and the scene's own: its instances',
	emitters', skinning's and micromaps') */
	if (!xgpu_vulkan_lt_mode())
		return;
	xgpu_vulkan_lt2_prepare();
	xgpu_vulkan_lt_sky_prepare();
	xgpu_vulkan_rt_prepare();
	/* Prepare sky_planet_bake.frag unconditionally so maps with older shipped records
	(like ui.map) never hitch 500+ ms on the first atmospheric planet bake. */
	{
		VkShaderModule bake_vs = xgpu_vulkan_lt_kernel("e1.vert");
		VkShaderModule bake_fs = xgpu_vulkan_lt_kernel("sky_planet_bake.frag");

		if (bake_vs && bake_fs)
		{
			struct xgpu_vulkan_pipeline_description bpipe;

			memset(&bpipe, 0, sizeof(bpipe));
			bpipe.vertex_shader = bake_vs;
			bpipe.pixel_shader = bake_fs;
			bpipe.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
			bpipe.color_mask = 15;
			bpipe.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
			bpipe.samples = 1;
			(void)xgpu_vulkan_pipeline_prepare(&bpipe);
		}
	}
	/* Prepare Track 4 GPU PBR surface synthesizer pipeline up-front (2-MRT RGBA16F normal + RGBA8 ORM). */
	{
		VkShaderModule synth_vs = xgpu_vulkan_lt_kernel("e1.vert");
		VkShaderModule synth_fs = xgpu_vulkan_lt_kernel("surface_bake.frag");

		if (synth_vs && synth_fs)
		{
			struct xgpu_vulkan_pipeline_description spipe;

			memset(&spipe, 0, sizeof(spipe));
			spipe.vertex_shader = synth_vs;
			spipe.pixel_shader = synth_fs;
			spipe.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
			spipe.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
			spipe.color_mask = 15;
			spipe.motion_format = XGPU_VULKAN_FORMAT_RGBA8;
			spipe.motion_mask = 15;
			spipe.samples = 1;
			(void)xgpu_vulkan_pipeline_prepare(&spipe);
		}
	}
}

/* ---------- the compose */

struct lt_compose_params
{
	int32_t other_corners[4];
	int32_t sizes[4];
	/* (the compose's: the fog screen's layers, lt/compose.frag's
	fog_screen_noise: their texture coordinates' rows, their colours, and x
	how many, y the times they were drawn; zero none) */
	float fog_screen_transforms[8][4];
	float fog_screen_colours[4][4];
	float fog_screen_count[4];
};
_Static_assert(LT_PARAMS_OFFSET + sizeof(struct lt_compose_params) <= 192 * 16, "the parameters within the uniforms");

/* a draw of pipeline (e1.vert's triangle) over rectangle of into */
static void lt_triangle_draw(struct xgpu_vulkan_image *into, const int32_t rectangle[4],
	const struct xgpu_world_ao_pass *uniforms, const struct lt_compose_params *params,
	const struct xgpu_vulkan_pipeline_description *pipeline, struct xgpu_vulkan_image *const *textures, int count,
	struct xgpu_vulkan_image *const *extras, uint32_t extra_count, uint8_t label)
{
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	unsigned char *bytes;
	int stage;

	memset(&draw, 0, sizeof(draw));
	draw.pipeline = xgpu_vulkan_pipeline_ready(pipeline);
	if (!draw.pipeline)
		return;
	for (stage = 0; stage < count && stage < XGPU_VULKAN_TEXTURES; stage++)
	{
		draw.textures[stage].kind = XGPU_VULKAN_IMAGE_2D;
		draw.textures[stage].sampler = lt.sampler;
		draw.textures[stage].image = textures[stage];
	}
	bytes = xgpu_vulkan_upload(192 * 16, 256, &draw.uniforms);
	if (!bytes)
		return;
	memset(bytes, 0, 192 * 16);
	memcpy(bytes, uniforms, sizeof(*uniforms));
	memcpy(bytes + LT_PARAMS_OFFSET, params, sizeof(*params));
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
	draw.dynamic_lights = 1;
	draw.kind[0] = LT_KIND;
	draw.kind[1] = label;
	if (extra_count && extras)
		xgpu_vulkan_set_extra_targets(extras, extra_count, into);
	xgpu_vulkan_set_target_views(into, NULL, 0, 1);
	xgpu_vulkan_draw(&draw);
	if (extra_count && extras)
		xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
}

/* the light applied once (~/dev/rt2-material-pass.md, M3; lt/compose.frag):
the bound light (the pass's light the surfaces read, at the output's
pixels) times the material pass's albedos plus its emission, then the fog
(lt/fog.glsl: the light grid's medium, which replaces a model's own fog
and the structure's fog pass), at the pixels the material pass drew (the structure's, the
models' and the first-person weapon's), into the window's colour (into, its
XGPU_VULKAN_FORMAT_* format) over rectangle; FALSE where it was not drawn
(no light bound, no material targets this frame, or its pipeline not made),
the caller then drawing the surfaces' passes as before */
/* the compose's pipeline into a window of format (lt.compose) */
static void lt_compose_with(struct xgpu_vulkan_pipeline_description *compose, VkShaderModule kernel, uint8_t format)
{
	memset(compose, 0, sizeof(*compose));
	compose->vertex_shader = lt.vertex;
	compose->pixel_shader = kernel;
	compose->primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	/* (the colour alone: the window's alpha as the passes left it) */
	compose->color_mask = 7;
	/* (its pixels written whole, alpha 1; at a pixel no surface of it
	covers, the fog screen over what is there, premultiplied by its
	coverage: lt/compose.frag's fog_screen_over) */
	compose->blend = 1;
	compose->blend_source = XGPU_BLEND_ONE;
	compose->blend_destination = XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA;
	compose->blend_operation = XGPU_BLEND_ADD;
	compose->color_format = format;
	compose->samples = 1;
}

#define LT_COMPOSE_FORMATS 4

static void lt_compose_described(uint8_t format)
{
	/* (its kernel read once a kernels' generation: a reload's own, as at
	the start; read for each window's format in turn, its file was opened
	and the kernel hashed twice a frame, and a reload never took it) */
	static VkShaderModule kernel, pending;
	static unsigned kernel_generation, kernel_reloads;
	/* (the windows' formats it has drawn into: a live reload's kernel taken
	once its pipeline for each is made) */
	static uint8_t formats[LT_COMPOSE_FORMATS];
	static int format_count;
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();
	int k;

	for (k = 0; k < format_count && formats[k] != format; k++)
		;
	if (k == format_count && format_count < LT_COMPOSE_FORMATS)
		formats[format_count++] = format;
	if (kernel_generation != lt_generation)
	{
		/* (the replay's reload: taken now) */
		kernel = xgpu_vulkan_lt_kernel("compose.frag");
		kernel_generation = lt_generation;
		kernel_reloads = reloads;
		pending = VK_NULL_HANDLE;
		lt.compose.pixel_shader = VK_NULL_HANDLE;
	}
	else if (kernel_reloads != reloads)
	{
		/* (a live reload, debug.agent_link's: the kernel changed only
		where its words did, modules being the same for the same words,
		xgpu_vulkan_shader; its pipelines made apart, the one before drawn
		until they are, never a frame waiting for a compiler) */
		VkShaderModule now = xgpu_vulkan_lt_kernel("compose.frag");

		kernel_reloads = reloads;
		pending = now && now != kernel ? now : VK_NULL_HANDLE;
	}
	if (pending)
	{
		int ready = 1;

		for (k = 0; k < format_count; k++)
		{
			struct xgpu_vulkan_pipeline_description next;

			lt_compose_with(&next, pending, formats[k]);
			if (!xgpu_vulkan_pipeline_ready(&next))
			{
				(void)xgpu_vulkan_pipeline_prepare(&next);
				ready = 0;
			}
		}
		if (ready || !kernel)
		{
			kernel = pending;
			pending = VK_NULL_HANDLE;
			lt.compose.pixel_shader = VK_NULL_HANDLE;
			host_logf(HOST_LOG_INFO, "vulkan: ray-traced lighting: the reloaded compose drawn from this frame");
		}
	}
	if (lt.compose.pixel_shader && lt.compose.color_format == format)
		return;
	lt_compose_with(&lt.compose, kernel, format);
}

static void lt_compose_pt_described(uint8_t format)
{
	static VkShaderModule kernel;
	static unsigned kernel_generation, kernel_reloads;
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();

	if (kernel_generation != lt_generation || kernel_reloads != reloads)
	{
		kernel = xgpu_vulkan_lt_kernel("compose_pt.frag");
		kernel_generation = lt_generation;
		kernel_reloads = reloads;
		lt.compose_pt.pixel_shader = VK_NULL_HANDLE;
	}
	if (lt.compose_pt.pixel_shader && lt.compose_pt.color_format == format)
		return;
	lt_compose_with(&lt.compose_pt, kernel, format);
}

void xgpu_vulkan_lt_compose_prepare(uint8_t format)
{
	if (!xgpu_vulkan_lt_mode() || !lt_shaders())
		return;
	lt_compose_described(format);
	if (lt.compose.pixel_shader)
		(void)xgpu_vulkan_pipeline_prepare(&lt.compose);
	lt_compose_pt_described(format);
	if (lt.compose_pt.pixel_shader)
	{
		struct xgpu_vulkan_pipeline_description rr_pipe;

		(void)xgpu_vulkan_pipeline_prepare(&lt.compose_pt);
		/* Pre-warm MRT variants used by decal_compose_again() to sync DLSS-RR albedo guides. */
		rr_pipe = lt.compose_pt;
		rr_pipe.motion_format = XGPU_VULKAN_FORMAT_RGBA8;
		rr_pipe.motion_mask = 15;
		rr_pipe.motion_blended = 0;
		(void)xgpu_vulkan_pipeline_prepare(&rr_pipe);
		rr_pipe.extra_formats[0] = XGPU_VULKAN_FORMAT_RGBA8;
		(void)xgpu_vulkan_pipeline_prepare(&rr_pipe);
	}
}

void xgpu_vulkan_lt_compose_clear(int clear)
{
	lt.undrawn_clear = clear != 0;
}

void xgpu_vulkan_lt_compose_target(struct xgpu_vulkan_image *into, int clear)
{
	lt.undrawn_clear = clear != 0;
	xgpu_vulkan_lt2_compose_target(into, clear != 0);
}

int xgpu_vulkan_lt_composed_inline(void)
{
	return xgpu_vulkan_lt2_composed_inline();
}

int xgpu_vulkan_lt_has_fog_screen(void)
{
	return lt.fog_screen.layers > 0.0f && lt.fog_screen.fans > 0.0f;
}

int xgpu_vulkan_lt_get_fog_screen(struct xgpu_vulkan_lt_fog_screen *out)
{
	if (lt.fog_screen.layers <= 0.0f || lt.fog_screen.fans <= 0.0f)
		return 0;
	if (out)
		*out = lt.fog_screen;
	return 1;
}

int xgpu_vulkan_lt_compose(struct xgpu_vulkan_image *into, uint8_t format, const int32_t rectangle[4],
	const struct xgpu_world_ao_pass *pass, struct xgpu_vulkan_image *inputs, struct xgpu_vulkan_image *decals,
	int decals_alone)
{
	struct xgpu_vulkan_image *materials[3], *textures[7];
	struct lt_compose_params params;
	_Static_assert(XGPU_VULKAN_TEXTURES >= 7, "the compose's seven textures (the decals' light at binding 6) bound");

	struct xgpu_vulkan_image *light = xgpu_vulkan_rt_bounce_image();
	struct xgpu_vulkan_image *fog = xgpu_vulkan_stream_material_fog();

	struct xgpu_vulkan_pipeline_description *pipe = &lt.compose;
	int use_pt_compose = xgpu_vulkan_pt_on() && lt.fog_screen.layers == 0.0f;

	if (!lt_shaders() || !light || !into || !inputs || !fog || (decals_alone && !decals) ||
		!xgpu_vulkan_stream_material_targets(materials))
		return 0;
	if (use_pt_compose)
	{
		lt_compose_pt_described(format);
		if (lt.compose_pt.pixel_shader && xgpu_vulkan_pipeline(&lt.compose_pt))
			pipe = &lt.compose_pt;
	}
	if (pipe == &lt.compose)
	{
		lt_compose_described(format);
		/* (its pipeline made now and waited for where it is not yet: never a
		frame without it; made at the map's preparation,
		xgpu_vulkan_lt_compose_prepare) */
		if (!lt.compose.pixel_shader || !xgpu_vulkan_pipeline(&lt.compose))
			return 0;
	}
	textures[0] = light;
	textures[1] = materials[0];
	textures[2] = materials[1];
	textures[3] = materials[2];
	textures[4] = inputs;
	textures[5] = fog;
	textures[6] = decals;
	memset(&params, 0, sizeof(params));
	params.sizes[0] = decals_alone != 0;
	/* (the lights' highlight in the light's left half's alpha, at the
	specular pass's albedo, lt/compose.frag) */
	params.sizes[1] = 1;
	/* (non-zero when decals were drawn pre-PT and must be folded into the
	full compose pass by compose_pt.frag) */
	params.sizes[3] = !decals_alone && decals != NULL ? 1 : 0;
	/* (HALO_LT2_HIGHLIGHT_VIEW, checking: 1 the lights' highlight
	times the specular pass's albedo alone, 2 that albedo, 3 the highlight;
	4 at a model's pixel its R over 2 (red) and the objects' share (green),
	in the compose's place: lt/compose.frag) */
	{
		static unsigned seen;
		static int view;

		if (xgpu_vulkan_lt2_settings_fresh(&seen))
		{
			const char *given = getenv("HALO_LT2_HIGHLIGHT_VIEW");

			view = given ? atoi(given) : 0;
			if (view < 0 || view > 4)
				view = 0;
		}
		params.sizes[2] = view;
	}
	memcpy(params.fog_screen_transforms, lt.fog_screen.transforms, sizeof(params.fog_screen_transforms));
	memcpy(params.fog_screen_colours, lt.fog_screen.colours, sizeof(params.fog_screen_colours));
	params.fog_screen_count[0] = lt.fog_screen.layers;
	params.fog_screen_count[1] = lt.fog_screen.fans;
	/* (z 1: the pixels it does not light are the window's clear, no sky
	drawn over it: xgpu_vulkan_lt_compose_clear, lt/compose.frag's
	fog_undrawn; w bitmask: bit 0 = pure linear HDR target, bit 1 =
	LT2_IMAGE_FINAL right half unwritten by inline fused compose) */
	params.fog_screen_count[2] = lt.undrawn_clear ? 1.0f : 0.0f;
	params.fog_screen_count[3] = (float)((xgpu_vulkan_lt2_pt_linear_hdr() ? 1u : 0u) |
		(xgpu_vulkan_lt2_pt_spec_half_unwritten() ? 2u : 0u));
	{
		struct xgpu_vulkan_image *rr_extras[2] = { NULL, NULL };
		uint32_t rr_extra_count = 0;
		struct xgpu_vulkan_pipeline_description rr_pipe;
		const struct xgpu_vulkan_pipeline_description *draw_pipe = pipe;

		if (decals_alone)
		{
			struct xgpu_vulkan_image *rr_diffuse = xgpu_vulkan_lt2_pt_rr_diffuse();
			const struct xgpu_vulkan_image_description *into_desc = xgpu_vulkan_image_description(into);

			if (rr_diffuse && into_desc)
			{
				const struct xgpu_vulkan_image_description *rd = xgpu_vulkan_image_description(rr_diffuse);

				if (rd && rd->width == into_desc->width && rd->height == into_desc->height &&
					(rd->usage & XGPU_VULKAN_USAGE_TARGET) != 0)
				{
					rr_pipe = *pipe;
					rr_pipe.motion_format = rd->format;
					rr_pipe.motion_mask = 15;
					rr_pipe.motion_blended = 0;
					rr_extras[0] = rr_diffuse;
					rr_extra_count = 1;
					if (xgpu_vulkan_lt2_pt_spec_half_unwritten())
					{
						struct xgpu_vulkan_image *rr_specular = xgpu_vulkan_lt2_pt_rr_specular();
						const struct xgpu_vulkan_image_description *rs = rr_specular ?
							xgpu_vulkan_image_description(rr_specular) : NULL;

						if (rs && rs->width == into_desc->width && rs->height == into_desc->height &&
							(rs->usage & XGPU_VULKAN_USAGE_TARGET) != 0)
						{
							rr_pipe.extra_formats[0] = rs->format;
							rr_pipe.extra_blended = 0;
							rr_pipe.extra_added = 0;
							rr_pipe.extra_unwritten = 0;
							rr_extras[1] = rr_specular;
							rr_extra_count = 2;
						}
					}
					if (xgpu_vulkan_pipeline(&rr_pipe))
						draw_pipe = &rr_pipe;
					else
						rr_extra_count = 0;
				}
			}
		}
		lt_triangle_draw(into, rectangle, pass, &params, draw_pipe, textures, 7,
			rr_extra_count ? rr_extras : NULL, rr_extra_count, 'C');
	}
	/* (fog-screen fallback: compose.frag only samples decals when sizes.x == 1;
	apply pre-PT decal light / wet blood clearcoat over decal pixels alone) */
	if (!decals_alone && decals != NULL && pipe == &lt.compose)
	{
		params.sizes[0] = 1;
		lt_triangle_draw(into, rectangle, pass, &params, pipe, textures, 7, NULL, 0, 'C');
	}
	if (!decals_alone)
		xgpu_vulkan_pt_mean_composed(light);
	return 1;
}

void xgpu_vulkan_lt_fog_screen(const struct xgpu_vulkan_lt_fog_screen *screen)
{
	static const float none[4];

	if (screen && screen->layers > 0.0f && screen->fans > 0.0f)
		lt.fog_screen = *screen;
	else
		memset(&lt.fog_screen, 0, sizeof(lt.fog_screen));
	xgpu_vulkan_lt_fog_screen_ramp(lt.fog_screen.layers > 0.0f ? lt.fog_screen.ramp : none);
}

void xgpu_vulkan_lt_drawn(const int32_t corners[4], const float conversion[2][4], const float viewport_scale[4],
	const float viewport_offset[4], float screen_offset, const int32_t viewport[4], float drawn[4])
{
	int axis;

	for (axis = 0; axis < 2; axis++)
	{
		/* (the conversion: v = sign (c[-38] clip / w + c[-37] + shift -
		viewport_offset) / viewport_scale, a scale of 0 taken as 1 as the
		shaders take it; y turned down, and g's y is the screen's down, the
		clip's up turned, so its sign cancels in the scale) */
		double scale = viewport_scale[axis] != 0.0f ? (double)viewport_scale[axis] : 1.0;
		double sign = axis ? -1.0 : 1.0;
		double shift = axis ? 0.5 : 0.5 + (double)screen_offset;
		double gain = (double)conversion[0][axis] / scale;
		double offset = sign * ((double)conversion[1][axis] + shift - (double)viewport_offset[axis]) / scale;
		/* (v -1 to 1 over the viewport's pixels, s over the corners') */
		double low = (double)viewport[axis], size = (double)viewport[axis + 2];
		double window_low = (double)corners[axis], window_size = (double)(corners[axis + 2] - corners[axis]);

		drawn[axis] = (float)(gain * size / window_size);
		drawn[axis + 2] = (float)((2.0 * (low - window_low) + size * (offset + 1.0)) / window_size - 1.0);
	}
}

void xgpu_vulkan_lt_drawn_camera(float camera[4][4], const float drawn[4])
{
	float middle[3];
	int k;

	/* (g = (s - B) / A: the ray at s is camera[1] + camera[2] g.x +
	camera[3] g.y) */
	for (k = 0; k < 3; k++)
		middle[k] = camera[1][k] - camera[2][k] * drawn[2] / drawn[0] - camera[3][k] * drawn[3] / drawn[1];
	for (k = 0; k < 3; k++)
	{
		camera[1][k] = middle[k];
		camera[2][k] /= drawn[0];
		camera[3][k] /= drawn[1];
	}
}

/* (the frame before's drawn map, its previous camera's; 0 none yet) */
static float lt_drawn_before[4];
static int lt_drawn_before_set;

void xgpu_vulkan_lt_drawn_pass(struct xgpu_world_ao_pass *pass, const float drawn[4])
{
	xgpu_vulkan_lt_drawn_camera(pass->camera, drawn);
	if (lt_drawn_before_set)
		xgpu_vulkan_lt_drawn_camera(pass->previous, lt_drawn_before);
	memcpy(lt_drawn_before, drawn, sizeof(lt_drawn_before));
	lt_drawn_before_set = 1;
}

int xgpu_vulkan_lt_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block)
{
	if (!xgpu_vulkan_lt_mode())
		return 0;
	return xgpu_vulkan_lt2_draw(inputs, pass, cells, block);
}
