/*
XGPU_VULKAN_LT2.H

The ray-traced lighting, lt2 (docs/lt2.md), built from the 8.33 ms frame
down (#1717's ceiling test: the old light pass could not reach it by cuts).
It draws the frame's light in the old pass's place (xgpu_vulkan_lt.c)
whenever the ray-traced lighting is on; everything else of it (the
pre-pass and its inputs, the material pass, the scene, the sky map, the
compose, DLSS) is shared.

THE CONTRACT. This header and lt/lt2_common.glsl are the one interface
between the lanes that build lt2. A lane edits only the files it owns (the
table in docs/lt2.md); it codes against this header, never against another
lane's internals. A change to this header is the frame lane's alone.

The idea, per frame (the old pass samples every light every frame; lt2
computes what is still once and traces only what changes):

  vis      (lane B)  each pixel's triangle: one short ray along the eye's ray
                     about the pre-pass's distance, once, for every pixel;
                     no later kernel traces the eye's ray again
  still    (lane C)  the still world's light at the structure's pixels,
                     read from a bake made once (at load, or from the disk
                     cache): the still lights' direct light with their
                     shadows from still geometry, and every bounce of all
                     light the still world sends, the suns' too; the suns'
                     own direct light is not in it (direct's, below)
  lights   (lane D)  the frame's lights for the kernels: the suns, and the
                     lights that change (the game's dynamic lights, the
                     level's lights of a changing class, #1706), each with
                     the BSP clusters it reaches
  direct   (lane F)  the suns' direct light (one deterministic shadow ray
                     each) and the changing lights' (a tile's short list,
                     one shadow ray a light; past the list's cap one sampled
                     light), at every pixel
  movers   (lane G)  the objects in the still light: a probe grid filled
                     from the bake as the map loads; the objects' shadows
                     on the still light, traced against the objects
                     that can move where the world AO's proxies are near
  reflect  (lane H)  one reflection ray at the pixels that shine (a list
                     the GPU compacts), its hit lit from the bake
  final    (frame)   the light image as the old pass's FINAL writes it, so
                     the compose and Halo's own shaders read it unchanged

No ReSTIR, no radiance cache, no denoiser: DLSS Super Resolution alone
(xgpu_vulkan_lt2_on forces SR in place of Ray Reconstruction). Nothing is
per tick: a frame is a rendered frame, time is seconds (lt2_common's time),
a change is an event, never a frame count's convergence.

Lane A (kernel times) has no entry here: it times every draw, launch and
dispatch by kernel name in the game run (HALO_KERNEL_TIMES).
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_LT2_H
#define __HALO_LINUX_XGPU_VULKAN_LT2_H

#include <stddef.h>
#include <stdint.h>
#include "xgpu_stream.h"
#include "xgpu_vulkan.h"
#include "pt/pt_slots.h"

struct xgpu_dynamic_lights_block;

/* ---------- the switch (frame lane) */

/* whether the ray-traced lighting is on (display.ray_traced_lighting, as the
game's light lists say: xgpu_vulkan_lt_mode): lt2 then draws the frame's
light (in xgpu_vulkan_lt_draw's place), and DLSS Super Resolution takes Ray
Reconstruction's place */
int xgpu_vulkan_lt2_on(void);
/* Experimental path tracing, selected by HALO_PT when ray-traced lighting is enabled. */
int xgpu_vulkan_pt_on(void);
int xgpu_vulkan_pt_sources_only(void);
int xgpu_vulkan_pt_wavefront(void);
/* HALO_LT2_VIEW (read once): the final light shows one lane's output alone,
for the checkpoints: LT2_VIEW_* (0 none). Each lane's output must be
readable in its view */
enum
{
	LT2_VIEW_NONE,
	LT2_VIEW_VIS,      /* vis: the triangle's id hashed to a colour, black none */
	LT2_VIEW_STILL,    /* still's rgb */
	LT2_VIEW_DIRECT,   /* direct's rgb */
	LT2_VIEW_MOVERS,   /* movers: the objects' rgb, the structure's a as grey */
	LT2_VIEW_REFLECT,  /* reflect's rgb */
	LT2_VIEW_LIGHTS,   /* the count of the tile's changing lights, as a heat map (lane F draws it into direct) */
	LT2_VIEW_VOLUME,   /* the lit air: the fog's in-scattered light at the pixel, its coverage (1 - transmittance) added as grey */
	LT2_VIEW_UPSAMPLE, /* the light as drawn, each output pixel tinted by how the readers' upsample found its light
	                      (lt/lt2_light_read.glsl's LT2_READ_CLASS_*); not in cycle's turn */
	LT2_VIEW_POSE      /* whether the traced objects are the drawn ones: at an object's pixel, the drawn point's
	                      distance from the vis's triangle as the lanes read it (r) and from the traced scene's own
	                      surface (g), and the normals' angle (b) or no vis triangle (b 2): lt/lt2_final.comp's
	                      lt2_final_pose; not in cycle's turn */
};
int xgpu_vulkan_lt2_view(void);
/* whether the HALO_LT2_* settings may have changed since *seen: 1 at the
first call and after each change of them (the light pass's settings
generation, xgpu_vulkan_lt.h's xgpu_vulkan_lt_settings_generation: the
replay's rt_set, debug.agent_link's "set"), *seen then the current one. A
setting read once is read again where this says so */
int xgpu_vulkan_lt2_settings_fresh(unsigned *seen);
/* a stamp of the named lt2 kernels (count of them): it changes when any one's
pipeline is drawn from other words than before (a reload's: the replay's
rt_reload, debug.agent_link's reload), never at their first making. A pass
made once a bake or a load (the movers' probes, the bake, the reflections'
scales) keeps the stamp it ran with and runs again when it changes, so a
reloaded kernel's fix is seen without a map's load */
unsigned xgpu_vulkan_lt2_kernels_stamp(const char *const *sources, int count);

/* ---------- lt2's light as its readers read it (frame lane, lane B: lt/lt2_light_read.glsl)

No light image at the output's resolution: a reader (the compose, Halo's own
draws that read the light) reads the light at the lighting's resolution
through lt2_light_read.glsl's lt2_light_at, the upsample at one pixel. What
it binds, in the occlusion set (xgpu_vulkan.h's XGPU_VULKAN_BINDING_RT_BOUNCE
and XGPU_VULKAN_BINDING_LT2_READ: the frame binds them there itself), this
frame's: */
struct xgpu_vulkan_lt2_light_read
{
	/* the light at the lighting's resolution (RT_BOUNCE): 2 W x (H + 1)
	RGBA32F, its last row the reader's parameters */
	struct xgpu_vulkan_image *light;
	/* LT2_READ's, in order: the pre-pass's inputs and guides at the
	lighting's resolution, its inputs and guides at the output's, lane H's
	reflect image, its mirrors and lane F's suns at the output's, lane V's sun
	in the fog at the lighting's, and the 16x1 RGBA32F reader metadata
	(LT2_IMAGE_META, binding 24) (NULL: none, the stand-in, not read) */
	struct xgpu_vulkan_image *reads[XGPU_VULKAN_LT2_READS];
};
/* this frame's (0: lt2 drew no light) */
int xgpu_vulkan_lt2_light_read(struct xgpu_vulkan_lt2_light_read *read);

/* ---------- the frame (frame lane: xgpu_vulkan_lt2.c) */

/* the light pass's arguments, as xgpu_vulkan_lt_draw has them; nonzero where
lt2 bound its light (the compose then reads it), 0 where it drew none (the
old pass's fallbacks then run as without lt2) */
int xgpu_vulkan_lt2_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block);
/* the map's pipelines asked for as it loads (xgpu_vulkan_lt_prepare's) */
void xgpu_vulkan_lt2_prepare(void);
/* the threads making a preparation's kernels stopped between kernels and
joined (the backend's shutdown, before it saves the pipeline cache) */
void xgpu_vulkan_lt2_kernels_stop(void);
/* invalidate LT2's kept/persistent descriptor caches when any Vulkan image or
buffer is destroyed so recycled VkImageView/VkBuffer handles never alias freed
VRAM inside cached compute descriptor sets */
void xgpu_vulkan_lt2_cache_forget(void);
void xgpu_vulkan_lt2_image_destroyed(const struct xgpu_vulkan_image *image);
/* Path Tracing Photo Mode state from XGPU_STREAM_PHOTO_MODE */
void xgpu_vulkan_lt2_photo_mode(uint32_t active, uint32_t sample_index, uint32_t bounces, uint32_t flags);

/* THE LIGHTING SCALE. Source-lit PT lights the view at the raster render
resolution by default. The hybrid lanes divide it by the smallest whole
number that brings the lighting within LT2_SCALE_PIXELS.
HALO_LT2_SCALE=N (1 to 4) overrides either default. Where scale is above 1 the frame lane
shrinks the pre-pass's inputs, guides and the material pass's targets to a
texel each (lt/lt2_scale_down.comp: the output pixel under the texel's
middle, its distance measured again along the texel's ray), every lane works
at the lighting's resolution, and the frame lane upsamples the light to each
output pixel on its own surface (lt/lt2_scale_up.comp: a joint bilateral
upsample by owner, plane and normals) before the compose. A lane never sees
the difference: its frame's width, height, rectangle, its slots' images and
the uniforms' corners are the lighting's. */
/* (At a lighting scale above 1, lt2_scale_down makes only the inputs, the
guides and the specular albedo at the lighting's resolution: no lane reads the
diffuse albedo or the emission there, and those slots then hold the stand-in.
A lane that comes to need them asks for them in xgpu_vulkan_lt2.c's scale-down
dispatch.) */
#define LT2_SCALE_PIXELS 2600000u

/* what every lane's frame entry is given: the images are the lighting's
size (width x height: the pre-pass's inputs' divided by scale; the window's
corners as rectangle, at the lighting's resolution); NULL where a lane before
it drew none (a reader then takes its stand-in: zero light, no triangle) */
struct xgpu_vulkan_lt2_frame
{
	/* the pre-pass's inputs (RGBA32_UINT, xgpu.h's XGPU_WORLD_AO_INPUT_*:
	the old light pass's surface_at decodes them), the frame before's (NULL none) */
	struct xgpu_vulkan_image *inputs, *previous_inputs;
	/* the material pass's targets (diffuse albedo, specular albedo,
	emission: RGBA16F; NULL none: xgpu_vulkan_stream_material_targets) */
	struct xgpu_vulkan_image *materials[3];
	/* the lanes' outputs, filled in the frame's order: vis, then still,
	lights' image, direct, movers, reflect (each the lane's own, made by it
	at the frame's size, formats below, and put in its LT2_IMAGE_* slot) */
	struct xgpu_vulkan_image *vis, *still, *lights, *direct, *movers, *reflect;
	/* Half-open range of changing light rows containing projected beams for this view. */
	int beam_first, beam_end;
	const struct xgpu_world_ao_pass *pass;
	/* the game's light grid and block, as the old pass has them */
	const unsigned char *cells;
	const struct xgpu_dynamic_lights_block *block;
	int32_t rectangle[4];
	uint32_t width, height;
	/* the lighting scale, and the output's (the pre-pass's) size and
	rectangle: the frame lane's alone */
	int scale;
	uint32_t full_width, full_height;
	int32_t full_rectangle[4];
	/* the frame's seconds since lt2's first frame (never set back, cuts
	included) and since the frame before (never ticks or frame counts) */
	float seconds, delta;
	/* 1 on the first frame after a cut (a map's start, a BSP switch, a
	reload, a camera jump): nothing of the frame before is valid */
	int cut;
	/* the frame's uniforms every lt2 kernel reads (lt2_common.glsl's
	Lt2Uniforms); each lane fills its own lane row in its _begin entry,
	before any lane dispatches */
	struct xgpu_vulkan_lt2_common *common;
	/* the effects' structure (lane I's; VK_NULL_HANDLE none) */
	VkAccelerationStructureKHR effects;
	/* the frame lane's state (the slots, the descriptor sets) */
	void *internal;
};

/* ---------- the kernels (frame lane: xgpu_vulkan_lt2.c)

Every lt2 kernel is a compute kernel (lt/lt2_*.comp; 8 x 8 threads a group for
a pixel kernel), not a full-window draw of the game's draw path: its own
pipeline layout (lt/lt2_common.glsl), with
  set 0  binding 0  the frame's uniforms (Lt2Uniforms: the world AO pass's
                    camera, the common rows, each lane's slot)
         binding 1  the scene (the acceleration structure)
         binding 2, 3  every image slot sampled (float, uint arrays)
         binding 4, 5  every image slot as a storage image (float, uint)
         binding 6  every buffer slot (storage buffers)
         binding 7  a linear, clamped sampler
  set 1  the hit set as the backend makes it (xgpu_vulkan_rt_hit_layout:
         binding 0 the hit table, 1 its textures, 4 the gels)
  push   the dispatch's own (at most LT2_OWN_BYTES)
Images and buffers are named by slot, not passed per draw: a lane puts its
images in its slots (xgpu_vulkan_lt2_set_image) and every later kernel reads
them by name (lt2_common.glsl's LT2_IMAGE_*). A slot with nothing in it reads
as a stand-in (zero). Indirect dispatches take their counts from a buffer
the GPU wrote: a sparse pass compacts its pixels into a list and launches one
thread an item (no lane waits on another lane's tracing threads). Ray queries
in compute (the raygen pipelines and their reordering went with the old light
pass). */

/* the image slots (lt2_common.glsl's): shared ones, then 8 a lane for its own */
enum
{
	LT2_IMAGE_INPUTS,           /* the pre-pass's inputs (uint) */
	LT2_IMAGE_PREVIOUS_INPUTS,  /* the frame before's (uint; zero none) */
	LT2_IMAGE_DIFFUSE_ALBEDO,   /* the material pass's targets (float) */
	LT2_IMAGE_SPECULAR_ALBEDO,
	LT2_IMAGE_EMISSION,
	LT2_IMAGE_SKY,              /* the sky map (lt/sky.glsl's: the frame lane binds it) */
	LT2_IMAGE_VIS,              /* lane B (uint) */
	LT2_IMAGE_STILL,            /* lane C */
	LT2_IMAGE_LIGHTS,           /* lane D */
	LT2_IMAGE_DIRECT,           /* lane F */
	LT2_IMAGE_MOVERS,           /* lane G */
	LT2_IMAGE_REFLECT,          /* lane H */
	LT2_IMAGE_FINAL,            /* the frame lane's: the light image the compose reads */
	LT2_IMAGE_GUIDES,           /* the pre-pass's guides (uint: x the shaded normal; lt2_surface reads it) */
	LT2_IMAGE_STILL_DIRECTION,  /* lane C: RGBA16F, xyz the still direct light's dominant direction at the
	                               pixel (unit, toward the light), w the share of the still light from it (0 to 1);
	                               lane G's shadows of the objects read it */
	LT2_IMAGE_PROBES,           /* lane G: its probe grid, read through lt/lt2_movers.glsl's lt2_probe_at */
	LT2_IMAGE_OWN_VIS = 16,     /* each lane's own: 8 from here */
	/* PT uses 16–17 to collect emitter feedback, then 16–19 for its resolve.
	RR packs its full-size guides in 20–23. */
	LT2_IMAGE_PT_FEEDBACK_SAMPLES = 16,
	LT2_IMAGE_PT_FEEDBACK_TILES = 17,
	LT2_IMAGE_META = 18,
	LT2_IMAGE_PT_RR_DEPTH = 19,
	LT2_IMAGE_PT_RR_NORMAL = 20,
	LT2_IMAGE_PT_RR_DIFFUSE,
	LT2_IMAGE_PT_RR_SPECULAR,
	LT2_IMAGE_PT_RR_DISTANCE,
	LT2_IMAGE_OWN_STILL = 24,
	LT2_IMAGE_OWN_LIGHTS = 32,
	LT2_IMAGE_OWN_DIRECT = 40,
	LT2_IMAGE_OWN_MOVERS = 48,
	LT2_IMAGE_OWN_REFLECT = 56,
	/* the frame lane's, at the output's resolution where the lighting's is
	lower (the lighting scale, below): the pre-pass's inputs and guides, the
	material pass's targets as drawn, and the light at the lighting's
	resolution before its upsample. No lane but the frame reads them; a lane
	that needs the output's resolution (a sun's shadow ray per output pixel)
	asks the frame lane */
	LT2_IMAGE_FULL_INPUTS = 64,
	LT2_IMAGE_FULL_GUIDES,
	LT2_IMAGE_FULL_DIFFUSE_ALBEDO,
	LT2_IMAGE_FULL_SPECULAR_ALBEDO,
	LT2_IMAGE_FULL_EMISSION,
	LT2_IMAGE_LIGHT_LOW,
	/* lane F: RGBA16F at the lighting's size, the changing lights' specular
	highlight at the pixel (radiance toward the eye per unit of the material's
	specular-pass albedo, the lights' E / pi times the shader's lobe, shadowed
	as the diffuse); the frame lane scales it by the material's specular-pass
	albedo and adds it to the light image's right half */
	LT2_IMAGE_SHINE,
	/* lane V (volume): reserved, unwritten. The lit air is the old pass's
	light grid's fog layers instead (lane V's own slots), which the compose and
	the transparents already read (xgpu_vulkan_lt2_volume_draw) */
	LT2_IMAGE_VOLUME,
	LT2_IMAGE_OWN_EFFECTS = 72,  /* lane I's own: 8 from here */
	LT2_IMAGE_OWN_VOLUME = 80,   /* lane V's own: 8 from here */
	LT2_IMAGE_WEATHER_ROOF = LT2_IMAGE_OWN_VOLUME + 3, /* 256x256 RGBA32F wind-aligned roof height map (slot 83) */
	LT2_IMAGE_COMPOSE_OUT = LT2_IMAGE_OWN_VOLUME + 5,  /* fused pure-PT compose scene color target (slot 85) */
	LT2_IMAGE_BLUE_NOISE = LT2_IMAGE_OWN_VOLUME + 6,   /* 64x128 RGBA8 Ulichney Void-and-Cluster blue noise (slot 86) */
	LT2_IMAGE_FOG_SIM = LT2_IMAGE_OWN_VOLUME + 7,      /* 512x513 RGBA16F interactive 3D floor fog atlas (slot 87) */
	LT2_IMAGE_SKY_MIP = 88,      /* 1024x1024 RGBA16F octahedral sky radiance with hardware mip chain (11 levels) */
	/* Dedicated non-colliding PT slots 89..103 live in pt/pt_slots.h (PT_IMG_*). */
	/* Track 2: Hillaire physical atmosphere & volumetric cloud skybox (104..110) */
	LT2_IMAGE_SKY_TRANSMITTANCE = 104, /* 256x64 RGBA16F Hillaire transmittance LUT */
	LT2_IMAGE_SKY_MULTISCATTER = 105,  /* 32x32 RGBA16F Hillaire multi-scattering LUT */
	LT2_IMAGE_SKY_VIEW = 106,          /* 256x128 RGBA16F Hillaire sky-view LUT */
	LT2_IMAGE_SKY_CLOUDS = 107,        /* half-res RGBA16F volumetric clouds (rgb radiance, a transmittance) */
	LT2_IMAGE_SKY_CELESTIAL = 108,     /* full-res RGBA16F preserved Halo Ring / Threshold / Basis / Stars */
	LT2_IMAGE_SKY_SCENERY = 109,       /* full-res RGBA16F preserved foreground cruisers / islands / mountains */
	LT2_IMAGE_SKY_ENV_RAW = 110,       /* 1024x1024 RGBA16F raw captured celestials+scenery octahedral map */
	LT2_IMAGE_SKY_CLOUD_NOISE = 111,   /* 512x512 RGBA8 64^3 Nubis Perlin-Worley 3D noise slice atlas */
	LT2_IMAGE_SKY_CLOUDS_HIST = 112,   /* half-res RGBA16F previous-frame temporal cloud history */
	LT2_IMAGE_PT_VOLUME = 113,         /* full-res RGBA16F pre-DLSS-RR stochastic volumetric fog (rgb, T) */
	LT2_IMAGE_SURFACE_SIM = 114,       /* 512x513 RGBA16F persistent grass bend/flatten & snow track clipmap */
	LT2_IMAGE_WATER_SIM = 115,         /* 512x513 RGBA16F interactive 2D wave-equation heightfield & caustics */
	LT2_IMAGES = 116
};
/* the buffer slots: 0 the frame lane's, then each lane's own */
enum
{
	LT2_BUFFER_FRAME,
	LT2_BUFFER_OWN_VIS = 1,      /* 2 */
	/* PT uses visibility's two spare buffer slots for secondary light proposals. */
	LT2_BUFFER_PT_SECONDARY_READ = LT2_BUFFER_OWN_VIS,
	LT2_BUFFER_PT_SECONDARY_WRITE = LT2_BUFFER_OWN_VIS + 1,
	LT2_BUFFER_OWN_STILL = 3,    /* 3: the bake's texels among them */
	LT2_BUFFER_OWN_LIGHTS = 6,   /* 3: +0 air/grid_meta, +1 glows (transient) then PT light ID LUT, +2 lists */
	LT2_BUFFER_OWN_DIRECT = 9,   /* 3 */
	LT2_BUFFER_OWN_MOVERS = 12,  /* 2 */
	LT2_BUFFER_OWN_REFLECT = 14, /* 2 */
	LT2_BUFFER_OWN_EFFECTS = 16, /* 4 */
	LT2_BUFFER_EXPOSURE = 20,    /* the frame lane's, kept: the eye's exposure (lt/lt2_final.comp) */
	/* Dedicated non-colliding PT buffer slots 21..23 live in pt/pt_slots.h (PT_BUF_*). */
	LT2_BUFFER_VOL_EFFECTS = 24, /* unified 3D emissive & volumetric effect primitives */
	LT2_BUFFER_SKY_ATMO = 25,    /* 128-byte std430 struct xgpu_world_rt_sky_atmo */
	LT2_BUFFER_BLOOD_DECALS = 26,/* world-space path-traced PBR fluid blood decals */
	LT2_BUFFER_PBR_MATERIALS = 27,/* canonical 128-byte PbrMaterial SSBO (xgpu_pbr_material_abi.h) */
	LT2_BUFFERS = 28
};
/* a written slot in a dispatch's list: an image's slot, or a buffer's by
LT2_WRITES_BUFFER(slot) */
#define LT2_WRITES_BUFFER(slot) (256 + (slot))
#define LT2_OWN_BYTES 128

enum
{
	/* the lanes' slots in the uniforms' lane rows (each a uvec4 its lane
	defines in its own GLSL header; the others read it only through that) */
	LT2_LANE_VIS, LT2_LANE_STILL, LT2_LANE_LIGHTS, LT2_LANE_DIRECT, LT2_LANE_MOVERS, LT2_LANE_REFLECT,
	LT2_LANE_EFFECTS,
	LT2_LANE_VOLUME,
	LT2_LANES
};
/* the frame's uniforms (lt/lt2_common.glsl's Lt2Uniforms, std140: every
member a 16-byte row) */
struct xgpu_vulkan_lt2_common
{
	/* the world AO pass (xgpu_stream.h's): its camera, as the old pass's
	kernels read it (lt/camera.glsl) */
	struct xgpu_world_ao_pass pass;
	/* x width, y height, z LT2_VIEW_*, w 1 on a cut */
	int32_t size[4];
	int32_t rectangle[4];
	/* the scene's per-frame places in the hit table, as the old pass's
	owners: x 0, y the materials' animated values (lt/material.glsl's
	frame_at), z the instances' colours (xgpu_vulkan_rt_instances_at), w the
	light tree's emitter slots (xgpu_vulkan_rt_emitter_slots_at) */
	uint32_t owners[4];
	/* x where the scene's records start (lt/scene_records.glsl's
	SCENE_RECORDS_AT), y the frame's scene copy, z the submitted additive
	draws' first word, w their count (xgpu_vulkan_rt_glow_draws) */
	uint32_t scene[4];
	/* x seconds, y delta, z, w 0 */
	float time[4];
	/* x 1 where the sky map is whole this frame, y, z, w 0 */
	uint32_t sky[4];
	uint32_t lane[LT2_LANES][4];
	/* unified RT weather (lt/lt2_weather_*.glsl):
	   weather_params: x kind (0=none, 1=rain, 2=snow), y precip_intensity, z surface_intensity, w fall_speed
	   weather_wind:   xyz wind velocity (wu/s), w flake_size
	   weather_roof:   xy snapped roof map origin (wu), z inv_extent (1/80.0), w ripple_rate
	   weather_tint:   xyz linear tint RGB, w visor_enabled (1.0 in 1P gameplay, 0.0 otherwise) */
	float weather_params[4];
	float weather_wind[4];
	float weather_roof[4];
	float weather_tint[4];
};

/* a kernel's module by its source's name (lt/lt2_*.comp: its SPIR-V built in
by tools/vulkan_lt_shaders.py, which finds every lt/lt2_* kernel itself, or
HALO_LT_SHADER_DIR's .spv, as the old pass's kernels) */
/* a kernel's SPIR-V as built in (FALSE: none of that name; HALO_LT_SHADER_DIR's
files are the caller's to read): what lane C's bake keys its disk cache by */
int xgpu_vulkan_lt2_kernel_words(const char *source, const uint32_t **words, size_t *count);
/* thread-safe read-only SPIR-V lookup for the current device (RADV vs plain):
for worker-thread pipeline creation without touching render-thread tables */
int xgpu_vulkan_lt2_kernel_spirv(const char *source, const uint32_t **words, size_t *count);
VkShaderModule xgpu_vulkan_lt2_kernel(const char *source);
/* ... the build's own, whatever HALO_LT_SHADER_DIR or a reload names (the
one kept where a file's will not make a pipeline) */
VkShaderModule xgpu_vulkan_lt2_kernel_built_in(const char *source);
/* an image or buffer in its slot for the dispatches from now on (until
the frame's end, or another in the slot) */
void xgpu_vulkan_lt2_set_image(struct xgpu_vulkan_lt2_frame *frame, int slot, struct xgpu_vulkan_image *image);
void xgpu_vulkan_lt2_set_buffer(struct xgpu_vulkan_lt2_frame *frame, int slot, struct xgpu_vulkan_buffer *buffer);
/* the kernel (its source's name) over groups[0] x [1] x [2] work groups, its
own bytes pushed; written: the slots it writes (images, and buffers by
LT2_WRITES_BUFFER), which the dispatches after it wait for. Outside the
render passes (xgpu_vulkan_outside_begin), timed under its source's name
(lane A's kernel times). FALSE not dispatched (no pipeline yet: made as the
map loads, xgpu_vulkan_lt2_prepare) */
int xgpu_vulkan_lt2_dispatch(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, const uint32_t groups[3],
	const void *own, size_t own_bytes, const int *written, int written_count);
/* the same, its groups the 3 words at offset in the buffer slot's buffer,
as an earlier kernel wrote them (VkDispatchIndirectCommand) */
int xgpu_vulkan_lt2_dispatch_indirect(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, int buffer_slot,
	uint32_t offset, const void *own, size_t own_bytes, const int *written, int written_count);
/* same as above, without emitting a preceding barrier inside the open lt2 section:
caller guarantees disjoint reads/writes with the preceding overlapped dispatch(es) */
int xgpu_vulkan_lt2_dispatch_nobarrier(struct xgpu_vulkan_lt2_frame *frame, const char *kernel,
	const uint32_t groups[3], const void *own, size_t own_bytes, const int *written, int written_count);
int xgpu_vulkan_lt2_dispatch_indirect_nobarrier(struct xgpu_vulkan_lt2_frame *frame, const char *kernel,
	int buffer_slot, uint32_t offset, const void *own, size_t own_bytes, const int *written, int written_count);
/* the piece of outside work lt2's dispatches share (xgpu_vulkan_lt2.c's
lt2_section) ended now, its barrier after the work recorded: by a caller that
dispatches between the stream's draws (the glass and water traces,
xgpu_vulkan_lt2_reflect.c), before the draws resume. Left open, the
piece's end was recorded at the next dispatch, inside the render pass begun
meanwhile (VUID-vkCmdPipelineBarrier-srcStageMask-09556) */
void xgpu_vulkan_lt2_section_end(void);
/* the kernel's pipeline made now, on the pipeline thread (as the map loads) */
void xgpu_vulkan_lt2_kernel_prepare(const char *kernel);
/* a lane's image at the frame's size: sampled and a storage image, made
again where it is not that size or format (kept between frames) */
struct xgpu_vulkan_image *xgpu_vulkan_lt2_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height);
/* a lane's buffer in the GPU's memory: storage, indirect, transfer (zeroed
when made) */
struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_buffer(uint32_t size);
/* a lane's buffer let go of (freed once the GPU is past the submission being
recorded; no kept set names it after) */
void xgpu_vulkan_lt2_buffer_free(struct xgpu_vulkan_buffer *buffer);
/* a lane's image let go of, as a buffer is */
void xgpu_vulkan_lt2_image_free(struct xgpu_vulkan_image *image);
/* the buffer cleared (its words zero, or value) before the next dispatch */
/* size bytes of one buffer copied into another at the frame's work (both
from their starts): FALSE where it could not be */
int xgpu_vulkan_lt2_copy(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_buffer *from,
	struct xgpu_vulkan_buffer *to, uint32_t size);
/* size bytes uploaded into buffer at offset inside the active lt2_section
(narrow transfer barrier, never breaking lt2_section with ALL_COMMANDS) */
int xgpu_vulkan_lt2_buffer_write(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_buffer *buffer,
	uint32_t offset, const void *bytes, uint32_t size);
void xgpu_vulkan_lt2_fill(struct xgpu_vulkan_lt2_frame *frame, int buffer_slot, uint32_t offset, uint32_t size,
	uint32_t value);
void xgpu_vulkan_lt2_lights_air_prebind(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_volume_prebind(struct xgpu_vulkan_lt2_frame *frame);

/* ---------- lane B: vis (xgpu_vulkan_lt2_vis.c, lt/lt2_vis.frag)

The visibility image: RGBA32_UINT at the frame's size, one texel a pixel:
  x  the hit's mesh record (lt/material.glsl's: the instance's shader binding
     table record offset & (HIT_MESHES - 1)); LT2_VIS_NONE where the pixel has
     no surface the scene holds (the sky, an effect, a pixel the pre-pass did
     not draw)
  y  the triangle in that mesh (the primitive, plus the second geometry's
     first where the hit is in it: as the old light store's store_pixel)
  z  the barycentrics (b.y, b.z) as packUnorm2x16
  w  the scene instance (its index in the frame's scene copy) in the low 24
     bits; the kind in the high 8 (LT2_VIS_KIND_*)
Every later kernel reads it (lt2_common.glsl's lt2_vis_read), none traces the
eye's ray. Its first form may trace the short eye segment; a raster form
later is the lane's own choice behind the same image. */
#define LT2_VIS_NONE 0xffffffffu
enum
{
	LT2_VIS_KIND_NONE,
	LT2_VIS_KIND_STRUCTURE,  /* the BSP: the bake's triangles */
	LT2_VIS_KIND_STILL,      /* a still object (#1706's class) */
	LT2_VIS_KIND_MOVING,     /* an object that may move */
	LT2_VIS_KIND_FIRST_PERSON
};
void xgpu_vulkan_lt2_vis_begin(struct xgpu_vulkan_lt2_frame *frame);
/* (the pixel's point and normals come from the pre-pass's inputs and
guides: lt2_common.glsl's lt2_surface; vis adds the triangle's identity,
which the bake and the materials need) */
/* fills frame->vis */
void xgpu_vulkan_lt2_vis_draw(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_vis_prepare(void);

/* ---------- lane C: still (xgpu_vulkan_lt2_bake.c, lt/lt2_bake*, lt/lt2_still.*)

The bake: the still world's light on the structure's triangles (the light
store's texels, forked from lt/store*.glsl, not edited), fully converged
before it is read, kept on disk per map and bake version. Its readers call
lt/lt2_still.glsl's lt2_still_at (a hit of the structure: the reflections',
the probes') and read the still image (the pixels'):
  still: RGBA16F at the frame's size: rgb the still light at the pixel as
  E / pi (the radiance a white Lambertian surface sends back) at its shaded
  normal; a 1 where the bake holds the pixel, 0 not (an object, the sky, a
  triangle not baked yet).
  still direction (LT2_IMAGE_STILL_DIRECTION): the still direct light's
  dominant direction and share at the pixel (the objects' shadows on it are
  lane G's). */
void xgpu_vulkan_lt2_bake_begin(struct xgpu_vulkan_lt2_frame *frame);
/* Publish the current frame's emitter proposals for PT. False if the GPU
could not build the proposals for the current lamp table. */
int xgpu_vulkan_lt2_pt_sources_draw(struct xgpu_vulkan_lt2_frame *frame, int need_near);
/* Hybrid irradiance and the still images requested by diagnostics. */
void xgpu_vulkan_lt2_still_draw(struct xgpu_vulkan_lt2_frame *frame, int draw_images);
/* 1 once the bake is whole for the map's structure (its readers read
nothing before) */
int xgpu_vulkan_lt2_bake_ready(void);
/* Generation of the active lamp proposals published by pt_sources_draw. */
/* Compact GPU-ready volumetric spotlight cone (64 bytes, uploaded to LT2_BUFFER_FRAME). */
struct xgpu_vulkan_lt2_volume_spot
{
	float pos[3], range;
	float color[3], outer_cos;
	float axis[3], inner_cos;
	float radius, density_scale;
	float t_near;
	uint32_t meta; /* bits 0..15: LT2_IMAGE_LIGHTS row (0xFFFF = static fixture), bit 16: has_gel */
};
_Static_assert(sizeof(struct xgpu_vulkan_lt2_volume_spot) == 64, "lt2_volume_spot 64 bytes");
int xgpu_vulkan_lt2_bake_volume_spots(const struct xgpu_vulkan_lt2_volume_spot **spots);
int xgpu_vulkan_lt2_lights_changing_beams(struct xgpu_vulkan_lt2_volume_spot *out, int capacity);
int xgpu_vulkan_lt2_lights_changing_point_glows(const float eye[3], const float fwd[3],
	struct xgpu_vulkan_lt2_volume_spot *out, int capacity);
struct xgpu_vulkan_lt2_fog_light
{
	float pos[3];
	float radius;
	float lum;
	uint32_t flags; /* bit 0: projectile, bit 1: first_person */
};
int xgpu_vulkan_lt2_lights_fog_impulses(const float center[3], float max_horiz_dist,
	float z_min, float z_max, struct xgpu_vulkan_lt2_fog_light *out, int capacity);

uint64_t xgpu_vulkan_lt2_bake_lamps_generation(void);
uint64_t xgpu_vulkan_lt2_bake_grid_generation(void);
struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_bake_lamps(void);
struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_bake_lamp_bvh(void);
uint32_t xgpu_vulkan_lt2_bake_lamp_count(void);
struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_pt_lamp_grid(void);
struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_pt_regir(void);
struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_pt_wf_counts(void);
int xgpu_vulkan_lt2_pt_wf_scratch(struct xgpu_vulkan_buffer **counts,
	struct xgpu_vulkan_buffer **rays, struct xgpu_vulkan_buffer **hits, uint32_t *max_rays);
/* (debug: the replay's rt_frames "until_baked") 1 once the bake is whole
(or source-only PT has published its measured emitters)
and nothing of it is under way: no bake begun again (other lamps, the
sky), no boxes baked again, no file being read */
int xgpu_vulkan_lt2_bake_settled(void);
/* the loading screen's hold for the bake (xgpu_vulkan_lt2_bake.c's header):
the XGPU_STREAM_BAKE_HOLD reply, 0 where none is wanted */
uint32_t xgpu_vulkan_lt2_bake_hold(int screen);
/* whether the loading screen holds for the bake now and the bake is not
whole (its frames unseen): lt2's frame draws only what the bake reads */
int xgpu_vulkan_lt2_bake_holding(void);
/* whether this window's lt2 frame was one of the hold's, its lanes left out
and no light drawn: a frame never shown (the hold lets go only after lt2's
frames are whole again), whose light the material pass does not compose */
int xgpu_vulkan_lt2_held(void);
/* lt2's frames drawn whole (every lane, the light; a window's each) in a row
since the last the hold left its lanes out of; LT2_WHOLE_NONE_HELD while
none has been */
#define LT2_WHOLE_NONE_HELD 0x40000000u
uint32_t xgpu_vulkan_lt2_whole_frames(void);
/* lt2's frames drawn whole in all (counted as each begins its lanes) */
uint64_t xgpu_vulkan_lt2_drawn_frames(void);
/* lane H's reflection scales of the bake shown still being made (the
lane drawn in lt2's last whole frame): the hold waits for them
(xgpu_vulkan_lt2_reflect_scale.c) */
int xgpu_vulkan_lt2_reflect_scale_pending(void);
/* lt2's clock in seconds (the wall clock's, or with HALO_LT2_FRAME_SECONDS
one that steps that much each lt2 frame), and whether it steps: the auto
exposure adapts by it */
double xgpu_vulkan_lt2_clock(void);
int xgpu_vulkan_lt2_clock_stepped(void);
/* 1 where the frame's scene has a structure the bake takes (a lattice: a
structure instance at the world's place with lightmapped triangles), 0
none (the menu's sky box): then lt2 has no still light anywhere, and an
object's is the BSP's default lighting (lane G's movers); as _begin found
it this frame */
int xgpu_vulkan_lt2_bake_lattice(void);
/* one more each time a bake is made whole (a whole bake, a cache's read, a
bake_changed region baked again): a reader of the bake that waits for a
change's bake compares it with its value at the change */
uint32_t xgpu_vulkan_lt2_bake_serial(void);
/* the replay's views of lt2 (port/linux/vulkan/tools/halo_replay.c: rt_view
"lt2", "lt2_reflect" and "lt2_mask", tools/lt2_reference.py): the last frame's images kept
by the frame (_view_keep: the light lt2_final drew, at the lighting's
resolution, and the frame's vis, direct and still), then read back, four
floats a pixel at the lighting's resolution into *values (malloc'd, the
caller's): which 0 the diffuse light (E / pi, rgb; a 1), 1 the mask (r the
vis's kind, LT2_VIS_KIND_*; g the suns' visibility, direct's a; b 1 where
the bake holds the pixel, still's a; a 0), 2 the reflections' radiance (rgb;
a 1). With HALO_LT2_REFERENCE the light is the reference's
(lt/lt2_reference.comp). 0 none (no lt2 frame drawn) */
void xgpu_vulkan_lt2_view_keep(const struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_image *light);
int xgpu_vulkan_lt2_view_read(int which, float **values, uint32_t *width, uint32_t *height);
/* an event: what is in the boxes (low, high pairs, world units) changed
(a still light or object demoted, a door, a BSP switch): its texels baked
again. The first form may bake all again */
void xgpu_vulkan_lt2_bake_changed(const float (*boxes)[2][3], int count);
void xgpu_vulkan_lt2_bake_prepare(void);

/* ---------- lane D: lights (xgpu_vulkan_lt2_lights.c, lt/lt2_lights.glsl)

The frame's lights as an image (frame->lights; its texel layout the lane's,
read only through lt/lt2_lights.glsl's functions): the suns (direction,
colour, cone), the changing lights (the game's dynamic lights, the level's
lights of a changing class: position, radius, colour, falloff, shape, their
cluster reach), and for each BSP cluster the changing lights that can reach
it (the cluster's list, made as a light changes, not each frame). The level's
still lights are the bake's (lane C asks lt2_lights_still for them as it
bakes). */
void xgpu_vulkan_lt2_lights_begin(struct xgpu_vulkan_lt2_frame *frame);
/* fills frame->lights */
void xgpu_vulkan_lt2_lights_draw(struct xgpu_vulkan_lt2_frame *frame);
/* the stamp the light in the air wrote its first sun's visibility with this
frame (lt/lt2_lights_air.comp's AIR_SUN_NOW, LT2_IMAGE_OWN_LIGHTS + 3: a cell's
a where it was lit now; lane V's sun edges read it); 0 where it wrote none */
uint32_t xgpu_vulkan_lt2_lights_air_stamp(void);
int xgpu_vulkan_lt2_lights_air_reprojected(void);
/* the sky's mean radiance over the sphere as the lightmap tool lit the level
(E / pi's unit, rgb): its dome's and its wide fills' (lt/lt2_sky_tag.glsl's
lights, as the bake and lane G's probes take them), each its radiance by
the share of the sphere it fills; the open air's light besides the suns
(lane D's air past the probes, lane V's reference). The last list's where
the frame has none; 0 where the sky has no such light */
void xgpu_vulkan_lt2_sky_tag_mean(float mean[3]);
/* the still lights for the bake: count, and each one's record in lane D's
layout (lt2_lights.glsl's Lt2Light, as the host has it) */
struct xgpu_vulkan_lt2_light
{
	float position[4];   /* xyz; w radius (0: a sun, xyz then its direction toward it) */
	float colour[4];     /* linear rgb power; w the cone's cosine (-1 none) */
	float axis[4];       /* a spot's or panel's axis; w the shape (LT2_LIGHT_*) */
	float extent[4];     /* the emitter's size (a disk's radius, a panel's halves) */
};
enum { LT2_LIGHT_POINT, LT2_LIGHT_SPOT, LT2_LIGHT_PANEL, LT2_LIGHT_SUN, LT2_LIGHT_LINE, LT2_LIGHT_RECTANGLE, LT2_LIGHT_CAPSULE };
int xgpu_vulkan_lt2_lights_still(const struct xgpu_vulkan_lt2_light **lights);
/* whether the still set is whole: no light of the last list waiting for its
gel's texture to come into the scene (lane C's bake begins once it is,
xgpu_vulkan_lt2_bake.c's lt2_bake_inputs_whole) */
int xgpu_vulkan_lt2_lights_still_whole(void);
/* changes since the frame before, for lane C's bake_changed: boxes of what a
light's change reaches (count 0: none) */
int xgpu_vulkan_lt2_lights_changed(const float (**boxes)[2][3]);
/* the map's lights let go (its still set, its grid): where the scene lets the
map go (xgpu_vulkan_rt.c, beside xgpu_vulkan_lt_lights_forget) */
void xgpu_vulkan_lt2_lights_forget(void);
/* the lane's pipelines asked for as the map loads (its objects' glows',
lt/lt2_lights_glow.comp), and the map's glows' log said again */
void xgpu_vulkan_lt2_lights_prepare(void);

/* ---------- lane F: direct (xgpu_vulkan_lt2_direct.c, lt/lt2_direct.frag, lt/lt2_tiles.comp)

direct: RGBA16F at the frame's size: rgb the suns' and the changing lights'
direct light at the pixel as E / pi at its shaded normal, shadowed by every
surface (still and moving), at every pixel with a surface; a the suns'
visibility (0 to 1; 1 none in the way), which the movers' shadows and the
final read. */
void xgpu_vulkan_lt2_direct_begin(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_direct_draw(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_direct_prepare(void);
/* the suns at the output's resolution, for sharp shadow edges where the
lighting's is lower (HALO_LT2_SUNS_FULL=1, or _set): then the lighting's
kernels leave the suns out, and the frame lane calls _full after the lanes and
before the upsample, which adds its image (LT2_IMAGE_OWN_DIRECT, the
output's size: rgb the suns' light, E / pi) at each output pixel; NULL where
off or not drawn */
void xgpu_vulkan_lt2_direct_suns_full_set(int on);
struct xgpu_vulkan_image *xgpu_vulkan_lt2_direct_suns_full(struct xgpu_vulkan_lt2_frame *frame);

/* ---------- lane G: movers (xgpu_vulkan_lt2_movers.c, lt/lt2_movers*, lt/lt2_probes*)

movers: RGBA16F at the frame's size: at an object's pixel rgb its still
light (E / pi at its shaded normal, from the probe grid), a the share of it
the other objects leave (rays against the objects that can move; the
pixel's own object left out); at a structure pixel rgb 0, a the share of
the still light the objects leave (1 none blocked: rays against the objects
that can move, about the bake's dominant direction and from every side,
where the world AO's proxies say one is near).
The probe grid (LT2_IMAGE_PROBES and lane G's buffers) is read by others only
through lt/lt2_movers.glsl's lt2_probe_at (the reflections' hits on objects). */
void xgpu_vulkan_lt2_movers_begin(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_movers_draw(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_movers_prepare(void);

/* ---------- lane I: effects (xgpu_vulkan_lt2_effects.c, lt/lt2_effects*)

The frame's effects (particles, contrails, beams, the bolts' and explosions'
sprites, muzzle flashes: Halo's effect draws) as a medium a ray passes
through: each frame lane I builds them into an acceleration structure of
their own (set 0 binding 8, `effects`: the scene's own stands in where none,
with lane I's row's count 0), and lt/lt2_effects.glsl's
lt2_effects_along(origin, direction, distance) gives what the ray meets of
them: the light they add toward the ray's origin and the share of what is
behind that they let through. The reflections' rays (lane H), the glass's
and the water's read it, so effects show in reflections. */
void xgpu_vulkan_lt2_effects_begin(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_effects_begin_for(struct xgpu_vulkan_lt2_frame *frame, int need_structure);
int xgpu_vulkan_lt2_reflect_used_recently(void);
/* builds the frame's effects' structure (before the lanes that read it:
called first) */
void xgpu_vulkan_lt2_effects_draw(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_effects_prepare(void);
void xgpu_vulkan_lt2_effects_prep_prepare(void);
/* (HALO_LT2_EFFECTS_DEBUG=1) the effects along each pixel's eye ray drawn
into the reflect slot's image, after lane H's draw (nothing where off) */
void xgpu_vulkan_lt2_effects_debug(struct xgpu_vulkan_lt2_frame *frame);

/* ---------- lane V (volume): the lit air (xgpu_vulkan_lt2_volume.c, lt/lt2_volume*)

Each frame after the movers: the level's fog (Halo's own: its colours,
coverage and fog screen) lit by lane D's light in the air (the suns through
their shadows, the still light, the changing lights), written as the old
pass's light grid whole (lane D's light quarters, the fog's quarters and row)
and bound with xgpu_vulkan_lt_grid_set, so the compose's fog and the
transparents' read it as they read the old pass's. Returns 1 where it made
and bound the grid, 0 where the window has no fog (lane D's grid stays). */
int xgpu_vulkan_lt2_volume_draw(struct xgpu_vulkan_lt2_frame *frame);
/* its kernels' pipelines, made with lt2's (xgpu_vulkan_lt2_prepare) */
void xgpu_vulkan_lt2_volume_prepare(void);
/* (the frame lane's) whether this frame made the fog's grid */
int xgpu_vulkan_lt2_volume_drawn(void);
/* the first sun's light in the fog at the lighting's resolution where the
grid's cells are too coarse for it (lt/lt2_volume_sun.comp: RGBA16F, rgb what
the compose adds to the grid's fog, upsampled with the light), this frame's;
NULL none */
struct xgpu_vulkan_image *xgpu_vulkan_lt2_volume_sun(void);
/* update the bound volume grid's view-corners metadata texel (0, XGPU_LT_GRID_ROWS - 1)
in stream order after DLSS Ray Reconstruction switches from render-res to display-res
(corners: left, top, right, bottom), so post-RR transparents sample exact display coords */
void xgpu_vulkan_lt2_volume_set_corners(const int32_t corners[4]);
/* SOTA Path-Traced Interactive Volumetric Floor Fog (lt/lt2_fog_sim.comp):
world-locked 128x128x16 RGBA16F fluid/density simulation active on planar-fog maps
(HALO_INTERACTIVE_FOG, default ON unless "0"; 0.00 ms on non-planar maps). */
int xgpu_vulkan_lt2_fog_sim_step(struct xgpu_vulkan_lt2_frame *frame);
struct xgpu_vulkan_image *xgpu_vulkan_lt2_fog_sim_image(void);
int xgpu_vulkan_lt2_pt_volume_draw(struct xgpu_vulkan_lt2_frame *frame, int has_sharc);
struct xgpu_vulkan_image *xgpu_vulkan_lt2_pt_volume_image(void);
int xgpu_vulkan_lt2_pt_volume_drawn(void);
void xgpu_vulkan_lt2_fog_sim_shutdown(void);
/* Unified GPU Surface Interaction Clipmaps (lt/lt2_surface_sim.comp, lt/lt2_water_sim.comp):
 * - Surface Trail Clipmap (LT2_IMAGE_SURFACE_SIM = 114, 512x513 RGBA16F, 40x40 wu):
 *   grass bend/flatten on grass maps (mode 1), persistent snow track/rim on snow maps (mode 2).
 *   0.00 ms & 0 VRAM on indoor maps. Controlled by HALO_SURFACE_SIM (default ON unless "0").
 * - Water Wave Clipmap (LT2_IMAGE_WATER_SIM = 115, 512x513 RGBA16F, 40x40 wu):
 *   2D damped wave equation with rayQueryEXT shore reflection & refractive caustic focusing.
 *   0.00 ms & 0 VRAM on non-water maps. Controlled by HALO_WATER_SIM (default ON unless "0"). */
int xgpu_vulkan_lt2_surface_sim_step(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_surface_sim_shutdown(void);
struct xgpu_vulkan_image *xgpu_vulkan_lt2_surface_sim_image(void);
void xgpu_vulkan_lt2_surface_sim_meta(float origin_xy[2], float *out_inv_extent, float *out_active);
struct xgpu_vulkan_image *xgpu_vulkan_lt2_water_sim_image(void);
/* optional scene color storage target for fused pure-PT compose inside lt2_pt_wf_reuse.comp */
void xgpu_vulkan_lt2_compose_target(struct xgpu_vulkan_image *into, int clear);
int xgpu_vulkan_lt2_composed_inline(void);
/* optional PT decal light storage target (PT_IMG_DECAL_LIGHT / PT_FLAG_DECAL_LIGHT) */
void xgpu_vulkan_lt2_set_decal_light(struct xgpu_vulkan_image *decal_light);
struct xgpu_vulkan_image *xgpu_vulkan_lt2_decal_light(void);
/* Wave 24A: Multi-Stage Async Compute Batch Scheduler (xgpu_vulkan_submit.c).
 * Batches eligible independent async work into ONE vk.async_queue submission per overlap window:
 *   PREPASS (Window 1): AS scene + lt2_lights_grid + lt2_lights_glow + lt2_weather_roof
 *                       overlapping Mode 2 VisBuf raster + 7-bucket primary shading.
 *   POST    (Window 2): lt2_lights_air* + sharc_resolve + regir_build overlapping DLSS-RR / FSR 4.
 * Controlled by HALO_VULKAN_ASYNC_SCHED (default ON = 1; "0" disables Window 1 while preserving
 * Wave 18A's Window 2 lights_air / sharc / regir overlap). */
#ifndef XGPU_VULKAN_ASYNC_STAGE_PREPASS
#define XGPU_VULKAN_ASYNC_STAGE_PREPASS 0
#define XGPU_VULKAN_ASYNC_STAGE_POST 1
#define XGPU_VULKAN_ASYNC_STAGES 2
#define XGPU_VULKAN_ASYNC_STAGE_JOBS_MAX 8

typedef void (*xgpu_vulkan_async_record_fn)(VkCommandBuffer acmd, void *ctx);
typedef void (*xgpu_vulkan_async_finish_fn)(uint64_t async_serial, void *ctx);
#endif

int xgpu_vulkan_async_sched_enabled(void);
uint64_t xgpu_vulkan_async_completed(void);
int xgpu_vulkan_async_queue_families(uint32_t *out_gfx, uint32_t *out_async);
int xgpu_vulkan_async_stage_arm(int stage);
int xgpu_vulkan_async_stage_armed(int stage);
uint64_t xgpu_vulkan_async_stage_in_flight(int stage);
int xgpu_vulkan_async_stage_add_job(int stage, const char *name,
	xgpu_vulkan_async_record_fn record_fn, xgpu_vulkan_async_record_fn release_fn,
	xgpu_vulkan_async_finish_fn finish_fn, xgpu_vulkan_async_finish_fn acquire_fn, void *ctx);
uint64_t xgpu_vulkan_async_stage_kick(int stage, VkPipelineStageFlags async_wait_stages);
void xgpu_vulkan_async_stage_wait(int stage, VkPipelineStageFlags dst_stage, int flush_overlapped_gfx);
void xgpu_vulkan_async_stage_cancel(int stage);

/* Whether xgpu_vulkan_rt_build() already built/queued this frame's TLAS during Prepass Window 1. */
int xgpu_vulkan_rt_prepass_scene_current(void);

/* Window 1 (Prepass/VisBuf overlap) LT2 hooks: prepare lights_grid + lights_glow + weather_roof
 * into XGPU_VULKAN_ASYNC_STAGE_PREPASS before Mode 2 VisBuf, wait right before PT compute,
 * and cancel any un-kicked snapshot on early exit. */
struct xgpu_vulkan_lt2_lights_prepass_job
{
	int has_grid;
	uint32_t grid_groups[3];
	int32_t grid_origin_count[4];
	uint32_t grid_flags_cap[4];
	struct xgpu_vulkan_buffer *grid_meta;
	struct xgpu_vulkan_buffer *lists_buf;
	int has_glow;
	uint32_t glow_groups[3];
	uint32_t glow_own[4];
	struct xgpu_vulkan_buffer *glow_buf;
	int glow_turn_index;
	int glow_count;
};
int xgpu_vulkan_lt2_lights_prepass_prepare(struct xgpu_vulkan_lt2_frame *frame,
	struct xgpu_vulkan_lt2_lights_prepass_job *out);
void xgpu_vulkan_lt2_lights_prepass_finish(uint64_t async_serial,
	const struct xgpu_vulkan_lt2_lights_prepass_job *job);
void xgpu_vulkan_lt2_prepass_async_prepare(const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block);
void xgpu_vulkan_lt2_prepass_async_wait(void);
void xgpu_vulkan_lt2_prepass_async_cancel(void);

/* DLSS-RR async compute overlap for volumetric air (lt2_lights_air_mark + lt2_lights_air):
kick right before DLSS RR (overlapping RT Cores with Tensor Cores), wait at next frame's
PREPASS_BEGIN (zero stall), cancel at frame_end if DLSS did not run this frame. */
void xgpu_vulkan_lt2_air_async_kick(void);
void xgpu_vulkan_lt2_air_async_wait(void);
void xgpu_vulkan_lt2_air_async_wait_prepass(void);
void xgpu_vulkan_lt2_air_async_cancel(void);
void xgpu_vulkan_lt2_lights_air_mark_used(void);
void xgpu_vulkan_lt2_upscaler_seen(void);
/* Wave 64 (Direct PT-Native G-Buffer): whether prepass should emit channel-aligned
 * DI_SURF + PT_MAT directly into Wavefront PT's own images, dropping specular_albedo
 * and Stage 1A G-buffer repacking. */
int xgpu_vulkan_lt2_pt_native_gbuffer_wanted(void);
int xgpu_vulkan_lt2_pt_native_gbuffer(void);
int xgpu_vulkan_lt2_rain_active(void);
int xgpu_vulkan_lt2_pt_native_targets(uint32_t width, uint32_t height,
	struct xgpu_vulkan_image **out_surf, struct xgpu_vulkan_image **out_mat);
uint32_t xgpu_vulkan_lt2_pt_native_flags(void);
int xgpu_vulkan_lt2_pt_native_view_read(int which, float **values, uint32_t *width, uint32_t *height);
/* the effects' structure the dispatches bind at set 0 binding 8 from now
(VK_NULL_HANDLE: the scene's in its place) */
void xgpu_vulkan_lt2_set_effects_structure(struct xgpu_vulkan_lt2_frame *frame, VkAccelerationStructureKHR structure);
/* a dispatch recorded with structure (the frame's effects' structure) in
its set: the slot that holds it read by the submission being recorded, so
that no later frame builds into it, or writes its quads, before the GPU is
past that submission (xgpu_vulkan_lt2_effects.c) */
void xgpu_vulkan_lt2_effects_used(VkAccelerationStructureKHR structure);

/* ---------- lane H: reflect (xgpu_vulkan_lt2_reflect.c, lt/lt2_reflect.frag)

reflect: RGBA16F at the frame's size: rgb the reflected radiance (as the
old pass's right half: what the compose multiplies by the specular albedo),
a 1 where a reflection was traced, 0 not (the final then writes 0). */
#define LT2_REFLECT_PT_SHARC 32u

void xgpu_vulkan_lt2_reflect_begin(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_reflect_draw(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_reflect_keep(struct xgpu_vulkan_lt2_frame *frame, int pt_mode);
void xgpu_vulkan_lt2_reflect_post_rr(const float jitter[2], uint32_t render_w, uint32_t render_h);
void xgpu_vulkan_lt2_reflect_prepare(void);
void xgpu_vulkan_lt2_reflect_prepare_glass(void);
/* forward glass's own reflection with lt2 (lt/lt2_reflect_glass.comp):
whether an lt2 frame was drawn in this submission; and a glass draw's layer
(RGBA32_UINT, xgpu_spirv.c's glass layer words, the window's size) traced over
rectangle (the window's corners) with that frame's slots and uniforms into the
lane's own light (RGBA16F, the layer's size: rgb the radiance, a 1 where the
ray met the scene or a sky not black), returned; NULL where it cannot be.
anchored (a glass's or a model's blended pass's, whose cube map is classic's
reflection: not a mirror's): its ratio to classic's cube texel at each pixel
instead (rgb, a 2: lt/lt2_reflect_glass_anchor.comp), which the draw
multiplies its cube texel by (xgpu_spirv.c's lt_reflection_texel) */
int xgpu_vulkan_lt2_reflect_glass_ready(void);
struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_glass(struct xgpu_vulkan_image *layer, const int32_t rectangle[4],
	int anchored);
struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_glass_rects(struct xgpu_vulkan_image *layer,
	const int32_t (*rectangles)[4], uint32_t rectangle_count, const int32_t viewport[4], int anchored);
/* glass's own (shader_transparent_glass): its mirror ray's light by glass's
Fresnel added to screen (the window's colour's copy) in place; the light the
draw then reads, 0 at its glass; NULL where it cannot be */
struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_glass_own(struct xgpu_vulkan_image *layer,
	const int32_t rectangle[4], struct xgpu_vulkan_image *screen);
struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_glass_own_rects(struct xgpu_vulkan_image *layer,
	const int32_t (*rectangles)[4], uint32_t rectangle_count, const int32_t viewport[4],
	struct xgpu_vulkan_image *screen);
/* water: the same layer, one reflection ray a block of the lighting's pixel's
side, the block's ripples' spread as the lobe, no reflection scale (its cube
map is the game's sky as it is) */
struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_water(struct xgpu_vulkan_image *layer, const int32_t rectangle[4]);
/* pure-PT underwater Beer-Lambert absorption + sunlit animated caustics (lt/lt2_pt_water_under.comp)
applied to screen in place right before water reflections are traced from layer */
int xgpu_vulkan_lt2_water_under_on(void);
struct xgpu_vulkan_image *xgpu_vulkan_lt2_reflect_water_pt(struct xgpu_vulkan_image *layer,
	const int32_t rectangle[4], struct xgpu_vulkan_image *screen, struct xgpu_vulkan_image *refract_src);
/* live interactive water wake impulses (xgpu_stream.h's
XGPU_WORLD_AO_MESH_WATER_WAKES): uploaded to a 1040-byte buffer bound at
LT2_BUFFER_OWN_REFLECT during water reflection and underwater passes */
void xgpu_vulkan_lt2_reflect_water_wakes(const void *data, uint32_t count);
void xgpu_vulkan_lt2_reflect_water_wakes_shutdown(void);
/* unified RT weather state (xgpu_stream.h's XGPU_WORLD_AO_MESH_WEATHER): NULL resets to none */
void xgpu_vulkan_lt2_weather_set(const struct xgpu_world_rt_weather *weather);
int xgpu_vulkan_lt2_weather_kind(void);
int xgpu_vulkan_lt2_sky_pvs_culled(void);
int xgpu_vulkan_lt2_sun_absent(void);
/* procedural 3D volumetric explosions & refractive shockwaves (xgpu_stream.h's
XGPU_WORLD_AO_MESH_BLASTS): up to XGPU_WORLD_RT_BLASTS active blasts */
void xgpu_vulkan_lt2_blasts_set(const void *data, uint32_t count);
uint32_t xgpu_vulkan_lt2_blasts_get(struct xgpu_world_rt_blast *out);
void xgpu_vulkan_lt2_blasts_shutdown(void);
/* unified 3D emissive & volumetric effect primitives (xgpu_stream.h's
XGPU_WORLD_AO_MESH_VOL_EFFECTS): up to XGPU_WORLD_RT_VOL_EFFECTS primitives
bound at LT2_BUFFER_VOL_EFFECTS (slot 24) */
void xgpu_vulkan_lt2_vol_effects_set(const void *data, uint32_t count);
uint32_t xgpu_vulkan_lt2_vol_effects_bind(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_vol_effects_shutdown(void);
/* world-space path-traced PBR fluid blood decals (xgpu_stream.h's
XGPU_WORLD_AO_MESH_BLOOD_DECALS): up to XGPU_WORLD_RT_BLOOD_DECALS records
bound at LT2_BUFFER_BLOOD_DECALS (slot 26) */
void xgpu_vulkan_lt2_blood_decals_set(const void *data, uint32_t count);
int xgpu_vulkan_lt2_blood_active(void);
uint32_t xgpu_vulkan_lt2_blood_decals_bind(struct xgpu_vulkan_lt2_frame *frame);
void xgpu_vulkan_lt2_blood_decals_shutdown(void);
/* destroy the persistently cached acoustic bake compute pipeline (xgpu_vulkan_acoustic.c) */
void xgpu_vulkan_acoustic_shutdown(void);
/* the traced glass (lt/lt2_glass.comp): the structure's breakable panes and
their fragments (xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_GLASS), drawn into
screen (a copy of the window's colour, its format, a storage image) over
rectangle, in place, each pixel's eye ray through the window's corners
(the pre-pass's) to the opaque surface: the frame behind tinted, the glass's
mirror ray's light added. 1 drawn, 0 not (no lt2 frame in this submission,
no glass in the scene, the kernel not made) */
int xgpu_vulkan_lt2_reflect_traced_glass(struct xgpu_vulkan_image *screen, const int32_t rectangle[4],
	const int32_t corners[4]);
/* Unified Hardware SER Water & Glass Reflections (lt2.ser_pipeline Stages 5 & 6) */
int xgpu_vulkan_lt2_ser_water_ready(void);
int xgpu_vulkan_lt2_ser_glass_ready(void);
int xgpu_vulkan_lt2_ser_water_dispatch(struct xgpu_vulkan_lt2_frame *frame,
	const int32_t (*rectangles)[4], uint32_t rectangle_count,
	uint32_t block, int clear_layer, int has_wakes, int has_rain);
int xgpu_vulkan_lt2_ser_glass_dispatch(struct xgpu_vulkan_lt2_frame *frame,
	const int32_t (*rectangles)[4], uint32_t rectangle_count, const int32_t viewport[4],
	uint32_t block, int clear_layer, int own_glass, int anchored, int allow_direct_lights,
	int is_traced, int pt_mode, const float jitter_ndc[2]);
/* Host scenery / FP weapon classification (xgpu_vulkan_lt2_materials.c): returns XGPU_SCENERY_FAMILY_* and optional profile. */
uint32_t xgpu_vulkan_lt2_material_scenery(uint32_t material, uint32_t *out_profile);
/* Monotonic generation counter incremented whenever scenery material classifications refresh. */
uint32_t xgpu_vulkan_lt2_materials_scenery_gen(void);

#endif
