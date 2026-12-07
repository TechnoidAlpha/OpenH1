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
fog_pass_take). Unlit it is Halo's fog exactly: the levels whose look is
their mist (port/linux/game/lt_fog_levels.c's table, sent with the fog
record) have a share of their fog unlit, at Classic's brightness, the light
it takes a blend of the air's and Classic's by that share; HALO_LT2_VOLUME_LIT
(0 to 1: 0 every level unlit, the comparison; 1 every level lit) overrides
the table. HALO_LT2_VOLUME_G sets the phase function's g (0.25; 0
isotropic, as the fog tags are). Where the window has no fog, nothing:
lane D's grid stays bound (its narrow image reads as no fog).

The grid's cells are too coarse for a sun's shadow's edge in the air (a
shaft's side drawn as stairs a column wide): where the four cells a pixel's
read blends do not agree on the first sun's visibility (the grid kernel's
sun edges), lt/lt2_volume_sun.comp traces it along the pixel's own ray, at
the lighting's resolution as the other lanes' pixel kernels run (a texel for
the output pixel under its middle), and the readers take the difference to
each output pixel with the rest of lt2's light, by the same upsample on the
pixel's own surface and by view distance (lt/lt2_light_read.glsl's
lt2_light_both); the compose adds it to the grid's fog. HALO_LT2_VOLUME_SUN=0
leaves it out (the grid's fog alone, the comparison).
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt.h"
#include "host.h"
#include "xgpu.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* (lt/lt2_volume.glsl's) */
#define VOLUME_GRID (LT2_IMAGE_OWN_VOLUME + 0)
/* (lt/lt2_volume_grid.comp's sun edges, lt/lt2_volume_sun.comp's output) */
#define VOLUME_EDGES (LT2_IMAGE_OWN_VOLUME + 1)
#define VOLUME_SUN (LT2_IMAGE_OWN_VOLUME + 2)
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
	/* the share of the fog lit (0 Halo's fog, 1 lit physically), the
	atmosphere dominant, g */
	float mode[4];
	/* the fog screen's ramp */
	float screen[4];
	int32_t corners[4];
	/* x lane D's stamp of the first sun's visibility this frame (0
	none: no sun edges) */
	int32_t sun[4];
	/* the sky tag's mean radiance (xgpu_vulkan_lt2_sky_tag_mean; w 0):
	the open air's light besides the suns, lt/lt2_volume.glsl's L_open */
	float sky[4];
};

static struct
{
	int read, sun_on;
	/* HALO_LT2_VOLUME_LIT's share, over the level's (-1 none given) */
	float lit;
	float g;
	/* the share last said in the log (-1 none yet) */
	float said_lit;
	struct xgpu_vulkan_image *grid, *edges, *sun;
	/* the sun's image made this frame */
	int sun_now;
	int said;
} volume;

static void volume_settings(void)
{
	const char *lit = getenv("HALO_LT2_VOLUME_LIT"), *g = getenv("HALO_LT2_VOLUME_G");
	const char *sun = getenv("HALO_LT2_VOLUME_SUN");

	static unsigned seen;

	if (!xgpu_vulkan_lt2_settings_fresh(&seen))
		return;
	volume.read = 1;
	volume.lit = lit && *lit ? (float)atof(lit) : -1.0f;
	if (volume.lit > 1.0f)
		volume.lit = 1.0f;
	if (!(volume.lit >= 0.0f))
		volume.lit = -1.0f;
	volume.sun_on = !(sun && sun[0] == '0');
	volume.g = g ? (float)atof(g) : VOLUME_G;
	if (!(volume.g >= 0.0f && volume.g <= 1.0f / 3.0f))
		volume.g = VOLUME_G;
}

/* the pixel kernel (lt/lt2_volume_sun.comp): the first sun in the fog where
the grid's cells do not agree, and the projectors' beams in the air (every
spot light with a gel), whether or not the window has fog; 1 dispatched */
static int volume_pixels(struct xgpu_vulkan_lt2_frame *frame, struct volume_own *own)
{
	uint32_t groups[3];
	int written[1] = { VOLUME_SUN };

	volume.edges = xgpu_vulkan_lt2_image(volume.edges, XGPU_VULKAN_FORMAT_RGBA32_UINT, XGPU_LT_GRID_WIDTH,
		XGPU_LT_GRID_HEIGHT);
	volume.sun = xgpu_vulkan_lt2_image(volume.sun, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	if (!volume.edges || !volume.sun)
		return 0;
	xgpu_vulkan_lt2_set_image(frame, VOLUME_EDGES, volume.edges);
	xgpu_vulkan_lt2_set_image(frame, VOLUME_SUN, volume.sun);
	groups[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8;
	groups[2] = 1;
	return xgpu_vulkan_lt2_dispatch(frame, "lt2_volume_sun.comp", groups, own, sizeof(*own), written, 1);
}

int xgpu_vulkan_lt2_volume_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	struct volume_own own;
	float fog[4][4];
	uint32_t groups[3];
	int written[2] = { VOLUME_GRID, VOLUME_EDGES }, fogged;
	float lit;

	volume.sun_now = 0;
	volume_settings();
	if (!frame->pass)
		return 0;
	memset(&own, 0, sizeof(own));
	fogged = xgpu_vulkan_lt_fog_now(frame->pass->camera[0], fog);
	xgpu_vulkan_lt_fog_screen_now(own.screen);
	own.mode[2] = volume.g;
	memcpy(own.corners, frame->pass->corners, sizeof(own.corners));
	xgpu_vulkan_lt2_sky_tag_mean(own.sky);
	if (!fogged && !(own.screen[2] > 0.0f))
	{
		/* (no fog: not this lane's grid left bound from a frame before,
		where lane D binds none of its own; the beams in the air still
		drawn, in clear air) */
		if (xgpu_vulkan_lt_grid_bound(volume.grid))
			xgpu_vulkan_lt_grid_set(NULL);
		volume.sun_now = volume_pixels(frame, &own);
		return 0;
	}
	volume.grid = xgpu_vulkan_lt2_image(volume.grid, XGPU_VULKAN_FORMAT_RGBA32F, 4 * XGPU_LT_GRID_WIDTH,
		XGPU_LT_GRID_ROWS);
	volume.edges = xgpu_vulkan_lt2_image(volume.edges, XGPU_VULKAN_FORMAT_RGBA32_UINT, XGPU_LT_GRID_WIDTH,
		XGPU_LT_GRID_HEIGHT);
	if (!volume.grid || !volume.edges)
		return 0;
	xgpu_vulkan_lt2_set_image(frame, VOLUME_GRID, volume.grid);
	xgpu_vulkan_lt2_set_image(frame, VOLUME_EDGES, volume.edges);
	if (fogged)
	{
		memcpy(own.plane, fog[0], sizeof(own.plane));
		memcpy(own.atmospheric, fog[1], sizeof(own.atmospheric));
		memcpy(own.planar, fog[2], sizeof(own.planar));
	}
	/* (the level's share, as the game sent it with the fog, or the setting's) */
	lit = volume.lit >= 0.0f ? volume.lit : fog[3][1];
	own.mode[0] = lit;
	own.mode[1] = fog[3][0];
	own.sun[0] = fogged && lit > 0.0f && volume.sun_on ? (int32_t)xgpu_vulkan_lt2_lights_air_stamp() : 0;
	groups[0] = (XGPU_LT_GRID_WIDTH + 7) / 8;
	groups[1] = (XGPU_LT_GRID_HEIGHT + 1 + 7) / 8;
	groups[2] = 1;
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_volume_grid.comp", groups, &own, sizeof(own), written, 2))
	{
		if (xgpu_vulkan_lt_grid_bound(volume.grid))
			xgpu_vulkan_lt_grid_set(NULL);
		return 0;
	}
	/* (the first sun at the lighting's resolution where the cells do not
	agree, with fog to light and the sun's visibility lane D wrote (own.sun's
	stamp, 0 none), and the beams) */
	volume.sun_now = volume_pixels(frame, &own);
	xgpu_vulkan_lt_grid_set(volume.grid);
	if (!volume.said || lit != volume.said_lit)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the lit air drawn (the light grid's fog layers, g %.2f, the fog %.2f "
			"lit%s)", volume.g, lit, volume.lit >= 0.0f ? ", HALO_LT2_VOLUME_LIT" : lit < 1.0f ? ", the level's" : "");
	volume.said = 1;
	volume.said_lit = lit;
	return 1;
}

void xgpu_vulkan_lt2_volume_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume_grid.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume_sun.comp");
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_volume_sun(void)
{
	return volume.sun_now ? volume.sun : NULL;
}
