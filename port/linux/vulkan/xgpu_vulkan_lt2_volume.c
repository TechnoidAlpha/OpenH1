/*
XGPU_VULKAN_LT2_VOLUME.C

lt2, lane V: the lit air (xgpu_vulkan_lt2.h's lane V, docs/lt2.md, the
design in lt/lt2_volume.glsl). Halo's own fog, the window's as the game made
it (xgpu_vulkan_lt_fog_now: the stream's fog record), lit by the light in
the air (lane D's lt/lt2_lights_air.comp: the suns through their shadows,
the still light, the changing lights), laid out as the old pass's light
grid with its fog layers (lt/lt2_volume_grid.comp, a thread a column), and
bound as the light grid (xgpu_vulkan_lt_grid_set) in place of lane D's,
which has no fog layers: so the compose shows the surfaces through it
(lt/compose.frag's fogged) and the transparents take their fog from it
(xgpu_spirv.c's lt_fog_register), as with the old pass, unchanged.

It replaces Halo's fog draw, as the old pass's fog did (the game's fog pass
is left out where the material pass owns the view: xgpu_vulkan_stream.c's
fog_pass_take). Unlit (HALO_LT2_VOLUME_LIT=0) it is Halo's fog exactly, the
comparison. HALO_LT2_VOLUME_G sets the phase function's g (0.25; 0
isotropic, as the fog tags are). Where the window has no fog, nothing:
lane D's grid stays bound (its narrow image reads as no fog).
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt_indirect.h"
#include "host.h"
#include "xgpu.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* (lt/lt2_volume.glsl's) */
#define VOLUME_GRID (LT2_IMAGE_OWN_VOLUME + 0)
/* the phase function's g: a modest forward lobe (haze's aerosols scatter
forward; the fog tags give none, and a strong one would brighten the haze
toward the sun past Halo's look; its first order is used, whose g past 1/3
would go negative behind) */
#define VOLUME_G 0.25f

_Static_assert(XGPU_LT_GRID_WIDTH == 160 && XGPU_LT_GRID_HEIGHT == 90 && XGPU_LT_GRID_DEPTH == 64,
	"lt/lt2_volume.glsl's LT2_VOLUME_W, _H, _D");

/* the kernel's own (lt/lt2_volume.glsl's LT2_OWN) */
struct volume_own
{
	float plane[4], atmospheric[4], planar[4];
	/* 1 lit, the atmosphere dominant, g */
	float mode[4];
	/* the fog screen's ramp */
	float screen[4];
	int32_t corners[4];
};

static struct
{
	int read, lit;
	float g;
	struct xgpu_vulkan_image *grid;
	int said;
} volume;

static void volume_settings(void)
{
	const char *lit = getenv("HALO_LT2_VOLUME_LIT"), *g = getenv("HALO_LT2_VOLUME_G");

	static unsigned seen;

	if (!xgpu_vulkan_lt2_settings_fresh(&seen))
		return;
	volume.read = 1;
	volume.lit = !(lit && lit[0] == '0');
	volume.g = g ? (float)atof(g) : VOLUME_G;
	if (!(volume.g >= 0.0f && volume.g <= 1.0f / 3.0f))
		volume.g = VOLUME_G;
}

int xgpu_vulkan_lt2_volume_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	struct volume_own own;
	float fog[4][4];
	uint32_t groups[3];
	int written = VOLUME_GRID, fogged;

	volume_settings();
	if (!frame->pass)
		return 0;
	memset(&own, 0, sizeof(own));
	fogged = xgpu_vulkan_lt_fog_now(frame->pass->camera[0], fog);
	xgpu_vulkan_lt_fog_screen_now(own.screen);
	if (!fogged && !(own.screen[2] > 0.0f))
	{
		/* (no fog: not this lane's grid left bound from a frame before,
		where lane D binds none of its own) */
		if (xgpu_vulkan_lt_grid_bound(volume.grid))
			xgpu_vulkan_lt_grid_set(NULL);
		return 0;
	}
	volume.grid = xgpu_vulkan_lt2_image(volume.grid, XGPU_VULKAN_FORMAT_RGBA32F, 4 * XGPU_LT_GRID_WIDTH,
		XGPU_LT_GRID_ROWS);
	if (!volume.grid)
		return 0;
	xgpu_vulkan_lt2_set_image(frame, VOLUME_GRID, volume.grid);
	if (fogged)
	{
		memcpy(own.plane, fog[0], sizeof(own.plane));
		memcpy(own.atmospheric, fog[1], sizeof(own.atmospheric));
		memcpy(own.planar, fog[2], sizeof(own.planar));
	}
	own.mode[0] = volume.lit ? 1.0f : 0.0f;
	own.mode[1] = fog[3][0];
	own.mode[2] = volume.g;
	memcpy(own.corners, frame->pass->corners, sizeof(own.corners));
	groups[0] = (XGPU_LT_GRID_WIDTH + 7) / 8;
	groups[1] = (XGPU_LT_GRID_HEIGHT + 1 + 7) / 8;
	groups[2] = 1;
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_volume_grid.comp", groups, &own, sizeof(own), &written, 1))
	{
		if (xgpu_vulkan_lt_grid_bound(volume.grid))
			xgpu_vulkan_lt_grid_set(NULL);
		return 0;
	}
	xgpu_vulkan_lt_grid_set(volume.grid);
	if (!volume.said)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the lit air drawn (the light grid's fog layers, g %.2f%s)", volume.g,
			volume.lit ? "" : ", unlit");
	volume.said = 1;
	return 1;
}

void xgpu_vulkan_lt2_volume_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume_grid.comp");
}
