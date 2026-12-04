/*
XGPU_VULKAN_LT.H

The one light-transport pass's experiments E1 and E2 (~/dev/rt2-realtime-design.md,
section 7): the flashlight's direct light alone, traced at the pre-pass's end
(xgpu_vulkan_lt.c). HALO_LT_E1 (debug.lt_e1's variable: the backend reads no
config file) chooses it: unset or "off", nothing (Classic and the normal modes
as they are); "raw", one stratified shadow ray a pixel a frame, no history (E1
at 1 spp); "on" (or "e2"), the same through a count-based accumulator (1/n up
to 64 frames) with reprojection rejection (E2); "accumulate", the same up to
2^20 frames, for a held view's comparison with the truth. In every mode the
surfaces found once a pixel leave the view's shadowed flashlight out of the
game's lights and add this pass's light linearly after them
(xgpu_spirv.c's lt_e1_*), at display.rt_bounce's binding (which the mode
takes over).
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_LT_H
#define __HALO_LINUX_XGPU_VULKAN_LT_H

#include "xgpu.h"
#include <stddef.h>
#include <stdint.h>
#include "xgpu_stream.h"

struct xgpu_vulkan_image;

enum
{
	XGPU_VULKAN_LT_OFF,
	XGPU_VULKAN_LT_RAW,
	XGPU_VULKAN_LT_E2,
	XGPU_VULKAN_LT_ACCUMULATE,
	/* "denoise": RAW's 1 spp through the denoiser (xgpu_vulkan_denoise.c, W3),
	whose result the surfaces read */
	XGPU_VULKAN_LT_DENOISE,
};

/* the ray-traced lighting's: DENOISE while the game sends its light lists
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
/* (lt2's bake, xgpu_vulkan_lt2_bake.c: LT2_IMAGE_SKY) the sky map as
xgpu_vulkan_lt_sky_frame last made it whole (lt/sky.glsl's layout), NULL
none (no map, or one not whole: a draw of it not drawn) */
struct xgpu_vulkan_image *xgpu_vulkan_lt_sky_image(void);
/* the pass's pipelines (its kernels', the unified direct light's, the
denoiser's, the indirect light's) asked for as the map's are made, so that
the compilers make them while it loads, not at its first lit frame; nothing
with the pass off */
void xgpu_vulkan_lt_prepare(void);
/* the pass on and its last frame's level lit live by the sky (lt/e1.frag's
LIGHTS_REAL from the sky's records: its lights the whole static light, no
lightmap, the view where it sees the sky), for the camera's contrast
(xgpu_hdr.h's XGPU_HDR_MODE_CAMERA). Not a level lit by its solved light
sources alone (port/assets/emitters): those are fitted to the bake's own
light, which the contrast would bend a second time */
int xgpu_vulkan_lt_live(void);
/* the pre-pass's twins' guides (xgpu_spirv.h's C1), which the pass reads
for the shaded normal */
void xgpu_vulkan_lt_guides(struct xgpu_vulkan_image *guides);
/* (lt2's) the guides this frame's pre-pass drew (NULL none) */
struct xgpu_vulkan_image *xgpu_vulkan_lt_guides_image(void);
/* the light table's image (NULL none): this frame's rows, then from
lights[2] the frame before's (the denoiser's deterministic gradients,
lt/denoise_gradient.frag); lights[0] and [1] the block's rows of each,
lights[3] the flashlight's cookie's first texel in the cells */
struct xgpu_vulkan_image *xgpu_vulkan_lt_table_halves(int32_t lights[4]);
/* at the pre-pass's end (xgpu_vulkan_stream.c): the pass drawn from its
inputs (the window's target's size), its uniforms and the frame's lights
(the cells as the GPU has them, the block), its light bound where the
surfaces read display.rt_bounce's; nonzero where the mode is on (the bounce
then not drawn) */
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
int xgpu_vulkan_lt_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block);
/* the pre-pass's BEGIN: the image to draw this frame's inputs into, given
the one the last frame's were drawn into, which the light pass keeps as its
previous frame's in place of a copy (inputs itself where it kept none) */
struct xgpu_vulkan_image *xgpu_vulkan_lt_inputs_next(struct xgpu_vulkan_image *inputs);
/* why the last xgpu_vulkan_lt_draw bound no light (NULL: it bound one) */
const char *xgpu_vulkan_lt_none_why(void);
/* HALO_LT_E1=denoise, for the denoiser's A-SVGF gradients: the pass drawn
into into (RGBA32F, a texel a 3x3 stratum of the previous frame) with this
frame's light but the previous frame's uniforms, inputs and guides (its
surfaces and its seed), each texel at its stratum's gradient pixel
(lt/gradient_pixel.glsl) */
void xgpu_vulkan_lt_reshade(struct xgpu_vulkan_image *into, const struct xgpu_world_ao_pass *previous_pass,
	struct xgpu_vulkan_image *previous_inputs, struct xgpu_vulkan_image *previous_guides);
/* (xgpu_vulkan_lt_kernel and _kernels_generation, for the denoiser: in
xgpu_vulkan_denoise.h, which has Vulkan's types) */
/* debug: the kernels read again, at the pass's next draw, from folder's
<source>.spv files (NULL: HALO_LT_SHADER_DIR's, or the last given), the
built-in ones where a file is not there (the replay's "reload") */
void xgpu_vulkan_lt_shaders_reload(const char *folder);
/* debug.agent_link's "set": the settings read again from the next frame
(the generation raised), nothing else let go of or made again */
void xgpu_vulkan_lt_settings_set(void);
/* debug.agent_link's "reload": the kernels read again from folder ("" the
build's own); lt2's and the compose's pipelines made again only where their
words changed, the old pass's only where it is drawn (not under lt2); the
stream's lights kept */
void xgpu_vulkan_lt_kernels_reload(const char *folder);
/* the replay's reloads (xgpu_vulkan_lt_shaders_reload) alone: the stream's
lights let go of as at its start when it changes */
unsigned xgpu_vulkan_lt_restart_generation(void);
/* the HALO_LT_* settings' generation, raised by each reload: the pass, the
bounce and the denoiser read their settings again when it changes */
unsigned xgpu_vulkan_lt_settings_generation(void);
/* the reloads that named a folder (or the built-in kernels: ""), raised as
each is asked: lt2's kernels made again when it changes */
unsigned xgpu_vulkan_lt_shaders_reloads(void);
/* a reload's folder's kernels said in one line (which were read from it,
which failed: their built-in ones kept): debug.agent_link's "reload" */
void xgpu_vulkan_lt_shaders_report(void);
/* every image of the light pass's that one frame leaves to the next (the
pass's, its bounce's, its denoiser's; each named, where its pointer is),
into out (at most most): their count. The replay's rt_state (digests) and
checkpoints read them */
struct xgpu_vulkan_lt_image
{
	const char *name;
	struct xgpu_vulkan_image **image;
};
#define XGPU_VULKAN_LT_IMAGES_MOST 64
int xgpu_vulkan_lt_images(struct xgpu_vulkan_lt_image *out, int most);
int xgpu_vulkan_lt_indirect_images(struct xgpu_vulkan_lt_image *out, int most);
int xgpu_vulkan_denoise_images(struct xgpu_vulkan_lt_image *out, int most);
/* the pre-pass's images the pass reads across frames (xgpu_vulkan_stream.c:
the occlusion's history in turn) */
int xgpu_vulkan_stream_lt_images(struct xgpu_vulkan_lt_image *out, int most);
/* the bounce's and the denoiser's CPU histories: into blob (restore 0) or
from it (restore 1); blob NULL: its size */
size_t xgpu_vulkan_lt_indirect_history(void *blob, int restore);
size_t xgpu_vulkan_denoise_history(void *blob, int restore);
/* a reload's beginning again done now (the kernels and the histories), not
at the next draw */
void xgpu_vulkan_lt_indirect_settle(void);
void xgpu_vulkan_denoise_settle(void);
/* the replay's checkpoint (rt_checkpoint): what 1 keep, 2 put back, 3 let
go, at the next frame's pre-pass (any thread, between frames); whether one
is asked still; whether one is kept */
void xgpu_vulkan_lt_checkpoint_ask(int what);
int xgpu_vulkan_lt_checkpoint_pending(void);
int xgpu_vulkan_lt_checkpoint_valid(void);
/* (the stream's, at each frame's pre-pass: what was asked done) */
void xgpu_vulkan_lt_checkpoint_service(void);
/* debug: the last whole frame's light-pass work (xgpu_vulkan_lt_work_note's
list, one draw a line), "" none: a reload must leave a replay drawing what a
fresh start draws, draw for draw */
const char *xgpu_vulkan_lt_work(void);
/* ---------- the denoisers' guides (HALO_LT_GUIDES=1, or a guide view)

One set of buffers that any denoiser reads (DLSS Ray Reconstruction, the
MetalFX denoised scaler, our own; ~/dev/rt2-denoiser-research.md section 5),
each written where its quantity is known: as extra outputs of the pass's own
draws (xgpu_vulkan_set_extra_targets), this frame's, at the lighting's
resolution (the pass's inputs': the output's, or 1/scale of it, lt_scaled),
no jitter. Off (the default: no consumer yet), none is drawn or made and the
pass is as it was; on, the pass's own outputs are unchanged (the guides are
extra attachments only).

Units: the pass's. Its diffuse light is irradiance over pi, the light a
white Lambertian surface sends to the eye: demodulated (radiance / albedo);
the surfaces multiply it by their albedo (xgpu_spirv.c's lt_e1_add). The
specular light is radiance before the surface's reflection strength
multiplies it (its Fresnel and specular mask, xgpu_spirv.c's
lt_reflection_texel): demodulated by specular albedo. Linear, not
pre-exposed (the camera's light curve comes after). Distances in world units
(a Halo world unit is about 3 m).

- direct_diffuse (RGBA16F, RR's "diffuse" part of pInColor): this frame's
  1-spp direct diffuse light (every light kind and the suns), before any
  history; a 1 where the pixel has a surface, 0 none.
- direct_specular (RGBA16F): the lights' shine (the GGX lobe of every light
  at the pixel, lt/indirect.glsl's direct_specular); a 1 where the pixel has
  a specular lobe, 0 none.
- indirect_diffuse (RGBA16F; under ReSTIR GI, the raw mode's and DLSS Ray
  Reconstruction's, the lighting's resolution: each pixel's estimate after
  the spatial reuse, a its sample's distance, 65504 a direction; otherwise
  HALF the lighting's resolution, a texel a 2x2
  block, its traced pixel this frame's phase's (lt/indirect.glsl's
  block_pixel; the pass's own bounce is this): the bounce's sample (cosine
  rays, the cache's light at the hits); a the mean hit distance of its rays
  that met the scene (primary point to hit), 65504 none did (the sky, or
  nothing within the ray's reach), 0 no
  surface. Upsample as the pass does (lt/indirect.glsl's upsampled).
- indirect_specular (RGBA16F): the reflection rays' mean radiance (faded
  out at their reach); a the hit distance (primary point to the hit: RR's
  pInSpecularHitDistance, NRD's, FSR's), 65504 where the reflection is the
  environment's (a miss, or a lobe too rough to trace: the cube map, the
  surfaces' own), 0 no specular lobe.
- normal_roughness, depth, motion, diffuse_albedo, specular_albedo, emission
  (NULL here): the surfaces' own, for the engine's material pass (its
  G-buffer, one evaluation a surface) to provide, not the light pass: the
  shaded normal and linear roughness (RR's pInNormals, roughness in alpha),
  the linear view depth, the motion (RR's pInMotionVectors, pixels, no
  jitter), the albedos (diffuse; specular with its Fresnel, the
  denominators of the light above) and the surfaces' own light; and color
  (NULL), the combined noisy colour, diffuse_albedo x (direct_diffuse +
  indirect_diffuse) + specular_albedo x (direct_specular +
  indirect_specular) + emission, which needs them.

valid: each is this frame's (bit XGPU_VULKAN_LT_GUIDE_*). */
enum
{
	XGPU_VULKAN_LT_GUIDE_DIRECT_DIFFUSE, XGPU_VULKAN_LT_GUIDE_DIRECT_SPECULAR, XGPU_VULKAN_LT_GUIDE_INDIRECT_DIFFUSE,
	XGPU_VULKAN_LT_GUIDE_INDIRECT_SPECULAR, XGPU_VULKAN_LT_GUIDE_NORMAL_ROUGHNESS, XGPU_VULKAN_LT_GUIDE_DEPTH,
	XGPU_VULKAN_LT_GUIDE_MOTION, XGPU_VULKAN_LT_GUIDE_DIFFUSE_ALBEDO, XGPU_VULKAN_LT_GUIDE_SPECULAR_ALBEDO,
	XGPU_VULKAN_LT_GUIDE_EMISSION, XGPU_VULKAN_LT_GUIDE_COLOR, XGPU_VULKAN_LT_GUIDES
};
struct xgpu_vulkan_lt_guides
{
	struct xgpu_vulkan_image *images[XGPU_VULKAN_LT_GUIDES];
	uint32_t valid;
	/* the lighting's window (its pixels) */
	int32_t corners[4];
};
/* (xgpu_vulkan_stream.c) the engine's material pass's targets this frame,
the window's size: the diffuse albedo, the specular albedo, the emission
(~/dev/rt2-material-pass.md, M1b); 0 none drawn */
int xgpu_vulkan_stream_material_targets(struct xgpu_vulkan_image *out[3]);
/* (xgpu_vulkan_stream.c) a model's fog the material pass wrote this frame (M3:
lt/material_draw.frag's fog, (1 - a) colour + rgb in Halo's gamma, which the
compose applies; 0 none, the structure's); NULL none drawn */
struct xgpu_vulkan_image *xgpu_vulkan_stream_material_fog(void);
/* (xgpu_vulkan_stream.c, HALO_LT_MATERIAL_CHECK=1) the evaluation's and
classic's own (the structure's T and M; a model's whole output), and each
pixel's class (0.25 structure, 0.5 a model, 0.75 the first-person weapon),
the window's size; 0 none (HALO_LT_GUIDE_VIEW's "material_fused",
"material_classic", "material_class") */
int xgpu_vulkan_stream_material_check(struct xgpu_vulkan_image *out[3]);
/* the guides' names (HALO_LT_GUIDE_VIEW's, the replay's "guide_<name>"
views) */
extern const char *const xgpu_vulkan_lt_guide_names[XGPU_VULKAN_LT_GUIDES];
/* this frame's guides (none valid where they are off) */
void xgpu_vulkan_lt_guides_get(struct xgpu_vulkan_lt_guides *out);
/* whether the pass draws them (HALO_LT_GUIDES=1 or HALO_LT_GUIDE_VIEW) */
int xgpu_vulkan_lt_guides_on(void);
/* debug (HALO_LT_GUIDE_VIEW=<name>): that guide's last frame's texels, RGBA
float rows from the first (malloc'd, the caller's to free); 0 none */
int xgpu_vulkan_lt_guide_view_read(float **values, uint32_t *width, uint32_t *height);

/* debug (HALO_LT_DROP=point|spot|panel|flashlight|all|id:<hex>, the
per-kind calibration's "off", in any mode): the frame's block of lights (count of them) as it
goes to the GPU, those of the kind given their colour 0; otherwise
nothing */
void xgpu_vulkan_lt_block_filter(struct xgpu_dynamic_lights_block *block, uint32_t count);

#endif
