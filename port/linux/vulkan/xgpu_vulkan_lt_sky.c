/*
XGPU_VULKAN_LT_SKY.C

The visible sky as the scene's sky light, with the light pass: the sky the
game draws, captured in a cube's six faces about the camera
(xgpu_vulkan_stream.c's sky_capture), made into the sky map (lt/sky.frag's
four draws: an equal-area octahedral map of its radiance, the pyramid of
its luminance, the alias tables that sample it and its harmonics;
lt/sky.glsl's layout)
that the pass's kernels read (the occlusion's sets' binding
XGPU_VULKAN_BINDING_LT_SKY): what a ray that leaves the scene sees and the
light the pass samples from the sky. At the frame's pass, before its
kernels, where the sky was drawn; kept where it was not. No sky drawn since
the stream began: the stand-in, zeros, no sky.

Two ages in the one image (lt/sky.glsl's header):
- level 0's radiance (rgb) is drawn every frame the sky is drawn (MAP, into
  the map itself, rgb alone): what a sampled direction or a ray that leaves
  the scene returns is always this frame's sky. b30's sky really changes
  every frame: render_sky.c advances each animation's phase by the time
  (lines 166-172) and draws the model at 1023/1024 of the camera's place
  (262-265), so it moves with the camera too;
- everything else (level 0's luminance, the pyramid, the harmonics, the
  alias tables) is a snapshot's, made by the build's three stages, one a
  frame the sky is drawn, each from the one before's image: LOW (the map's
  level 0 radiance, this frame's: the snapshot, with its luminance, and
  levels 1 to 4) into work, HIGH (levels 5 to 9, the harmonics, the sweep
  sums) into other, TABLE (the alias tables, and a copy of the rest) into
  the map, whole at once, then MAP again (TABLE copied the snapshot's rgb).
  The tables only steer the sampling: sky_sample's pdf and sky_pdf read the
  same snapshot, so a sample's divisor is the density it was drawn by and
  the estimate stays unbiased whichever snapshot the map holds.
The schedule is the build's own: SKY_STAGES draws, each needing the one
before's whole image, one a frame. A snapshot is taken every SKY_STAGES
frames the sky is drawn and is in the map from the last stage's frame on:
the tables follow the sky SKY_STAGES - 1 to 2 SKY_STAGES - 2 frames behind
(2 to 4). The whole build at once (every stage, this frame's snapshot) on
the first map, a change of light, a frame with no faces that changes the
light, after a draw not drawn, and a cut (the pass's history begun again:
xgpu_vulkan_lt.c's, as Ray Reconstruction's; a map's load is one, its
frames not drawn in a row).

A snapshot's stages are drawn only where its level 0 changed: everything
past level 0's rgb is a function of the snapshot's level 0 and whether the
sky is a light. The work image keeps the level 0 of the snapshot in the map
(LOW's, which HIGH and TABLE only read) until the next LOW, so at a
snapshot's frame SAME compares the map's level 0 (this frame's radiance,
the snapshot's luminance) with it bit for bit, reduced to one texel; LOW,
HIGH and TABLE of that snapshot draw nothing where it says none differs:
their targets keep what they hold, and the map its tables, exactly what
they would draw. The roles are fixed (LOW from map into work, HIGH from
work into other, TABLE from other into map), so nothing is swapped.

The old light pass lit a level by this map, the sky the player sees, in
place of the sky tag's dome and wide fills (xgpu_vulkan_lt.c's
lt_sky_stand_in dropped those rows). lt2's bake does not: the lightmap tool
lit a level by the tag's dome and fills, its model of the sky, and lt2's
light terms are the tool's, so the sky of the bake and of lane G's probes
is the tag's (lt/lt2_sky_tag.glsl; at a30's dusk this map is much darker
than the tag's dome and fill, and the still light was some 0.4 of the
lightmap's in shade). The map is what a ray that leaves the scene shows:
the reflections' sky, and the air's. Where the sky is no light (light 0:
HALO_LT_SKY_LIGHT=0, comparing; HALO_LT_KIND_OFF's dome) the map is what a
ray sees alone.

HALO_LT_SKY_DUMP=<file> (checking): the next map made, written once as
"LTSK", its width and height (uint32 each), 0, then its texels as RGBA
half floats, rows from the first.
*/

#include "host.h"
#include "xgpu_vulkan.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt_sky_atmo.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (lt/sky.frag's) */
#define SKY_DRAW_MAP 0
#define SKY_DRAW_LOW 1
#define SKY_DRAW_HIGH 2
#define SKY_DRAW_COPY 3
#define SKY_DRAW_TABLE 4
#define SKY_DRAW_SAME 5
#define SKY_DRAW_MAP_HR 6
/* high-resolution octahedral radiance map with hardware mip chain */
#define SKY_MIP_SIZE 1024
#define SKY_MIP_LEVELS 11
/* the tables' stages, one a frame (above) */
#define SKY_STAGES 3
/* (SAME's steps' targets, a side: level 0's 512 by 8 a step, lt/sky.frag's
SAME_BLOCK) */
#define SKY_SAME_STEPS 3
static const uint32_t sky_same_sides[SKY_SAME_STEPS] = { 64, 8, 1 };
/* (lt/sky.glsl's layout: level 0 and the pyramid beside it, the alias
tables below them) */
#define SKY_WIDTH 1024
#define SKY_HEIGHT 1024
/* (the old light pass's LT_KIND: the draws' timing label) */
#define SKY_KIND 0xfa

static struct
{
	/* the faces given this frame (NULL none since the last map) and their
	axes */
	struct xgpu_vulkan_image *atlas;
	float basis[6][3][3];
	/* the map (MAP into it each frame; LOW from it into work, HIGH from
	work into other and TABLE from other into it), its copy for the dump,
	SAME's steps' targets; whether it is a light (-1 none made) */
	struct xgpu_vulkan_image *map, *other, *work, *dump, *same[SKY_SAME_STEPS];
	/* 1024x1024 RGBA16F octahedral radiance map with 11 hardware mip levels */
	struct xgpu_vulkan_image *radiance_mip;
	/* 1024x1024 RGBA16F raw captured celestials+scenery octahedral map (Track 2 physical sky) */
	struct xgpu_vulkan_image *env_raw;
	uint64_t capture_gen;
	/* (radiance: MAP's, its rgb alone) */
	struct xgpu_vulkan_pipeline_description pass, radiance, copy;
	unsigned generation;
	int made, failed, dumped, said, light;
	/* (the kernels' reloads its kernel was last read at: xgpu_vulkan_lt_shaders_reloads) */
	unsigned reloads;
	/* the stage the next frame draws (0 LOW: a snapshot), whether this
	snapshot's stages watch SAME's texel */
	int stage, watching;
} sky = { .light = -1 };

void xgpu_vulkan_lt_sky_atlas(struct xgpu_vulkan_image *atlas, const float (*basis)[3][3])
{
	sky.atlas = atlas;
	if (atlas && basis)
		memcpy(sky.basis, basis, sizeof(sky.basis));
}

static struct xgpu_vulkan_image *sky_image_of(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height)
{
	struct xgpu_vulkan_image_description description;

	if (image)
		return image;
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET | XGPU_VULKAN_USAGE_COMPUTE;
	description.width = width;
	description.height = height;
	description.depth_or_layers = 1;
	description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

static struct xgpu_vulkan_image *sky_image(struct xgpu_vulkan_image *image, uint8_t format)
{
	return sky_image_of(image, format, SKY_WIDTH, SKY_HEIGHT);
}

static struct xgpu_vulkan_image *sky_map_image(struct xgpu_vulkan_image *image)
{
	if (image)
		return image;
	/* LT2_IMAGE_SKY is read by Window-2 async compute (weather_precip fallback):
	 * allocate CONCURRENT when async compute images are available (safe no-op otherwise). */
	xgpu_vulkan_image_async_hint(1);
	image = sky_image(NULL, XGPU_VULKAN_FORMAT_RGBA32F);
	xgpu_vulkan_image_async_hint(0);
	return image;
}

static struct xgpu_vulkan_image *sky_mip_image(struct xgpu_vulkan_image *image)
{
	struct xgpu_vulkan_image_description description;

	if (image)
		return image;
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_RGBA16F;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET | XGPU_VULKAN_USAGE_COMPUTE;
	description.width = SKY_MIP_SIZE;
	description.height = SKY_MIP_SIZE;
	description.depth_or_layers = 1;
	description.levels = SKY_MIP_LEVELS;
	/* LT2_IMAGE_SKY_MIP is read directly by Window-2 async compute (weather_precip):
	 * allocate CONCURRENT when async compute images are available (safe no-op otherwise). */
	xgpu_vulkan_image_async_hint(1);
	image = xgpu_vulkan_image_create(&description);
	xgpu_vulkan_image_async_hint(0);
	return image;
}

static int sky_shaders(void)
{
	unsigned generation = xgpu_vulkan_lt_kernels_generation();

	if (sky.generation != generation)
	{
		sky.made = sky.failed = 0;
		sky.generation = generation;
	}
	/* (a live reload (debug.agent_link's, which leaves the generation as it
	was): its sky.frag drawn from now where its words changed, and the map
	made again whole with it, so its fix is seen without a load) */
	if (sky.made && sky.reloads != xgpu_vulkan_lt_shaders_reloads())
	{
		sky.reloads = xgpu_vulkan_lt_shaders_reloads();
		if (xgpu_vulkan_lt_kernel("sky.frag") != sky.pass.pixel_shader)
		{
			sky.made = 0;
			sky.light = -1;
			host_logf(HOST_LOG_INFO, "vulkan: the sky map's kernel reloaded: the map made again with it");
		}
	}
	if (sky.made)
		return 1;
	sky.reloads = xgpu_vulkan_lt_shaders_reloads();
	if (sky.failed)
		return 0;
	memset(&sky.pass, 0, sizeof(sky.pass));
	sky.pass.vertex_shader = xgpu_vulkan_lt_kernel("e1.vert");
	sky.pass.pixel_shader = xgpu_vulkan_lt_kernel("sky.frag");
	sky.pass.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	sky.pass.color_mask = 15;
	sky.pass.color_format = XGPU_VULKAN_FORMAT_RGBA32F;
	sky.pass.samples = 1;
	sky.copy = sky.pass;
	sky.copy.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
	sky.radiance = sky.pass;
	sky.radiance.color_mask = 7;
	if (!sky.pass.vertex_shader || !sky.pass.pixel_shader)
	{
		xgpu_vulkan_fail("the sky map: its kernel cannot be made");
		sky.failed = 1;
		return 0;
	}
	sky.made = 1;
	return 1;
}

/* one of lt/sky.frag's draws: into the whole of into, reading source and
second (NULL: source again), with its control's z and w */
static int sky_draw_with(const struct xgpu_vulkan_pipeline_description *description, int which, int light,
	struct xgpu_vulkan_image *source, struct xgpu_vulkan_image *second, int32_t z, int32_t w,
	struct xgpu_vulkan_image *into)
{
	struct xgpu_vulkan_sampler_description sampler;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	unsigned char *bytes;
	int32_t control[4] = { which, light, z, w };
	float basis[6][3][4];
	int face, axis;

	memset(&draw, 0, sizeof(draw));
	draw.pipeline = xgpu_vulkan_pipeline(description);
	if (!draw.pipeline)
		return 0;
	memset(&sampler, 0, sizeof(sampler));
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
	sampler.mip = XGPU_VULKAN_MIP_NONE;
	sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
	sampler.anisotropy = 1;
	draw.textures[0].kind = XGPU_VULKAN_IMAGE_2D;
	draw.textures[0].sampler = xgpu_vulkan_sampler(&sampler);
	draw.textures[0].image = source;
	draw.textures[1] = draw.textures[0];
	draw.textures[1].image = second ? second : source;
	memset(basis, 0, sizeof(basis));
	for (face = 0; face < 6; face++)
		for (axis = 0; axis < 3; axis++)
			memcpy(basis[face][axis], sky.basis[face][axis], sizeof(sky.basis[face][axis]));
	bytes = xgpu_vulkan_upload(192 * 16, 256, &draw.uniforms);
	if (!bytes)
		return 0;
	memset(bytes, 0, 192 * 16);
	memcpy(bytes, control, sizeof(control));
	memcpy(bytes + sizeof(control), basis, sizeof(basis));
	draw.constants = draw.uniforms;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.viewport[2] = dynamic.scissor[2] = (int32_t)xgpu_vulkan_image_description(into)->width;
	dynamic.viewport[3] = dynamic.scissor[3] = (int32_t)xgpu_vulkan_image_description(into)->height;
	dynamic.depth_range[1] = 1.0f;
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	draw.kind[0] = SKY_KIND;
	draw.kind[1] = 'K';
	xgpu_vulkan_set_target_views(into, NULL, 0, 1);
	xgpu_vulkan_draw(&draw);
	return 1;
}

static int sky_draw(const struct xgpu_vulkan_pipeline_description *description, int which, int light,
	struct xgpu_vulkan_image *source, struct xgpu_vulkan_image *into)
{
	return sky_draw_with(description, which, light, source, NULL, 0, 0, into);
}

/* HALO_LT_SKY_DUMP: the map written once (its copy in half floats) */
static void sky_dump(void)
{
	const char *path = getenv("HALO_LT_SKY_DUMP");
	uint16_t *halves = NULL;
	uint32_t header[4];
	FILE *file;

	if (!path || !*path || sky.dumped)
		return;
	sky.dump = sky_image(sky.dump, XGPU_VULKAN_FORMAT_RGBA16F);
	if (!sky.dump || !sky_draw(&sky.copy, SKY_DRAW_COPY, 0, sky.map, sky.dump))
		return;
	sky.dumped = 1;
	if (xgpu_vulkan_read_halves(sky.dump, 0, &halves) != 1 || !halves)
		return;
	file = fopen(path, "wb");
	if (file)
	{
		memcpy(header, "LTSK", 4);
		header[1] = SKY_WIDTH;
		header[2] = SKY_HEIGHT;
		header[3] = 0;
		fwrite(header, sizeof(header), 1, file);
		fwrite(halves, (size_t)SKY_WIDTH * SKY_HEIGHT * 8, 1, file);
		fclose(file);
		host_logf(HOST_LOG_INFO, "vulkan: the sky map written (%s)", path);
	}
	free(halves);
}

/* (a reload: the map let go of, as at the stream's start, until the sky is
drawn again: a replay played from its start again lit its first frames by
the last play's sky, which a fresh start has not) */
static unsigned sky_kept_generation;

static void sky_restart(void)
{
	unsigned generation = xgpu_vulkan_lt_kernels_generation();

	if (sky_kept_generation == generation)
		return;
	sky_kept_generation = generation;
	xgpu_vulkan_lt_sky_set(NULL);
	xgpu_vulkan_image_destroy(sky.map);
	xgpu_vulkan_image_destroy(sky.other);
	xgpu_vulkan_image_destroy(sky.work);
	xgpu_vulkan_image_destroy(sky.radiance_mip);
	xgpu_vulkan_image_destroy(sky.env_raw);
	sky.map = sky.other = sky.work = sky.radiance_mip = sky.env_raw = NULL;
	sky.capture_gen = 0;
	sky.light = -1;
}

/* one of the tables' stages (0 LOW from the map into work, 1 HIGH from work
into other, 2 TABLE from other into the map); watching SAME's texel where
watch (nothing drawn where it is 0) */
static int sky_stage(int stage, int light, int watch)
{
	static const int draws[SKY_STAGES] = { SKY_DRAW_LOW, SKY_DRAW_HIGH, SKY_DRAW_TABLE };
	struct xgpu_vulkan_image *const from[SKY_STAGES] = { sky.map, sky.work, sky.other };
	struct xgpu_vulkan_image *const into[SKY_STAGES] = { sky.work, sky.other, sky.map };

	return sky_draw_with(&sky.pass, draws[stage], light, from[stage], watch ? sky.same[SKY_SAME_STEPS - 1] : NULL,
		0, watch, into[stage]);
}

/* this frame's radiance into the map's level 0 (its rgb alone), and the
1024x1024 high-resolution octahedral radiance mip chain */
static int sky_radiance(int light)
{
	if (xgpu_vulkan_lt_sky_atmo_active())
	{
		sky.env_raw = sky_image_of(sky.env_raw, XGPU_VULKAN_FORMAT_RGBA16F, SKY_MIP_SIZE, SKY_MIP_SIZE);
		sky.radiance_mip = sky_mip_image(sky.radiance_mip);
		if (!sky.env_raw || !sky.radiance_mip)
			return 0;
		if (!sky_draw_with(&sky.copy, SKY_DRAW_MAP_HR, light, sky.atlas, NULL, SKY_MIP_SIZE, 0, sky.env_raw))
			return 0;
		sky.capture_gen++;
		return 1;
	}
	if (!sky_draw(&sky.radiance, SKY_DRAW_MAP, light, sky.atlas, sky.map))
		return 0;
	sky.radiance_mip = sky_mip_image(sky.radiance_mip);
	if (sky.radiance_mip &&
		sky_draw_with(&sky.copy, SKY_DRAW_MAP_HR, light, sky.atlas, NULL, SKY_MIP_SIZE, 0, sky.radiance_mip))
		xgpu_vulkan_image_make_levels(sky.radiance_mip, 1);
	return 1;
}

int xgpu_vulkan_lt_sky_frame(int light, int cut)
{
	int from_faces = sky.atlas != NULL, whole, stage, step, drawn = 1;

	sky_restart();

	light = light != 0;
	/* (no faces this frame: the map kept, its stages too; its tables made
	again whole from its level 0 where it turned to or from a light) */
	if (!from_faces && (!sky.map || light == sky.light))
		return sky.map && sky.light == light;
	if (!sky_shaders())
		return 0;
	/* (every stage this frame: no map made whole with this light (sky.light
	-1 until one is, and again where a draw of one was not drawn), no
	faces (here a change of light), or a cut) */
	whole = !sky.map || light != sky.light || !from_faces || cut;
	stage = whole ? 0 : sky.stage;
	sky.map = sky_map_image(sky.map);
	sky.other = sky_image(sky.other, XGPU_VULKAN_FORMAT_RGBA32F);
	sky.work = sky_image(sky.work, XGPU_VULKAN_FORMAT_RGBA32F);
	if (!sky.map || !sky.other || !sky.work)
	{
		xgpu_vulkan_fail("the sky map: its images cannot be made");
		sky.light = -1;
		return 0;
	}
	/* (a snapshot's stages watch SAME where there is a snapshot in the map
	made with this light, and SAME's images are had) */
	if (!whole && stage == 0)
	{
		sky.watching = 1;
		for (step = 0; sky.watching && step < SKY_SAME_STEPS; step++)
		{
			sky.same[step] = sky_image_of(sky.same[step], XGPU_VULKAN_FORMAT_RGBA32F, sky_same_sides[step],
				sky_same_sides[step]);
			sky.watching = sky.same[step] != NULL;
		}
	}
	/* (never the image the sets name while it is drawn into) */
	xgpu_vulkan_lt_sky_set(NULL);
	/* When physical sky atmosphere is active, sky_radiance() captures ONLY preserved
	celestials/scenery into sky.env_raw; lt2_sky_atmo_env.comp then fills sky.radiance_mip
	and sky.map level 0 and calls xgpu_vulkan_lt_sky_rebuild_tables(). */
	if (xgpu_vulkan_lt_sky_atmo_active())
	{
		if (from_faces && !sky_radiance(light))
		{
			sky.light = -1;
			return 0;
		}
		sky.atlas = NULL;
		sky.radiance_mip = sky_mip_image(sky.radiance_mip);
		if (sky.light < 0)
			sky.light = light;
		xgpu_vulkan_lt_sky_set(sky.map);
		return 1;
	}
	/* (this frame's radiance: before LOW reads it, after TABLE, which
	copies its snapshot's over it) */
	if (from_faces && (whole || stage < SKY_STAGES - 1))
		drawn = sky_radiance(light);
	if (whole)
	{
		for (stage = 0; drawn && stage < SKY_STAGES; stage++)
			drawn = sky_stage(stage, light, 0);
		sky.stage = 0;
	}
	else
	{
		/* (a snapshot: whether this frame's level 0 differs from the
		map's snapshot's, kept in work, bit for bit: SAME's steps to one
		texel) */
		for (step = 0; drawn && stage == 0 && sky.watching && step < SKY_SAME_STEPS; step++)
			drawn = sky_draw_with(&sky.pass, SKY_DRAW_SAME, light, step ? sky.same[step - 1] : sky.map,
				step ? NULL : sky.work, step, 0, sky.same[step]);
		drawn = drawn && sky_stage(stage, light, sky.watching);
		if (drawn && stage == SKY_STAGES - 1)
			drawn = sky_radiance(light);
		sky.stage = (stage + 1) % SKY_STAGES;
	}
	if (!drawn)
	{
		/* (a draw not drawn: the map is no longer one whole map, made
		whole at the next) */
		xgpu_vulkan_fail("the sky map: its kernel's pipeline is not made");
		sky.light = -1;
		return 0;
	}
	sky.atlas = NULL;
	sky.light = light;
	xgpu_vulkan_lt_sky_set(sky.map);
	if (!sky.said)
	{
		sky.said = 1;
		host_logf(HOST_LOG_INFO, "vulkan: the sky map made from the sky's draws (the scene's sky light%s)",
			light ? "" : ": none, what a ray sees alone");
	}
	sky_dump();
	return 1;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt_sky_image(void)
{
	return sky.map && sky.light >= 0 ? sky.map : NULL;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt_sky_mip_image(void)
{
	return sky.radiance_mip && sky.light >= 0 ? sky.radiance_mip : NULL;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt_sky_env_raw_image(void)
{
	return sky.env_raw && sky.capture_gen > 0 ? sky.env_raw : NULL;
}

uint64_t xgpu_vulkan_lt_sky_capture_generation(void)
{
	return sky.capture_gen;
}

int xgpu_vulkan_lt_sky_ensure_images(void)
{
	sky_restart();
	sky.map = sky_map_image(sky.map);
	sky.other = sky_image(sky.other, XGPU_VULKAN_FORMAT_RGBA32F);
	sky.work = sky_image(sky.work, XGPU_VULKAN_FORMAT_RGBA32F);
	sky.radiance_mip = sky_mip_image(sky.radiance_mip);
	if (!sky.map || !sky.other || !sky.work || !sky.radiance_mip)
		return 0;
	if (sky.light < 0)
		sky.light = 1;
	xgpu_vulkan_lt_sky_set(sky.map);
	return 1;
}

void xgpu_vulkan_lt_sky_rebuild_tables(int light)
{
	int stage, drawn = 1;

	sky_restart();
	if (!sky.map || !sky.other || !sky.work || !sky_shaders())
		return;
	light = light != 0;
	xgpu_vulkan_lt_sky_set(NULL);
	for (stage = 0; drawn && stage < SKY_STAGES; stage++)
		drawn = sky_stage(stage, light, 0);
	sky.stage = 0;
	if (drawn)
	{
		sky.light = light;
		xgpu_vulkan_lt_sky_set(sky.map);
	}
}

void xgpu_vulkan_lt_sky_prepare(void)
{
	if (sky_shaders())
	{
		(void)xgpu_vulkan_pipeline_prepare(&sky.pass);
		(void)xgpu_vulkan_pipeline_prepare(&sky.radiance);
		(void)xgpu_vulkan_pipeline_prepare(&sky.copy);
	}
}
