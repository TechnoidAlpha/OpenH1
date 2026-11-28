/*
GALAXY_IMAGE.H

ui.map's sky\sky_x10\bitmaps\galaxy drawn as a particle galaxy
(port/assets/galaxy: our own fitted particle model and traced clusters, no
bitmap pixels): the image the texture cache draws in that bitmap's place
(xbox_textures.c), made by the Vulkan backend from the rows and the block's
camera (xgpu_galaxy.h, xgpu_vulkan_galaxy.c). The tags' side, which finds
the bitmap and gives the menu camera's heading, is
port/linux/game/galaxy_sky.c. Without HALO_VULKAN, or with the setting
display.menu_galaxy "off", nothing is registered and the bitmap is drawn.
*/

#ifndef GALAXY_IMAGE_H
#define GALAXY_IMAGE_H

/* the drawn view's height in pixels: the image registered in the galaxy
bitmap's place (galaxy_sky_data says which texture that is) */
void galaxy_image_register(long view_height);
void galaxy_image_forget(void);
/* the menu camera's heading this frame (radians, atan2 of its forward j, i) */
void galaxy_image_frame(float yaw);
/* the image for a texture whose data word is data, and its levels, or 0 */
unsigned int galaxy_sky_texture(unsigned long data, unsigned long *levels);
/* whether a draw's bound stages hold the galaxy's bitmap (its HDR tag) */
int galaxy_sky_bound(void *const *textures, unsigned long count);

#endif
