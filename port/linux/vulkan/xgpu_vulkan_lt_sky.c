/*
XGPU_VULKAN_LT_SKY.C

The visible sky as a reflection's rays see it, with the light pass: the
sky the game draws, captured in a cube's six faces about the camera
(xgpu_vulkan_stream.c's sky_capture), made into the sky map
(lt/sky.frag: an equal-area octahedral map of its radiance, lt/sky.glsl's
layout) that the pass's kernels read where a reflection's ray leaves the
scene (the occlusion's sets' binding XGPU_VULKAN_BINDING_LT_SKY). Made
again each frame the sky was drawn (the clouds move), at the frame's pass,
before its kernels; kept where it was not drawn. No sky drawn since the
stream began: the stand-in, zeros, a black sky.

The map is what a ray sees, not a light: the scene's sky light stays the
sky tag's sun, fills and dome (lt_lights_build.c), which the lightmap tool
lit the level by and its bake measures (the drawn sky is not: b30's bake
holds none of its shape).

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

/* (lt/sky.glsl's SKY_SIZE) */
#define SKY_SIZE 512
/* (lt/e1.frag's LT_KIND: the draws' timing label) */
#define SKY_KIND 0xfa

static struct
{
	/* the faces given this frame (NULL none since the last map) and their
	axes */
	struct xgpu_vulkan_image *atlas;
	float basis[6][3][3];
	struct xgpu_vulkan_image *map;
	struct xgpu_vulkan_pipeline_description pass;
	unsigned generation;
	int made, failed, dumped, said;
} sky;

void xgpu_vulkan_lt_sky_atlas(struct xgpu_vulkan_image *atlas, const float (*basis)[3][3])
{
	sky.atlas = atlas;
	if (atlas && basis)
		memcpy(sky.basis, basis, sizeof(sky.basis));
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
	sky.pass.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
	sky.pass.samples = 1;
	if (!sky.pass.vertex_shader || !sky.pass.pixel_shader)
	{
		xgpu_vulkan_fail("the sky map: its kernel cannot be made");
		sky.failed = 1;
		return 0;
	}
	sky.made = 1;
	return 1;
}

/* lt/sky.frag's draw: the faces into the whole map */
static int sky_draw(void)
{
	struct xgpu_vulkan_sampler_description sampler;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	unsigned char *bytes;
	float basis[6][3][4];
	int face, axis;

	memset(&draw, 0, sizeof(draw));
	draw.pipeline = xgpu_vulkan_pipeline(&sky.pass);
	if (!draw.pipeline)
		return 0;
	memset(&sampler, 0, sizeof(sampler));
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
	sampler.mip = XGPU_VULKAN_MIP_NONE;
	sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
	sampler.anisotropy = 1;
	draw.textures[0].kind = XGPU_VULKAN_IMAGE_2D;
	draw.textures[0].sampler = xgpu_vulkan_sampler(&sampler);
	draw.textures[0].image = sky.atlas;
	memset(basis, 0, sizeof(basis));
	for (face = 0; face < 6; face++)
		for (axis = 0; axis < 3; axis++)
			memcpy(basis[face][axis], sky.basis[face][axis], sizeof(sky.basis[face][axis]));
	bytes = xgpu_vulkan_upload(192 * 16, 256, &draw.uniforms);
	if (!bytes)
		return 0;
	memset(bytes, 0, 192 * 16);
	memcpy(bytes, basis, sizeof(basis));
	draw.constants = draw.uniforms;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.viewport[2] = dynamic.scissor[2] = SKY_SIZE;
	dynamic.viewport[3] = dynamic.scissor[3] = SKY_SIZE;
	dynamic.depth_range[1] = 1.0f;
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	draw.kind[0] = SKY_KIND;
	draw.kind[1] = 'K';
	xgpu_vulkan_set_target_views(sky.map, NULL, 0, 1);
	xgpu_vulkan_draw(&draw);
	return 1;
}

/* HALO_LT_SKY_DUMP: the map written once */
static void sky_dump(void)
{
	const char *path = getenv("HALO_LT_SKY_DUMP");
	uint16_t *halves = NULL;
	uint32_t header[4];
	FILE *file;

	if (!path || !*path || sky.dumped)
		return;
	sky.dumped = 1;
	if (xgpu_vulkan_read_halves(sky.map, 0, &halves) != 1 || !halves)
		return;
	file = fopen(path, "wb");
	if (file)
	{
		memcpy(header, "LTSK", 4);
		header[1] = SKY_SIZE;
		header[2] = SKY_SIZE;
		header[3] = 0;
		fwrite(header, sizeof(header), 1, file);
		fwrite(halves, (size_t)SKY_SIZE * SKY_SIZE * 8, 1, file);
		fclose(file);
		host_logf(HOST_LOG_INFO, "vulkan: the sky map written (%s)", path);
	}
	free(halves);
}

void xgpu_vulkan_lt_sky_frame(void)
{
	struct xgpu_vulkan_image_description description;

	if (!sky.atlas || !sky_shaders())
		return;
	if (!sky.map)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA16F;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
		description.width = SKY_SIZE;
		description.height = SKY_SIZE;
		description.depth_or_layers = 1;
		description.levels = 1;
		sky.map = xgpu_vulkan_image_create(&description);
		if (!sky.map)
		{
			xgpu_vulkan_fail("the sky map: its image cannot be made");
			return;
		}
	}
	/* (never the image the sets name while it is drawn into) */
	xgpu_vulkan_lt_sky_set(NULL);
	if (!sky_draw())
	{
		xgpu_vulkan_fail("the sky map: its kernel's pipeline is not made");
		return;
	}
	sky.atlas = NULL;
	xgpu_vulkan_lt_sky_set(sky.map);
	if (!sky.said)
	{
		sky.said = 1;
		host_logf(HOST_LOG_INFO, "vulkan: the sky map made from the sky's draws (what a reflection's ray that leaves "
			"the scene sees)");
	}
	sky_dump();
}

void xgpu_vulkan_lt_sky_prepare(void)
{
	if (sky_shaders())
		(void)xgpu_vulkan_pipeline_prepare(&sky.pass);
}
