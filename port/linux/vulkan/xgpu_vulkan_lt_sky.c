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
light the pass samples from the sky. Made again each frame the sky was
drawn (the clouds move), at the frame's pass, before its kernels; kept
where it was not drawn. No sky drawn since the stream began: the stand-in,
zeros, no sky.

Its tables are made again only where its level 0 changed: everything past
level 0 (its pyramid, harmonics and alias tables) is a function of level 0
and whether the sky is a light, so a frame whose faces give the level 0 of
the map made before, bit for bit, with the same light, has that map's
tables. The GPU tells (lt/sky.frag's SAME: the two level 0s compared, then
reduced to one texel), and LOW, HIGH and TABLE draw nothing where it says
none differs: the map keeps what it holds, exactly what they would draw.
The map's image is the same one throughout (made into from the work
images: MAP into work, LOW into other, HIGH into work, TABLE into map), so
it holds the map made before when they draw nothing.

This departs from the bake on purpose: the lightmap tool lit a level by
the sky tag's dome and wide fills, its model of the sky; the pass lights
it by the sky the player sees (xgpu_vulkan_lt.c's lt_sky_stand_in drops
those rows). Where the sky is no light (light 0: HALO_LT_SKY_LIGHT=0,
comparing; HALO_LT_KIND_OFF's dome) the map is what a ray sees alone.

HALO_LT_SKY_DUMP=<file> (checking): the next map made, written once as
"LTSK", its width and height (uint32 each), 0, then its texels as RGBA
half floats, rows from the first.
*/

#include "host.h"
#include "xgpu_vulkan.h"
#include "xgpu_vulkan_denoise.h"
#include "xgpu_vulkan_lt.h"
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
/* (SAME's steps' targets, a side: level 0's 512 by 8 a step, lt/sky.frag's
SAME_BLOCK) */
#define SKY_SAME_STEPS 3
static const uint32_t sky_same_sides[SKY_SAME_STEPS] = { 64, 8, 1 };
/* (lt/sky.glsl's layout: level 0 and the pyramid beside it, the alias
tables below them) */
#define SKY_WIDTH 1024
#define SKY_HEIGHT 1024
/* (lt/e1.frag's LT_KIND: the draws' timing label) */
#define SKY_KIND 0xfa

static struct
{
	/* the faces given this frame (NULL none since the last map) and their
	axes */
	struct xgpu_vulkan_image *atlas;
	float basis[6][3][3];
	/* the map (made from work and other: MAP into work, LOW into other,
	HIGH into work and TABLE into map), its copy for the dump, SAME's
	steps' targets; whether it is a light (-1 none made) */
	struct xgpu_vulkan_image *map, *other, *work, *dump, *same[SKY_SAME_STEPS];
	struct xgpu_vulkan_pipeline_description pass, copy;
	unsigned generation;
	int made, failed, dumped, said, light;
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
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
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

static int sky_shaders(void)
{
	unsigned generation = xgpu_vulkan_lt_kernels_generation();

	if (sky.generation != generation)
	{
		sky.made = sky.failed = 0;
		sky.generation = generation;
	}
	if (sky.made)
		return 1;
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
	sky.map = sky.other = sky.work = NULL;
	sky.light = -1;
}

/* the frame's three draws past level 0 (LOW into other, HIGH into work,
TABLE into the map), from level0; where second is given, each watching its
texel (SAME's: nothing drawn where it is 0) */
static int sky_tables(int light, struct xgpu_vulkan_image *level0, struct xgpu_vulkan_image *second)
{
	int watch = second != NULL;

	return sky_draw_with(&sky.pass, SKY_DRAW_LOW, light, level0, second, 0, watch, sky.other) &&
		sky_draw_with(&sky.pass, SKY_DRAW_HIGH, light, sky.other, second, 0, watch, sky.work) &&
		sky_draw_with(&sky.pass, SKY_DRAW_TABLE, light, sky.work, second, 0, watch, sky.map);
}

void xgpu_vulkan_lt_sky_frame(int light)
{
	int from_faces = sky.atlas != NULL, watch, step, drawn;

	sky_restart();

	light = light != 0;
	/* (no faces this frame: the map kept; its pyramid and harmonics made
	again from its level 0 where it turned to or from a light) */
	if (!from_faces && (!sky.map || light == sky.light))
		return;
	if (!sky_shaders())
		return;
	/* (the tables watch SAME where level 0 is made from faces and there is
	a map made before with the same light: sky.light -1 until a map is
	made whole, and again where a draw of one was not drawn) */
	watch = from_faces && sky.map && light == sky.light;
	sky.map = sky_image(sky.map, XGPU_VULKAN_FORMAT_RGBA32F);
	sky.other = sky_image(sky.other, XGPU_VULKAN_FORMAT_RGBA32F);
	sky.work = sky_image(sky.work, XGPU_VULKAN_FORMAT_RGBA32F);
	for (step = 0; watch && step < SKY_SAME_STEPS; step++)
	{
		sky.same[step] = sky_image_of(sky.same[step], XGPU_VULKAN_FORMAT_RGBA32F, sky_same_sides[step],
			sky_same_sides[step]);
		watch = sky.same[step] != NULL;
	}
	if (!sky.map || !sky.other || !sky.work)
	{
		xgpu_vulkan_fail("the sky map: its images cannot be made");
		sky.light = -1;
		return;
	}
	/* (never the image the sets name while it is drawn into) */
	xgpu_vulkan_lt_sky_set(NULL);
	if (from_faces)
	{
		/* (level 0 from the faces into work; then whether any texel of it
		differs from the map's, bit for bit: SAME's steps to one texel) */
		drawn = sky_draw(&sky.pass, SKY_DRAW_MAP, light, sky.atlas, sky.work);
		for (step = 0; drawn && watch && step < SKY_SAME_STEPS; step++)
			drawn = sky_draw_with(&sky.pass, SKY_DRAW_SAME, light, step ? sky.same[step - 1] : sky.work,
				step ? NULL : sky.map, step, 0, sky.same[step]);
		drawn = drawn && sky_tables(light, sky.work, watch ? sky.same[SKY_SAME_STEPS - 1] : NULL);
	}
	else
		drawn = sky_tables(light, sky.map, NULL);
	if (!drawn)
	{
		/* (a draw not drawn: the map is no longer one whole map, made
		whole at the next) */
		xgpu_vulkan_fail("the sky map: its kernel's pipeline is not made");
		sky.light = -1;
		return;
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
}

void xgpu_vulkan_lt_sky_prepare(void)
{
	if (sky_shaders())
	{
		(void)xgpu_vulkan_pipeline_prepare(&sky.pass);
		(void)xgpu_vulkan_pipeline_prepare(&sky.copy);
	}
}
