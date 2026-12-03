/*
XGPU_VULKAN_LT_INDIRECT.H

The light-transport pass's indirect light and reflections from the dynamic
lights (~/dev/rt2-realtime-design.md sections 1.3 and 1.4;
xgpu_vulkan_lt_indirect.c), drawn by xgpu_vulkan_lt.c after its direct
light: the bounce at half resolution with the radiance cache, added to the
direct light's diffuse signal; the reflections' GGX rays, their own
(specular) history, read by the surfaces' reflection stage. HALO_LT_INDIRECT
(unset or "on": both; "0": neither; "only": the indirect alone in the light,
checking; "nocache": the bounce without the cache) and HALO_LT_SPECULAR ("0":
no reflections) choose. Render thread alone.
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_LT_INDIRECT_H
#define __HALO_LINUX_XGPU_VULKAN_LT_INDIRECT_H

#include "xgpu_stream.h"

#include <stddef.h>
#include <stdint.h>

struct xgpu_vulkan_image;

/* a frame's light transport as the indirect light reads it */
struct xgpu_vulkan_lt_indirect_frame
{
	/* the pre-pass's inputs (this frame's, the last's), its guides, the
	light table */
	struct xgpu_vulkan_image *inputs, *previous_inputs, *guides, *table;
	/* the direct light's draw this frame (its 1-spp sample, or its mean) */
	struct xgpu_vulkan_image *direct;
	/* the surfaces' diffuse and specular albedos as the material pass drew
	them at the lighting's pixels (xgpu_vulkan_lt.c's lt_raster_materials);
	NULL where it did not */
	struct xgpu_vulkan_image *materials[2];
	const struct xgpu_world_ao_pass *pass;
	/* the direct light's kernel's parameters (lt/e1.frag's, at 1024 of
	the uniforms), their size, where their control (ivec4) is in them */
	const void *params;
	size_t params_size, control_offset;
	const int32_t *rectangle;
	/* the output's window corners (its pixels: the pass's own unless it
	lights at a reduced resolution): the light grid's view row */
	const int32_t *output_corners;
	/* XGPU_VULKAN_LT_* (xgpu_vulkan_lt.h); the count's cap; the count
	started again; the last frame's inputs had */
	int mode, cap, start, previous_valid;
	/* the bounce folded into the denoiser's one temporal stage (ours runs:
	"denoise" without RR): no history, upsampling or sum of its own here,
	the draw's diffuse signal the direct light's alone; the denoiser takes
	the bounce from xgpu_vulkan_lt_indirect_bounce */
	int fold;
	/* a level lit live (lt/e1.frag's LIGHTS_REAL): the cache warmed where it
	starts again (INDIRECT_WARM passes) */
	int live;
	/* the hits lit by the old samplers, not the unified direct light (its
	parameters' di[0] without LT_DI_ON: HALO_LT_DI=old, comparing): the
	parts' LT_HIT_OLD kernels drawn (lt/di.glsl's di_hit_on) */
	int hits_old;
	/* the sky map whole this frame (xgpu_vulkan_lt_sky_frame's): the one
	input of the light store's samples the frame makes (the rest are the
	level's: its structure, its lights, the radiance cache). Without it a
	ray that leaves the scene reads the map's 1x1 stand-in, no sky, and the
	store, a mean that keeps every sample it takes, would keep that dark
	sample for good: no sample is taken then (indirect_store_frame) */
	int sky_whole;
};

/* the window's fog (lt/fog.glsl, the volumetric fog the light grid's
layout integrates): its fog constants as the game set them
(rasterizer_xbox.c's _rasterizer_window_fog: the vertex constants -88 to
-85), given before each frame's light; and its atmospheric and planar
fogs' colours (8-bit r << 16 | g << 8 | b) as its fog pass last gave them */
void xgpu_vulkan_lt_fog_given(const float constants[4][4]);
void xgpu_vulkan_lt_fog_colours(uint32_t atmospheric, uint32_t planar);
/* ... or the window's fog as the game sent it (xgpu_stream.h's FOG), which
then stands in for both from that window's frame on */
void xgpu_vulkan_lt_fog_record(const float plane[4], const float atmospheric[4], const float planar[4],
	const float colours[2][4]);

/* the open-air e0 the sky's own lights give (xgpu_vulkan_lt.c's
lt_fog_sky), each frame: the light the fog's colour is lit by */
void xgpu_vulkan_lt_fog_sky(const float e0[3]);
/* the atmospheric fog's eye share the game's fog pass drew with
(rasterizer_xbox_environment_fog.c: the eye's height over the atmospheric
fog's maximum distance, or 1 where the fog's atmosphere is dominant): 1
says the atmosphere is dominant (lt/fog.glsl's fog_eye_share; the shader
finds any other share from this frame's geometry) */
void xgpu_vulkan_lt_fog_eye_share(float share);
/* the window's fog now, for the eye given: fog[0..2] lt/fog.glsl's struct Fog,
fog[3][0] the atmosphere dominant at the eye; 0 where the window has no fog
(lt2's lane V, for recordings without the stream's fog record) */
int xgpu_vulkan_lt_fog_now(const float eye[3], float fog[4][4]);
/* the fog screen's depth ramp now (near, far, the near density over the far, the
colour; all zero none), for lt2's lane V */
void xgpu_vulkan_lt_fog_screen_now(float ramp[4]);
/* the fog screen's depth ramp, which the grid's layout integrates (lt/fog.glsl's
fog_screen_ramp, xgpu_vulkan_lt.h's struct xgpu_vulkan_lt_fog_screen's ramp):
its near and far view distances, its near density over its far and its
colour (8-bit r << 16 | g << 8 | b); all zero: no fog screen */
void xgpu_vulkan_lt_fog_screen_ramp(const float ramp[4]);

/* whether the indirect light and the reflections are drawn (the settings,
read once); the light the surfaces read is then twice as wide, its right
half the reflections' (xgpu_vulkan_lt_indirect_final) */
int xgpu_vulkan_lt_indirect_on(void);
/* every pipeline a frame of mode (folded or not) draws asked for, the
guides' where they are on (xgpu_vulkan_lt_prepare's), where it is on */
void xgpu_vulkan_lt_indirect_prepare(int mode, int fold);
/* the frame's indirect light and reflections: the diffuse light the
denoiser (or, accumulated, the surfaces) then takes (the direct and the
indirect, one signal), or NULL where there is none (the direct as it is) */
struct xgpu_vulkan_image *xgpu_vulkan_lt_indirect_draw(const struct xgpu_vulkan_lt_indirect_frame *frame);
/* this frame's bounce (half resolution: lt/indirect.glsl's BOUNCE), the
phase its blocks were traced at, whether the direct light is to be left out
(HALO_LT_INDIRECT=only); NULL where none was drawn */
struct xgpu_vulkan_image *xgpu_vulkan_lt_indirect_bounce(int *phase, int *only);
/* the denoisers' guides this pass draws (xgpu_vulkan_lt.h): the bounce's
(half resolution), the reflections' direct specular and indirect specular,
into images (XGPU_VULKAN_LT_INDIRECT_GUIDES of them, NULL none); valid's bit
k: images[k] is this frame's */
#define XGPU_VULKAN_LT_INDIRECT_GUIDES 3
void xgpu_vulkan_lt_indirect_guides(struct xgpu_vulkan_image **images, uint32_t *valid);
/* forward glass's reflections (lt/indirect.glsl's GLASS): whether this
frame's pass is had for them (drawn since the frame's pre-pass began), and a glass draw's layer's mirror rays (layer:
RGBA32Uint, xgpu_spirv.c's glass layer's words) traced into into (RGBA16F:
rgb the radiance, a the hits' share) over rectangle (the window's corners);
0 where they cannot be */
int xgpu_vulkan_lt_indirect_glass_ready(void);
/* (a frame's pre-pass begun: the last frame's pass no longer the glass's) */
void xgpu_vulkan_lt_indirect_glass_forget(void);
int xgpu_vulkan_lt_indirect_glass(struct xgpu_vulkan_image *layer, struct xgpu_vulkan_image *into,
	const int32_t rectangle[4]);
/* a visibility test counted by rays (xgpu_stream.h's VISIBILITY_RAYS: the
lens flares' with the ray-traced lighting), traced now through this
frame's scene by the kernel's TREE_RAYS draw (lt/light_tree.glsl), each ray
nothing stops adding 1 to the draw set's counts at word counter
(xgpu_vulkan_visibility_counter_take); 0 where it cannot be (no pass drawn
this frame, or no stores from draws), and nothing counted */
struct xgpu_stream_visibility_rays;
int xgpu_vulkan_lt_indirect_rays(const struct xgpu_stream_visibility_rays *rays, uint32_t counter);
/* this frame's reflections' noisy radiance (their rays: rgb, a the hit's
distance, less than 0 none) and their hits' share (counted), for the
denoiser; NULL where they are not drawn */
struct xgpu_vulkan_image *xgpu_vulkan_lt_indirect_specular(struct xgpu_vulkan_image **coverage);
/* the light the surfaces read drawn by the denoiser instead of
xgpu_vulkan_lt_indirect_final, and its reflections' denoised radiance (for
HALO_LT_SPECULAR_DUMP) */
void xgpu_vulkan_lt_indirect_finished(struct xgpu_vulkan_image *final, struct xgpu_vulkan_image *specular);
/* the reflections' denoising (HALO_LT_E1=denoise, after the diffuse's) and
their part of the light the surfaces read: final's right half */
void xgpu_vulkan_lt_indirect_final(const struct xgpu_vulkan_lt_indirect_frame *frame, struct xgpu_vulkan_image *final);
/* HALO_LT_E1_DUMP's frame since (with HALO_LT_SPECULAR_DUMP): the
reflections' light as lt_spec_<since>.rgba16f (the E1 dumps' form: rgb the
radiance, a the hits' share) */
void xgpu_vulkan_lt_indirect_dump(const struct xgpu_vulkan_lt_indirect_frame *frame, unsigned long since);

#endif
