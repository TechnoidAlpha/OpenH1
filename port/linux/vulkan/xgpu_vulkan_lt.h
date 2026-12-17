/*
XGPU_VULKAN_LT.H

The ray-traced lighting's shared base (xgpu_vulkan_lt.c; docs/lt2.md): its
switch, the frame's light (lt2's, xgpu_vulkan_lt2.h), its kernels and their
reloads, the raster's camera, the compose, the sky map
(xgpu_vulkan_lt_sky.c) and the fog (xgpu_vulkan_lt_fog.c).
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_LT_H
#define __HALO_LINUX_XGPU_VULKAN_LT_H

#include "xgpu.h"
#include <stddef.h>
#include <stdint.h>
#include "xgpu_stream.h"
#include "xgpu_vulkan.h"

struct xgpu_vulkan_image;

enum
{
	XGPU_VULKAN_LT_OFF,
	XGPU_VULKAN_LT_ON,
};

/* the ray-traced lighting's: ON while the game sends its light lists
(display.ray_traced_lighting: xgpu_vulkan_lt_lights_on), which lt2 draws
(xgpu_vulkan_lt2_on), OFF until it does and once it says it is off */
int xgpu_vulkan_lt_mode(void);
/* the sky map, the visible sky as the scene's sky light
(xgpu_vulkan_lt_sky.c): the faces the sky was drawn into this frame and
each face's right, up and forward (the stream's sky_capture; NULL none);
the map made from them at the frame's pass (xgpu_vulkan_lt_sky_frame;
light 0: what a ray sees alone, no light; cut: its tables made whole
this frame, the pass's history begun again; it returns whether the sets
name a whole map of that light this frame: none where no faces were ever
drawn since the map was let go (a level's first frames before its sky's
draw, a reload, a replay's frames played without their GPU work), or where
a draw of it was not drawn); its kernel's pipelines asked for with the
pass's */
void xgpu_vulkan_lt_sky_atlas(struct xgpu_vulkan_image *atlas, const float (*basis)[3][3]);
int xgpu_vulkan_lt_sky_frame(int light, int cut);
void xgpu_vulkan_lt_sky_prepare(void);
/* (lt2's lanes that see the drawn sky, bound by xgpu_vulkan_lt2_bake.c as
LT2_IMAGE_SKY: the reflections, the air; not the bake or lane G's probes,
whose sky is the sky tag's) the sky map as
xgpu_vulkan_lt_sky_frame last made it whole (lt/sky.glsl's layout), NULL
none (no map, or one not whole: a draw of it not drawn) */
struct xgpu_vulkan_image *xgpu_vulkan_lt_sky_image(void);
/* 1024x1024 RGBA16F octahedral sky radiance map with hardware mip chain (LT2_IMAGE_SKY_MIP), NULL none */
struct xgpu_vulkan_image *xgpu_vulkan_lt_sky_mip_image(void);
/* Track 2 physical sky env integration: raw captured celestials+scenery octahedral map,
capture counter, image allocation, and table/SH rebuild from physical sky level 0 */
struct xgpu_vulkan_image *xgpu_vulkan_lt_sky_env_raw_image(void);
uint64_t xgpu_vulkan_lt_sky_capture_generation(void);
int xgpu_vulkan_lt_sky_ensure_images(void);
void xgpu_vulkan_lt_sky_rebuild_tables(int light);
/* the lighting's pipelines (lt2's, the sky map's, the scene's own kernels')
asked for as the map's are made, so that the compilers make them while it
loads, not at its first lit frame; nothing with the lighting off */
void xgpu_vulkan_lt_prepare(void);
/* the lighting on, its level lit live (no lightmap), for the camera's
contrast (xgpu_hdr.h's XGPU_HDR_MODE_CAMERA) */
int xgpu_vulkan_lt_live(void);
/* the pre-pass's twins' guides (xgpu_spirv.h's C1), which lt2 reads for
the shaded normal */
void xgpu_vulkan_lt_guides(struct xgpu_vulkan_image *guides);
/* (lt2's) the guides this frame's pre-pass drew (NULL none) */
struct xgpu_vulkan_image *xgpu_vulkan_lt_guides_image(void);
/* the light pass's camera made the raster's (lt/camera.glsl). The pass's
camera (render.c's: the game's projection, its screen -1 to 1 over the
window's corners) is not where the draws put the picture: their screen
conversion (xgpu_spirv.c's: the clip position by c[-38] and c[-37], the
half pixel and screen_offset, less the draw's viewport_offset, which has the
jitter, over viewport_scale, y turned down) into the draws' viewport (in
the target's pixels) moves and scales it. drawn: the map from the game's
screen point g to the light pass's s (-1 to 1 over corners), s = A g + B,
as { A.x, A.y, B.x, B.y }: from the draw's conversion (c[-38], c[-37]), its
uniforms' viewport_scale, viewport_offset and screen_offset, and its
viewport (x, y, width, height). */
void xgpu_vulkan_lt_drawn(const int32_t corners[4], const float conversion[2][4], const float viewport_scale[4],
	const float viewport_offset[4], float screen_offset, const int32_t viewport[4], float drawn[4]);
/* ... a camera taken through drawn: its rays the same through each pixel
as the draws' (the middle ray off the view's axis where B is not 0) */
void xgpu_vulkan_lt_drawn_camera(float camera[4][4], const float drawn[4]);
/* ... a pass's: its camera by drawn, its previous camera by the frame
before's drawn (kept here, with the pass's checkpointed state) */
void xgpu_vulkan_lt_drawn_pass(struct xgpu_world_ao_pass *pass, const float drawn[4]);
/* the light applied once into the window's colour (M3: lt/compose.frag), the
decals' light (decals: RGBA16F, the window's size; xgpu_vulkan_stream.c's
decal_draw) added to the pass's; decals_alone: drawn again at the pixels a
decal drew alone (its alpha past 0). FALSE not drawn */
/* whether the pixels the next compose does not light are the window's clear
(no sky drawn into it this frame): their fog then the medium's at the far
clip (lt/compose.frag's fog_undrawn) */
void xgpu_vulkan_lt_compose_clear(int clear);
void xgpu_vulkan_lt_compose_target(struct xgpu_vulkan_image *into, int clear);
int xgpu_vulkan_lt_composed_inline(void);
int xgpu_vulkan_lt_has_fog_screen(void);
int xgpu_vulkan_lt2_pt_linear_hdr(void);
int xgpu_vulkan_lt2_pt_spec_half_unwritten(void);
int xgpu_vulkan_lt_compose(struct xgpu_vulkan_image *into, uint8_t format, const int32_t rectangle[4],
	const struct xgpu_world_ao_pass *pass, struct xgpu_vulkan_image *inputs, struct xgpu_vulkan_image *decals,
	int decals_alone);
/* its pipeline into a window of format asked for (a map's preparation's:
each colour its draws go to), where the pass is on */
void xgpu_vulkan_lt_compose_prepare(uint8_t format);
/* Halo's fog screen (rasterizer_xbox_environment_fog.c's
_rasterizer_environment_fog_screen_begin and _end) as the window's last
frame drew it (xgpu_vulkan_stream.c's fog_screen_take), a medium of the
light pass's (lt/fog.glsl's fog_screen_ramp, lt/compose.frag's
fog_screen_noise): ramp, its depth ramp (the near and far view distances,
the near density over the far, 1 where no ramp is drawn, and the screen's
colour, 8-bit r << 16 | g << 8 | b; xgpu_vulkan_lt_fog_screen_ramp);
transforms, each layer's two rows of texture coordinates from the window's
corners (x, y, 0, 1: x -1 at the left, y 1 at the top), the vertex
constants -81 to -74; colours, each layer's weights of its map's r, g and b
(its pixel shader's stage constants); layers, how many (1 to 4; 0 none);
fans, how many times its layers were drawn over the window's colour. Its
maps are the hit set's (xgpu_vulkan_rt_fog_screen_maps) */
struct xgpu_vulkan_lt_fog_screen
{
	float ramp[4];
	float transforms[4][2][4];
	float colours[4][4];
	float layers, fans, pad[2];
};
void xgpu_vulkan_lt_fog_screen(const struct xgpu_vulkan_lt_fog_screen *screen);
int xgpu_vulkan_lt_get_fog_screen(struct xgpu_vulkan_lt_fog_screen *out);
/* the window's fog (xgpu_vulkan_lt_fog.c; lt/fog.glsl): its fog constants as
the game set them (rasterizer_xbox.c's _rasterizer_window_fog: the vertex
constants -88 to -85), given before each frame's light; and its atmospheric
and planar fogs' colours (8-bit r << 16 | g << 8 | b) as its fog pass last
gave them */
void xgpu_vulkan_lt_fog_given(const float constants[4][4]);
void xgpu_vulkan_lt_fog_colours(uint32_t atmospheric, uint32_t planar);
/* ... or the window's fog as the game sent it (xgpu_stream.h's FOG), which
then stands in for both from that window's frame on, with the share of it
drawn at Classic's brightness on the level (the record's classic) */
void xgpu_vulkan_lt_fog_record(const float plane[4], const float atmospheric[4], const float planar[4],
	const float colours[2][4], float classic);
/* the atmospheric fog's eye share the game's fog pass drew with
(rasterizer_xbox_environment_fog.c: the eye's height over the atmospheric
fog's maximum distance, or 1 where the fog's atmosphere is dominant): 1
says the atmosphere is dominant (lt/fog.glsl's fog_eye_share; the shader
finds any other share from this frame's geometry) */
void xgpu_vulkan_lt_fog_eye_share(float share);
/* the fog screen's depth ramp (lt/fog.glsl's fog_screen_ramp, struct
xgpu_vulkan_lt_fog_screen's ramp): its near and far view distances, its
near density over its far and its colour (8-bit r << 16 | g << 8 | b); all
zero: no fog screen */
void xgpu_vulkan_lt_fog_screen_ramp(const float ramp[4]);
/* the window's fog now, for the eye given: fog[0..2] lt/fog.glsl's struct Fog,
fog[3][0] the atmosphere dominant at the eye, fog[3][1] the share of it lit
physically on the level (1 where no record said: lt_fog_levels.c); 0 where
the window has no fog (lt2's lit air and volume) */
int xgpu_vulkan_lt_fog_now(const float eye[3], float fog[4][4]);
/* the fog screen's depth ramp now (near, far, the near density over the far,
the colour; all zero none), for lt2's volume */
void xgpu_vulkan_lt_fog_screen_now(float ramp[4]);
/* at the pre-pass's end (xgpu_vulkan_stream.c): the frame's light drawn by
lt2 from the pre-pass's inputs, its uniforms and the frame's lights (the
cells as the GPU has them, the block), and bound where the surfaces read
display.rt_bounce's; nonzero where the lighting is on (the bounce then not
drawn) */
int xgpu_vulkan_lt_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block);
/* debug: the kernels read again, at their next use, from folder's
<source>.spv files (NULL: HALO_LT_SHADER_DIR's, or the last given), the
built-in ones where a file is not there (the replay's "reload") */
void xgpu_vulkan_lt_shaders_reload(const char *folder);
/* debug.agent_link's "set": the settings read again from the next frame
(the generation raised), nothing else let go of or made again */
void xgpu_vulkan_lt_settings_set(void);
/* debug.agent_link's "reload": the kernels read again from folder ("" the
build's own); lt2's and the compose's pipelines made again only where their
words changed; the stream's lights kept */
void xgpu_vulkan_lt_kernels_reload(const char *folder);
/* the replay's reloads (xgpu_vulkan_lt_shaders_reload) alone: the stream's
lights let go of as at its start when it changes */
unsigned xgpu_vulkan_lt_restart_generation(void);
/* the settings' generation, raised by each reload and "set": lt2 reads its
settings again when it changes (xgpu_vulkan_lt2_settings_fresh) */
unsigned xgpu_vulkan_lt_settings_generation(void);
/* the reloads that named a folder (or the built-in kernels: ""), raised as
each is asked: lt2's kernels made again when it changes */
unsigned xgpu_vulkan_lt_shaders_reloads(void);
/* the folder the kernels are read from now ("" the build's own): HALO_LT_SHADER_DIR's, or the last reload's */
const char *xgpu_vulkan_lt_shader_folder(void);
/* a kernel built in (the build's SPIR-V of lt/: tools/vulkan_lt_shaders.py's
KERNELS) by its source's name, or HALO_LT_SHADER_DIR's (a reload's folder)
<source>.spv where that file is there; VK_NULL_HANDLE none */
VkShaderModule xgpu_vulkan_lt_kernel(const char *source);
/* the kernels' generation, raised by the replay's reload: a kernel's user
makes its pipelines again when it changes */
unsigned xgpu_vulkan_lt_kernels_generation(void);
/* the source's name of a kernel xgpu_vulkan_lt_kernel (or lt2's) made, NULL
where module is none of theirs (the pipeline statistics', the kernel times') */
const char *xgpu_vulkan_lt_kernel_name(VkShaderModule module);
/* a reload's folder's kernels said in one line (which were read from it,
which failed: their built-in ones kept): debug.agent_link's "reload" */
void xgpu_vulkan_lt_shaders_report(void);
/* (xgpu_vulkan_stream.c) the engine's material pass's targets this frame,
the window's size: the diffuse albedo, the specular albedo, the emission
(~/dev/rt2-material-pass.md, M1b); 0 none drawn */
int xgpu_vulkan_stream_material_targets(struct xgpu_vulkan_image *out[3]);
/* (xgpu_vulkan_stream.c) a model's fog the material pass wrote this frame (M3:
lt/material_draw.frag's fog, (1 - a) colour + rgb in Halo's gamma, which the
compose applies; 0 none, the structure's); NULL none drawn */
struct xgpu_vulkan_image *xgpu_vulkan_stream_material_fog(void);

#endif
