/*
XGPU_VULKAN_LT2_VOLUME.C

lt2, lane V: the lit air (xgpu_vulkan_lt2.h's lane V, docs/lt2.md, the
design in lt/lt2_volume.glsl). Halo's own fog, the window's as the game made
it (xgpu_vulkan_lt_fog_now: the stream's fog record), lit by the suns through
their shadows and by the still light, on a grid of cells along the view.
Each frame there is fog:

  tiles  (lt/lt2_volume_tiles.comp, a thread a column) each column's tile's
         greatest view distance;
  cells  (lt/lt2_volume_cells.comp, a thread a cell) the light at each
         cell's middle over the open air's: one shadow ray to each sun, the
         phase function, the probes' still light; nothing traced behind
         every surface of the tile or where no fog's coverage changes;
  sums   (lt/lt2_volume_sums.comp, a thread a column) the in-scattered light
         from the eye to each slice's end;
  pixels (lt/lt2_volume.comp, a thread a pixel) LT2_IMAGE_VOLUME: the sums
         at the pixel's view distance, Halo's transmittance at its point.

It replaces Halo's fog draw, as the old pass's fog did (the game's fog pass
is left out where the material pass owns the view: xgpu_vulkan_stream.c's
fog_pass_take): the compose shows a surface's light as volume.a x light +
volume.rgb. Unlit (HALO_LT2_VOLUME_LIT=0) it is Halo's fog exactly, the
comparison: the same medium, its colour by each step's coverage.
HALO_LT2_VOLUME_G sets the phase function's g (0.25; 0 isotropic, as the fog
tags are).
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt_indirect.h"
#include "host.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* (lt/lt2_volume.glsl's) */
#define VOLUME_W 160u
#define VOLUME_H 90u
#define VOLUME_D 64u
#define VOLUME_TILES (LT2_IMAGE_OWN_VOLUME + 0)
#define VOLUME_CELLS (LT2_IMAGE_OWN_VOLUME + 1)
#define VOLUME_SUMS (LT2_IMAGE_OWN_VOLUME + 2)
/* the phase function's g: a modest forward lobe (haze's aerosols scatter
forward; the fog tags give none, and a strong one would brighten the haze
toward the sun past Halo's look) */
#define VOLUME_G 0.25f
/* the furthest the slices reach (lt/e1.frag's SUN_REACH: the view's) */
#define VOLUME_FAR 4096.0f

void xgpu_vulkan_lt2_volume_prepare(void);

/* the kernels' own (lt/lt2_volume.glsl's LT2_OWN) */
struct volume_own
{
	float plane[4], atmospheric[4], planar[4];
	/* zs, zf, the atmosphere dominant, g */
	float range[4];
	/* 1 lit */
	float mode[4];
};

static struct
{
	int read, lit;
	float g;
	struct xgpu_vulkan_image *tiles, *cells, *sums, *image;
	int said;
} volume;

static void volume_settings(void)
{
	const char *lit = getenv("HALO_LT2_VOLUME_LIT"), *g = getenv("HALO_LT2_VOLUME_G");

	if (volume.read)
		return;
	volume.read = 1;
	volume.lit = !(lit && lit[0] == '0');
	volume.g = g ? (float)atof(g) : VOLUME_G;
	if (!(volume.g > -0.9f && volume.g < 0.9f))
		volume.g = VOLUME_G;
}

/* the slices' range along the view's axis: from the atmospheric fog's
start where it is the only fog (no light is scattered nearer), else the
eye; to the furthest either fog reaches (past it nothing more is) */
static int volume_range(const float fog[4][4], float range[2])
{
	int atmospheric = fog[1][2] > 0.0f, planar = fog[2][1] > 0.0f;
	float far = 0.0f;

	range[0] = !planar && atmospheric && fog[1][0] > 0.0f ? fog[1][0] : 0.0f;
	if (atmospheric)
		far = fog[1][1];
	if (planar && fog[2][0] > far)
		far = fog[2][0];
	if (!(far > range[0]))
		return 0;
	range[1] = far < VOLUME_FAR ? far : VOLUME_FAR;
	return range[1] > range[0];
}

int xgpu_vulkan_lt2_volume_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	struct volume_own own;
	float fog[4][4], range[2];
	uint32_t columns[3], cells[3], pixels[3];
	int written;

	volume_settings();
	if (!frame->pass || !xgpu_vulkan_lt_fog_now(frame->pass->camera[0], fog) || !volume_range(fog, range))
		return 0;
	volume.tiles = xgpu_vulkan_lt2_image(volume.tiles, XGPU_VULKAN_FORMAT_RGBA32F, VOLUME_W, VOLUME_H);
	volume.cells = xgpu_vulkan_lt2_image(volume.cells, XGPU_VULKAN_FORMAT_RGBA16F, VOLUME_W, VOLUME_D * VOLUME_H);
	volume.sums = xgpu_vulkan_lt2_image(volume.sums, XGPU_VULKAN_FORMAT_RGBA16F, VOLUME_W, VOLUME_D * VOLUME_H);
	volume.image = xgpu_vulkan_lt2_image(volume.image, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	if (!volume.tiles || !volume.cells || !volume.sums || !volume.image)
		return 0;
	xgpu_vulkan_lt2_set_image(frame, VOLUME_TILES, volume.tiles);
	xgpu_vulkan_lt2_set_image(frame, VOLUME_CELLS, volume.cells);
	xgpu_vulkan_lt2_set_image(frame, VOLUME_SUMS, volume.sums);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_VOLUME, volume.image);

	memset(&own, 0, sizeof(own));
	memcpy(own.plane, fog[0], sizeof(own.plane));
	memcpy(own.atmospheric, fog[1], sizeof(own.atmospheric));
	memcpy(own.planar, fog[2], sizeof(own.planar));
	own.range[0] = range[0];
	own.range[1] = range[1];
	own.range[2] = fog[3][0];
	own.range[3] = volume.g;
	own.mode[0] = volume.lit ? 1.0f : 0.0f;

	columns[0] = (VOLUME_W + 7u) / 8u;
	columns[1] = (VOLUME_H + 7u) / 8u;
	columns[2] = 1;
	memcpy(cells, columns, sizeof(cells));
	cells[2] = VOLUME_D;
	pixels[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8;
	pixels[1] = (uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8;
	pixels[2] = 1;
	written = VOLUME_TILES;
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_volume_tiles.comp", columns, &own, sizeof(own), &written, 1))
		return 0;
	written = VOLUME_CELLS;
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_volume_cells.comp", cells, &own, sizeof(own), &written, 1))
		return 0;
	written = VOLUME_SUMS;
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_volume_sums.comp", columns, &own, sizeof(own), &written, 1))
		return 0;
	written = LT2_IMAGE_VOLUME;
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_volume.comp", pixels, &own, sizeof(own), &written, 1))
		return 0;
	if (!volume.said)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the lit air drawn (%ux%ux%u cells, %.0f to %.0f units, g %.2f%s)",
			VOLUME_W, VOLUME_H, VOLUME_D, range[0], range[1], volume.g, volume.lit ? "" : ", unlit");
	volume.said = 1;
	return 1;
}

void xgpu_vulkan_lt2_volume_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume_tiles.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume_cells.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume_sums.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume.comp");
}
