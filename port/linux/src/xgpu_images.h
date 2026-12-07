/*
XGPU_IMAGES.H

The high-res replacements' pictures (the high-res HUD's and titles'
textures, the menus' art, the high-res text's atlas: hud_hires.c,
menu_files.c, text_hires.c), for the renderer's backend on the host
(xgpu_stream_encode.c): pixels in the game's memory, which the host reads
where they are and makes a texture of (xgpu_stream.h's
XGPU_STREAM_SOURCE_IMAGE). xgpu_images.c.
*/

#ifndef __HALO_LINUX_XGPU_IMAGES_H
#define __HALO_LINUX_XGPU_IMAGES_H

#include "xgpu.h"
#include "xgpu_galaxy.h"
#include "xgpu_stream.h"

/* an image's pixels: 4 bytes each, red, green, blue and alpha (the PNGs'
order) */
enum
{
	XGPU_IMAGE_RGBA,
	/* A Vulkan-only generated image. pixels names an xgpu_galaxy_block,
	whose rows stay in guest memory. */
	XGPU_IMAGE_GALAXY,
	/* RGBA as XGPU_IMAGE_RGBA, with every level stored, each after the one
	before (each half the one before's width and height, at least 1): the
	host makes none (none made now: the hosts draw it for the render
	streams recorded with it) */
	XGPU_IMAGE_RGBA_LEVELS,
	/* an MCC map's texture: pixels names an xgpu_stream_image_texels, whose
	texels the host decodes, every stored level (levels of them), and draws
	as they are (xbox_textures.c) */
	XGPU_IMAGE_TEXELS,
};
_Static_assert(XGPU_IMAGE_GALAXY == XGPU_GALAXY_IMAGE_FORMAT, "the host's number for it (xgpu_galaxy.h)");
_Static_assert(XGPU_IMAGE_RGBA_LEVELS == XGPU_STREAM_IMAGE_RGBA_LEVELS, "the host's number for it (xgpu_stream.h)");
_Static_assert(XGPU_IMAGE_TEXELS == XGPU_STREAM_IMAGE_TEXELS, "the host's number for it (xgpu_stream.h)");

struct xgpu_image
{
	void *pixels;
	unsigned long width, height;
	/* the mip levels drawn from it (the host makes those past the first,
	but an XGPU_IMAGE_RGBA_LEVELS or XGPU_IMAGE_TEXELS image's) */
	unsigned long levels;
	int format;
	/* changes whenever its pixels do (unique among all images') */
	unsigned long serial;
	/* the pixels are the image's, freed with it */
	BOOL owned;
};

/* an image of the first level's pixels (XGPU_IMAGE_*), owned or not: its
number (from 1), or 0 if there is no room */
unsigned int xgpu_image_create(void *pixels, unsigned long width, unsigned long height, unsigned long levels,
	int format, BOOL owned);
/* its pixels have changed */
void xgpu_image_changed(unsigned int image);
/* it is drawn no more (its pixels are freed once the frames that drew it
are done) */
void xgpu_image_delete(unsigned int image);
/* the image of a number (NULL: none) */
const struct xgpu_image *xgpu_image_get(unsigned int image);
/* an image's serial (changes with its pixels), 0 if there is none or it was
deleted */
unsigned long xgpu_image_serial(unsigned int image);
/* moves as any image is made, changed or deleted */
unsigned long xgpu_images_serial(void);
/* a frame is submitted (xgpu_stream_encode.c) */
void xgpu_images_frame_end(void);

/* (xbox_textures.c) refresh replacement choices after HUD settings change,
and retire unused generated HUD images */
void xgpu_texture_cache_begin_frame(void);

/* (xbox_textures.c) the image drawn in place of the Xbox texture whose
header is at resource, 0 if none, and its description as the replacement
changes it (its levels, hires and what goes with it); and the channels the
texels at address are sampled from at the stage (a Custom Edition map's:
xgpu_stream.h's texture stage) */
unsigned int xgpu_texture_replacement(DWORD resource, struct xgpu_texture_description *description);
/* (xbox_textures.c) what a texture's replacement is chosen from has changed
(a placeholder or a menu's art registered or let go), on any thread: each
texture's choice is made again at its next bind */
void xgpu_texture_replacements_changed(void);
/* moves as a texture's replacement may be other than it was (the
replacements changed); moves as a choice is made that is not kept (chosen
again as the texture is next bound: the high-res text's placeholder, a
picture being made, an MCC texture's image); and whether a Custom Edition
HUD meter's channels are sampled now */
unsigned long xgpu_texture_choices_serial(void);
unsigned long xgpu_texture_choices_unkept(void);
/* the frame of the replacements' (a replacement's use is noted once in
each: xgpu_backend_set_textures_kept) */
unsigned long xgpu_texture_replacement_frame(void);
int xgpu_texture_hud_meter(void);
unsigned long xgpu_texture_channels(unsigned long address, int stage);

#endif
