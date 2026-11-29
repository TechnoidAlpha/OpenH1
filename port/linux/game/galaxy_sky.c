/*
GALAXY_SKY.C

The tags' side of the menus' galaxy sky layer (port/linux/src/galaxy_image.h):
ui.map's sky\sky_x10\bitmaps\galaxy found when the tags are loaded, its
texture handed to the image registered in its place while a menu screen has
declared the galaxy sky (<screen sky="galaxy">, menu_screen.c), and the menu
camera's heading given each frame, which turns the galaxy as the camera drifts.
*/

#include "cseries.h"
#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmap_group_lookup.h"
#include "tag_files/tag_groups.h"
#include "render/render.h"
#include "render/render_cameras.h"
#include "galaxy_sky.h"
#include "../src/galaxy_image.h" /* port: port/linux/src/galaxy_image.c */

#include <math.h>

/* d3d8_device.c: the display's pixels for each of the 480 lines */
float halo_screen_pixel_scale(void);

#define GALAXY_TAG "sky\\sky_x10\\bitmaps\\galaxy"

/* xbox_textures.c: the textures' replacements chosen again */
void xgpu_texture_replacements_changed(void);

/* the tag (NONE: not in the map), its bitmap looked up as drawn: a mod's
bitmap file is plugged in after the tags are loaded (mod_bitmaps.c), so the
group's bitmap then is the mod's, whose pixels are the ones drawn */
static long galaxy_group = NONE;
/* whether the open menu screens' sky is the galaxy (galaxy_sky_declare) */
static int galaxy_declared;
/* the main view's heading, kept from its last frame (galaxy_sky_camera) */
static float galaxy_yaw;
static int galaxy_yaw_seen;

void galaxy_sky_tags_unloaded(void)
{
	galaxy_group = NONE;
	galaxy_declared = 0;
	galaxy_yaw_seen = 0;
	galaxy_image_forget();
}

void galaxy_sky_declare(int galaxy)
{
	galaxy = galaxy != 0;
	if (galaxy == galaxy_declared)
		return;
	galaxy_declared = galaxy;
	/* (the bitmap's texture drawn as the galaxy or as itself from the next draw) */
	xgpu_texture_replacements_changed();
}

void galaxy_sky_tags_loaded(void)
{
	long group;
	struct bitmap_data *bitmap;

	galaxy_image_forget();
	galaxy_group = NONE;
	galaxy_declared = 0;
	galaxy_yaw_seen = 0;
	group = tag_loaded(BITMAP_GROUP_TAG, GALAXY_TAG);
	bitmap = group == NONE ? NULL : bitmap_group_try_and_get_bitmap(group, 0);
	if (!bitmap)
		return;
	/* (map bitmaps have no header of their own: the texture cache loads
	the pixels when first drawn, and its header's data word is their
	base_address, as hud_hires_tags.c reads it) */
	galaxy_group = group;
	/* (the display's lines: the camera's window is in the game's 480) */
	galaxy_image_register((long)(480.0f * halo_screen_pixel_scale() + 0.5f));
}

unsigned long galaxy_sky_data(void)
{
	struct bitmap_data *bitmap = galaxy_group == NONE || !galaxy_declared ? NULL :
		bitmap_group_try_and_get_bitmap(galaxy_group, 0);

	return bitmap && bitmap->cache_block_index != NONE ? (unsigned long)bitmap->base_address : 0;
}

void galaxy_sky_camera(const struct render_camera *camera)
{
	galaxy_yaw = atan2f(camera->forward.j, camera->forward.i);
	galaxy_yaw_seen = 1;
}

void galaxy_sky_begin_frame(void)
{
	/* (from the first view drawn, so the turn starts at the menu's first heading) */
	/* (nothing drawn while no screen shows it) */
	if (galaxy_yaw_seen && galaxy_declared)
		galaxy_image_frame(galaxy_yaw);
}
