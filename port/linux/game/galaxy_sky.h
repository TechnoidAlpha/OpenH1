/* GALAXY_SKY.H - the tags' side of the menus' galaxy sky and its baked layers
(galaxy_sky.c; port/linux/src/galaxy_image.h and sky_layers.h have the images) */

#ifndef GALAXY_SKY_H
#define GALAXY_SKY_H

void galaxy_sky_tags_loaded(void);
void galaxy_sky_tags_unloaded(void);
/* the menus' scene's sky from now on: nonzero the galaxy (a screen's
sky="galaxy", menu_screen.c), zero the map's own bitmap; the map's tags
unloaded set it back to the bitmap */
void galaxy_sky_declare(int galaxy);
/* the same for the baked layers under the galaxy (a screen's
sky-layers="baked"): nonzero ours, zero the map's bitmaps */
void galaxy_sky_declare_layers(int baked);
void galaxy_sky_begin_frame(void);
struct render_camera;
/* the main view's camera, from render_window (render.c): its heading turns
the galaxy at the next frame's start, when render.camera holds the
interface's camera instead */
void galaxy_sky_camera(const struct render_camera *camera);
/* the texture-cache address the galaxy bitmap's pixels are loaded at (its
texture header's data word), or 0 while it is not resident or no screen has
declared the galaxy sky */
unsigned long galaxy_sky_data(void);
/* the same for a sky layer under it (sky_layers.h's SKY_LAYER_*), or 0 while
no screen has declared the baked layers with the galaxy */
unsigned long sky_layer_data(int which);

#endif
