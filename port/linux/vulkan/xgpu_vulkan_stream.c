/*
XGPU_VULKAN_STREAM.C

The Vulkan backend as the command stream's backend table (struct
host_render_backend, port/android/host/host_render_stream.h): each record's
entry, in terms of xgpu_vulkan.h's functions, called by the render thread
in the records' order. As the Metal backend's (port/macos/xgpu_metal_stream.m),
with OpenCE's OpenGL backend's ways where the two differ: the backend these
were made to draw as.

What the records name, this file keeps: the game's render targets (by its
numbers) as images, a multisampled one's attachment beside its texture,
resolved into it (before anything reads the texture); the
mirror's segments as buffers; the vertex programs, the pipelines'
definitions and the shaders made for each (SPIR-V, port/linux/src/xgpu_spirv.c);
the vertex input of the last set_vertices. A draw's pipeline is the
pipeline's fixed-function part with the attributes its vertex shader reads,
from the streams that feed them or from the inputs' values.

The shaders depend on the draw besides the pipeline's key where the device
lacks what it needs: the unnormalized shorts read as integers (no SSCALED
vertex formats) and the border colours drawn by the shader (no custom border
colours). The stages' textures are the cache's (xgpu_vulkan_textures.c);
a stage that samples the target the draw draws into samples a copy of it; a
render target sampled with its mip levels (the game's levels drawn one by
one) samples a composite of them, the levels past them made from the last.

The VR host supplies the eyes' targets and transforms, and consumes their
images for the OpenXR layers. The enhanced dynamic lights' block and cells
are the draw set's, and their glows a pass of their own; in the VR mode's
eyes, the light each bolt scatters toward each eye. The VR mode's
effects (a pipeline whose pixel key has vr_effect: xgpu_spirv.h) sample the
scene's depth (texture 2, in a pass that writes none: xgpu_vulkan_draw's
reads_depth) and their bitmap's thickness (texture 3, baked by the texture
cache), and reconstruct the world from each view's unprojection
(xgpu_vulkan_effects.h) in their uniforms.
Anti-aliasing's passes are xgpu_vulkan_post.c's, over the target's pixels as
the record names them, in its first layer.

display.hdr (docs/hdr.md): where the core's draws can read their colour
attachment (its capabilities' color_read: the desktop's), the stream says it
draws HDR. The front end's back buffer is then RGBA16F, read where it is
drawn; a draw whose tag blends in its shader has its pipeline's blending
off and reads the pixel it draws over (xgpu_spirv.c); the tone map is a
draw in the view's pass (xgpu_vulkan_post.c), the encoding the core's, for
its swapchain.
*/

#include "host.h"
#include "host_load_trace.h"
#include "host_render_stream.h"
#include "xgpu.h"
#include "xgpu_backend.h"
#include "xgpu_dynamic_lights_world.h"
#include "xgpu_vulkan_lt_lights.h"
#include "xgpu_hdr.h"
#include "xgpu_shader.h"
#include "xgpu_spirv.h"
#include "xgpu_vulkan.h"
#include "xgpu_vulkan_rt.h"
#include "xgpu_vulkan_contact_shadows.h"
#include "xgpu_vulkan_effects.h"
#include "xgpu_vulkan_lt2_effects.h"
#include "xgpu_vulkan_lt2_lights_grid.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "xgpu_vulkan_lt2_visibility.h"
#include "xgpu_vulkan_loading.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt_sky_atmo.h"
#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_primary.h"
#include "xgpu_vulkan_dev.h"
#include "xgpu_vulkan_post.h"
#include "xgpu_vulkan_post_shaders.h"
#include "xgpu_vulkan_fsr.h"
#include "xgpu_vulkan_dlss.h"
#include "xgpu_vulkan_framegen.h"
#include "xgpu_vulkan_stream.h"
#include "xgpu_vulkan_sim_world.h"
#include "xgpu_vulkan_scenery.h"
#include "xgpu_vulkan_surface_synth.h"
#include "xgpu_vulkan_textures.h"
#include "pt/pt_cluster_pvs.h"
#ifdef HALO_VR
#include "host_vulkan_vr.h"
#endif

#include <SDL3/SDL.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (the occlusion's set, as the shaders read it) */
_Static_assert(XGPU_SPIRV_SET_OCCLUSION == XGPU_VULKAN_SET_OCCLUSION &&
	XGPU_SPIRV_BINDING_WORLD_SDF == XGPU_VULKAN_BINDING_WORLD_SDF &&
	XGPU_SPIRV_BINDING_WORLD_AO == XGPU_VULKAN_BINDING_WORLD_AO &&
	XGPU_SPIRV_BINDING_WORLD_SDF_TABLE == XGPU_VULKAN_BINDING_WORLD_SDF_TABLE &&
	XGPU_SPIRV_BINDING_WORLD_AO_SCENERY == XGPU_VULKAN_BINDING_WORLD_AO_SCENERY &&
	XGPU_SPIRV_BINDING_WORLD_AO_OBJECTS == XGPU_VULKAN_BINDING_WORLD_AO_OBJECTS,
	"display.ambient_occlusion \"world\"'s bindings");
/* (the empty light table, xgpu_vulkan.c's, as the forward receivers read a table) */
_Static_assert(XGPU_VULKAN_BINDING_LT_TABLE == XGPU_SPIRV_BINDING_LT_TABLE &&
	XGPU_VULKAN_LT_TABLE_TEXELS == XGPU_SPIRV_LT_TABLE_TEXELS && XGPU_VULKAN_LT_KIND_CLASSIC == XGPU_SPIRV_LT_KIND_CLASSIC,
	"the light table the forward receivers read");
_Static_assert(XGPU_SPIRV_SET_RT_HITS == XGPU_VULKAN_SET_RT_HITS &&
	XGPU_SPIRV_BINDING_RT_HIT_TABLE == XGPU_VULKAN_BINDING_RT_HIT_TABLE &&
	XGPU_SPIRV_BINDING_RT_HIT_TEXTURES == XGPU_VULKAN_BINDING_RT_HIT_TEXTURES, "the ray-traced scene's hit set");
/* (and its hit table as xgpu_vulkan_rt.c lays it out: the meshes' records,
four words each, then the materials') */
_Static_assert(XGPU_SPIRV_RT_HIT_MATERIALS == XGPU_STREAM_WORLD_AO_MESHES * 4u &&
	XGPU_STREAM_WORLD_AO_MESHES == XGPU_SPIRV_RT_HIT_MESHES && XGPU_WORLD_RT_TEXTURES == XGPU_SPIRV_RT_HIT_TEXTURES &&
	XGPU_WORLD_RT_MATERIAL_TRANSPARENT == XGPU_SPIRV_RT_HIT_TRANSPARENT &&
	XGPU_SPIRV_RT_HIT_EVALS == XGPU_SPIRV_RT_HIT_MATERIALS + XGPU_WORLD_RT_MATERIALS * 16u &&
	XGPU_SPIRV_RT_HIT_EVAL_FRAMES == XGPU_SPIRV_RT_HIT_EVALS + XGPU_WORLD_RT_MATERIALS * 32u &&
	XGPU_SPIRV_RT_HIT_INSTANCES == XGPU_SPIRV_RT_HIT_EVAL_FRAMES + 3u * XGPU_WORLD_RT_MATERIALS * 8u &&
	XGPU_SPIRV_RT_HIT_INSTANCE_ENTRIES == 2u * XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM &&
	XGPU_SPIRV_RT_HIT_INSTANCE_COPY == 2u * XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM + 3u * XGPU_WORLD_RT_INSTANCE_COLOUR_ENTRIES,
	"the hit table as the shaders read it");
_Static_assert(XGPU_SPIRV_RT_SKIN_GROUP == XGPU_VULKAN_RT_SKIN_GROUP, "the skinning's groups");

int xgpu_vulkan_rt_skin_shader(uint32_t **words, uint32_t *count)
{
	struct xgpu_spirv_module module;

	if (!xgpu_spirv_rt_skin(&module))
		return 0;
	*words = (uint32_t *)module.words;
	*count = (uint32_t)module.count;
	return 1;
}

void xgpu_vulkan_spirv_ray_query_proceed_first(int first)
{
	xgpu_spirv_ray_query_proceed_first(first ? TRUE : FALSE);
}

/* the mirror's segments: 4 MB of the contiguous window each */
#define MIRROR_SEGMENT_SIZE 0x400000u
#define MIRROR_SEGMENT_MAXIMUM 64
#define PROGRAM_BUCKETS 256
/* the uniforms' and constants' sizes in the ring: the draw set's ranges
(xgpu_vulkan.c draw_set_make) */
#define UNIFORMS_RANGE 2048
#define CONSTANTS_RANGE (192 * 16)

_Static_assert(sizeof(struct xgpu_spirv_uniforms) <= UNIFORMS_RANGE, "the uniforms' range");
_Static_assert(offsetof(struct xgpu_spirv_uniforms, texture_scale) == 496,
	"the stages' scales as lt/material_draw.frag reads them");
_Static_assert(offsetof(struct xgpu_spirv_uniforms, ps_c0) == 48 &&
	offsetof(struct xgpu_spirv_uniforms, fog_color) == 48 + 18 * 16 &&
	offsetof(struct xgpu_spirv_uniforms, fog_parameters) == 48 + 19 * 16,
	"the combiners' constants and the fog's as lt/material_draw.frag reads them");
_Static_assert(offsetof(struct xgpu_spirv_uniforms, material) == XGPU_SPIRV_UNIFORMS_MATERIAL,
	"the material's uniforms as lt/material_draw.frag reads them");
_Static_assert(XGPU_VULKAN_ADDRESS_REGION == XGPU_ADDRESS_REGION, "XGPU_ADDRESS_REGION's number");
_Static_assert(XGPU_VULKAN_ADDRESS_MSDF == XGPU_ADDRESS_MSDF, "XGPU_ADDRESS_MSDF's number");
_Static_assert(sizeof(struct xgpu_stream_dynamic_state) == sizeof(struct xgpu_vulkan_dynamic_state),
	"the dynamic state's layouts");
/* the stream's copies of the intermediate form's pieces are their bytes */
_Static_assert(sizeof(struct xgpu_vertex_instruction) == XGPU_STREAM_VERTEX_INSTRUCTION_SIZE, "vertex instruction");
_Static_assert(sizeof(struct xgpu_texture_stage) == XGPU_STREAM_TEXTURE_STAGE_SIZE, "texture stage");
_Static_assert(sizeof(struct xgpu_combiner_stage) == XGPU_STREAM_COMBINER_STAGE_SIZE, "combiner stage");
_Static_assert(sizeof(struct xgpu_final_combiner) == XGPU_STREAM_FINAL_COMBINER_SIZE, "final combiner");
_Static_assert(XGPU_VERTEX_PROGRAM_MAXIMUM == XGPU_STREAM_VERTEX_PROGRAM_MAXIMUM, "vertex program");

/* ---------- the interface's values (xgpu_backend.h) */

enum
{
	_primitive_points, _primitive_lines, _primitive_line_loop, _primitive_line_strip, _primitive_triangles,
	_primitive_triangle_strip, _primitive_triangle_fan,
};

enum
{
	_filter_none, _filter_point, _filter_linear, _filter_anisotropic,
};

enum
{
	_source_none, _source_texture, _source_target,
};

enum
{
	_vertex_none, _vertex_float1, _vertex_float2, _vertex_float3, _vertex_float4, _vertex_color,
	_vertex_short1, _vertex_short2, _vertex_short3, _vertex_short4,
	_vertex_normshort1, _vertex_normshort2, _vertex_normshort3, _vertex_normshort4,
	_vertex_byte1, _vertex_byte2, _vertex_byte3, _vertex_byte4, _vertex_packed3, _vertex_float2h,
};

enum
{
	_lighting_none, _lighting_model, _lighting_model_point, _lighting_environment, _lighting_model_split,
};

/* ---------- state */

/* every stage's texture looked at again (stream.textures_dirty) */
#define TEXTURES_ALL ((1u << XGPU_STREAM_TEXTURE_STAGES) - 1)

/* (debug.pass_times, the performance overlay) the graphics settings whose
passes are labeled by them (xgpu_vulkan_pass_owner): display.anti_aliasing
(FXAA, SMAA, MSAA's resolve), display.panini, display.ambient_occlusion's
pre-pass, and the frame's last pass (its composition, encoding, present) */
#define PASS_OWNER_FXAA "FXAA"
#define PASS_OWNER_SMAA "SMAA"
#define PASS_OWNER_MSAA_RESOLVE "MSAA RESOLVE"
#define PASS_OWNER_PANINI "PANINI"
#define PASS_OWNER_AO "AO"
#define PASS_OWNER_FINAL "FINAL PASS"
#define PASS_OWNER_MOTION "MOTION"
#define PASS_OWNER_VIEW_STRETCH "RENDER SCALE"

struct stream_target
{
	struct xgpu_vulkan_image *image;
	/* its multisampled attachment (samples > 1), drawn into since it was
	last resolved into image, or last resolved with its samples kept
	(target_resolve_kept: image the mean of their codes, not of their
	light) */
	struct xgpu_vulkan_image *multisampled;
	int samples, unresolved, resolved_kept;
	uint32_t width, height, layers;
	int depth, borrowed;
	/* its colour's XGPU_VULKAN_FORMAT_* (display.hdr's back buffer:
	RGBA16F, read where it is drawn) */
	uint8_t format;
	/* Layer 3 Phase 1: 1 while this RGBA16F target holds pure linear HDR
	radiance (post-RR transparents & RT glass/water before stream_tone_map) */
	uint8_t pt_linear;
	/* counts the draws and clears into it */
	uint32_t written;
	/* (a depth target) a copy of its depth for the draws that sample it
	while it is their attachment (target_depth_sampled), copied from
	image when depth_writes was depth_copied; counts its depth's writes
	(draws, clears, copies into it) */
	struct xgpu_vulkan_image *depth_copy, *depth_copied_from;
	uint32_t depth_writes, depth_copied;
	/* (a depth target) its stencil copied into depth_copy too
	(target_stencil_sampled), as it was in stencil_copied_from when
	depth_writes was stencil_copied and stencil_clears (its clears of the
	stencil) stencil_copied_clears */
	struct xgpu_vulkan_image *stencil_copy, *stencil_copied_from;
	uint32_t stencil_copied, stencil_clears, stencil_copied_clears;
	/* (a depth target) the image a clear of the game's last cleared whole
	(NULL: none), depth_writes just after it, and the depth it cleared to:
	where depth_writes is still that, the image holds that depth alone
	(prepass_prime_begin) */
	struct xgpu_vulkan_image *depth_cleared;
	uint32_t depth_cleared_writes;
	float depth_cleared_value;
	/* (a depth target) > 1.0 when populated by nearest upsampling from a
	lower-resolution render depth (scales hardware slope bias for coplanar
	transparents so angled walls never Z-fight against upsampled depth) */
	float depth_upsample_scale;
};

/* what a pipeline's shaders are made for besides its key */
struct variant
{
	uint16_t integer_attributes;
	uint8_t border[4];
	/* (light_transport: the light-transport pass on, xgpu_vulkan_lt_mode:
	the shaders made again as it is turned on or off; linear_target: Layer 3
	Phase 1 XGPU_SPIRV_LINEAR_* mode for pure linear HDR 3D transparents) */
	uint8_t foveated, light_transport, linear_target;
};

/* the most world pipelines waiting for their shaders, and the most made a
frame (after the load: never in it) */
#define WORLD_WAITING_MOST 1024
#define WORLD_MADE_A_FRAME 2
/* the longest a map's preparation waits for the effects' thicknesses its
draws asked for (a slow machine's many large bitmaps: the rest come back
in play, between frames) */
#define THICKNESS_SETTLE_SECONDS 3.0

struct stream_pipeline
{
	/* XGPU_STREAM_PIPELINE_* */
	uint8_t state;
	VkShaderModule vertex_shader, pixel_shader;
	/* the inputs its vertex shader reads */
	uint16_t inputs;
	struct variant variant;
	/* its pixel shader is a VR effect's (XGPU_SPIRV_EFFECT_*: it samples
	the scene's depth and the bitmap's thickness) */
	uint8_t effect;
	/* and a z-sprite's (xgpu_shader.h, xgpu_pixel_program_depth_stage),
	which tests the depth itself, by its fade: xgpu_spirv.c */
	uint8_t effect_tests_depth;
	/* display.hdr: its pixel shader blends in the shader, interlocked
	(interlocked): it writes its target as a storage image */
	uint8_t interlocked;
	/* display.rt_reflections: its pixel shader traces its reflection's
	texel (xgpu.h's XGPU_RT_REFLECTION_*: rt_reflection_of), 0 none */
	uint8_t rt_reflection;
	/* M6: its pixel shader lights it by the light grid in its light
	input's place (xgpu_spirv_vertex_light): the grid's sets bound */
	uint8_t lt_light;
	/* the volumetric fog: its pixel shader's fog register the light grid's
	medium (xgpu_spirv.h's lt_fog): the grid's sets bound */
	uint8_t lt_fog;
	/* the vertex constants its vertex shader reads (xgpu_spirv_module's),
	and the run of registers from the first of them to the last */
	uint64_t constants_read[3], constants_run[3];
	uint8_t constants_first, constants_end;
	/* generation of stream.pipeline_gen[id] this entry was built for (0 = unset) */
	uint32_t defined_gen;
	uint8_t defined_model;
};

struct program_entry
{
	struct program_entry *next;
	uint64_t hash;
	void *record;
};

/* where a stream's vertices are: the mirror's segment at offset, or data
(host memory, bytes of it), copied into the ring once a submission (the
range it was copied to, for the submission uploaded) */
struct vertex_source
{
	struct xgpu_vulkan_buffer *segment;
	int32_t segment_id;
	uint32_t offset;
	const void *data;
	uint32_t bytes;
	struct xgpu_vulkan_range range;
	uint64_t uploaded;
};

/* a render target's mip levels in one image (mip_composite_get) */
struct composite
{
	struct composite *next;
	uint32_t data, width, height, levels, layers;
	uint8_t format;
	struct xgpu_vulkan_image *image;
	uint32_t rendered_levels;
	uint32_t level_targets[XGPU_STREAM_MIP_LEVELS], level_written[XGPU_STREAM_MIP_LEVELS];
};

static struct
{
	struct xgpu_vulkan_capabilities capabilities;
	unsigned char *ring;
	uint32_t ring_size;
	struct stream_target **targets;
	uint32_t target_count;
	struct xgpu_vulkan_buffer *segments[MIRROR_SEGMENT_MAXIMUM];
	struct program_entry *programs[PROGRAM_BUCKETS], *lightings[PROGRAM_BUCKETS];
	struct stream_pipeline pipelines[XGPU_STREAM_PIPELINES];
	uint32_t pipeline_gen[XGPU_STREAM_PIPELINES];

	/* the draws' pipeline: its number and definition, its fixed-function
	part */
	uint32_t pipeline_id;
	const struct xgpu_stream_pipeline_define *definition;
	struct xgpu_vulkan_pipeline_description pipeline;

	/* the uniforms' inputs, and their upload (made again where an input
	changed or another submission reads them) */
	struct xgpu_stream_draw_uniforms uniforms;
	uint32_t uniforms_serial;
	int uniforms_set, uniforms_dirty;
	uint32_t uniforms_dirty_mask;
	/* (the constant depth bias the uniforms were made with) */
	float depth_bias;
	/* (the draw's fog register's function: material_fog; its twin words'
	flags: material_flags; a model draw's relief parameters for
	draw.material_view.xyz: material_is_model, material_relief) */
	float material_fog, material_flags;
	int material_is_model;
	float material_relief[3];
	/* the uniforms uploaded have the VR effects' views (effect_views: 1,
	the eyes'; 2, a flat screen's one), for
	the projection as it is; and the views, made for the projection, the
	screen conversion, the viewport, the depth range and the eyes as they
	are (effect_valid), and the conversion's uniforms they were made for */
	int uniforms_effect, effect_valid;
	float effect_unproject[4][4][4], effect_eye[4][4];
	float effect_scale[4], effect_offset[4], effect_screen_offset;
	/* (and made for a flat screen's one view: effect_views) */
	int effect_flat;
	int32_t effect_viewport[4];
	/* (F8 #8: sky_planet.frag encoded kind/flags last uploaded in material[0]) */
	uint32_t sky_planet_code;
	/* the uniforms last uploaded, as they were made (uniforms_update), and
	a flat screen's soft effect's copy of them for the first-person
	weapon's pixels (effect_first_person_uniforms: their scene's depth as
	the world's projection would have it, xgpu_stream.h's
	xgpu_depth_remap), uploaded for the serial of the first */
	struct xgpu_spirv_uniforms made;
	int made_valid, made_has_effect, made_is_sky_draw;
	uint32_t made_rt_eval_frame_at, made_visibility_counter;
	int32_t made_vr_viewport[4];
	uint32_t made_count, first_person_made;
	/* last target binding seen by targets_bind (-1 invalidated) */
	struct xgpu_vulkan_image *bound_color, *bound_depth;
	uint32_t bound_base, bound_views;
	int bound_mode;
	struct xgpu_vulkan_range first_person_range;
	uint64_t first_person_uploaded;
	float first_person_remap[2];
	/* the first-person weapon's depth line (xgpu_depth_line) in the depth
	target its draws marked with the stencil's first bit since that
	target's stencil was last cleared (first_person_depth: 0 none; the
	target's number), its pixels' projection (first_person_latch) */
	uint32_t first_person_depth;
	float first_person_line[2];
	/* (and past them the previous frame's, display.temporal_aa's: the
	192 as they are, but where a record of them sets them apart,
	xgpu_stream.h's MOTION) */
	float constants[2 * XGPU_STREAM_PREVIOUS_CONSTANTS][4];
	/* the registers set since the constants were last uploaded, and those
	that upload has (bit n of word n / 64: c[n], from c[-96]) */
	uint64_t constants_changed[3], constants_valid[3];
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_range uniforms_range, constants_range;
	uint64_t uniforms_uploaded, constants_uploaded;
	/* (both frames' registers, all 384, as uploaded for the last draw that
	read them (draw_pipeline's previous_constants): their range, in the
	submission constants_both_uploaded, 0 none; set 0 wherever a register
	of either frame is written: constants_both_changed) */
	struct xgpu_vulkan_range constants_both_range;
	uint64_t constants_both_uploaded;
	uint64_t constants_both_changed[3], constants_both_valid[3];
	/* the enhanced dynamic lights' tint, and the colour it is of */
	float tint[3], tint_from[4];
	int tint_valid;

	/* the stages as set, their samplers' border axes the shader draws, and
	what is bound for them (looked at again where a stage changed, a
	watched page was written, or a target drawn into is sampled): the
	stages to look at again (bits; TEXTURES_ALL) */
	struct host_render_texture_stage stages[XGPU_STREAM_TEXTURE_STAGES];
	uint8_t border[XGPU_STREAM_TEXTURE_STAGES];
	/* each stage's sampler, and the sampler and border axes it was made
	for (until the frame's end) */
	struct xgpu_stream_sampler sampler_from[XGPU_STREAM_TEXTURE_STAGES];
	uint8_t sampler_axes[XGPU_STREAM_TEXTURE_STAGES], sampler_valid[XGPU_STREAM_TEXTURE_STAGES];
	VkSampler sampler_made[XGPU_STREAM_TEXTURE_STAGES];
	unsigned int textures_dirty;
	int feedback_bound;
	uint32_t textures_serial;
	struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES];
	/* the copy of a target drawn into that a draw samples: of which
	target, as of which of its draws */
	struct xgpu_vulkan_image *feedback;
	uint32_t feedback_target, feedback_written;
	/* texture 0's thickness, for the VR effects (effect_textures), and the
	stage, the watched pages' serial and the texture cache's thickness epoch
	it was looked up for (it is looked up again once any changes: the
	texture another, or read again, or the image destroyed: its texture let
	go of, which may come back for the same stage and serial) */
	struct xgpu_vulkan_image *thickness;
	int thickness_known;
	struct xgpu_stream_texture_stage thickness_stage;
	uint32_t thickness_serial, thickness_epoch;
	struct composite *composites;

	/* the vertex input: each input's attribute, the streams, the inputs'
	values; streamed data's guest addresses, copied into the ring for a
	submission at its first draw */
	struct xgpu_vulkan_attribute attributes[16];
	struct xgpu_stream_vertex_element elements[16];
	uint32_t element_count;
	int element_scaled_shorts;
	uint16_t strides[16];
	uint16_t integer_attributes;
	uint32_t present;
	struct vertex_source streams[16];
	float constant_attributes[16][4];

	uint32_t color, depth, samples;
	uint32_t views, base;
	int hud_group;
	uint32_t back_buffer;
	/* display.hdr: the frames are HDR (stream_hdr) */
	int hdr_active;
	int preparing, prepared, lt_prepared;
	int pt_lean_prepared;
	uint32_t pt_wait_lattice_frames;
	uint64_t prepare_pipelines, prepare_skipped;
	/* the dynamic lights' glows' shaders for 1, 2 and 4 layers
	(halo_shaders) */
	VkShaderModule halo_vertex[3], halo_pixel[3];
	int halo_failed[3];
	int trace_preparing, trace_pipeline_descriptions, trace_frames;
	struct xgpu_vulkan_statistics trace_statistics;
	struct xgpu_vulkan_texture_statistics trace_textures;
	/* (debug.load_trace: the textures made in the frames after a map's
	preparation, until these are drawn: textures it left to play) */
	struct xgpu_vulkan_texture_statistics after_textures;
	uint32_t after_frames;
	double trace_seconds[4];
	uint64_t trace_counts[4];
	uint32_t pipeline_misses;
	/* (the ray-traced lighting: a world pipeline's or a twin's draw made and waited for
	now, not drawn apart: draw_input, prepass_draw) */
	int world_now, wait_world;
	/* the depth targets' copies made for the draws that sample them
	(target_depth_sampled), for the statistics */
	uint32_t depth_copies;
	/* display.ambient_occlusion "world": each pipeline's definition as last
	bound, and its stand-in (0 none: PIPELINE_STAND_IN), which draws until
	its own is made (prepared only where its own cannot be); the pipelines whose
	shaders wait to be made after the load (and in which variant, and
	whether the window's motion's: motion.entries') */
	const struct xgpu_stream_pipeline_define *definitions[XGPU_STREAM_PIPELINES];
	uint16_t stand_ins[XGPU_STREAM_PIPELINES];
	struct
	{
		uint16_t id;
		struct variant variant;
		uint8_t motion;
	} world_waiting[WORLD_WAITING_MOST];
	uint32_t world_waiting_count;
	/* the debugging settings (xgpu_vulkan_stream_debug): the statistics
	logged, the folder the shader modules are written into (NULL: none) */
	int statistics;
	const char *shader_folder;
	/* Layer 3 Phase 1: 1 between pure-linear DLSS-RR upscale and stream_tone_map */
	int pt_linear_3d;
} stream;

/* Layer 3 Phase 1: separate pipeline cache for pure-linear 3D transparent draws so
 * pipelines shared with classic/prepass or post-tonemap sRGB HUD never evict each other. */
static struct
{
	struct stream_pipeline *entries;
	struct xgpu_stream_pipeline_define *definitions;
	int prepare_variant;
} pt_linear;

static int pt_linear_tables(void)
{
	if (pt_linear.entries)
		return 1;
	pt_linear.entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*pt_linear.entries));
	pt_linear.definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*pt_linear.definitions));
	if (pt_linear.entries && pt_linear.definitions)
		return 1;
	free(pt_linear.entries);
	free(pt_linear.definitions);
	pt_linear.entries = NULL;
	pt_linear.definitions = NULL;
	return 0;
}

/* display.ambient_occlusion "world" found once a pixel (xgpu_stream.h's
WORLD_AO_PREPASS): the pre-pass is drawing (into inputs and depth, its own
targets of the window's target's size); each pipeline's twin, made of its
definition (xgpu_stream_world_ao_twin) and its shaders when first drawn, a
few a frame, or as a map is prepared (twins: its draws are the pre-pass's
in play, XGPU_WORLD_AO_PREPASS_TWINS); the occlusion, and the pass's
shaders, sampler and pipeline's description */
#define WORLD_AO_TWINS_A_FRAME 4
static struct
{
	int active, failed, twins;
	uint32_t width, height, twins_made;
	struct xgpu_vulkan_image *inputs, *depth, *pixels, *guides;
	/* the previous pass's occlusion (the history the next reprojects:
	the two in turn), and the cascades' linear sampler */
	struct xgpu_vulkan_image *history;
	VkSampler linear;
	struct xgpu_stream_pipeline_define *definitions;
	struct stream_pipeline *entries;
	/* (draw_pipeline: the twin's entry drawn with, in place of the
	pipeline's own) */
	struct stream_pipeline *drawing;
	/* (the ray-traced lighting: the twin made, or drawn, writes its motion into the
	guides, xgpu_spirv.h's C1: its vertex shader run on the frame before's
	registers too, the 384 uploaded for it) */
	int motion_making, motion_drawing;
	VkShaderModule shaders[2];
	VkSampler sampler;
	struct xgpu_vulkan_pipeline_description pass;
	/* display.ambient_occlusion "ray_traced": the pass's pixel shader and
	pipeline with ray queries, where the device has them (0: none) */
	VkShaderModule rays_shader;
	struct xgpu_vulkan_pipeline_description rays;
	int rays_drawn;
	/* (and its filter, what the surfaces read in its place: the rays'
	occlusion averaged over the 3x3 texels of the same surface, #1429;
	xgpu_spirv.h's XGPU_SPIRV_WORLD_AO_FILTER) */
	VkShaderModule filter_shader;
	struct xgpu_vulkan_pipeline_description filter;
	struct xgpu_vulkan_image *filtered;
	int filter_said;
	/* (the history's texels the rays' pass's, which hold their length:
	xgpu_spirv.c's world_ao_history_pack; the other pass reads only its
	own) and the objects changed this frame (xgpu_vulkan_rt_ao_changes) */
	int history_rays;
	const float (*changes)[4];
	int change_count;
	/* the window's depth target the pre-pass began from (its depth copied
	into the pre-pass's at the BEGIN of a walk played twice), whose depth
	the pre-pass's is copied back into at the END: prepass_prime_begin (0:
	none, the pre-pass's depth cleared as before) */
	uint32_t primed_depth;
	int primed_logged;
	/* direct window depth+stencil in Pass 1 (no prepass_prime copy): whether
	active for this view, window depth_writes at END, whether a later depth
	write snapshotted depth->image into prepass.depth for lt2_motion_resolve,
	and count of Pass-1 events requiring Pass-2 walk_replay */
	int direct_depth;
	uint64_t end_depth_writes;
	int motion_depth_snapshotted;
	uint32_t replay_needed;
	uint32_t begin_color, begin_depth, begin_samples, begin_views, begin_base;
	int begin_hud_group;
	/* (the ray-traced lighting: the pre-pass's draws' screen conversion, the last one's
	(the window's: c[-38], c[-37], the uniforms' viewport scale and offset,
	which has the jitter, and screen offset, and the viewport), which the
	light pass's camera is made the raster's by (xgpu_vulkan_lt_drawn)) */
	int drawn_set;
	float drawn_conversion[2][4], drawn_scale[4], drawn_offset[4], drawn_screen_offset;
	int32_t drawn_viewport[4];
	/* Stage 3 primary-ray / visbuf world + FP camera state */
	float begin_camera[4][4];
	int begin_camera_valid;
	float world_depth_line[2];
	float world_depth_range[2];
	float world_to_clip[4][4];
	float prev_world_to_clip[4][4];
	int32_t prev_world_viewport[4];
	int world_camera_captured;
	int prev_world_camera_valid;
	float fp_world_to_clip[4][4];
	float fp_prev_world_to_clip[4][4];
	float fp_depth_range[2];
	int32_t prev_fp_viewport[4];
	int fp_camera_captured;
	int fp_prev_camera_valid;
	int fp_d3d8_drawn;
	int primary_drawn;
	uint32_t structure_mesh;
	/* Wave 64: prepass.inputs & prepass.guides aliased onto Wavefront PT's di_surf & wf_mat */
	int inputs_aliased;
	int pt_native;
	int pt_wait_lattice;
} prepass;

/* whether a window of this frame was one of the loading screen's hold for
lt2's bake, its light left out (xgpu_vulkan_lt2_held): never to be shown */
static int lt2_held_frame;

/* a draw's kind in the material pass (its uniforms' material[2], the
game's halo_world_rt_material_draw): a structure's material draw (the
texture pass's), a model's, the first-person weapon's, and a structure's
lightmap pass whose surface the material pass draws (its twin the
material draw's) */
enum { MATERIAL_KIND_STRUCTURE, MATERIAL_KIND_MODEL, MATERIAL_KIND_FIRST_PERSON, MATERIAL_KIND_LIGHTMAP };
#define MATERIAL_KIND() ((int)(stream.uniforms.material[2] + 0.5f))
#define MATERIAL_TAGGED() (sky.category != SKY_CATEGORY && sky.category != SKY_LIGHT_CATEGORY && \
	stream.uniforms.material[0] >= 0.5f)

/* (lt/material_draw.frag's MATERIAL_FLAG_*: material_flags) */
#define MATERIAL_FLAG_NORMAL_MAP 1u
#define MATERIAL_FLAG_ORM_MAP 2u
#define MATERIAL_FLAG_PER_PIXEL 4u
#define MATERIAL_FLAG_CUBE 8u
#define MATERIAL_FLAG_INPUTS 16u
#define MATERIAL_FLAG_OCCLUDER 32u
#define MATERIAL_FLAG_PT 64u
#define MATERIAL_FLAG_NO_FOG 128u
/* (a model's alpha test, its program's D3DCMP_* function, in bits 8-11) */
#define MATERIAL_ALPHA_SHIFT 8
/* Track 4: GPU-synthesized physical PBR normal + ORM maps */
#define MATERIAL_FLAG_SYNTH_PBR 4096u

/* the engine's material pass (~/dev/rt2-material-pass.md, M1b), with the
light-transport pass: the structure's texture pass drawn again in the
pre-pass (the game's structure_render_materials), each draw with its
material (its uniforms' material[0]), drawn by its own vertex program (lit
as the structure's, so it hands on the world's frame too) and
lt/material_draw.frag into the material's targets (the diffuse albedo, the
specular albedo at the view, the emission: RGBA16F, the window's size) over
the pre-pass's depth, equal; cleared at the pre-pass's first material
draw (drawn: this frame's), the pre-pass's own targets bound again for any
twin after (bound) and at its end. Each pipeline's entry and definition its
own (the texture pass's, lit as the structure); drawing the entry being
drawn (draw_pipeline) */
static struct
{
	/* (the diffuse albedo, the specular albedo, the emission; and a
	model's fog, M3: lt/material_draw.frag's fog, which the compose applies,
	xgpu_vulkan_stream_material_fog) */
	struct xgpu_vulkan_image *targets[4];
	struct stream_pipeline *entries;
	struct xgpu_stream_pipeline_define *definitions;
	struct stream_pipeline *drawing;
	VkShaderModule fragment;
	int bound, drawn, cleared, failed, logged;
	/* HALO_LT_MATERIAL_CHECK=1 (checking; ~/dev/rt2-material-pass.md, M1's
	gate): each material draw drawn again as the game's own texture pass
	(its definition and pixel shader, the combiners Halo set: classic's
	operands T and M), unblended into check[1], beside the evaluation's T
	and M (lt/material_draw.frag's fourth output) in check[0]; each draw's
	entry of the classic's, and the one being drawn (draw_pipeline); -1 the
	setting not read yet */
	int check;
	unsigned check_generation;
	/* (and each pixel's class, check_images[2]: 0.25 the structure's, 0.5 a
	model's, 0.75 the first-person weapon's; 0 none: the check's coverage;
	its gba the evaluation's self-illumination S, the structure's. And
	classic's S, check_images[3]: the lightmap pass as the game's own, its
	lightmap black, material_illumination_check, from black: a 1x1 of 0) */
	struct xgpu_vulkan_image *check_images[4], *black;
	int check_black;
	struct stream_pipeline *check_entries, *check_drawing;
	struct xgpu_stream_pipeline_define *check_definitions;
	/* (a model's fragment shader, M2: lt/material_draw.frag's MODEL; opaque Early-Z variants
	without discard for non-alpha-tested BSP & model draws; the one the draw being made takes) */
	VkShaderModule fragment_model, fragment_opaque, fragment_model_opaque, fragment_drawn;
	/* (the two with the check's outputs, lt/material_draw.frag's CHECK:
	checking, the attachments at 6 and 7 bound; and whether the pipelines
	made were made checking, check_made) */
	VkShaderModule fragment_check, fragment_model_check;
	int check_made;
	/* the light pass's inputs and guides as the material draws write them
	(lt/material_draw.frag's inputs and guides: RGBA32Uint, the pre-pass's
	size), beside the twins' (HALO_LT_MATERIAL_CHECK compares them word for
	word: material_words_check); its pipelines made with the motion
	(making), and the flags of the twin words of the draw being drawn
	(material_flags: lt/material_draw.frag's MATERIAL_FLAG_*, the draw
	uniforms' material[7]) */
	struct xgpu_vulkan_image *words[2];
	int making;
	float flags;
	/* (a model draw's host-side relief parameters passed via draw.material_view.xyz:
	parallax, relief_bump, relief_ao; structure draws leave material_view.xyz as view_axis) */
	int is_model;
	float relief[3];
	/* the material draws in their twins' place (the light pass on, not
	checking): their inputs and guides the pre-pass's own, their depth
	written with their twins' function (depth_function: the lightmap pass's,
	or an occluder's strictly nearer), the surfaces' lightmap passes and
	the models' twins not drawn (draw_input); checking, the twins drawn and
	the material draws' words beside them (material.words) */
	int replaces;
	uint8_t depth_function, depth_write;
	/* (M3) the view's structure composed (the light applied once: the
	pre-pass's end, xgpu_vulkan_lt_compose), so that the walk leaves out the
	passes whose light it applied (compose_skips); where it could not be,
	an error that fails the run (xgpu_vulkan_fail) */
	int composed;
	/* (M7) the view's structure is the material pass's (the light pass
	on, not checking: the pre-pass's end tried the compose), whether or not
	it was composed: the walk leaves out the passes the compose lights and
	draws the models it lights without their colour all the same, so that
	it draws no pipeline the map's preparation left out (a view not
	composed: an error that fails the run, never the classic passes) */
	int owned;
	int pt_wait_lattice;
	/* Pre-PT deferred decals: defer xgpu_vulkan_lt_draw() + compose past
	DECAL_CATEGORY_* so decals update diffuse/emission/decal.light before
	PT traces and fused compose runs once, eliminating decal_compose_again(). */
	int pt_deferred;
	struct
	{
		struct xgpu_world_ao_pass lt_pass;
		uint32_t color_id;
		struct xgpu_vulkan_image *color_image;
		uint8_t color_format;
		int32_t full[4];
		int clear_sky;
	} pt_snap;
	struct
	{
		struct xgpu_stream_visibility_rays record;
		uint32_t counter;
	} pt_vis[64];
	uint32_t pt_vis_count;
	/* (M3) the view's colour target while another's draws come between
	its own (a transparent's copy of the window for its refraction, water's:
	set_targets away and back): the view's composed and owned, given back
	when its colour is the target again (stream_set_targets) */
	uint32_t away_color;
	int away, away_composed, away_owned;
	/* (M3) a surface the compose cannot light, in a composed view: one
	that reads the world's light but has no material (compose_unlit),
	said as an error once per material, or per pipeline where untagged */
	uint8_t *unlit_said;
	/* (M3) a model's draw in a composed view drawn without its colour
	(compose_model): its depth, stencil (the first-person weapon's mark) and
	motion as ever, its colour the compose's */
	int masking;
	/* the window's depth target the walk is played over, the pre-pass's
	depth and stencil copied into it at the pre-pass's end
	(prepass_prime_end), and its image then; 0 none (another pre-pass begun,
	its depth cleared, the frame ended). A model's masking draw over it is
	left out where nothing it writes is read (masking_left_out) */
	uint32_t walk_depth;
	struct xgpu_vulkan_image *walk_depth_image;
	/* the pre-pass's model draws in the material draw's place (draw_input),
	in order, each one's material draw drawn or not (a bit each: models_drawn,
	room for models_room); the walk played again from its BEGIN plays the
	same draws in the same order (models_walked: the next one's place), so
	that a masking draw is left out only where its material draw was drawn
	(recorded: set by draw_pipeline as a material draw is recorded) */
	uint8_t *models_drawn;
	uint32_t models_seen, models_walked, models_room;
	int recorded;
	int prepass_motion_ready;
	uint32_t models_motion_skipped;
	/* HALO_LT_MASKING_DRAWN=1: every masking draw drawn, as before (-1 not
	read yet) */
	int masking_drawn;
	/* (a structure's material draw: its bump map, read as its lightmap
	pass's stage 0 reads it (the texture pass's stage 0 sampler, the same
	states: rasterizer_xbox_environment.c), at lt/material_draw.frag's
	bump_map) */
	struct xgpu_vulkan_image *bump;
	/* (... and its self-illumination map, read as the lightmap pass's stage
	1 reads it: the same states as stage 0 but its filtering, which its
	unfiltered flag makes point (rasterizer_xbox_environment.c's
	_lightmap_draw), at lt/material_draw.frag's illumination_map) */
	struct xgpu_vulkan_image *illumination;
	int illumination_point;
	VkSampler synth_sampler;
	/* (HALO_LT_MATERIAL_CHECK_REPORT: this frame's twins with inputs of
	draws without a material, by pipeline: draws, and the pipeline's
	lighting and occlusion's light, the report's list of the surfaces the
	material pass does not evaluate) */
	uint32_t *untagged;
	/* (and each structure material's draws this frame: its lightmap
	passes' twins with inputs, as occluders, none; its material draws) */
	uint32_t (*counted)[4];
} material = { .check = -1, .masking_drawn = -1 };
static int fog_screen_depth_cleared;

/* Forward glass's own reflections (xgpu.h's XGPU_RT_REFLECTION_GLASS), with
the ray-traced lighting: a glass draw's reflection is its own mirror ray's,
traced from its own surface, not the reflection of the opaque surface
behind it. Just before each such draw (glass_trace): its layer's variant
(xgpu_spirv_options' glass_layer: the same draw, its vertex program, depth
test and coverage, into layer, RGBA32Uint, cleared first: its world point
and the vector texture 3 is looked up by) over the window's depth; the
lt2's mirror rays from it (xgpu_vulkan_lt2_reflect_glass) into light
(RGBA16F, the window's size), which the
occlusion sets name (xgpu_vulkan_lt_glass_set); then the draw, whose
reflection stage reads light at its pixel (xgpu_spirv.c's
lt_reflection_texel). The layer's variant's entries and definitions (each
pipeline's, made with the map's preparation), the one being drawn
(draw_pipeline) and made (pipeline_shaders); the pre-pass's window corners
(the kernel's) */
static struct
{
	struct stream_pipeline *entries;
	struct xgpu_stream_pipeline_define *definitions;
	struct stream_pipeline *drawing;
	int making, said;
	struct xgpu_vulkan_image *layer, *cube_ratio;
	int32_t corners[4];
	/* (lt2's: the layer known all clear in the submission clean_serial,
	every texel a draw wrote since taken and cleared by lt2's kernel) */
	int clean;
	uint64_t clean_serial;
} glass;

/* The ray-traced glass (the structure's breakable panes and their fragments:
xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_GLASS, which the game draws no
raster glass for), once a view as its queued transparents begin
(traced_glass): the window's colour copied into screen (its format, a
storage image), lt2's kernel over it in place (xgpu_vulkan_lt2_reflect_
traced_glass), and copied back. said: its first draw told, or why none */
#define TRACED_GLASS_CATEGORY 22u
static struct
{
	struct xgpu_vulkan_image *screen;
	int said;
} traced;

/* The level's water's refraction with the ray-traced lighting (xgpu.h's
XGPU_RT_REFLECTION_REFRACTION, rasterizer_xbox_water.c's
rasterizer_water_refraction): just before its pass, the window's colour
copied into screen (its format and size) and its depth into the depth
target's copy (target_depth_sampled), bound at the pass's textures 1 and
2, which its stages leave free (two dot products: xgpu_spirv.c's
water_refraction); the pass drawn unblended, its colour the screen's at the
bent point. said: its first draw told */
#define REFRACTION_SCREEN_BINDING 1
#define REFRACTION_DEPTH_BINDING 2
#define UNIFORMS_REFRACTION 3
static struct
{
	struct xgpu_vulkan_image *screen, *copied_from;
	uint64_t copied_serial;
	uint32_t copied_written;
	int said;
} refraction;
static struct xgpu_vulkan_image *refraction_screen_copy_rect(struct xgpu_vulkan_image *src,
	const struct xgpu_vulkan_image_description *size, const int32_t rectangle[4]);
static int refraction_textures(struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES]);

/* The visible sky, the scene's sky light, with the light pass (lt/sky.frag,
xgpu_vulkan_lt_sky.c): each draw of the sky (the game's category
_rasterizer_profile_model_sky: render_sky.c's model, about the camera) is
drawn again into the six faces of a cube about the camera, side by side in
atlas (3 x 2 faces of SKY_FACE texels, the window's colour format, over
its own depth). Each face is the draw's own pipeline, textures and
uniforms; only its view (c[-96] to c[-93]) is the face's: the game's view
turned to the face's axes, its clip depth row the game's (sky_face_views).
Cleared at a frame's first sky draw (frame counts the frames, cleared_frame
the last one cleared). basis: each face's right, up and forward in the world (the kernel
looks a direction up by them) */
#define SKY_FACE 1024
/* (rasterizer.h's _rasterizer_profile_model_sky: CATEGORY's value) */
#define SKY_CATEGORY 1u
/* (halo_linux_source_fixups.h's HALO_TIMING_SKY_LIGHT: the sky drawn for
the light alone, where the view sees none; captured, never drawn to the
screen: draw_input) */
#define SKY_LIGHT_CATEGORY 30u
/* Track 2 sky part role bits in draw_material[0] (matching sky_planets.h) */
#define SKY_PART_ROLE_SCENERY   0u
#define SKY_PART_ROLE_CELESTIAL 1u
#define SKY_PART_ROLE_STARS     2u
#define SKY_PART_ROLE_DOME      3u
#define SKY_PART_ROLE_CLOUD     4u
#define SKY_PART_ROLE_SHIFT     11u
#define SKY_PART_ROLE_MAGIC     (1u << 22u)
static struct
{
	struct xgpu_vulkan_image *atlas, *depth;
	/* Track 2 preserved sky layers (RGBA16F, cleared to (0,0,0,1) transmittance T_bg=1):
	   celestial = Halo Ring / Threshold / Basis / Stars (behind atmosphere & clouds),
	   scenery   = Covenant cruisers / Pillar of Autumn / distant islands/mountains (in front) */
	struct xgpu_vulkan_image *celestial, *scenery, *layer_target;
	unsigned long celestial_cleared_frame, scenery_cleared_frame;
	int layer_has_celestial, layer_has_scenery, layer_preparing;
	int capturing, said, deferred, early_z;
	uint32_t category;
	unsigned long frame, cleared_frame;
	float basis[6][3][3];
	/* (a sky drawn into a window this frame, and that window's colour:
	draw_input, xgpu_vulkan_lt_compose_clear) */
	int window_drawn;
	uint32_t window_color;
	/* (F8 #8: 4K procedural atmospheric sky planets & moons, lt/sky_planet.frag;
	baked once into cached mipmapped 2D RGBA16F textures so runtime sky costs 1 tex fetch) */
#define SKY_PLANET_CACHE_SIZE 16
	struct
	{
		uint32_t code_key;
		struct xgpu_vulkan_image *src_image;
		float params[7]; /* material[1..3], material_view[0..3] */
		struct xgpu_vulkan_image *baked;
		unsigned long used_frame;
	} planet_cache[SKY_PLANET_CACHE_SIZE];
	struct stream_pipeline *planet_entries;
	VkShaderModule planet_fragment, planet_bake_fragment, planet_sample_fragment, planet_bake_vertex;
	VkSampler planet_sampler;
	unsigned planet_generation, planet_reloads;
	uint64_t planet_map_gen;
	int planet_failed;
} sky = { .category = XGPU_STREAM_CATEGORY_NONE };

static void sky_planet_cache_clear(void)
{
	int i;

	for (i = 0; i < SKY_PLANET_CACHE_SIZE; i++)
	{
		if (sky.planet_cache[i].baked)
		{
			xgpu_vulkan_image_destroy(sky.planet_cache[i].baked);
			sky.planet_cache[i].baked = NULL;
		}
		sky.planet_cache[i].src_image = NULL;
		sky.planet_cache[i].code_key = 0;
		sky.planet_cache[i].used_frame = 0;
	}
}

static int sky_planet_ready(void)
{
	unsigned gen = xgpu_vulkan_lt_kernels_generation();
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();

	if (sky.planet_entries && (sky.planet_generation != gen || sky.planet_reloads != reloads))
	{
		memset(sky.planet_entries, 0, XGPU_STREAM_PIPELINES * sizeof(*sky.planet_entries));
		sky.planet_fragment = VK_NULL_HANDLE;
		sky.planet_bake_fragment = VK_NULL_HANDLE;
		sky.planet_sample_fragment = VK_NULL_HANDLE;
		sky.planet_bake_vertex = VK_NULL_HANDLE;
		sky.planet_sampler = VK_NULL_HANDLE;
		sky_planet_cache_clear();
		sky.planet_failed = 0;
	}
	if (sky.planet_failed)
		return 0;
	if (!sky.planet_entries)
		sky.planet_entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*sky.planet_entries));
	if (!sky.planet_fragment)
	{
		sky.planet_fragment = xgpu_vulkan_lt_kernel("sky_planet.frag");
		sky.planet_bake_fragment = xgpu_vulkan_lt_kernel("sky_planet_bake.frag");
		sky.planet_sample_fragment = xgpu_vulkan_lt_kernel("sky_planet_sample.frag");
		sky.planet_bake_vertex = xgpu_vulkan_lt_kernel("e1.vert");
		sky.planet_generation = gen;
		sky.planet_reloads = reloads;
	}
	if (!sky.planet_entries || !sky.planet_fragment)
	{
		free(sky.planet_entries);
		sky.planet_entries = NULL;
		sky.planet_failed = 1;
		return 0;
	}
	return 1;
}

/* The ray-traced lighting's deferred decals (~/dev/rt2-rt-audit.md, group
C): in a view the compose lit, each of the level's decals (the game's
categories _rasterizer_profile_environment_decals_light, _alpha_tested,
_primary and _secondary: DECAL_CATEGORY_*) is drawn into the material
pass's targets by its own blend (xgpu_spirv.h's XGPU_SPIRV_DECAL_*: its
pipeline's variant, xgpu_spirv_options' decal_gbuffer), so the compose
lights it by the surface's light and the denoisers' guides have it, in
place of its colour over the lit picture. The attachments: the diffuse
albedo, the emission (the second), the specular albedo and the decals'
light (light, RGBA16F, the window's size: the light layer's light, a 1 in
alpha where a decal drew; cleared before the compose, which adds it). The
compose is drawn again at the decals' pixels alone once their categories
end (pending, decal_compose_again), into the window it drew (color,
format, rectangle, pass). Each pipeline's variants (entries, definitions:
[0] after the diffuse texture pass, [1] before it) made with the map's
preparation (a draw whose pixel shader is the game's decal shader,
decal_shader) and the one being drawn or made (drawing, making: its blend
mode). A min or max decal (not affine) is drawn as before */
#define DECAL_CATEGORY_LIGHT 6u
#define DECAL_CATEGORY_ALPHA_TESTED 7u
#define DECAL_CATEGORY_TEXTURES 8u
#define DECAL_CATEGORY_PRIMARY 9u
#define DECAL_CATEGORY_SECONDARY 10u
#define LENS_FLARE_OCCLUSION_SUBMIT_CATEGORY 23u
static void pt_deferred_flush(void);
static struct
{
	struct stream_pipeline *entries[2], *blood_entries[2];
	struct xgpu_stream_pipeline_define *definitions[2], *blood_definitions[2];
	struct stream_pipeline *drawing;
	VkShaderModule blood_fragment;
	unsigned blood_generation, blood_reloads;
	int blood_failed, blood_drawing;
	int making, under, pending, cleared, said;
	/* (depth: the window's depth the decal being drawn is tested against,
	which targets_bind binds with the material pass's targets; run: those
	targets left bound after a decal for the next one, so a run of decals
	is one pass, not one each: decal_run_end) */
	int run;
	struct xgpu_vulkan_image *light, *color, *depth;
	uint8_t format;
	int32_t rectangle[4];
	struct xgpu_world_ao_pass pass;
} decal;

/* display.temporal_aa's motion (xgpu_stream.h's MOTION): on once a record
has come (the previous registers kept from then on); a window's objects
drawing their motion (objects) into the objects' image (RGBA32F: the
motion, the depth, 1 where drawn) beside its target's; each pipeline's
variant that writes it (its shaders xgpu_spirv_options' motion), made as
first drawn; the window's motion resolved (RGBA16F, the target's size:
for the technique), and the passes' shaders and sampler */
/* (a map prepared with it on: its objects' draws, whose variants are made
with the rest, preparing; the variant made now, prepare_variant) */
static struct
{
	int on, objects, making, failed, reset, preparing, prepare_variant;
	/* lazy 4K RGBA32F motion.drawn clear: deferred in XGPU_MOTION_OBJECTS_BEGIN
	until the first unskipped motion-writing draw in draw_pipeline */
	int drawn_dirty, drawn_written;
	struct xgpu_vulkan_image *drawn_target_image;
	uint32_t drawn_width, drawn_height;
	/* (the last resolve's jitter, in the target's pixels: DLSS Ray
	Reconstruction's at the tone map, where no technique took the view) */
	float jitter[2];
	/* (... and its reprojection: display.frame_generation's camera) */
	float reproject[4][4];
	struct xgpu_vulkan_image *drawn, *motion, *zero;
	struct stream_pipeline *entries;
	struct xgpu_stream_pipeline_define *definitions;
	VkShaderModule vertex, resolve, view, resolve_lt2;
	unsigned resolve_lt2_gen, resolve_lt2_reloads;
	int resolve_lt2_failed;
	VkSampler sampler;
} motion;

static double preparation_start(void)
{
	return stream.trace_preparing ? host_load_trace_clock(CLOCK_MONOTONIC) : -1.0;
}

static void preparation_end(int stage, double started)
{
	double finished;

	if (started < 0.0)
		return;
	finished = host_load_trace_clock(CLOCK_MONOTONIC);
	if (finished >= started)
	{
		stream.trace_seconds[stage] += finished - started;
		stream.trace_counts[stage]++;
	}
}

/* ---------- vertex programs and lightings, by their hash */

static struct program_entry *program_find(struct program_entry **buckets, uint64_t hash)
{
	struct program_entry *entry;

	for (entry = buckets[hash % PROGRAM_BUCKETS]; entry; entry = entry->next)
	{
		if (entry->hash == hash)
			return entry;
	}
	return NULL;
}

static void program_keep(struct program_entry **buckets, uint64_t hash, const void *record, size_t size)
{
	struct program_entry *entry = program_find(buckets, hash);
	void *copy = malloc(size);

	if (!copy)
		return;
	memcpy(copy, record, size);
	if (!entry)
	{
		entry = calloc(1, sizeof(*entry));
		if (!entry)
		{
			free(copy);
			return;
		}
		entry->hash = hash;
		entry->next = buckets[hash % PROGRAM_BUCKETS];
		buckets[hash % PROGRAM_BUCKETS] = entry;
	}
	free(entry->record);
	entry->record = copy;
}

/* ---------- incremental shadow uniform dirty bits & draw coalescer */

enum
{
	UNIFORMS_DIRTY_BASE = 1u << 0,
	UNIFORMS_DIRTY_MATERIAL = 1u << 1,
	UNIFORMS_DIRTY_DEPTH_BIAS = 1u << 2,
	UNIFORMS_DIRTY_BLEND = 1u << 3,
	UNIFORMS_DIRTY_SAMPLERS = 1u << 4,
	UNIFORMS_DIRTY_LIGHTS = 1u << 5,
	UNIFORMS_DIRTY_VR = 1u << 6,
	UNIFORMS_DIRTY_VISIBILITY = 1u << 7,
	UNIFORMS_DIRTY_EFFECT = 1u << 8,
	UNIFORMS_DIRTY_ALL = 0x1ffu
};

/* stream-level adjacent indexed-draw coalescer (HALO_DRAW_COALESCE, default 1) */
struct coalesced_draw
{
	int active;
	uint64_t serial;
	struct xgpu_vulkan_draw draw;
	struct xgpu_vulkan_dynamic_state dynamic;
};

static struct coalesced_draw coalesced;

static int draw_coalesce_enabled(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *env = getenv("HALO_DRAW_COALESCE");

		enabled = !env || !*env || strcmp(env, "0") != 0;
	}
	return enabled;
}

static void coalesced_draw_flush(void)
{
	if (!coalesced.active)
		return;
	coalesced.active = 0;
	coalesced.draw.dynamic = &coalesced.dynamic;
	xgpu_vulkan_draw(&coalesced.draw);
}

static void glass_batch_flush(void);

/* flush any pending coalesced draw before uploading to the ring so a ring-wrap
submission can never split a pending draw from its submission's ring ranges */
static void *stream_upload(uint32_t size, uint32_t alignment, struct xgpu_vulkan_range *range)
{
	coalesced_draw_flush();
	return xgpu_vulkan_upload(size, alignment, range);
}

/* ---------- targets */

static struct stream_target *target_get(uint32_t number)
{
	return number && number < stream.target_count ? stream.targets[number] : NULL;
}

static struct xgpu_vulkan_image *target_image(uint32_t number)
{
	struct stream_target *target = target_get(number);

	return target ? target->image : NULL;
}

/* Deferred window-begin full-target clear for Mode 2 VisBuf PT:
   In Mode 2 VisBuf PT, _rasterizer_window_begin() clears (render_primary, depth, stencil)
   immediately before XGPU_WORLD_AO_PREPASS_BEGIN clears depth+stencil again and before
   VisBuf + lt2_sky_compose.comp + wf_compose overwrite 100% of render_primary. Deferring
   the clear lets PREPASS_BEGIN absorb the depth+stencil clear, lets a non-atmo sky draw
   fuse color LOAD_OP_CLEAR into its own pass, and lets physical-sky PT compose discard
   the color clear altogether. Every reader/writer flushes any still-pending part first. */
static struct
{
	int active;
	int has_color, has_depth;
	uint32_t color_id, depth_id;
	struct xgpu_vulkan_image *color_image, *depth_image;
	uint32_t width, height;
	float color[4];
	float depth;
	uint32_t stencil;
} pending_clear;

static void pending_clear_flush(int do_color, int do_depth, int on_current_targets);

/* a multisampled target's pixels drawn since, into its texture: a view
drawn to its end (the frame's, the post passes', a readback), each pixel
the mean of its samples' light, which its samples are each made
(xgpu_vulkan_image_resolve) */
static void target_resolve(struct stream_target *target)
{
	if (!target || !target->multisampled || (!target->unresolved && !target->resolved_kept))
		return;
	coalesced_draw_flush();
	target->unresolved = target->resolved_kept = 0;
	xgpu_vulkan_image_resolve(target->multisampled, target->image);
}

/* ... for a view still being drawn into (what a draw or pass reads of it
before its end: the contact shadows' light, a target sampled), its samples
kept as they were drawn (xgpu_vulkan_image_resolve_kept): made each the
pixel's mean there, an edge's samples would hold another surface's light
when the passes after drew their own surfaces over them (#1882) */
static void target_resolve_kept(struct stream_target *target)
{
	if (pending_clear.active && !stream.preparing && target &&
		((pending_clear.has_color && target->image == pending_clear.color_image) ||
		(pending_clear.has_depth && target->image == pending_clear.depth_image)))
		pending_clear_flush(target->image == pending_clear.color_image,
			target->image == pending_clear.depth_image, 0);
	if (!target || !target->unresolved || !target->multisampled)
		return;
	coalesced_draw_flush();
	target->unresolved = 0;
	target->resolved_kept = 1;
	xgpu_vulkan_image_resolve_kept(target->multisampled, target->image);
}

static struct xgpu_vulkan_image *target_image_make(const struct stream_target *target, int samples);
static void targets_bind(void);

/* Opt-in 1-frame render-pass/clear profiler (HALO_PT_PASS_TRACE=1, default OFF).
   Records exact xgpu_vulkan_statistics deltas at each stream boundary during steady
   frame 120 (or HALO_PT_PASS_TRACE=<N>) and logs one concise table at frame end. */
#define PT_PASS_TRACE_MAX 128u
static struct
{
	int initialized, enabled, active, done;
	uint32_t target_frame, frame_count;
	struct xgpu_vulkan_statistics frame_start, last;
	uint32_t deferred_clears, discarded_clears, sky_clears_saved;
	uint32_t glass_passes_skipped, depth_snap_swaps, prepass_mrt_clears_saved;
	uint32_t count;
	struct
	{
		const char *reason;
		uint32_t color_w, color_h, depth_w, depth_h, category;
		uint8_t color_fmt, depth_fmt;
		uint32_t passes, draws, clears, loads, att_clears;
	} entries[PT_PASS_TRACE_MAX];
} pt_pass_trace;

static const char *pt_pass_trace_fmt_name(uint8_t format)
{
	switch (format)
	{
	case XGPU_VULKAN_FORMAT_NONE: return "NONE";
	case XGPU_VULKAN_FORMAT_BGRA8: return "BGRA8";
	case XGPU_VULKAN_FORMAT_RGBA8: return "RGBA8";
	case XGPU_VULKAN_FORMAT_RGBA16: return "RGBA16";
	case XGPU_VULKAN_FORMAT_RGBA16F: return "RGBA16F";
	case XGPU_VULKAN_FORMAT_RGBA32F: return "RGBA32F";
	case XGPU_VULKAN_FORMAT_RGBA32_UINT: return "RGBA32U";
	case XGPU_VULKAN_FORMAT_D24S8: return "D24S8";
	case XGPU_VULKAN_FORMAT_S8: return "S8";
	case XGPU_VULKAN_FORMAT_RG8: return "RG8";
	case XGPU_VULKAN_FORMAT_RGB10A2: return "RGB10A2";
	case XGPU_VULKAN_FORMAT_R11G11B10F: return "R11G11B10F";
	case XGPU_VULKAN_FORMAT_RG32_UINT: return "RG32U";
	case XGPU_VULKAN_FORMAT_R16F: return "R16F";
	case XGPU_VULKAN_FORMAT_R32F: return "R32F";
	default: return "OTHER";
	}
}

static void pt_pass_trace_reset_map(void)
{
	pt_pass_trace.frame_count = 0;
	pt_pass_trace.active = 0;
	pt_pass_trace.done = 0;
}

static void pt_pass_trace_begin_frame(void)
{
	if (!pt_pass_trace.initialized)
	{
		const char *env = getenv("HALO_PT_PASS_TRACE");
		int v = env && *env ? atoi(env) : 0;

		pt_pass_trace.initialized = 1;
		pt_pass_trace.enabled = v > 0;
		pt_pass_trace.target_frame = v == 1 ? 120u : (v > 1 ? (uint32_t)v : 0u);
	}
	if (!pt_pass_trace.enabled || pt_pass_trace.done || stream.preparing)
		return;
	pt_pass_trace.frame_count++;
	if (pt_pass_trace.frame_count == pt_pass_trace.target_frame)
	{
		xgpu_vulkan_statistics_peek(&pt_pass_trace.frame_start);
		pt_pass_trace.last = pt_pass_trace.frame_start;
		pt_pass_trace.count = 0;
		pt_pass_trace.deferred_clears = 0;
		pt_pass_trace.discarded_clears = 0;
		pt_pass_trace.sky_clears_saved = 0;
		pt_pass_trace.glass_passes_skipped = 0;
		pt_pass_trace.depth_snap_swaps = 0;
		pt_pass_trace.prepass_mrt_clears_saved = 0;
		pt_pass_trace.active = 1;
	}
}

static void pt_pass_trace_mark(const char *reason, const struct xgpu_vulkan_image *color,
	const struct xgpu_vulkan_image *depth, uint32_t category)
{
	struct xgpu_vulkan_statistics now;
	uint32_t dp, dd, dc, dl, dac;

	if (!pt_pass_trace.active)
		return;
	xgpu_vulkan_statistics_peek(&now);
	dp = now.passes - pt_pass_trace.last.passes;
	dd = now.draws - pt_pass_trace.last.draws;
	dc = now.clears - pt_pass_trace.last.clears;
	dl = now.attachment_loads - pt_pass_trace.last.attachment_loads;
	dac = now.attachment_clears - pt_pass_trace.last.attachment_clears;
	if (!dp && !dd && !dc && !dl && !dac)
		return;
	if (pt_pass_trace.count < PT_PASS_TRACE_MAX)
	{
		const struct xgpu_vulkan_image_description *cd = color ? xgpu_vulkan_image_description(color) : NULL;
		const struct xgpu_vulkan_image_description *ddesc = depth ? xgpu_vulkan_image_description(depth) : NULL;
		uint32_t idx = pt_pass_trace.count++;

		pt_pass_trace.entries[idx].reason = reason;
		pt_pass_trace.entries[idx].color_fmt = cd ? cd->format : XGPU_VULKAN_FORMAT_NONE;
		pt_pass_trace.entries[idx].color_w = cd ? cd->width : 0u;
		pt_pass_trace.entries[idx].color_h = cd ? cd->height : 0u;
		pt_pass_trace.entries[idx].depth_fmt = ddesc ? ddesc->format : XGPU_VULKAN_FORMAT_NONE;
		pt_pass_trace.entries[idx].depth_w = ddesc ? ddesc->width : 0u;
		pt_pass_trace.entries[idx].depth_h = ddesc ? ddesc->height : 0u;
		pt_pass_trace.entries[idx].category = category;
		pt_pass_trace.entries[idx].passes = dp;
		pt_pass_trace.entries[idx].draws = dd;
		pt_pass_trace.entries[idx].clears = dc;
		pt_pass_trace.entries[idx].loads = dl;
		pt_pass_trace.entries[idx].att_clears = dac;
	}
	pt_pass_trace.last = now;
}

static void pt_pass_trace_end_frame(void)
{
	struct xgpu_vulkan_statistics end;
	uint32_t i;

	if (!pt_pass_trace.active)
		return;
	pt_pass_trace_mark("frame_end/present", target_image(stream.back_buffer), NULL, sky.category);
	xgpu_vulkan_statistics_peek(&end);
	host_logf(HOST_LOG_INFO,
		"vulkan: pt_pass_trace frame=%u (primary_mode=%d pt_native=%d): "
		"passes=%u draws=%u clears=%u loads=%u att_clears=%u "
		"[opt: deferred_clr=%u discarded_clr=%u sky_clr_fused=%u glass_p3_skip=%u depth_swap=%u prepass_mrt_skip=%u]",
		pt_pass_trace.frame_count, xgpu_vulkan_lt2_primary_mode(), prepass.pt_native,
		end.passes - pt_pass_trace.frame_start.passes,
		end.draws - pt_pass_trace.frame_start.draws,
		end.clears - pt_pass_trace.frame_start.clears,
		end.attachment_loads - pt_pass_trace.frame_start.attachment_loads,
		end.attachment_clears - pt_pass_trace.frame_start.attachment_clears,
		pt_pass_trace.deferred_clears, pt_pass_trace.discarded_clears,
		pt_pass_trace.sky_clears_saved, pt_pass_trace.glass_passes_skipped,
		pt_pass_trace.depth_snap_swaps, pt_pass_trace.prepass_mrt_clears_saved);
	for (i = 0; i < pt_pass_trace.count; i++)
	{
		host_logf(HOST_LOG_INFO,
			"vulkan: pt_pass_trace [%02u] %-24s color=%-7s(%ux%u) depth=%-5s(%ux%u) cat=%3u "
			"passes=%u draws=%u clears=%u loads=%u att_clears=%u",
			i, pt_pass_trace.entries[i].reason,
			pt_pass_trace_fmt_name(pt_pass_trace.entries[i].color_fmt),
			pt_pass_trace.entries[i].color_w, pt_pass_trace.entries[i].color_h,
			pt_pass_trace_fmt_name(pt_pass_trace.entries[i].depth_fmt),
			pt_pass_trace.entries[i].depth_w, pt_pass_trace.entries[i].depth_h,
			pt_pass_trace.entries[i].category,
			pt_pass_trace.entries[i].passes, pt_pass_trace.entries[i].draws,
			pt_pass_trace.entries[i].clears, pt_pass_trace.entries[i].loads,
			pt_pass_trace.entries[i].att_clears);
	}
	pt_pass_trace.active = 0;
	pt_pass_trace.done = 1;
}

/* A depth target's depth copied into another of its size and format, as a
draw (#1847): one triangle into the copy's depth attachment
(tools/vulkan_post_shaders.py's DEPTH_COPY), its depth test ALWAYS and its
depth written, the stencil neither tested nor written, each texel the depth
it samples. Not a vkCmdCopyImage of the depth aspect alone: that is valid
Vulkan, but it reads and writes depth and stencil images around their
depth path, and a driver that keeps a depth target's depth and stencil
compressed together in tiles must keep both whole through it. On an RX 6600
with AMD's Windows driver the copies read wrong in tile-shaped blocks: the
contact shadows marched through surfaces that were not there (#1847), and
the soft effects that read the copy (#1247's explosions) came out in
blocks. A draw reads the target as any depth texture is read and writes
the copy as any depth attachment is written. Its cost is the copy's: the
depth read and written once (1080p: 8 MB each way). Its pipeline is made as
the map is prepared (depth_copy_prepare); a layered target's (the VR
mode's), or one before its pipeline is made, is copied as before. */
static struct
{
	VkShaderModule vertex, pixel;
	VkSampler sampler;
	int failed;
} depth_copy;

struct depth_copy_uniforms
{
	float scale_jitter[4];
	float clamp_rect[4];
	float mode[4];
};

static int depth_copy_pipeline(struct xgpu_vulkan_pipeline_description *pipeline)
{
	if (depth_copy.failed)
		return 0;
	if (!depth_copy.vertex)
		depth_copy.vertex = xgpu_vulkan_shader(xgpu_vulkan_post_vertex.words, xgpu_vulkan_post_vertex.count);
	if (!depth_copy.pixel)
		depth_copy.pixel = xgpu_vulkan_shader(xgpu_vulkan_post_depth_copy.words, xgpu_vulkan_post_depth_copy.count);
	if (!depth_copy.sampler)
	{
		struct xgpu_vulkan_sampler_description sampler;

		memset(&sampler, 0, sizeof(sampler));
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
		sampler.mip = XGPU_VULKAN_MIP_NONE;
		sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
		sampler.anisotropy = 1;
		depth_copy.sampler = xgpu_vulkan_sampler(&sampler);
	}
	if (!depth_copy.vertex || !depth_copy.pixel || !depth_copy.sampler)
	{
		host_logf(HOST_LOG_WARN, "vulkan: the depth's copy cannot be drawn: copied");
		depth_copy.failed = 1;
		return 0;
	}
	memset(pipeline, 0, sizeof(*pipeline));
	pipeline->vertex_shader = depth_copy.vertex;
	pipeline->pixel_shader = depth_copy.pixel;
	pipeline->primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	pipeline->depth_test = 1;
	pipeline->depth_function = XGPU_COMPARE_ALWAYS;
	pipeline->depth_write = 1;
	pipeline->color_format = XGPU_VULKAN_FORMAT_NONE;
	pipeline->depth_format = XGPU_VULKAN_FORMAT_D24S8;
	pipeline->samples = 1;
	return 1;
}

/* 1-bit first-person stencil copy pass (same shader as depth_copy, discarding
where source stencil bit 0 is clear and writing ref=1 through write_mask=1) */
static int stencil_copy_pipeline(struct xgpu_vulkan_pipeline_description *pipeline)
{
	if (!depth_copy_pipeline(pipeline))
		return 0;
	pipeline->depth_test = 0;
	pipeline->depth_write = 0;
	pipeline->stencil_test = 1;
	pipeline->stencil_function = XGPU_COMPARE_ALWAYS;
	pipeline->stencil_fail = XGPU_STENCIL_KEEP;
	pipeline->stencil_depth_fail = XGPU_STENCIL_KEEP;
	pipeline->stencil_pass = XGPU_STENCIL_REPLACE;
	pipeline->stencil_read_mask = 0xff;
	pipeline->stencil_write_mask = 1;
	return 1;
}

/* (a map's preparation) */
static void depth_copy_prepare(void)
{
	struct xgpu_vulkan_pipeline_description pipeline;

	if (depth_copy_pipeline(&pipeline))
		(void)xgpu_vulkan_pipeline_prepare(&pipeline);
	if (stencil_copy_pipeline(&pipeline))
		(void)xgpu_vulkan_pipeline_prepare(&pipeline);
}

/* from's depth into into's (single-sampled, one layer, of one size and
format: xgpu_vulkan_image_copy_depth's conditions), drawn where it can be,
else copied; 0 where it is neither. clear_stencil=1 also fast-clears into's
stencil so LOAD_OP_CLEAR replaces LOAD_OP_LOAD on both aspects (0 preserves
into's stencil, e.g. when copying back into the window's depth target). */
static int depth_copy_make_ex(struct xgpu_vulkan_image *from, struct xgpu_vulkan_image *into, int clear_stencil)
{
	static const float zero[4];
	const struct xgpu_vulkan_image_description *source = xgpu_vulkan_image_description(from);
	const struct xgpu_vulkan_image_description *destination = xgpu_vulkan_image_description(into);
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	int32_t whole[1][4];
	void *uniforms = NULL;

	if (pending_clear.active && pending_clear.has_depth && pending_clear.depth_image == from)
		pending_clear_flush(0, 1, 0);
	memset(&draw, 0, sizeof(draw));
	if (source->format == destination->format && source->format == XGPU_VULKAN_FORMAT_D24S8 &&
		source->type == XGPU_VULKAN_IMAGE_2D && destination->type == XGPU_VULKAN_IMAGE_2D &&
		source->width == destination->width && source->height == destination->height && source->samples <= 1 &&
		destination->samples <= 1 && source->depth_or_layers <= 1 && destination->depth_or_layers <= 1 &&
		depth_copy_pipeline(&pipeline))
		draw.pipeline = stream.prepared ? xgpu_vulkan_pipeline_ready(&pipeline) : xgpu_vulkan_pipeline(&pipeline);
	if (draw.pipeline)
		uniforms = stream_upload(UNIFORMS_RANGE, 256, &draw.uniforms);
	if (!draw.pipeline || !uniforms)
	{
		coalesced_draw_flush();
		return xgpu_vulkan_image_copy_depth(from, into);
	}
	memset(uniforms, 0, sizeof(struct depth_copy_uniforms));
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.viewport[2] = dynamic.scissor[2] = whole[0][2] = (int32_t)destination->width;
	dynamic.viewport[3] = dynamic.scissor[3] = whole[0][3] = (int32_t)destination->height;
	whole[0][0] = whole[0][1] = 0;
	dynamic.depth_range[1] = 1.0f;
	draw.dynamic = &dynamic;
	draw.textures[0].image = from;
	draw.textures[0].kind = XGPU_VULKAN_IMAGE_2D;
	draw.textures[0].sampler = depth_copy.sampler;
	draw.textures[1].image = from;
	draw.textures[1].kind = XGPU_VULKAN_IMAGE_2D_STENCIL;
	draw.textures[1].sampler = depth_copy.sampler;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	draw.writes_depth = 1;
	/* (HALO_VULKAN_DRAW_TIMES: its own kind) */
	draw.kind[0] = 0xfb;
	coalesced_draw_flush();
	if (pt_pass_trace.active)
		pt_pass_trace_mark("pre_depth_copy", stream.bound_color, stream.bound_depth, sky.category);
	stream.bound_mode = -1;
	xgpu_vulkan_set_target_views(NULL, into, 0, 1);
	xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
		XGPU_VULKAN_CLEAR_DEPTH | (clear_stencil ? XGPU_VULKAN_CLEAR_STENCIL : 0u), zero, 1.0f, 0);
	xgpu_vulkan_draw(&draw);
	if (pt_pass_trace.active)
		pt_pass_trace_mark("depth_copy_make", NULL, into, sky.category);
	/* (the stream's targets again, for what follows) */
	targets_bind();
	return 1;
}

static int depth_copy_make(struct xgpu_vulkan_image *from, struct xgpu_vulkan_image *into)
{
	return depth_copy_make_ex(from, into, 1);
}

/* the depth image Pass 1 renders into: the window's depth directly when
prepass.direct_depth is active, else prepass.depth */
static struct xgpu_vulkan_image *prepass_depth_image(void)
{
	if (prepass.direct_depth)
	{
		struct stream_target *depth = target_get(prepass.primed_depth ? prepass.primed_depth : stream.depth);

		if (depth && depth->image)
			return depth->image;
	}
	return prepass.depth;
}

static struct xgpu_vulkan_image *prepass_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height, int storage);

/* lazy depth snapshot for lt2_motion_resolve.frag when prepass.direct_depth is
active: before any post-prepass draw or depth clear mutates material.walk_depth,
copy depth->image into prepass.depth once so prepass_depth stays intact.
When target_depth_sampled() already holds an exact copy of prepass depth in
depth->depth_copy, swap pointers with zero render passes, copies, or loads. */
static void prepass_motion_depth_snapshot(void)
{
	struct stream_target *depth;
	const struct xgpu_vulkan_image_description *desc;

	if (!prepass.direct_depth || prepass.motion_depth_snapshotted || !motion.on ||
		stream.preparing || !material.walk_depth || stream.depth != material.walk_depth)
		return;
	if (!material.models_motion_skipped && !material.models_seen)
		return;
	depth = target_get(stream.depth);
	if (!depth || !depth->image || depth->image != material.walk_depth_image)
		return;
	desc = xgpu_vulkan_image_description(depth->image);
	if (!desc)
		return;
	/* Zero-copy reuse when depth->depth_copy already captured this exact prepass depth */
	if (depth->depth_copy && depth->depth_copied_from == depth->image &&
		depth->depth_copied == depth->depth_writes && depth->depth_writes == prepass.end_depth_writes)
	{
		const struct xgpu_vulkan_image_description *copy_desc = xgpu_vulkan_image_description(depth->depth_copy);
		const struct xgpu_vulkan_image_description *prev_desc = prepass.depth ?
			xgpu_vulkan_image_description(prepass.depth) : NULL;

		if (copy_desc && copy_desc->format == XGPU_VULKAN_FORMAT_D24S8 &&
			copy_desc->width == desc->width && copy_desc->height == desc->height &&
			copy_desc->samples <= 1 && copy_desc->depth_or_layers <= 1 &&
			(!prev_desc || !memcmp(prev_desc, copy_desc, sizeof(*copy_desc))))
		{
			struct xgpu_vulkan_image *reused = depth->depth_copy;

			depth->depth_copy = prepass.depth;
			prepass.depth = reused;
			depth->depth_copied_from = NULL;
			depth->stencil_copy = NULL;
			prepass.motion_depth_snapshotted = 1;
			pt_pass_trace.depth_snap_swaps++;
			return;
		}
	}
	/* Allocate prepass.depth with target_image_make() (same USAGE_COPIED description
	   as depth->depth_copy) so subsequent frames can zero-copy swap without recreating. */
	if (prepass.depth)
	{
		const struct xgpu_vulkan_image_description *pd = xgpu_vulkan_image_description(prepass.depth);

		if (!pd || pd->format != XGPU_VULKAN_FORMAT_D24S8 || pd->width != desc->width ||
			pd->height != desc->height || pd->samples > 1 || pd->depth_or_layers > 1 ||
			!(pd->usage & XGPU_VULKAN_USAGE_COPIED))
		{
			xgpu_vulkan_image_destroy(prepass.depth);
			prepass.depth = NULL;
		}
	}
	if (!prepass.depth)
		prepass.depth = target_image_make(depth, 0);
	if (!prepass.depth)
		return;
	if (depth_copy_make_ex(depth->image, prepass.depth, 1))
		prepass.motion_depth_snapshotted = 1;
}

/* unjittered nearest depth + pixel-locked 1-bit first-person stencil upsample
from render-res depth into display-res dest_depth after DLSS Ray Reconstruction */
static int depth_upsample_make(struct xgpu_vulkan_image *from, struct xgpu_vulkan_image *into,
	const int32_t src_rect[4], const int32_t dst_rect[4], const float jitter[2], int copy_stencil)
{
	static const float zero[4];
	const struct xgpu_vulkan_image_description *source = xgpu_vulkan_image_description(from);
	const struct xgpu_vulkan_image_description *destination = xgpu_vulkan_image_description(into);
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	struct xgpu_vulkan_range depth_range, stencil_range;
	struct depth_copy_uniforms *depth_u = NULL, *stencil_u = NULL;
	VkPipeline depth_pipe, stencil_pipe;
	int32_t clear_rect[1][4];
	float scale_x, scale_y;
	int attempt;

	if (!source || !destination || source->format != XGPU_VULKAN_FORMAT_D24S8 ||
		destination->format != XGPU_VULKAN_FORMAT_D24S8 || source->type != XGPU_VULKAN_IMAGE_2D ||
		destination->type != XGPU_VULKAN_IMAGE_2D || source->samples > 1 || destination->samples > 1 ||
		source->depth_or_layers > 1 || destination->depth_or_layers > 1)
		return 0;
	if (src_rect[2] <= src_rect[0] || src_rect[3] <= src_rect[1] ||
		dst_rect[2] <= dst_rect[0] || dst_rect[3] <= dst_rect[1])
		return 0;
	if (!depth_copy_pipeline(&pipeline))
		return 0;
	depth_pipe = xgpu_vulkan_pipeline(&pipeline);
	stencil_pipe = VK_NULL_HANDLE;
	if (copy_stencil)
	{
		if (!stencil_copy_pipeline(&pipeline))
			return 0;
		stencil_pipe = xgpu_vulkan_pipeline(&pipeline);
	}
	if (!depth_pipe || (copy_stencil && !stencil_pipe))
		return 0;
	for (attempt = 0; attempt < 3; attempt++)
	{
		uint64_t serial = xgpu_vulkan_serial();

		depth_u = stream_upload(UNIFORMS_RANGE, 256, &depth_range);
		stencil_u = (depth_u && copy_stencil) ? stream_upload(UNIFORMS_RANGE, 256, &stencil_range) : NULL;
		if (!depth_u || (copy_stencil && !stencil_u))
			return 0;
		if (serial == xgpu_vulkan_serial())
			break;
	}
	if (attempt == 3)
		return 0;
	scale_x = (float)(src_rect[2] - src_rect[0]) / (float)(dst_rect[2] - dst_rect[0]);
	scale_y = (float)(src_rect[3] - src_rect[1]) / (float)(dst_rect[3] - dst_rect[1]);
	memset(depth_u, 0, sizeof(*depth_u));
	depth_u->scale_jitter[0] = scale_x;
	depth_u->scale_jitter[1] = scale_y;
	depth_u->scale_jitter[2] = (float)src_rect[0] - (float)dst_rect[0] * scale_x + (jitter ? jitter[0] : 0.0f);
	depth_u->scale_jitter[3] = (float)src_rect[1] - (float)dst_rect[1] * scale_y + (jitter ? jitter[1] : 0.0f);
	depth_u->clamp_rect[0] = (float)src_rect[0];
	depth_u->clamp_rect[1] = (float)src_rect[1];
	depth_u->clamp_rect[2] = (float)(src_rect[2] - 1);
	depth_u->clamp_rect[3] = (float)(src_rect[3] - 1);
	depth_u->mode[0] = 1.0f;
	depth_u->mode[1] = 0.0f;
	if (copy_stencil)
	{
		*stencil_u = *depth_u;
		stencil_u->mode[1] = 1.0f;
	}
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.viewport[0] = dynamic.scissor[0] = clear_rect[0][0] = dst_rect[0];
	dynamic.viewport[1] = dynamic.scissor[1] = clear_rect[0][1] = dst_rect[1];
	dynamic.viewport[2] = dynamic.scissor[2] = clear_rect[0][2] = dst_rect[2] - dst_rect[0];
	dynamic.viewport[3] = dynamic.scissor[3] = clear_rect[0][3] = dst_rect[3] - dst_rect[1];
	dynamic.depth_range[1] = 1.0f;
	memset(&draw, 0, sizeof(draw));
	draw.dynamic = &dynamic;
	draw.textures[0].image = from;
	draw.textures[0].kind = XGPU_VULKAN_IMAGE_2D;
	draw.textures[0].sampler = depth_copy.sampler;
	draw.textures[1].image = from;
	draw.textures[1].kind = XGPU_VULKAN_IMAGE_2D_STENCIL;
	draw.textures[1].sampler = depth_copy.sampler;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	draw.writes_depth = 1;
	draw.kind[0] = 0xfb;
	coalesced_draw_flush();
	if (pt_pass_trace.active)
		pt_pass_trace_mark("pre_depth_upsample", stream.bound_color, stream.bound_depth, sky.category);
	stream.bound_mode = -1;
	xgpu_vulkan_set_target_views(NULL, into, 0, 1);
	{
		int whole_dst = dst_rect[0] <= 0 && dst_rect[1] <= 0 &&
			dst_rect[2] >= (int32_t)destination->width && dst_rect[3] >= (int32_t)destination->height;

		xgpu_vulkan_clear((const int32_t (*)[4])clear_rect, 1,
			XGPU_VULKAN_CLEAR_STENCIL | (whole_dst ? XGPU_VULKAN_CLEAR_DEPTH : 0u), zero, 1.0f, 0);
	}
	draw.pipeline = depth_pipe;
	draw.uniforms = depth_range;
	xgpu_vulkan_draw(&draw);
	if (copy_stencil)
	{
		dynamic.stencil_reference = 1;
		draw.writes_depth = 0;
		draw.pipeline = stencil_pipe;
		draw.uniforms = stencil_range;
		xgpu_vulkan_draw(&draw);
	}
	if (pt_pass_trace.active)
		pt_pass_trace_mark("depth_upsample_make", NULL, into, sky.category);
	targets_bind();
	return 1;
}

/* The depth a draw samples of the single-sampled depth target it is drawn
against (the soft effects', the glows', the ray-traced and contact
shadows': the target stays their attachment, for their depth or stencil
test): a copy of it, made again only where the depth was written since
(depth_writes), outside a pass, so that no pass samples the image it has
as its attachment. Vulkan allows that read where the pass writes none of
it, but a driver may then read the attachment's compressed depth as it is
(AMD's on Windows: blocks of an effect drawn wrong, #1247), and it split
the passes at each effect after a draw that wrote depth. NULL where the
copy cannot be made (the caller samples the attachment then, as before) */
static struct xgpu_vulkan_image *target_depth_sampled(struct stream_target *target)
{
	const struct xgpu_vulkan_image_description *have;

	if (!target || !target->depth || !target->image)
		return NULL;
	have = target->depth_copy ? xgpu_vulkan_image_description(target->depth_copy) : NULL;
	if (have && (have->width != target->width || have->height != target->height ||
		have->depth_or_layers != (target->layers > 1 ? target->layers : 1)))
	{
		xgpu_vulkan_image_destroy(target->depth_copy);
		target->depth_copy = NULL;
	}
	if (!target->depth_copy)
	{
		target->depth_copy = target_image_make(target, 0);
		target->depth_copied_from = NULL;
		target->stencil_copy = NULL;
		if (!target->depth_copy)
			return NULL;
	}
	/* (preparation draws nothing: the copy is bound, not made) */
	if (stream.preparing)
		return target->depth_copy;
	if (target->depth_copied_from != target->image || target->depth_copied != target->depth_writes)
	{
		if (!depth_copy_make(target->image, target->depth_copy))
			return NULL;
		target->depth_copied_from = target->image;
		target->depth_copied = target->depth_writes;
		stream.depth_copies++;
	}
	return target->depth_copy;
}

/* target_depth_sampled's copy with the target's stencil copied into it too,
for a draw that reads the first-person weapon's marks (the stencil's first
bit) beside the depth (display.contact_shadows'): made again where the
depth was written or the stencil cleared since. Only the weapon's draws,
which write depth (first_person_latch), and clears change that bit; the
decals' (the second) may be older. NULL where it cannot be made */
static struct xgpu_vulkan_image *target_stencil_sampled(struct stream_target *target)
{
	struct xgpu_vulkan_image *copy = target_depth_sampled(target);

	if (!copy || stream.preparing)
		return copy;
	if (target->stencil_copy != copy || target->stencil_copied_from != target->image ||
		target->stencil_copied != target->depth_writes || target->stencil_copied_clears != target->stencil_clears)
	{
		coalesced_draw_flush();
		if (!xgpu_vulkan_image_copy_stencil(target->image, copy))
			return NULL;
		target->stencil_copy = copy;
		target->stencil_copied_from = target->image;
		target->stencil_copied = target->depth_writes;
		target->stencil_copied_clears = target->stencil_clears;
	}
	return copy;
}

static void composites_forget(uint32_t number)
{
	struct composite *composite;
	uint32_t level;

	for (composite = stream.composites; composite; composite = composite->next)
	{
		for (level = 0; level < composite->rendered_levels && level < XGPU_STREAM_MIP_LEVELS; level++)
		{
			if (composite->level_targets[level] == number)
			{
				composite->rendered_levels = ~0u;
				break;
			}
		}
	}
}

static void target_forget(uint32_t number)
{
	struct stream_target *target = target_get(number);

	if (!target)
		return;
	if (pending_clear.active)
	{
		if (pending_clear.color_id == number || pending_clear.color_image == target->image)
		{
			pending_clear.has_color = 0;
			pending_clear.color_id = 0;
			pending_clear.color_image = NULL;
		}
		if (pending_clear.depth_id == number || pending_clear.depth_image == target->image)
		{
			pending_clear.has_depth = 0;
			pending_clear.depth_id = 0;
			pending_clear.depth_image = NULL;
		}
		if (!pending_clear.has_color && !pending_clear.has_depth)
			pending_clear.active = 0;
	}
	if (motion.drawn_target_image == target->image)
	{
		motion.drawn_target_image = NULL;
		motion.drawn_dirty = 0;
		motion.drawn_written = 0;
	}
	if (prepass.primed_depth == number)
	{
		prepass.primed_depth = 0;
		prepass.direct_depth = 0;
		prepass.motion_depth_snapshotted = 0;
	}
	if (material.walk_depth == number)
	{
		material.walk_depth = 0;
		material.walk_depth_image = NULL;
		prepass.direct_depth = 0;
		prepass.motion_depth_snapshotted = 0;
	}
	if (!target->borrowed)
		xgpu_vulkan_image_destroy(target->image);
	xgpu_vulkan_image_destroy(target->multisampled);
	xgpu_vulkan_image_destroy(target->depth_copy);
	free(target);
	stream.targets[number] = NULL;
	composites_forget(number);
	if (stream.feedback_target == number)
		stream.feedback_target = 0;
	stream.textures_dirty = TEXTURES_ALL;
}

static struct xgpu_vulkan_image *target_image_make(const struct stream_target *target, int samples)
{
	struct xgpu_vulkan_image_description description;

	memset(&description, 0, sizeof(description));
	description.type = target->layers > 1 ? XGPU_VULKAN_IMAGE_2D_ARRAY : XGPU_VULKAN_IMAGE_2D;
	description.format = target->depth ? XGPU_VULKAN_FORMAT_D24S8 :
		target->format == XGPU_VULKAN_FORMAT_RGBA16F || target->format == XGPU_VULKAN_FORMAT_RGBA16 ? target->format :
		XGPU_VULKAN_FORMAT_BGRA8;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
	/* Wave 74: Single-sample 2D viewport color targets get STORAGE_BIT (when format supports it)
	   for in-place Compute SMAA, zero-copy lt2_sun_flare, and fused PT compose in SDR. */
	if (!target->depth && samples <= 1 && target->layers <= 1 &&
		target->width >= 256u && target->height >= 256u)
		description.usage |= XGPU_VULKAN_USAGE_COMPUTE;
	/* (an input of the draws that read it: display.hdr's, and a
	multisampled colour's resolve in light, #1227) */
	if (description.format == XGPU_VULKAN_FORMAT_RGBA16F || (samples > 1 && !target->depth))
		description.usage |= XGPU_VULKAN_USAGE_INPUT;
	description.samples = (uint8_t)(samples > 1 ? samples : 0);
	description.width = target->width;
	description.height = target->height;
	description.depth_or_layers = target->layers > 1 ? target->layers : 1;
	description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

static void stream_target_create(void *context, const struct xgpu_stream_target_create *record)
{
	struct stream_target *target;

	(void)context;
	if (!record->target || record->target > 0xffff)
		return;
	glass_batch_flush();
	target_forget(record->target);
	if (record->target >= stream.target_count)
	{
		uint32_t count = stream.target_count ? stream.target_count : 64;
		struct stream_target **grown;

		while (count <= record->target)
			count *= 2;
		grown = realloc(stream.targets, count * sizeof(*grown));
		if (!grown)
			return;
		memset(grown + stream.target_count, 0, (count - stream.target_count) * sizeof(*grown));
		stream.targets = grown;
		stream.target_count = count;
	}
	target = calloc(1, sizeof(*target));
	if (!target)
		return;
	target->width = record->width;
	target->height = record->height;
	target->layers = record->layers ? record->layers : 1;
	target->depth = record->depth != 0;
	target->format = record->format == XGPU_FORMAT_RGBA16F && stream.capabilities.color_read && !target->depth ?
		XGPU_VULKAN_FORMAT_RGBA16F : record->format == XGPU_FORMAT_RGBA16 && stream.capabilities.deep_sdr &&
		!target->depth ? XGPU_VULKAN_FORMAT_RGBA16 : XGPU_VULKAN_FORMAT_BGRA8;
	target->image = target_image_make(target, 0);
	if (!target->image)
	{
		free(target);
		return;
	}
	stream.targets[record->target] = target;
	stream.textures_dirty = TEXTURES_ALL;
}

struct xgpu_vulkan_image *xgpu_vulkan_stream_target(uint32_t number)
{
	struct stream_target *target = target_get(number);

	glass_batch_flush();
	coalesced_draw_flush();
	target_resolve(target);
	return target ? target->image : NULL;
}

unsigned char *xgpu_vulkan_stream_read(uint32_t number, uint32_t *width, uint32_t *height)
{
	struct stream_target *target = target_get(number);
	unsigned char *pixels;

	glass_batch_flush();
	coalesced_draw_flush();
	if (!target || target->depth)
		return NULL;
	target_resolve(target);
	*width = target->width;
	*height = target->height;
	pixels = malloc((size_t)target->width * target->height * 4);
	if (pixels && !xgpu_vulkan_read_pixels(target->image, 0, pixels, target->width * 4, 1))
	{
		free(pixels);
		pixels = NULL;
	}
	return pixels;
}

uint16_t *xgpu_vulkan_stream_read_halves(uint32_t number, uint32_t *width, uint32_t *height)
{
	struct stream_target *target = target_get(number);
	uint16_t *halves = NULL;

	coalesced_draw_flush();
	if (!target || target->depth || target->format != XGPU_VULKAN_FORMAT_RGBA16F)
		return NULL;
	target_resolve(target);
	*width = target->width;
	*height = target->height;
	if (xgpu_vulkan_read_halves(target->image, 0, &halves) > 0)
		return halves;
	free(halves);
	return NULL;
}

int xgpu_vulkan_stream_shot(uint32_t number, const char *path)
{
	uint32_t width, height;
	unsigned char *pixels = xgpu_vulkan_stream_read(number, &width, &height);
	SDL_Surface *surface;
	size_t pixel;
	int written;

	if (!pixels)
		return 0;
	/* (the frame's alpha is the game's scratch, not transparency) */
	for (pixel = 0; pixel < (size_t)width * height; pixel++)
		pixels[pixel * 4 + 3] = 0xff;
	surface = SDL_CreateSurfaceFrom((int)width, (int)height, SDL_PIXELFORMAT_BGRA32, pixels, (int)(width * 4));
	written = surface && SDL_SavePNG(surface, path);
	SDL_DestroySurface(surface);
	free(pixels);
	return written;
}

/* the ID buffer's target (0 none), whose image or multisampled image the
draws are looked at in */
static uint32_t ids_target;

int xgpu_vulkan_stream_ids_begin(uint32_t number, uint32_t depth)
{
	coalesced_draw_flush();
	ids_target = number;
	return xgpu_vulkan_inspect_begin(depth);
}

void xgpu_vulkan_stream_ids_draw(uint32_t index)
{
	struct stream_target *target = target_get(ids_target);

	coalesced_draw_flush();
	xgpu_vulkan_inspect_next(index, target ? target->image : NULL, target ? target->multisampled : NULL);
}

uint32_t *xgpu_vulkan_stream_ids_read(uint32_t number, uint32_t *width, uint32_t *height)
{
	struct stream_target *target = target_get(number);

	coalesced_draw_flush();
	return target ? xgpu_vulkan_inspect_read(target->image, width, height) : NULL;
}

void xgpu_vulkan_stream_ids_end(void)
{
	coalesced_draw_flush();
	ids_target = 0;
	xgpu_vulkan_inspect_end();
}

void xgpu_vulkan_stream_set_vr_target(uint32_t number, struct xgpu_vulkan_image *image)
{
	const struct xgpu_vulkan_image_description *description;
	struct stream_target *target;

	coalesced_draw_flush();
	if (!image || !number)
		return;
	description = xgpu_vulkan_image_description(image);
	target = target_get(number);
	if (!target)
	{
		struct xgpu_stream_target_create record;

		memset(&record, 0, sizeof(record));
		record.target = number;
		record.width = description->width;
		record.height = description->height;
		record.layers = description->depth_or_layers;
		stream_target_create(NULL, &record);
		target = target_get(number);
	}
	if (!target)
		return;
	if (target->image != image)
	{
		if (!target->borrowed)
			xgpu_vulkan_image_destroy(target->image);
		target->image = image;
	}
	target->borrowed = 1;
	target->width = description->width;
	target->height = description->height;
	target->layers = description->type == XGPU_VULKAN_IMAGE_2D_ARRAY ? description->depth_or_layers : 1;
	target->written++;
	stream.textures_dirty = TEXTURES_ALL;
	stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_VR;
	stream.uniforms_dirty = 1;
	stream.uniforms_effect = stream.effect_valid = 0;
	stream.bound_mode = -1;
}

void xgpu_vulkan_stream_vr_changed(void)
{
	coalesced_draw_flush();
	stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_VR;
	stream.uniforms_dirty = 1;
	stream.textures_dirty = TEXTURES_ALL;
	stream.uniforms_effect = stream.effect_valid = 0;
	stream.bound_mode = -1;
}

static void stream_target_delete(void *context, uint32_t target)
{
	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	stream.bound_mode = -1;
	target_forget(target);
}

static void stream_target_multisample(void *context, const struct xgpu_stream_target_multisample *record)
{
	struct stream_target *target = target_get(record->target);
	int samples = record->samples > 1 ? record->samples : 0;

	(void)context;
	if (!target || target->samples == samples)
		return;
	glass_batch_flush();
	coalesced_draw_flush();
	if (pending_clear.active && (pending_clear.color_id == record->target || pending_clear.depth_id == record->target))
		pending_clear_flush(1, 1, 0);
	stream.bound_mode = -1;
	/* (its pixels resolved first; the new attachment's are cleared: the
	front end changes it between frames, which clear the screen's targets
	before they draw) */
	target_resolve(target);
	xgpu_vulkan_image_destroy(target->multisampled);
	target->multisampled = samples ? target_image_make(target, samples) : NULL;
	target->samples = target->multisampled ? samples : 0;
	target->unresolved = 0;
}

static void stream_target_resolve(void *context, uint32_t number)
{
	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	if (pending_clear.active && (pending_clear.color_id == number || pending_clear.depth_id == number))
		pending_clear_flush(1, 1, 0);
	/* (debug.pass_times: display.anti_aliasing's MSAA, its resolve where
	it is no part of the pass before it) */
	xgpu_vulkan_pass_owner(PASS_OWNER_MSAA_RESOLVE);
	target_resolve(target_get(number));
	xgpu_vulkan_pass_owner(NULL);
}

/* the images draws go to: the targets' multisampled attachments where the
record says so */
static void targets_bind(void)
{
	struct stream_target *color = target_get(stream.color), *depth = target_get(stream.depth);
	struct xgpu_vulkan_image *color_image = color ? color->image : NULL, *depth_image = depth ? depth->image : NULL;

	/* (a run of decals left bound, no decal being drawn: whatever binds the
	targets now draws, clears or reads others, so the run ends) */
	if (decal.run && !decal.drawing)
	{
		coalesced_draw_flush();
		decal.run = 0;
		decal.depth = NULL;
		stream.bound_mode = -1;
		xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
	}
	/* (display.ambient_occlusion "world"'s pre-pass draws into its own; the
	material pass's into the material's; Wave 15A deferred Early-Z sky draws
	into the window's colour + populated opaque depth buffer) */
	if (prepass.active && !sky.deferred && !sky.capturing)
	{
		struct xgpu_vulkan_image *prepass_color = material.bound ? material.targets[0] : prepass.inputs;
		struct xgpu_vulkan_image *prepass_depth = prepass_depth_image();
		int mode = material.bound ? 5 : 1;

		if (stream.color != prepass.begin_color || stream.depth != prepass.begin_depth ||
			stream.samples != prepass.begin_samples || stream.views != prepass.begin_views ||
			stream.base != prepass.begin_base || stream.hud_group != prepass.begin_hud_group)
			prepass.replay_needed++;
		if (stream.bound_mode != mode || stream.bound_color != prepass_color ||
			stream.bound_depth != prepass_depth || stream.bound_base != 0 || stream.bound_views != 1)
		{
			coalesced_draw_flush();
			stream.bound_mode = mode;
			stream.bound_color = prepass_color;
			stream.bound_depth = prepass_depth;
			stream.bound_base = 0;
			stream.bound_views = 1;
		}
		xgpu_vulkan_set_target_views(prepass_color, prepass_depth, 0, 1);
		return;
	}
	/* (a deferred decal's variant drawn: the material pass's targets, as
	decal_draw bound them. Its draw binds its textures, which binds the
	targets again (textures_bind): without this the decal was drawn into
	the window, its albedo over the lit picture, not lit by the compose) */
	if (decal.drawing && decal.depth && !stream.preparing)
	{
		struct xgpu_vulkan_image *spec_attach = (!prepass.pt_native && material.targets[1]) ?
			material.targets[1] : decal.color;
		struct xgpu_vulkan_image *extras[3];

		extras[0] = material.targets[2];
		extras[1] = spec_attach;
		extras[2] = decal.light;

		if (stream.bound_mode != 2 || stream.bound_color != material.targets[0] ||
			stream.bound_depth != decal.depth || stream.bound_base != 0 || stream.bound_views != 1)
		{
			coalesced_draw_flush();
			stream.bound_mode = 2;
			stream.bound_color = material.targets[0];
			stream.bound_depth = decal.depth;
			stream.bound_base = 0;
			stream.bound_views = 1;
		}
		xgpu_vulkan_set_extra_targets(extras, 3, material.targets[0]);
		xgpu_vulkan_set_target_views(material.targets[0], decal.depth, 0, 1);
		return;
	}
	/* (forward glass's layer, its variant drawn: glass_trace) */
	if (glass.drawing && glass.layer && !stream.preparing)
	{
		if (stream.bound_mode != 3 || stream.bound_color != glass.layer ||
			stream.bound_depth != depth_image || stream.bound_base != 0 || stream.bound_views != 1)
		{
			coalesced_draw_flush();
			stream.bound_mode = 3;
			stream.bound_color = glass.layer;
			stream.bound_depth = depth_image;
			stream.bound_base = 0;
			stream.bound_views = 1;
		}
		xgpu_vulkan_set_target_views(glass.layer, depth_image, 0, 1);
		return;
	}
	/* (the sky's faces: sky_capture) */
	if (sky.capturing)
	{
		if (stream.bound_mode != 4 || stream.bound_color != sky.atlas ||
			stream.bound_depth != sky.depth || stream.bound_base != 0 || stream.bound_views != 1)
		{
			coalesced_draw_flush();
			stream.bound_mode = 4;
			stream.bound_color = sky.atlas;
			stream.bound_depth = sky.depth;
			stream.bound_base = 0;
			stream.bound_views = 1;
		}
		xgpu_vulkan_set_target_views(sky.atlas, sky.depth, 0, 1);
		return;
	}
	/* (Track 2 preserved celestial & foreground scenery layers during deferred Early-Z sky) */
	if (sky.deferred && sky.layer_target && !stream.preparing)
	{
		if (stream.bound_mode != 6 || stream.bound_color != sky.layer_target ||
			stream.bound_depth != depth_image || stream.bound_base != 0 || stream.bound_views != 1)
		{
			coalesced_draw_flush();
			stream.bound_mode = 6;
			stream.bound_color = sky.layer_target;
			stream.bound_depth = depth_image;
			stream.bound_base = 0;
			stream.bound_views = 1;
		}
		xgpu_vulkan_set_target_views(sky.layer_target, depth_image, 0, 1);
		return;
	}

	if (stream.samples)
	{
		if (color && color->multisampled)
		{
			color_image = color->multisampled;
			color->unresolved = 1;
		}
		if (depth && depth->multisampled)
		{
			depth_image = depth->multisampled;
			depth->unresolved = 1;
		}
	}
#ifdef HALO_VR
	if (stream.hud_group >= 0)
	{
		struct xgpu_vulkan_image *group = host_vulkan_vr_hud_group(stream.color, stream.hud_group);

		if (group)
			color_image = group;
	}
#endif
	if (stream.bound_mode != 0 || stream.bound_color != color_image ||
		stream.bound_depth != depth_image || stream.bound_base != stream.base ||
		stream.bound_views != stream.views)
	{
		coalesced_draw_flush();
		if (pt_pass_trace.active)
			pt_pass_trace_mark("targets_switch", stream.bound_color, stream.bound_depth, sky.category);
		stream.bound_mode = 0;
		stream.bound_color = color_image;
		stream.bound_depth = depth_image;
		stream.bound_base = stream.base;
		stream.bound_views = stream.views;
	}
	xgpu_vulkan_set_target_views(color_image, depth_image, stream.base, stream.views);
}

static int pt_primary_active(void);

static void pending_clear_flush(int do_color, int do_depth, int on_current_targets)
{
	int flush_color, flush_depth;
	struct xgpu_vulkan_image *color_img, *depth_img;
	uint32_t parts;
	int32_t whole[1][4];
	float color_val[4];
	float depth_val;
	uint32_t stencil_val;

	if (!pending_clear.active)
		return;
	flush_color = do_color && pending_clear.has_color;
	flush_depth = do_depth && pending_clear.has_depth;
	if (!flush_color && !flush_depth)
		return;
	color_img = flush_color && target_image(pending_clear.color_id) == pending_clear.color_image ?
		pending_clear.color_image : NULL;
	depth_img = flush_depth && target_image(pending_clear.depth_id) == pending_clear.depth_image ?
		pending_clear.depth_image : NULL;
	parts = (color_img ? (XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS) : 0u) |
		(depth_img ? (XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL) : 0u);
	whole[0][0] = whole[0][1] = 0;
	whole[0][2] = (int32_t)pending_clear.width;
	whole[0][3] = (int32_t)pending_clear.height;
	memcpy(color_val, pending_clear.color, sizeof(color_val));
	depth_val = pending_clear.depth;
	stencil_val = pending_clear.stencil;
	if (flush_color)
	{
		pending_clear.has_color = 0;
		pending_clear.color_id = 0;
		pending_clear.color_image = NULL;
	}
	if (flush_depth)
	{
		pending_clear.has_depth = 0;
		pending_clear.depth_id = 0;
		pending_clear.depth_image = NULL;
	}
	if (!pending_clear.has_color && !pending_clear.has_depth)
		pending_clear.active = 0;
	if (!parts)
		return;
	if (on_current_targets)
	{
		xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, parts, color_val, depth_val, stencil_val);
		if (pt_pass_trace.active)
			pt_pass_trace_mark("pending_clear_fused", color_img, depth_img, sky.category);
		return;
	}
	coalesced_draw_flush();
	if (pt_pass_trace.active)
		pt_pass_trace_mark("pre_pending_clear", stream.bound_color, stream.bound_depth, sky.category);
	stream.bound_mode = -1;
	xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
	xgpu_vulkan_set_target_views(color_img, depth_img, 0, 1);
	xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, parts, color_val, depth_val, stencil_val);
	if (pt_pass_trace.active)
		pt_pass_trace_mark("pending_clear_flush", color_img, depth_img, sky.category);
	targets_bind();
}

static void prepass_prepare(void);
static void rt_shadows_prepare(void);
static void contact_shadows_prepare(void);

/* (a map's preparation, as it sets the targets) the ray-traced lighting's
pipelines asked for: its passes', and its compose's into the colour the
map's draws go to (the window's among them; a multisampled one's never),
whose pre-pass END preparation does not see */
static void stream_lt_prepare(void)
{
	struct stream_target *color = target_get(stream.color);

	/* Launch the async LT2/RT/sky kernel batch once per preparation so later
	 * stream_set_targets() calls during the same enumeration do not re-enter
	 * xgpu_vulkan_lt2_prepare() and synchronously block on lt2_prepare_batch_finish(1). */
	if (!stream.lt_prepared)
	{
		stream.lt_prepared = 1;
		xgpu_vulkan_lt_prepare();
		xgpu_vulkan_lt2_primary_prepare();
	}
	if (color && color->image && !(stream.samples > 1 && color->multisampled))
	{
		/* Prepare compose.frag only for the active window format rather than
		compiling all 4 SDR/HDR formats up front; toggling HDR re-runs map
		enumeration, and lt_compose() still compiles lazily if ever needed. */
		xgpu_vulkan_lt_compose_prepare(color->format);
	}
}

static void stream_set_targets(void *context, const struct xgpu_stream_set_targets *record)
{
	int same = record->color == stream.color && record->depth == stream.depth && record->samples == stream.samples &&
		(record->views > 1 ? (uint32_t)record->views : 1) == stream.views &&
		(record->views == -2 ? 1 : record->base) == stream.base && record->hud_group == stream.hud_group;

	(void)context;
	if (!same || stream.preparing)
	{
		glass_batch_flush();
		coalesced_draw_flush();
	}
	/* (M3: another window's colour, not the composed one's view; the
	composed view's own again, its composed and owned given back: a draw
	into another target between its draws (a transparent's copy of the
	window, which water's refraction samples) leaves the view what it was.
	Kept off, the view's later draws took the classic passes the compose
	had lit or the light pass's medium had replaced: c10's swamp fog pass
	drawn over the composed structure after its water's copy, the
	structure fogged twice and its models once) */
	if (record->color != stream.color)
	{
		if (material.pt_deferred)
			pt_deferred_flush();
		if (material.away && record->color == material.away_color)
		{
			material.composed = material.away_composed;
			material.owned = material.away_owned;
			material.away = 0;
		}
		else
		{
			if (!material.away && (material.owned || material.composed))
			{
				material.away = 1;
				material.away_color = stream.color;
				material.away_composed = material.composed;
				material.away_owned = material.owned;
			}
			material.composed = material.owned = 0;
		}
	}
	stream.color = record->color;
	stream.depth = record->depth;
	stream.samples = record->samples;
	stream.views = record->views > 1 ? (uint32_t)record->views : 1;
	stream.base = record->views == -2 ? 1 : record->base;
	stream.hud_group = record->hud_group;
	/* (whether a stage samples the target drawn into: the stages of
	targets and images looked at again; a texture's stage is not the
	targets', and the guest sets the targets before most draws) */
	{
		int index;

		for (index = 0; index < XGPU_STREAM_TEXTURE_STAGES; index++)
		{
			if (stream.stages[index].stage.source != _source_texture)
				stream.textures_dirty |= 1u << index;
		}
	}
	/* (the guest sets the targets before most draws: the window a run of
	decals is drawn over set again keeps the run's targets bound, its pass
	open for the next decal; any other targets end it, targets_bind) */
	if (!(decal.run && same && !stream.preparing))
		targets_bind();
	/* (display.ambient_occlusion "world"'s passes' pipelines, as the map's
	are made) */
	if (stream.preparing)
	{
		prepass_prepare();
		rt_shadows_prepare();
		contact_shadows_prepare();
		depth_copy_prepare();
		/* (the ray-traced lighting's: its kernels compiled as the map loads,
		never at its first lit frame) */
		stream_lt_prepare();
	}
	/* The game's clears of some of the colour's channels are of alpha alone
	(a fog screen's, and a split screen's window's end, which the map's
	enumeration may not reach): their pipeline is made for each of the
	targets the map's draws go to, as the map loads. */
	if (stream.preparing)
		(void)xgpu_vulkan_clear_prepare(XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_ALPHA);
}

static void stream_clear(void *context, const struct xgpu_stream_clear *record)
{
	uint32_t parts = record->flags & 0xff;
	uint64_t before;

	(void)context;
	/* (none in the pre-pass) */
	if (prepass.active)
	{
		prepass.replay_needed++;
		return;
	}
	glass_batch_flush();
	coalesced_draw_flush();
	if (pending_clear.active)
		pending_clear_flush(1, 1, 0);
	if (material.pt_deferred && (parts & (XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_DEPTH)))
		pt_deferred_flush();
	/* (the first-person weapon's marks cleared: its pixels the world's) */
	if (parts & XGPU_VULKAN_CLEAR_STENCIL)
	{
		stream.first_person_depth = 0;
		if (target_get(stream.depth))
			target_get(stream.depth)->stencil_clears++;
	}
	if (target_get(stream.color))
	{
		target_get(stream.color)->written++;
		if (parts & XGPU_VULKAN_CLEAR_COLOR)
			target_get(stream.color)->pt_linear = 0;
	}
	if ((parts & XGPU_VULKAN_CLEAR_DEPTH) && target_get(stream.depth))
	{
		struct stream_target *depth = target_get(stream.depth), *color = target_get(stream.color);
		uint32_t index;

		if (material.owned)
			fog_screen_depth_cleared = 1;

		prepass_motion_depth_snapshot();
		depth->depth_writes++;
		depth->depth_upsample_scale = 0.0f;
		if (stream.depth == material.walk_depth)
			material.walk_depth = 0;
		/* (cleared whole, one sample, one layer, the image the stream's own,
		no smaller colour bound with it (the clear's rectangles are kept
		inside both): its depth that value alone until its next write) */
		depth->depth_cleared = NULL;
		for (index = 0; index < record->count && !stream.preparing && depth->image && !depth->multisampled &&
			!depth->borrowed && depth->layers <= 1 && stream.views <= 1 &&
			(!color || (color->width >= depth->width && color->height >= depth->height)); index++)
		{
			const int32_t *rectangle = record->rectangles[index];

			if (rectangle[0] <= 0 && rectangle[1] <= 0 && (int64_t)rectangle[0] + rectangle[2] >= (int64_t)depth->width &&
				(int64_t)rectangle[1] + rectangle[3] >= (int64_t)depth->height)
			{
				depth->depth_cleared = depth->image;
				depth->depth_cleared_writes = depth->depth_writes;
				depth->depth_cleared_value = record->depth;
				break;
			}
		}
	}
	/* In Mode 2 VisBuf PT, defer the full-target window-begin clear (COLOR+DEPTH+STENCIL):
	   XGPU_WORLD_AO_PREPASS_BEGIN clears depth+stencil next (absorbing has_depth), a
	   non-atmo sky draw fuses color LOAD_OP_CLEAR into its pass, and physical-sky PT
	   compose overwrites 100% of color (discarding has_color completely). */
	if (!stream.preparing && pt_primary_active() && xgpu_vulkan_lt2_primary_mode() == 2 &&
		stream.samples <= 1 && stream.views <= 1 && stream.base == 0 && stream.hud_group < 0 &&
		parts == (XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS |
			XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL) &&
		record->count == 1)
	{
		struct stream_target *color = target_get(stream.color), *depth = target_get(stream.depth);
		const int32_t *r = record->rectangles[0];

		if (color && !color->depth && color->image && !color->multisampled && !color->borrowed && color->layers <= 1 &&
			depth && depth->depth && depth->image && !depth->multisampled && !depth->borrowed && depth->layers <= 1 &&
			color->width == depth->width && color->height == depth->height &&
			r[0] <= 0 && r[1] <= 0 &&
			(int64_t)r[0] + r[2] >= (int64_t)color->width &&
			(int64_t)r[1] + r[3] >= (int64_t)color->height)
		{
			pending_clear.active = 1;
			pending_clear.has_color = 1;
			pending_clear.has_depth = 1;
			pending_clear.color_id = stream.color;
			pending_clear.depth_id = stream.depth;
			pending_clear.color_image = color->image;
			pending_clear.depth_image = depth->image;
			pending_clear.width = color->width;
			pending_clear.height = color->height;
			memcpy(pending_clear.color, record->color, sizeof(pending_clear.color));
			pending_clear.depth = record->depth;
			pending_clear.stencil = record->stencil;
			pt_pass_trace.deferred_clears++;
			return;
		}
	}
	targets_bind();
	/* Preparation clears nothing: the enumeration's frame is not seen, and
	its draws are not drawn, so its clears were its only GPU work, each a
	pass of the whole target that a tiler loads and stores (1585 passes for
	Blood Gulch, 0.4 s of the Steam Frame's preparation). Some of the
	colour's channels are drawn, through a pipeline made now. */
	if (stream.preparing)
	{
		if ((parts & XGPU_VULKAN_CLEAR_COLOR) && (parts & XGPU_VULKAN_CLEAR_CHANNELS) != XGPU_VULKAN_CLEAR_CHANNELS)
			(void)xgpu_vulkan_clear_prepare(parts);
		return;
	}
	before = xgpu_vulkan_pipeline_count();
	xgpu_vulkan_clear((const int32_t (*)[4])record->rectangles, record->count, parts, record->color, record->depth,
		record->stencil);
	if (pt_pass_trace.active)
		pt_pass_trace_mark("stream_clear", stream.bound_color, stream.bound_depth, sky.category);
	if (!stream.preparing && stream.prepared && xgpu_vulkan_pipeline_count() != before)
	{
		stream.pipeline_misses++;
		host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: a clear of channels %x, views %u, "
			"samples %u, total %u", (unsigned)(parts & XGPU_VULKAN_CLEAR_CHANNELS), (unsigned)stream.views,
			(unsigned)stream.samples, stream.pipeline_misses);
	}
}

static void stream_clear_target(void *context, const struct xgpu_stream_clear_target *record)
{
	struct stream_target *target = target_get(record->target);
	int32_t whole[1][4];

	(void)context;
	if (prepass.active)
	{
		if (target)
			prepass.replay_needed++;
		return;
	}
	if (!target)
		return;
	glass_batch_flush();
	coalesced_draw_flush();
	if (pending_clear.active && (pending_clear.color_id == record->target || pending_clear.depth_id == record->target))
	{
		if (pending_clear.color_id == record->target)
		{
			pending_clear.has_color = 0;
			pending_clear.color_id = 0;
			pending_clear.color_image = NULL;
		}
		if (pending_clear.depth_id == record->target)
		{
			pending_clear.has_depth = 0;
			pending_clear.depth_id = 0;
			pending_clear.depth_image = NULL;
		}
		if (!pending_clear.has_color && !pending_clear.has_depth)
			pending_clear.active = 0;
	}
	target->written++;
	target->pt_linear = 0;
	/* (not while preparing, as stream_clear) */
	if (stream.preparing)
		return;
	whole[0][0] = whole[0][1] = 0;
	whole[0][2] = (int32_t)target->width;
	whole[0][3] = (int32_t)target->height;
	stream.bound_mode = -1;
	xgpu_vulkan_set_targets(target->image, NULL, 0);
	xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS, record->color,
		1.0f, 0);
	if (pt_pass_trace.active)
		pt_pass_trace_mark("stream_clear_target", target->image, NULL, sky.category);
	targets_bind();
}

static int stream_read_target(void *context, const struct xgpu_stream_read_target *record)
{
	struct stream_target *target = target_get(record->target);

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	if (pending_clear.active && pending_clear.color_id == record->target)
		pending_clear_flush(1, 0, 0);
	if (!target || target->depth || !record->pixels || (uint64_t)target->width * target->height * 4 > record->size)
		return 0;
	/* (debug.screenshot_halves: the half floats as they are) */
	if (record->tone_map == XGPU_STREAM_READ_HALVES)
	{
		uint16_t *halves = NULL;
		size_t size = (size_t)target->width * target->height * 8;
		int read;

		if (size > record->size)
			return 0;
		target_resolve(target);
		read = xgpu_vulkan_read_halves(target->image, 0, &halves) > 0;
		if (read)
			memcpy(host_pointer(record->pixels), halves, size);
		free(halves);
		return read;
	}
	target_resolve(target);
	return xgpu_vulkan_read_pixels(target->image, record->layer > 0 ? (uint32_t)record->layer : 0,
		host_pointer(record->pixels), target->width * 4, record->tone_map != 0);
}

/* the screenshot key's display.hdr back buffer as it is (its half
floats): tone mapped on the PNG's thread, not this one */
static int stream_read_target_halves(void *context, uint32_t number, uint32_t width, uint32_t height,
	uint16_t **halves)
{
	struct stream_target *target = target_get(number);

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	if (pending_clear.active && pending_clear.color_id == number)
		pending_clear_flush(1, 0, 0);
	*halves = NULL;
	if (!target || target->depth || target->width != width || target->height != height)
		return 0;
	target_resolve(target);
	return xgpu_vulkan_read_halves(target->image, 0, halves);
}

/* the screenshot key's target read back without a wait
(xgpu_vulkan_readback_begin): BGRA8, display.hdr's half floats or
display.output_depth's 16-bit channels */
struct later_pixels
{
	struct host_render_later_pixels pixels;
	struct xgpu_vulkan_readback *readback;
};

static const void *later_pixels_wait(struct host_render_later_pixels *pixels)
{
	return xgpu_vulkan_readback_wait(((struct later_pixels *)pixels)->readback);
}

static void later_pixels_release(struct host_render_later_pixels *pixels)
{
	xgpu_vulkan_readback_release(((struct later_pixels *)pixels)->readback);
	free(pixels);
}

static struct host_render_later_pixels *stream_read_target_later(void *context, uint32_t number, uint32_t width,
	uint32_t height)
{
	struct stream_target *target = target_get(number);
	struct later_pixels *later;
	int format;

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	if (pending_clear.active && pending_clear.color_id == number)
		pending_clear_flush(1, 0, 0);
	if (!target || target->depth || target->width != width || target->height != height ||
		!(later = calloc(1, sizeof(*later))))
	{
		return NULL;
	}
	target_resolve(target);
	later->readback = xgpu_vulkan_readback_begin(target->image, 0, &format);
	if (!later->readback)
	{
		free(later);
		return NULL;
	}
	later->pixels.format = format == XGPU_VULKAN_FORMAT_RGBA16F ? HOST_RENDER_LATER_HALVES :
		format == XGPU_VULKAN_FORMAT_RGBA16 ? HOST_RENDER_LATER_DEEP : HOST_RENDER_LATER_BGRA8;
	later->pixels.wait = later_pixels_wait;
	later->pixels.release = later_pixels_release;
	return &later->pixels;
}

/* ---------- textures */

/* the axes (bit 0 u, 1 v, 2 w) whose border colour the shader draws: none
where the device's samplers have any colour; else every axis addressed by
the border, whatever its colour (the uniforms'), so that the pipeline is the
same for every colour: a draw's is the stage's as the draw before left it
where the game's code sets none, and a pipeline told apart by it (the
device's own colours drawn by the sampler, the others by the shader) was
made as the map was prepared for one colour and missed in play for another
(xgpu_metal_pipeline.m's xgpu_metal_border_axes) */
static uint8_t border_axes(const struct xgpu_stream_sampler *sampler)
{
	uint8_t axes = 0;
	int axis;

	/* (a region of a 2D texture: its border on u and v, the shader's
	whatever the sampler can do) */
	if (sampler->address[0] == XGPU_VULKAN_ADDRESS_REGION)
		return 3 | XGPU_BORDER_REGION;
	/* (the high-res text's distance fields: the shader's, whatever the
	sampler can do) */
	if (sampler->address[2] == XGPU_VULKAN_ADDRESS_MSDF)
		return XGPU_BORDER_MSDF;
	if (stream.capabilities.custom_border_colors)
		return 0;
	for (axis = 0; axis < 3; axis++)
	{
		if (sampler->address[axis] == XGPU_VULKAN_ADDRESS_BORDER)
			axes |= (uint8_t)(1u << axis);
	}
	return axes;
}

/* the sampler the record describes; axes: those whose border the shader
draws, clamped to the edge here */
static VkSampler sampler_get(const struct xgpu_stream_sampler *from, uint8_t axes)
{
	struct xgpu_vulkan_sampler_description to;
	int axis;

	memset(&to, 0, sizeof(to));
	to.minify = from->minify == _filter_point ? XGPU_VULKAN_FILTER_POINT : XGPU_VULKAN_FILTER_LINEAR;
	to.magnify = from->magnify == _filter_point ? XGPU_VULKAN_FILTER_POINT : XGPU_VULKAN_FILTER_LINEAR;
	to.mip = from->mip == _filter_none ? XGPU_VULKAN_MIP_NONE : from->mip == _filter_point ? XGPU_VULKAN_MIP_POINT :
		XGPU_VULKAN_MIP_LINEAR;
	for (axis = 0; axis < 3; axis++)
		to.address[axis] = (axes & (1u << axis)) ? XGPU_VULKAN_ADDRESS_CLAMP : from->address[axis];
	to.anisotropy = (uint8_t)(from->minify == _filter_anisotropic && from->anisotropy > 1 ?
		(from->anisotropy > 16 ? 16 : from->anisotropy) : 1);
	to.lod_bias = from->lod_bias;
	to.min_lod = (float)from->first_level;
	to.border_color = from->border_color;
	return xgpu_vulkan_sampler(&to);
}

/* a stage of a palettized Xbox texture, whose palette's colours are read as
its texture is looked for (xgpu_vulkan_textures.c): a palette is not
watched, so such a stage is looked at again whenever the stages are set,
as every stage was */
static int stage_palettized(const struct xgpu_stream_texture_stage *stage)
{
	return stage->source == _source_texture && stage->palette &&
		((stage->resource_format & D3DFORMAT_FORMAT_MASK) >> D3DFORMAT_FORMAT_SHIFT) == 0x0b;
}

static void stream_set_textures(void *context, const struct host_render_texture_stage stages[XGPU_STREAM_TEXTURE_STAGES])
{
	int index;

	(void)context;
	for (index = 0; index < XGPU_STREAM_TEXTURE_STAGES; index++)
	{
		const struct xgpu_stream_texture_stage *stage = &stages[index].stage;

		/* (only the stages that changed are looked at again, and copied: the
		guest sends all four when any changes, and a draw's textures were a
		noticeable part of the render thread's time on a headset) */
		if (!memcmp(&stream.stages[index], &stages[index], sizeof(stages[index])))
		{
			if (stage_palettized(stage))
				stream.textures_dirty |= 1u << index;
			continue;
		}
		if (memcmp(&stream.stages[index].stage.sampler, &stage->sampler, sizeof(stage->sampler)))
		{
			stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_SAMPLERS;
			stream.uniforms_dirty = 1;
		}
		stream.textures_dirty |= 1u << index;
		stream.stages[index] = stages[index];
		/* (the shader draws the border of a 2D or 3D texture's sampler) */
		stream.border[index] = stage->source != _source_none && stage->sampler_type != _xgpu_sampler_cube &&
			stage->sampler_type != _xgpu_sampler_2d_layered ? border_axes(&stage->sampler) : 0;
	}
}

/* a copy of a target the draw draws into, which it samples (Vulkan cannot
sample an attachment of the pass): copied again once the target has been
drawn into since */
static struct xgpu_vulkan_image *feedback_copy(uint32_t number, struct stream_target *target)
{
	const struct xgpu_vulkan_image_description *description;
	const struct xgpu_vulkan_image_description *source = xgpu_vulkan_image_description(target->image);

	if (target->depth)
		return target->image;
	description = stream.feedback ? xgpu_vulkan_image_description(stream.feedback) : NULL;
	if (!description || description->width != target->width || description->height != target->height ||
		description->depth_or_layers != target->layers || description->format != source->format)
	{
		struct xgpu_vulkan_image_description made;

		coalesced_draw_flush();
		xgpu_vulkan_image_destroy(stream.feedback);
		memset(&made, 0, sizeof(made));
		made.type = target->layers > 1 ? XGPU_VULKAN_IMAGE_2D_ARRAY : XGPU_VULKAN_IMAGE_2D;
		made.format = source->format;
		made.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
		made.width = target->width;
		made.height = target->height;
		made.depth_or_layers = target->layers;
		made.levels = 1;
		stream.feedback = xgpu_vulkan_image_create(&made);
		stream.feedback_target = 0;
	}
	if (stream.feedback && (stream.feedback_target != number || stream.feedback_written != target->written))
	{
		uint32_t layer;

		coalesced_draw_flush();
		for (layer = 0; layer < target->layers; layer++)
			xgpu_vulkan_image_copy(target->image, 0, layer, stream.feedback, 0, layer);
		stream.feedback_target = number;
		stream.feedback_written = target->written;
	}
	return stream.feedback ? stream.feedback : target->image;
}

/* a render target sampled with its mip levels: its levels' targets copied
into an image of them all, the levels past them made from the last; copied
again only once a level's target has been drawn into since */
static struct xgpu_vulkan_image *composite_get(const struct host_render_texture_stage *source)
{
	const struct xgpu_stream_texture_stage *stage = &source->stage;
	struct composite *composite;
	uint32_t level, rendered = stage->rendered_levels, levels = stage->levels;
	struct stream_target *base = target_get(stage->target);
	uint32_t layers = base ? base->layers : 1;
	uint8_t format = base ? xgpu_vulkan_image_description(base->image)->format : XGPU_VULKAN_FORMAT_BGRA8;
	int changed;

	if (levels > XGPU_STREAM_MIP_LEVELS)
		levels = XGPU_STREAM_MIP_LEVELS;
	if (rendered > levels)
		rendered = levels;
	for (composite = stream.composites; composite; composite = composite->next)
	{
		if (composite->data == stage->data && composite->width == stage->width && composite->height == stage->height &&
			composite->levels == levels && composite->layers == layers && composite->format == format)
			break;
	}
	if (!composite)
	{
		struct xgpu_vulkan_image_description made;

		composite = calloc(1, sizeof(*composite));
		if (!composite)
			return NULL;
		composite->data = stage->data;
		composite->width = stage->width;
		composite->height = stage->height;
		composite->levels = levels;
		composite->layers = layers;
		composite->format = format;
		memset(&made, 0, sizeof(made));
		made.type = layers > 1 ? XGPU_VULKAN_IMAGE_2D_ARRAY : XGPU_VULKAN_IMAGE_2D;
		made.format = format;
		made.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
		made.width = stage->width;
		made.height = stage->height;
		made.depth_or_layers = layers;
		made.levels = levels ? levels : 1;
		composite->image = xgpu_vulkan_image_create(&made);
		composite->rendered_levels = ~0u;
		composite->next = stream.composites;
		stream.composites = composite;
	}
	if (!composite->image)
		return NULL;
	changed = rendered != composite->rendered_levels;
	for (level = 0; level < rendered && !changed; level++)
	{
		changed = source->levels[level].target != composite->level_targets[level] ||
			source->levels[level].written != composite->level_written[level];
	}
	if (!changed)
		return composite->image;
	composite->rendered_levels = rendered;
	for (level = 0; level < rendered; level++)
	{
		struct stream_target *target = target_get(source->levels[level].target);

		composite->level_targets[level] = source->levels[level].target;
		composite->level_written[level] = source->levels[level].written;
		if (!target)
			continue;
		target_resolve_kept(target);
		coalesced_draw_flush();
		{
			uint32_t layer;

			for (layer = 0; layer < target->layers && layer < layers; layer++)
				xgpu_vulkan_image_copy(target->image, 0, layer, composite->image, level, layer);
		}
	}
	/* levels the game did not render come from the ones it did */
	if (rendered < composite->levels)
	{
		coalesced_draw_flush();
		xgpu_vulkan_image_make_levels(composite->image, rendered ? rendered : 1);
	}
	return composite->image;
}

/* the stages' images and samplers for a draw */
static void textures_bind(void)
{
	uint32_t serial = host_memory_watch_serial();
	unsigned int dirty = stream.textures_dirty;
	int index;

	/* (a watched page written: any texture may be read again; a target
	drawn into sampled: its copy is checked at each draw. Otherwise the
	stages that did not change keep what they have: each stage's image
	and sampler are its own stage's alone, and the targets' changes mark
	them all) */
	if (serial != stream.textures_serial || stream.feedback_bound)
		dirty = TEXTURES_ALL;
	if (!dirty)
		return;
	stream.textures_dirty = 0;
	stream.textures_serial = serial;
	stream.feedback_bound = 0;
	for (index = 0; index < XGPU_STREAM_TEXTURE_STAGES; index++)
	{
		const struct host_render_texture_stage *source = &stream.stages[index];
		const struct xgpu_stream_texture_stage *stage = &source->stage;
		struct xgpu_vulkan_texture *texture = &stream.textures[index];
		struct xgpu_stream_sampler effective;

		if (!(dirty & (1u << index)))
			continue;
		effective = stage->sampler;
		/* Never apply DLSS/FSR negative MIP LOD bias to model normal/ORM maps:
		 * sampling normals past Nyquist causes severe GGX/RR_NORMAL aliasing. */
		if ((index == XGPU_SPIRV_BINDING_NORMAL_MAP || index == XGPU_SPIRV_BINDING_ORM_MAP) &&
			effective.lod_bias < 0.0f)
			effective.lod_bias = 0.0f;
		texture->image = NULL;
		texture->kind = stage->sampler_type == _xgpu_sampler_3d ? XGPU_VULKAN_IMAGE_3D :
			stage->sampler_type == _xgpu_sampler_cube ? XGPU_VULKAN_IMAGE_CUBE :
			stage->sampler_type == _xgpu_sampler_2d_layered ? XGPU_VULKAN_IMAGE_2D_ARRAY : XGPU_VULKAN_IMAGE_2D;
		/* (the sampler kept while its stage's is the same: most changes of
		a stage are of its texture) */
		if (stage->source == _source_none)
		{
			texture->sampler = VK_NULL_HANDLE;
		}
		else if (stream.sampler_valid[index] && stream.sampler_axes[index] == stream.border[index] &&
			!memcmp(&stream.sampler_from[index], &effective, sizeof(effective)))
		{
			texture->sampler = stream.sampler_made[index];
		}
		else
		{
			texture->sampler = sampler_get(&effective, stream.border[index]);
			memcpy(&stream.sampler_from[index], &effective, sizeof(effective));
			stream.sampler_axes[index] = stream.border[index];
			stream.sampler_made[index] = texture->sampler;
			stream.sampler_valid[index] = 1;
		}
		if (stage->source == _source_target)
		{
			struct stream_target *target = target_get(stage->target);

			if (!target)
				continue;
			/* (read as the view may still be drawn into: its samples
			kept, #1882) */
			target_resolve_kept(target);
			if (stage->levels)
			{
				texture->image = composite_get(source);
			}
			else if (stage->drawn && stage->drawn == stage->target && stage->target == stream.color)
			{
				/* (drawn into by this draw: its copy, checked at each draw) */
				texture->image = feedback_copy(stage->target, target);
				stream.feedback_bound = 1;
			}
			else
			{
				texture->image = target->image;
			}
		}
		else if (stage->source == _source_texture || stage->source == XGPU_STREAM_SOURCE_IMAGE)
		{
			coalesced_draw_flush();
			texture->image = xgpu_vulkan_textures_get(stage);
		}
		/* (an image of another kind than the shader samples: none) */
		if (texture->image)
		{
			const struct xgpu_vulkan_image_description *description = xgpu_vulkan_image_description(texture->image);
			uint8_t kind = description->type;

			if (kind != texture->kind && !(kind == XGPU_VULKAN_IMAGE_2D_ARRAY && texture->kind == XGPU_VULKAN_IMAGE_2D))
				texture->image = NULL;
		}
	}
	/* (the images' uploads may have ended the targets' pass) */
	targets_bind();
}

/* ---------- pipelines */

/* the per-pixel lighting's lights' registers (xgpu_backend.h's
XGPU_MODEL_LIGHT_REGISTER: c[-82], c[-79] to c[-69], c[-57]) */
#define MODEL_LIGHT_FIRST (96 - 82)
#define MODEL_LIGHT_LAST (96 - 69)
#define MODEL_LIGHT_OWN_LIGHTS (96 - 57)
/* the screen conversion's registers (c[-38], c[-37]) */
#define SCREEN_CONVERSION (96 - 38)

/* bits first to end - 1 of a mask of the 192 registers */
static void registers_mask(uint32_t first, uint32_t end, uint64_t mask[3])
{
	int word;

	for (word = 0; word < 3; word++)
	{
		uint32_t low = first > (uint32_t)word * 64 ? first - (uint32_t)word * 64 : 0;
		uint32_t high = end < (uint32_t)word * 64 + 64 ? (end > (uint32_t)word * 64 ? end - (uint32_t)word * 64 : 0) : 64;

		mask[word] = low >= high ? 0 : (high - low == 64 ? ~(uint64_t)0 : (((uint64_t)1 << (high - low)) - 1) << low);
	}
}

/* (count registers from first about to be written with values: mark the
corresponding bits in constants_both_changed where any differs; returns 1 if
any bytes changed, 0 if already identical) */
static int constants_both_changed(uint32_t first, const void *values, uint32_t count)
{
	uint32_t local = first >= XGPU_STREAM_PREVIOUS_CONSTANTS ? first - XGPU_STREAM_PREVIOUS_CONSTANTS : first;
	uint64_t changed[3];

	if (!memcmp(stream.constants[first], values, (size_t)count * sizeof(stream.constants[0])))
		return 0;
	registers_mask(local, local + count, changed);
	stream.constants_both_changed[0] |= changed[0];
	stream.constants_both_changed[1] |= changed[1];
	stream.constants_both_changed[2] |= changed[2];
	return 1;
}

static void stream_set_constants(void *context, const struct xgpu_stream_constants *record)
{
	uint32_t count = record->count;
	uint64_t changed[3];

	(void)context;
	/* (display.temporal_aa: the previous frame's alone) */
	if (record->first >= XGPU_STREAM_PREVIOUS_CONSTANTS)
	{
		if (record->first < 2 * XGPU_STREAM_PREVIOUS_CONSTANTS)
		{
			if (count > 2 * XGPU_STREAM_PREVIOUS_CONSTANTS - record->first)
				count = 2 * XGPU_STREAM_PREVIOUS_CONSTANTS - record->first;
			if (constants_both_changed(record->first, record->values, count))
				memcpy(stream.constants[record->first], record->values, (size_t)count * sizeof(stream.constants[0]));
		}
		return;
	}
	if (count > 192 - record->first)
		count = 192 - record->first;
	/* (and the previous frame's the same, until a record sets them apart) */
	if (motion.on && constants_both_changed(XGPU_STREAM_PREVIOUS_CONSTANTS + record->first, record->values, count))
		memcpy(stream.constants[XGPU_STREAM_PREVIOUS_CONSTANTS + record->first], record->values,
			(size_t)count * sizeof(stream.constants[0]));
	if (!memcmp(stream.constants[record->first], record->values, (size_t)count * sizeof(stream.constants[0])))
		return;
	memcpy(stream.constants[record->first], record->values, (size_t)count * sizeof(stream.constants[0]));
	/* (uploaded again for the draws that read them) */
	registers_mask(record->first, record->first + count, changed);
	stream.constants_changed[0] |= changed[0];
	stream.constants_changed[1] |= changed[1];
	stream.constants_changed[2] |= changed[2];
	stream.constants_both_changed[0] |= changed[0];
	stream.constants_both_changed[1] |= changed[1];
	stream.constants_both_changed[2] |= changed[2];
	/* (the world's projection or the screen conversion: the effects' views) */
	if (record->first < 4 || (record->first <= SCREEN_CONVERSION + 1 && record->first + count > SCREEN_CONVERSION))
		stream.uniforms_effect = stream.effect_valid = 0;
	if ((record->first <= MODEL_LIGHT_LAST && record->first + count > MODEL_LIGHT_FIRST) ||
		(record->first <= MODEL_LIGHT_OWN_LIGHTS && record->first + count > MODEL_LIGHT_OWN_LIGHTS))
	{
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_LIGHTS;
		stream.uniforms_dirty = 1;
	}
}

static void stream_vertex_program(void *context, const struct xgpu_stream_vertex_program *record)
{
	uint64_t hash = record->hash[0] | ((uint64_t)record->hash[1] << 32);

	(void)context;
	program_keep(stream.programs, hash, record, XGPU_STREAM_HEADER_SIZE(record->header));
}

static void stream_vertex_lighting(void *context, const struct xgpu_stream_vertex_lighting *record)
{
	uint64_t hash = record->hash[0] | ((uint64_t)record->hash[1] << 32);

	(void)context;
	program_keep(stream.lightings, hash, record, sizeof(*record));
}

static void stream_pipeline_define(void *context, const struct xgpu_stream_pipeline_define *record)
{
	(void)context;
	glass_batch_flush();
	/* (a number defined again is another pipeline) */
	if (record->id && record->id < XGPU_STREAM_PIPELINES)
	{
		stream.pipelines[record->id].state = XGPU_STREAM_PIPELINE_UNKNOWN;
		stream.stand_ins[record->id] = 0;
		stream.pipeline_gen[record->id]++;
		if (!stream.pipeline_gen[record->id])
			stream.pipeline_gen[record->id] = 1;
		if (sky.planet_entries)
			sky.planet_entries[record->id].state = XGPU_STREAM_PIPELINE_UNKNOWN;
	}
	if (record->id == stream.pipeline_id)
		stream.pipeline_id = 0;
}

/* ---------- the shaders (SPIR-V, xgpu_spirv.c)

The stream sends the vertex programs and pixel programs as the guest's
structures' bytes (xgpu_stream.h): they become the host's structures
(xgpu_shader.h, whose unsigned longs are 8 bytes here) field by field. */

static void vertex_program_convert(const struct xgpu_stream_vertex_program *record, struct xgpu_vertex_program *program)
{
	uint32_t count = record->instruction_count;

	memset(program, 0, sizeof(*program));
	if (count > XGPU_VERTEX_PROGRAM_MAXIMUM)
		count = XGPU_VERTEX_PROGRAM_MAXIMUM;
	program->instruction_count = count;
	memcpy(program->instructions, record->instructions, (size_t)count * sizeof(program->instructions[0]));
	program->hash = record->hash[0] | ((unsigned long long)record->hash[1] << 32);
	program->projects = (unsigned char)(record->projects != 0);
}

static void vertex_lighting_convert(const struct xgpu_stream_vertex_lighting *record,
	struct nv2a_vertex_lighting *lighting)
{
	memset(lighting, 0, sizeof(*lighting));
	if (!record)
		return;
	lighting->lights = record->lights;
	lighting->normal_instruction = record->normal_instruction;
	lighting->normal_register = record->normal_register;
	lighting->position_instruction = record->position_instruction;
	lighting->position_register = record->position_register;
	lighting->world_found = record->world_found != 0;
	lighting->world_instruction = record->world_instruction;
	lighting->world_register = record->world_register;
}

static void pixel_program_convert(const struct xgpu_stream_pixel_program *wire, struct xgpu_pixel_program *program)
{
	memset(program, 0, sizeof(*program));
	memcpy(program->stages, wire->stages, sizeof(program->stages));
	program->combiner_count = wire->combiner_count <= 8 ? wire->combiner_count : 8;
	memcpy(program->combiners, wire->combiners, sizeof(program->combiners));
	program->mux_msb = wire->mux_msb;
	memcpy(&program->final, wire->final, sizeof(program->final));
	program->fog = wire->fog;
	program->fog_mode = wire->fog_mode;
	program->alpha_test = wire->alpha_test;
	program->alpha_test_samples = wire->alpha_test_samples;
	program->count_samples = wire->count_samples;
	program->coverage_alpha = wire->coverage_alpha;
	program->point_threshold = wire->point_threshold;
	program->per_pixel_lighting = wire->per_pixel_lighting;
	program->dynamic_lights = wire->dynamic_lights;
	program->multiview = wire->multiview;
	program->source_blend = wire->source_blend;
	program->ambient_occlusion = wire->ambient_occlusion;
	program->lightmap_filter = wire->lightmap_filter;
	program->hdr = wire->hdr;
}

/* debug.gpu_dump_shaders (HALO_VULKAN_SHADERS) writes each module into its
folder as it is made */
static void shader_dump(const char *name, const struct xgpu_spirv_module *module)
{
	char path[1024];
	FILE *file;

	if (!stream.shader_folder)
		return;
	snprintf(path, sizeof(path), "%s/%s.spv", stream.shader_folder, name);
	if ((file = fopen(path, "wb")) != NULL)
	{
		fwrite(module->words, 4, module->count, file);
		fclose(file);
	}
}

static uint32_t bytes_hash(const void *data, size_t size)
{
	const unsigned char *bytes = data;
	uint32_t hash = 2166136261u;
	size_t index;

	for (index = 0; index < size; index++)
		hash = (hash ^ bytes[index]) * 16777619u;
	return hash;
}

/* how a VR effect fades under its pipeline's blend (XGPU_SPIRV_FADE_*): to
its blend's nothing, which leaves the target as it is. The effects' blends
(rasterizer_xbox.c's framebuffer blend functions): alpha blend, multiply,
double multiply, add, subtract, min, max, alpha-multiply add. */
static int effect_fade(const struct xgpu_stream_pipeline_key *key)
{
	if (!key->blend)
		return XGPU_SPIRV_FADE_NONE;
	switch (key->blend_operation)
	{
	case XGPU_BLEND_MIN:
		return XGPU_SPIRV_FADE_TO_WHITE;
	case XGPU_BLEND_MAX:
	case XGPU_BLEND_REVERSE_SUBTRACT:
		return XGPU_SPIRV_FADE_COLOR;
	case XGPU_BLEND_ADD:
		break;
	default:
		return XGPU_SPIRV_FADE_NONE;
	}
	if (key->blend_source == XGPU_BLEND_SOURCE_ALPHA &&
		(key->blend_destination == XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA || key->blend_destination == XGPU_BLEND_ONE))
		return XGPU_SPIRV_FADE_ALPHA;
	if (key->blend_source == XGPU_BLEND_ONE && key->blend_destination == XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA)
		return XGPU_SPIRV_FADE_COLOR_ALPHA;
	if (key->blend_destination == XGPU_BLEND_ONE)
		return XGPU_SPIRV_FADE_COLOR;
	if ((key->blend_source == XGPU_BLEND_DESTINATION_COLOR && key->blend_destination == XGPU_BLEND_ZERO) ||
		(key->blend_source == XGPU_BLEND_ZERO && key->blend_destination == XGPU_BLEND_SOURCE_COLOR))
		return XGPU_SPIRV_FADE_TO_WHITE;
	if (key->blend_source == XGPU_BLEND_DESTINATION_COLOR && key->blend_destination == XGPU_BLEND_SOURCE_COLOR)
		return XGPU_SPIRV_FADE_TO_GREY;
	return XGPU_SPIRV_FADE_NONE;
}

/* the shaders' debugging switches (HALO_GPU_DEBUG_T0, _FLAT), each read once
(the render thread's; Windows's getenv locks and scans the environment);
-1 until read */
static int debug_texture0 = -1, debug_flat = -1, debug_grid_log = -1;

static int debug_switch(const char *variable, int *cached)
{
	if (*cached < 0)
		*cached = getenv(variable) != NULL;
	return *cached;
}

/* the vertex constants a pipeline's vertex shader reads, and their run */
static void constants_read_set(struct stream_pipeline *entry, const unsigned long long read[3])
{
	int number;

	entry->constants_first = entry->constants_end = 0;
	for (number = 0; number < 3; number++)
		entry->constants_read[number] = (uint64_t)read[number];
	for (number = 0; number < 192; number++)
	{
		if (!(read[number >> 6] & (1ull << (number & 63))))
			continue;
		if (entry->constants_first == entry->constants_end)
			entry->constants_first = (uint8_t)number;
		entry->constants_end = (uint8_t)(number + 1);
	}
	registers_mask(entry->constants_first, entry->constants_end, entry->constants_run);
}


/* display.hdr: a pipeline whose draws blend in the shader orders its own
triangles over the same pixel by the device's fragment shader interlock,
reading and writing its target as a storage image (xgpu_spirv_options
interlock), where the device's reads are not in rasterization order and
the draw can take its depth and stencil tests before its shader: it writes
neither, nor replaces its depth. Not a VR effect's nor a view of several
eyes' (the VR mode draws SDR); a flat screen's soft effect's
(display.soft_particles) can be, its fade before the blend. Else its
triangles over the same pixel are unordered (docs/hdr.md, "ceiling"). */
static int interlocked(const struct xgpu_stream_pipeline_define *definition)
{
	const struct xgpu_stream_pipeline_key *key = &definition->key;
	struct xgpu_pixel_program pixel;

	if (key->color_format != XGPU_FORMAT_RGBA16F || !stream.capabilities.color_read ||
		!XGPU_HDR_SHADER_BLENDS(key->pixel.hdr) || stream.capabilities.raster_order ||
		!stream.capabilities.pixel_interlock || key->views > 1 ||
		(key->pixel.vr_effect && key->views != XGPU_MULTIVIEW_NONE))
		return 0;
	if (key->depth_test && key->depth_write)
		return 0;
	if (key->stencil_test && (key->stencil_write_mask & 0xff) &&
		(key->stencil_fail != XGPU_STENCIL_KEEP || key->stencil_depth_fail != XGPU_STENCIL_KEEP ||
		key->stencil_pass != XGPU_STENCIL_KEEP))
		return 0;
	pixel_program_convert(&definition->pixel_program, &pixel);
	pixel.material_maps = xgpu_pixel_program_material_maps(&pixel, definition->key.pixel.texture_modes);
	return !xgpu_pixel_program_depth_stage(&pixel);
}

/* display.rt_reflections (docs/rt-plan/2-reflections.md, xgpu.h's
XGPU_TEXTURE_MODES_RT_REFLECTION): the class a pipeline's pixel shader
traces its reflection's texel as, where the device has ray queries, its
texture 3 is the game's reflection lookup (CUBEMAP, DOT_REFLECT_SPECULAR or
its constant's), one view, and its vertex shader can hand the pixel its
world position: its lighting's, or (the level's surfaces, their vertices in
the world) its position as it is (world_position_input); else 0, the cube
map */
static uint8_t rt_reflection_of(const struct xgpu_stream_pipeline_key *key,
	const struct nv2a_vertex_lighting *lighting, BOOL *world_position_input, BOOL *world_position_projected)
{
	unsigned long reflection = XGPU_RT_REFLECTION_OF(key->pixel.texture_modes);
	unsigned long stage3 = (key->pixel.texture_modes >> 15) & 0x1f;

	*world_position_input = *world_position_projected = FALSE;
	if (!reflection || !stream.capabilities.ray_queries || key->immediate || key->views != XGPU_MULTIVIEW_NONE ||
		(stage3 != 0x03 && stage3 != 0x0c && stage3 != 0x12))
		return 0;
	if (xgpu_spirv_vertex_world_position(lighting))
		return (uint8_t)reflection;
	if (XGPU_RT_REFLECTION_WORLD_VERTICES(reflection))
	{
		*world_position_input = TRUE;
		return (uint8_t)reflection;
	}
	/* (glass, the level's or an object's: the point its program projects,
	the world's) */
	if (reflection == XGPU_RT_REFLECTION_GLASS)
	{
		*world_position_projected = TRUE;
		return (uint8_t)reflection;
	}
	return 0;
}

/* M6: a pipeline lit by the light grid in its light input's place said
where its program is not affine in that light (xgpu_spirv_pixel_light:
drawn with the grid's light substituted for it), and, checking
(HALO_LT_GRID_LOG=1), every one; with its combiners' words: each stage's
rgb (c) and alpha (a) inputs as register.mapping (a: its alpha), > the
registers written (AB, CD, sum), then the final combiner's A to G */
static void lt_light_report(const struct xgpu_pixel_program *pixel, uint64_t hash)
{
	char words[640] = { 0 };
	const char *why = NULL;
	int stage_light, affine = xgpu_spirv_pixel_light(pixel, &stage_light, &why), length = 0;
	unsigned long stage;
	int portion, input;

	/* A GRID_LIT effect that never reads v0 gets the grid multiplied
	into the final colour. Only a negative result signals a failed
	affinity check and supplies a reason. */
	if (affine >= 0 && !getenv("HALO_LT_GRID_LOG"))
		return;
	for (stage = 0; stage < pixel->combiner_count && stage < 8 && length < (int)sizeof(words) - 64; stage++)
	{
		for (portion = 0; portion < 2; portion++)
		{
			const struct xgpu_combiner_portion *part = &pixel->combiners[stage].portions[portion];

			length += snprintf(words + length, sizeof(words) - (size_t)length, "%s%lu%c[", stage || portion ? " " : "",
				stage, portion ? 'a' : 'c');
			for (input = 0; input < 4; input++)
				length += snprintf(words + length, sizeof(words) - (size_t)length, "%s%u.%u%s", input ? "," : "",
					(unsigned)part->inputs[input].reg, (unsigned)part->inputs[input].mapping,
					part->inputs[input].alpha ? "a" : "");
			length += snprintf(words + length, sizeof(words) - (size_t)length, "%s%s%s>%u,%u,%u]",
				part->ab_dot ? " ab.dot" : "", part->cd_dot ? " cd.dot" : "", part->mux ? " mux" : "",
				(unsigned)part->ab, (unsigned)part->cd, (unsigned)part->sum);
		}
	}
	for (input = 0; pixel->final.present && input < 7 && length < (int)sizeof(words) - 16; input++)
		length += snprintf(words + length, sizeof(words) - (size_t)length, "%s%u.%u%s", input ? "," : " final[",
			(unsigned)pixel->final.inputs[input].reg, (unsigned)pixel->final.inputs[input].mapping,
			pixel->final.inputs[input].alpha ? "a" : "");
	if (pixel->final.present && length < (int)sizeof(words) - 2)
		snprintf(words + length, sizeof(words) - (size_t)length, "]");
	host_logf(HOST_LOG_WARN, "vulkan: light grid: vertex program %08x%08x's light input %s%s (lightmap stage %d, "
		"hdr %x): %s", (unsigned)(hash >> 32), (unsigned)hash, affine > 0 ? "lit, affine" :
		affine == 0 ? "unused, grid applied to output" : "NOT AFFINE, drawn with the grid's light substituted: ",
		why ? why : "", stage_light,
		(unsigned)pixel->hdr, words);
}

/* a pipeline's shaders for a variant: made if the pipeline has none for it;
0 if they cannot be */
static int pipeline_shaders(struct stream_pipeline *entry, const struct xgpu_stream_pipeline_define *definition,
	const struct variant *variant)
{
	static const struct nv2a_vertex_lighting environment = { .lights = XGPU_ENVIRONMENT_LIGHTING };
	const struct xgpu_stream_pipeline_key *key = &definition->key;
	uint64_t hash = key->vertex_program[0] | ((uint64_t)key->vertex_program[1] << 32);
	struct program_entry *program_record, *lighting_record;
	struct xgpu_vertex_program *program;
	struct xgpu_pixel_program pixel;
	struct nv2a_vertex_lighting model, light_normal;
	const struct nv2a_vertex_lighting *lighting;
	const char *light_why;
	int light_stage;
	struct xgpu_spirv_options options;
	struct xgpu_spirv_module module;
	unsigned long packed = key->immediate ? 0 : key->packed_attributes;
	unsigned long integers = key->immediate ? 0 : variant->integer_attributes;
	char name[96];

	/* (made in this variant: the draw's usual answer, a compare; the
	programs looked for only where its shaders are made) */
	if (entry->state == XGPU_STREAM_PIPELINE_MADE && !memcmp(&entry->variant, variant, sizeof(*variant)))
		return 1;
	program_record = program_find(stream.programs, hash);
	lighting_record = program_find(stream.lightings, hash);
	if (entry->state == XGPU_STREAM_PIPELINE_FAILED || !program_record)
	{
		entry->state = XGPU_STREAM_PIPELINE_FAILED;
		return 0;
	}
	entry->variant = *variant;
	entry->vertex_shader = entry->pixel_shader = VK_NULL_HANDLE;
	/* (a model lighting program's normal and position, or a structure's
	lightmap pass's own) */
	vertex_lighting_convert(lighting_record ? lighting_record->record : NULL, &model);
	/* (display.ambient_occlusion "world": lit for each vertex, the ambient
	light handed on apart) */
	model.split = key->lighting == _lighting_model_split;
	lighting = key->lighting == _lighting_none ? NULL : key->lighting == _lighting_environment ? &environment : &model;
	memset(&options, 0, sizeof(options));
	memcpy(options.border, variant->border, sizeof(options.border));
	options.multiview = key->views;
	options.foveated = variant->foveated;
	options.count_samples = key->pixel.count_samples != 0;
	/* (display.hdr: a draw blending in its shader reads its target's
	pixel, each sample's own) */
	options.input_samples = key->samples > 1 ? key->samples : 1;
	/* (and, where the device's reads are not in rasterization order, its
	own triangles over the same pixel ordered by the interlock: interlocked) */
	entry->interlocked = 0;
	if (interlocked(definition) && !glass.making && !decal.making)
	{
		options.interlock = options.input_samples > 1 && stream.capabilities.sample_interlock ?
			XGPU_SPIRV_INTERLOCK_SAMPLE : XGPU_SPIRV_INTERLOCK_PIXEL;
		options.interlock_mask = key->color_mask & 15;
		entry->interlocked = 1;
	}
	options.debug_texture0 = debug_switch("HALO_GPU_DEBUG_T0", &debug_texture0);
	options.debug_flat = debug_switch("HALO_GPU_DEBUG_FLAT", &debug_flat);
	options.reversed_depth = XGPU_VULKAN_REVERSED_DEPTH;
	options.subgroups = stream.capabilities.subgroups;
	/* (display.temporal_aa: a window's objects' variant, its motion too) */
	options.motion = (motion.making != 0 || prepass.motion_making || material.making) && !decal.making;
	/* (the light-transport pass: its surfaces and twins, its light model) */
	options.light_transport = variant->light_transport;
	options.linear_target = variant->linear_target;
	/* (display.rt_reflections: rt_reflection_of) */
	entry->rt_reflection = rt_reflection_of(key, lighting, &options.world_position_input,
		&options.world_position_projected);
	/* (forward glass's layer's variant: glass_trace) */
	options.glass_layer = glass.making != 0;
	/* (a deferred decal's variant: its colour into the material pass's
	targets, unlit (the compose lights it), decal_draw) */
	options.decal_gbuffer = decal.making;
	if (decal.making)
		entry->rt_reflection = 0;
	program = malloc(sizeof(*program));
	if (!program)
		return 0;
	vertex_program_convert(program_record->record, program);
	/* (M6, the light-transport pass on: a draw whose vertex program lights
	its diffuse colour by the game's model lighting, with no lighting of
	its own (a transparent: generic lit, glass's diffuse pass), whose pixel
	program's colour that light reaches: lit by the light grid in its light
	input's place, by the normal that lighting lit by, handed on; whatever
	the game's grid choice (xgpu_draw_lt_grid leaves glass out, its group
	being a specular kind, and the blends other than alpha), as the light
	input is light whatever the draw's blend) */
	entry->lt_light = 0;
	pixel_program_convert(&definition->pixel_program, &pixel);
	/* (the light-transport pass on: a draw that fogs reads the volumetric
	fog in its fog register's place, lt/fog.glsl) */
	entry->lt_fog = variant->light_transport && pixel.fog && !decal.making;
	options.lt_fog = entry->lt_fog;
	if (variant->light_transport && !decal.making && !lighting && (!pixel.dynamic_lights ||
		pixel.dynamic_lights == XGPU_DYNAMIC_LIGHTS_GRID) && xgpu_spirv_vertex_light(program, &light_normal) &&
		xgpu_spirv_pixel_light(&pixel, &light_stage, &light_why) != 0)
	{
		entry->lt_light = 1;
		options.lt_vertex_light = TRUE;
		if (light_normal.lights)
		{
			lighting = &light_normal;
			options.lt_vertex_normal = TRUE;
		}
	}
	/* (... and a draw the game left unlit for the grid, HALO_HDR_KIND_LIT:
	a particle (shader_effect, tinted in v1), a detail object (tinted in v0);
	the grid's light multiplies its colour linearly) */
	else if (variant->light_transport && !lighting && pixel.dynamic_lights == XGPU_DYNAMIC_LIGHTS_GRID_LIT)
	{
		entry->lt_light = 1;
		options.lt_lit_colour = TRUE;
	}
	/* (checking, HALO_LT_GRID_LOG=1: a draw with the pass on whose program
	adds a lightmap to its vertex light, as glass's diffuse pass does, left
	to read that lightmap: none should be) */
	else if (variant->light_transport && getenv("HALO_LT_GRID_LOG") &&
		xgpu_spirv_pixel_light(&pixel, &light_stage, &light_why) != 0 && light_stage >= 0)
		host_logf(HOST_LOG_WARN, "vulkan: light grid: pipeline %08x%08x reads its lightmap (stage %d) with the pass "
			"on (blend %u, lights %u)", (unsigned)(hash >> 32), (unsigned)hash, light_stage,
			(unsigned)definition->key.blend, (unsigned)pixel.dynamic_lights);
	entry->inputs = (uint16_t)xgpu_spirv_vertex_inputs(program, lighting);
	if (xgpu_spirv_vertex_shader(program, packed, integers, lighting, &options, &module))
	{
		snprintf(name, sizeof(name), "vs%08x%08x_%lx_%lx_%u_view%u_fovea%u%s", (unsigned)(hash >> 32), (unsigned)hash,
			packed, integers, key->lighting, key->views, variant->foveated, options.motion ? "_motion" : "");
		shader_dump(name, &module);
		entry->vertex_shader = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
		constants_read_set(entry, module.constants_read);
	}
	free(program);
	pixel_program_convert(&definition->pixel_program, &pixel);
	pixel.material_maps = xgpu_pixel_program_material_maps(&pixel, definition->key.pixel.texture_modes);
	pixel.rt_reflection = entry->rt_reflection;
	/* (a deferred decal's colour as Halo's: no light of the grid's, no
	display.hdr shaping, the compose's light and the tone map after) */
	if (decal.making)
	{
		pixel.dynamic_lights = 0;
		pixel.hdr = 0;
	}
	if (entry->lt_light)
	{
		if (!options.lt_lit_colour)
			pixel.dynamic_lights = XGPU_DYNAMIC_LIGHTS_GRID;
		lt_light_report(&pixel, hash);
	}
	/* (a VR effect's, where its program leaves the effects' textures free) */
	entry->effect = entry->effect_tests_depth = 0;
	if (key->pixel.vr_effect && key->pixel.vr_effect <= XGPU_SPIRV_EFFECT_THICK && xgpu_spirv_effect_possible(&pixel))
	{
		entry->effect = key->pixel.vr_effect;
		entry->effect_tests_depth = xgpu_pixel_program_depth_stage(&pixel) != 0;
		options.effect = key->pixel.vr_effect;
		options.effect_fade = effect_fade(key);
	}

	if (xgpu_spirv_pixel_shader(&pixel, &options, &module))
	{
		snprintf(name, sizeof(name), "ps_%08x_%02x%02x%02x%02x_fovea%u_effect%u%u%s", bytes_hash(&definition->pixel_program,
			sizeof(definition->pixel_program)), options.border[0], options.border[1], options.border[2], options.border[3],
			variant->foveated, (unsigned)options.effect, (unsigned)options.effect_fade, options.motion ? "_motion" :
			options.glass_layer ? "_glass" : options.decal_gbuffer ? "_decal" : "");
		shader_dump(name, &module);
		entry->pixel_shader = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
	}
	if (entry->vertex_shader && entry->pixel_shader)
	{
		entry->state = XGPU_STREAM_PIPELINE_MADE;
		return 1;
	}
	/* (one that fails is not tried again for every draw) */
	entry->state = XGPU_STREAM_PIPELINE_FAILED;
	host_logf(HOST_LOG_WARN, "vulkan: the shaders of a pipeline (vertex program %08x%08x) cannot be made",
		(unsigned)(hash >> 32), (unsigned)hash);
	return 0;
}

/* a definition whose pixel shader has display.ambient_occlusion "world"'s
light */
static int world_definition(const struct xgpu_stream_pipeline_define *definition)
{
	return (definition->pixel_program.ambient_occlusion & XGPU_AMBIENT_OCCLUSION_WORLD) != 0;
}

/* the variant the draws have now */
static void variant_current(const struct xgpu_stream_pipeline_key *key, struct variant *variant)
{
	memset(variant, 0, sizeof(*variant));
#ifdef HALO_VR
	variant->foveated = host_vulkan_vr_foveated() != 0;
#endif
	variant->integer_attributes = key->immediate ? 0 : stream.integer_attributes;
	variant->light_transport = xgpu_vulkan_lt_mode() != 0;
	memcpy(variant->border, stream.border, sizeof(variant->border));
}

static int stream_pipeline(void *context, uint32_t id, const struct xgpu_stream_pipeline_define *definition)
{
	struct stream_pipeline *entry;
	const struct xgpu_stream_pipeline_key *key = &definition->key;
	struct xgpu_vulkan_pipeline_description *pipeline = &stream.pipeline;

	(void)context;
	stream.pipeline_id = 0;
	if (!id || id >= XGPU_STREAM_PIPELINES)
		return 0;
	entry = &stream.pipelines[id];
	stream.definitions[id] = definition;
	/* (made at first in the variant the draws have now, to tell the guest
	whether it can be; display.ambient_occlusion "world"'s not: made at
	their first draw, or after the load where they have a stand-in) */
	if (entry->state == XGPU_STREAM_PIPELINE_UNKNOWN && !world_definition(definition))
	{
		struct variant variant;

		variant_current(key, &variant);
		pipeline_shaders(entry, definition, &variant);
	}
	if (entry->state != XGPU_STREAM_PIPELINE_MADE &&
		!(entry->state == XGPU_STREAM_PIPELINE_UNKNOWN && world_definition(definition)))
	{
		return 0;
	}
	stream.pipeline_id = id;
	stream.definition = definition;
	memset(pipeline, 0, sizeof(*pipeline));
	pipeline->blend = key->blend;
	pipeline->blend_source = key->blend_source;
	pipeline->blend_destination = key->blend_destination;
	pipeline->blend_operation = key->blend_operation;
	pipeline->color_mask = key->color_mask;
	pipeline->depth_test = key->depth_test;
	pipeline->depth_function = key->depth_function;
	pipeline->depth_write = key->depth_write;
	/* (a VR z-sprite's puff is nearer than its card, which the scene's
	depth would cut where it stands on a floor: its shader tests the depth
	it computes against the scene's, sampled, and writes none) */
	if (entry->effect_tests_depth)
		pipeline->depth_test = pipeline->depth_write = 0;
	pipeline->stencil_test = key->stencil_test;
	pipeline->stencil_function = key->stencil_function;
	pipeline->stencil_fail = key->stencil_fail;
	pipeline->stencil_depth_fail = key->stencil_depth_fail;
	pipeline->stencil_pass = key->stencil_pass;
	pipeline->stencil_read_mask = (uint8_t)key->stencil_read_mask;
	pipeline->stencil_write_mask = (uint8_t)key->stencil_write_mask;
	pipeline->cull = key->cull;
	pipeline->front_counter_clockwise = key->front_counter_clockwise;
	pipeline->cull_front = key->cull_front;
	pipeline->fill = key->fill;
	pipeline->depth_bias = key->depth_bias;
	/* (the targets' formats: XGPU_FORMAT_NONE, _BGRA8, _D24S8, _RGBA16F,
	_RGBA16) */
	pipeline->color_format = key->color_format == XGPU_FORMAT_BGRA8 ? XGPU_VULKAN_FORMAT_BGRA8 :
		key->color_format == XGPU_FORMAT_RGBA16F && stream.capabilities.color_read ? XGPU_VULKAN_FORMAT_RGBA16F :
		key->color_format == XGPU_FORMAT_RGBA16 && stream.capabilities.deep_sdr ? XGPU_VULKAN_FORMAT_RGBA16 :
		XGPU_VULKAN_FORMAT_NONE;
	/* (display.hdr: a tag that blends in the shader, which reads the pixel
	it draws over: the pipeline's blending off) */
	pipeline->color_read = pipeline->color_format == XGPU_VULKAN_FORMAT_RGBA16F &&
		XGPU_HDR_SHADER_BLENDS(key->pixel.hdr);
	pipeline->color_store = pipeline->color_read && entry->interlocked;
	pipeline->depth_format = key->depth_format == 2 ? XGPU_VULKAN_FORMAT_D24S8 : XGPU_VULKAN_FORMAT_NONE;
	pipeline->samples = key->samples > 1 ? key->samples : 1;
	return 1;
}

static void stream_pipeline_stand_in(void *context, uint32_t id, uint32_t stand_in,
	const struct xgpu_stream_pipeline_define *definition)
{
	(void)context;
	stream.stand_ins[id] = (uint16_t)stand_in;
	if (stand_in)
		stream.definitions[stand_in] = definition;
}

static void stream_draw_state(void *context, const struct xgpu_stream_dynamic_state *dynamic,
	const struct xgpu_stream_draw_uniforms *uniforms, uint32_t uniforms_serial)
{
	(void)context;
	if (dynamic)
	{
		if (memcmp(stream.dynamic.blend_color, dynamic->blend_color, sizeof(stream.dynamic.blend_color)))
		{
			stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_BLEND;
			stream.uniforms_dirty = 1;
		}
		if (memcmp(stream.dynamic.viewport, dynamic->viewport, sizeof(stream.dynamic.viewport)))
		{
			stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_VR;
			stream.uniforms_dirty = 1;
			stream.effect_valid = 0;
		}
		/* (the VR effects' views are of the depth range too) */
		if (memcmp(stream.dynamic.depth_range, dynamic->depth_range, sizeof(stream.dynamic.depth_range)))
			stream.uniforms_effect = stream.effect_valid = 0;
		memcpy(&stream.dynamic, dynamic, sizeof(stream.dynamic));
	}
	if (uniforms && (!stream.uniforms_set || uniforms_serial != stream.uniforms_serial))
	{
		if (stream.uniforms_set &&
			!memcmp(&stream.uniforms, uniforms, offsetof(struct xgpu_stream_draw_uniforms, material)))
		{
			if (memcmp(stream.uniforms.material, uniforms->material, sizeof(stream.uniforms.material)))
			{
				memcpy(stream.uniforms.material, uniforms->material, sizeof(stream.uniforms.material));
				stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_MATERIAL;
				stream.uniforms_dirty = 1;
			}
		}
		else
		{
			stream.uniforms = *uniforms;
			stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_BASE | UNIFORMS_DIRTY_MATERIAL;
			stream.uniforms_dirty = 1;
		}
		stream.uniforms_serial = uniforms_serial;
		stream.uniforms_set = 1;
	}
}

static void color_from_argb(uint32_t argb, float color[4])
{
	color[0] = (float)((argb >> 16) & 0xff) / 255.0f;
	color[1] = (float)((argb >> 8) & 0xff) / 255.0f;
	color[2] = (float)(argb & 0xff) / 255.0f;
	color[3] = (float)(argb >> 24) / 255.0f;
}

/* the VR effects' views (xgpu_vulkan_effects.h) into the uniforms: the
eyes', or foveated the eyes' peripheries and insets, as the uniforms' eye
corrections and insets have them (host_vulkan_vr_uniforms, made first), for
a projection (c[-96] to c[-93], c[-38], c[-37]) and the screen conversion,
in the viewport and depth range drawn with; their clip transforms into
clip (NULL: not wanted). flat: a flat screen's one view instead
(display.soft_particles), the game's own. The count made. */
static int effect_views(const struct xgpu_spirv_uniforms *to, const float projection[6][4], const float scale[4],
	const float offset[4], float screen_offset, int flat, float (*unproject)[4][4], float (*eye)[4], float (*clip)[4][4])
{
	struct xgpu_vulkan_effects_view made;
	float depth_range[2];
#ifdef HALO_VR
	int foveated = host_vulkan_vr_foveated(), view, count = 0;
#endif

	depth_range[0] = stream.dynamic.depth_range[0] >= 0.0f && stream.dynamic.depth_range[0] <= 1.0f ?
		stream.dynamic.depth_range[0] : 0.0f;
	depth_range[1] = stream.dynamic.depth_range[1] >= 0.0f && stream.dynamic.depth_range[1] <= 1.0f ?
		stream.dynamic.depth_range[1] : 1.0f;
	/* (a flat screen's, display.soft_particles: one view, the game's own,
	no eye's correction nor inset) */
	if (flat)
	{
		(void)to;
		if (!xgpu_vulkan_effects_view(projection, scale, offset, screen_offset, NULL, NULL, stream.dynamic.viewport,
			depth_range, &made))
			return 0;
		memcpy(unproject[0], made.unproject, sizeof(made.unproject));
		memcpy(eye[0], made.eye, sizeof(made.eye));
		if (clip)
			memcpy(clip[0], made.clip, sizeof(made.clip));
		return 1;
	}
#ifdef HALO_VR
	for (view = 0; view < (foveated ? 4 : 2); view++)
	{
		if (!xgpu_vulkan_effects_view(projection, scale, offset, screen_offset, to->eye_correction[foveated ? view >> 1 :
			view], foveated ? to->fovea_view[view] : NULL, stream.dynamic.viewport, depth_range, &made))
			continue;
		memcpy(unproject[view], made.unproject, sizeof(made.unproject));
		memcpy(eye[view], made.eye, sizeof(made.eye));
		if (clip)
			memcpy(clip[view], made.clip, sizeof(made.clip));
		count++;
	}
	return count;
#else
	(void)to;
	return 0;
#endif
}

/* the vertex constants a pipeline reads, in the ring for this submission:
uploaded again only where one of them was set since the last upload, or
that upload lacks one, and then only the run from the first of them to the
last (the range bound is the 192 registers', but the shader reads no
other) */
static int constants_update(const struct stream_pipeline *entry, uint64_t serial)
{
	const uint64_t *read = entry->constants_read;
	uint8_t *to;
	int word;

	if (stream.constants_uploaded == serial &&
		!(read[0] & (stream.constants_changed[0] | ~stream.constants_valid[0])) &&
		!(read[1] & (stream.constants_changed[1] | ~stream.constants_valid[1])) &&
		!(read[2] & (stream.constants_changed[2] | ~stream.constants_valid[2])))
		return 1;
	to = stream_upload(CONSTANTS_RANGE, 256, &stream.constants_range);
	if (!to)
		return 0;
	if (entry->constants_end > entry->constants_first)
		memcpy(to + (size_t)entry->constants_first * sizeof(stream.constants[0]), stream.constants[entry->constants_first],
			(size_t)(entry->constants_end - entry->constants_first) * sizeof(stream.constants[0]));
	for (word = 0; word < 3; word++)
	{
		stream.constants_valid[word] = entry->constants_run[word];
		stream.constants_changed[word] = 0;
	}
	stream.constants_uploaded = serial;
	return 1;
}

/* both frames' vertex constants (bank 0 and bank 1) a motion-writing or
material-pass pipeline reads, in the ring for this submission: uploaded again
only where a read register changed in either bank or was outside the last
upload's run, copying only [constants_first .. constants_end) of each bank */
static int constants_both_update(const struct stream_pipeline *entry, uint64_t serial)
{
	const uint64_t *read = entry->constants_read;
	uint8_t *to;
	int word;

	if (stream.constants_both_uploaded == serial &&
		!(read[0] & (stream.constants_both_changed[0] | ~stream.constants_both_valid[0])) &&
		!(read[1] & (stream.constants_both_changed[1] | ~stream.constants_both_valid[1])) &&
		!(read[2] & (stream.constants_both_changed[2] | ~stream.constants_both_valid[2])))
		return 1;
	to = stream_upload((uint32_t)sizeof(stream.constants), 256, &stream.constants_both_range);
	if (!to)
		return 0;
	if (entry->constants_end > entry->constants_first)
	{
		size_t offset = (size_t)entry->constants_first * sizeof(stream.constants[0]);
		size_t bytes = (size_t)(entry->constants_end - entry->constants_first) * sizeof(stream.constants[0]);
		size_t bank1 = (size_t)XGPU_STREAM_PREVIOUS_CONSTANTS * sizeof(stream.constants[0]);

		memcpy(to + offset, stream.constants[entry->constants_first], bytes);
		memcpy(to + bank1 + offset, stream.constants[XGPU_STREAM_PREVIOUS_CONSTANTS + entry->constants_first], bytes);
	}
	for (word = 0; word < 3; word++)
	{
		stream.constants_both_valid[word] = entry->constants_run[word];
		stream.constants_both_changed[word] = 0;
	}
	stream.constants_both_uploaded = serial;
	return 1;
}

/* the uniforms both stages read and the vertex constants, in the ring for
this submission (with the VR effects' views, for a VR effect's draw) */
/* the draw's fog register's factor as its pixel program finds it
(xgpu_spirv.c's fog_register), for lt/material_draw.frag's MODEL: 0 none
(a factor of 1), D3DFOG_EXP, _EXP2 or _LINEAR's 1-3 of the program's fog
parameters, 4 the vertex's fog itself */
static float material_fog(void)
{
	const struct xgpu_stream_pixel_program *program = stream.definition ? &stream.definition->pixel_program : NULL;

	if (!program || !program->fog)
		return 0.0f;
	return program->fog_mode == D3DFOG_EXP || program->fog_mode == D3DFOG_EXP2 ||
		program->fog_mode == D3DFOG_LINEAR ? (float)program->fog_mode : 4.0f;
}

/* the water's refraction (the struct refraction above): whether a pipeline
draws it, its class's with the light pass (xgpu_spirv.c's lt_refraction:
its shaders made with the pass on) */
static int refraction_drawn(const struct stream_pipeline *entry)
{
	return entry->rt_reflection == XGPU_RT_REFLECTION_REFRACTION && entry->variant.light_transport;
}

/* its view in the uniforms, the window's own (a flat screen's, as
display.soft_particles' effects have it: effect_views): the world point at
a pixel and depth (effect_unproject[0]: columns), a world point's pixel
(effect_unproject[1]: rows, xgpu_vulkan_effects_view's project) and the eye
(effect_eye[0]); all 0 where the view cannot be inverted (nothing bent:
xgpu_spirv.c's water_refraction finds no point) */
static void refraction_uniforms(struct xgpu_spirv_uniforms *to, const struct xgpu_stream_draw_uniforms *from)
{
	struct xgpu_vulkan_effects_view made;
	float projection[6][4], depth_range[2];

	memcpy(projection, stream.constants[0], 4 * sizeof(projection[0]));
	memcpy(projection[4], stream.constants[SCREEN_CONVERSION], 2 * sizeof(projection[0]));
	depth_range[0] = stream.dynamic.depth_range[0] >= 0.0f && stream.dynamic.depth_range[0] <= 1.0f ?
		stream.dynamic.depth_range[0] : 0.0f;
	depth_range[1] = stream.dynamic.depth_range[1] >= 0.0f && stream.dynamic.depth_range[1] <= 1.0f ?
		stream.dynamic.depth_range[1] : 1.0f;
	if (!xgpu_vulkan_effects_view((const float (*)[4])projection, from->viewport_scale, from->viewport_offset,
		from->screen_offset, NULL, NULL, stream.dynamic.viewport, depth_range, &made))
		return;
	memcpy(to->effect_unproject[0], made.unproject, sizeof(made.unproject));
	memcpy(to->effect_unproject[1], made.project, sizeof(made.project));
	memcpy(to->effect_eye[0], made.eye, sizeof(made.eye));
}

static int uniforms_update(const struct stream_pipeline *entry, int upload_constants)
{
	uint64_t serial = xgpu_vulkan_serial();
	int effect = entry->effect;
	/* (display.soft_particles: a flat screen's effect, of no views) */
	int effect_flat = effect && stream.definition && stream.definition->key.views == XGPU_MULTIVIEW_NONE;
	/* (the water's refraction: the window's view, refraction_uniforms) */
	int refracted = !effect && refraction_drawn(entry);
	int is_sky_draw = (sky.category == SKY_CATEGORY || sky.category == SKY_LIGHT_CATEGORY);
	uint32_t sky_planet_code = 0;
	uint32_t blood_decal_code = 0;
	/* (the constant depth bias, reversed depth's: the pipeline's and the
	dynamic state's; for non-biased blended LESSEQUAL non-depth-writing draws,
	add a tie-breaker so coplanar decals & transparent strips do not Z-fight or
	trigger 8x8 coarse-Z tile rejection against Mode 2 VisBuf depth where
	lt2_visbuf.vert's CPU vk_rows rounds by a few ULPs from D3D8 projection) */
	float depth_bias = 0.0f;
	if (XGPU_VULKAN_REVERSED_DEPTH && stream.definition)
	{
		int visbuf_primary = xgpu_vulkan_lt2_primary_mode() != 0;
		float raw_bias = stream.definition->key.depth_bias ? stream.dynamic.depth_bias[1] : 0.0f;

		if (decal.drawing && visbuf_primary)
		{
			if (raw_bias > -64.0f)
				raw_bias = -64.0f;
			depth_bias = xgpu_reversed_depth_bias(1, raw_bias);
		}
		else if (stream.definition->key.depth_bias)
		{
			if (visbuf_primary && !stream.definition->key.depth_write && stream.definition->key.depth_test &&
				raw_bias > -32.0f)
				raw_bias = -32.0f;
			depth_bias = xgpu_reversed_depth_bias(1, raw_bias);
		}
		else if (!stream.definition->key.depth_write && stream.definition->key.depth_test &&
			stream.definition->key.depth_function == XGPU_COMPARE_LESS_EQUAL &&
			(stream.definition->key.blend || XGPU_HDR_SHADER_BLENDS(stream.definition->key.pixel.hdr)))
		{
			depth_bias = xgpu_reversed_depth_bias(1, visbuf_primary ? -32.0f : -2.0f);
		}
	}

	if (is_sky_draw && stream.uniforms.material[0] >= 16384.0f &&
		(((uint32_t)(stream.uniforms.material[0] + 0.5f)) & 0x4000u) != 0u)
	{
		struct xgpu_vulkan_image *color_img = target_image(stream.color);
		int linear_out = !sky.layer_target && color_img &&
			xgpu_vulkan_image_description(color_img)->format == XGPU_VULKAN_FORMAT_RGBA16F;
		unsigned alpha_fn = stream.definition &&
			stream.definition->pixel_program.alpha_test >= D3DCMP_NEVER &&
			stream.definition->pixel_program.alpha_test <= D3DCMP_ALWAYS ?
			(unsigned)(stream.definition->pixel_program.alpha_test - D3DCMP_NEVER + 1) : 0u;

		sky_planet_code = (uint32_t)(stream.uniforms.material[0] + 0.5f);
		if (linear_out)
			sky_planet_code |= 64u;
		sky_planet_code |= (alpha_fn & 15u) << 7;
	}
	if (decal.blood_drawing && decal.making > 0 && stream.uniforms.material[0] >= 32768.0f &&
		(((uint32_t)(stream.uniforms.material[0] + 0.5f)) & 0x8000u) != 0u)
	{
		blood_decal_code = (((uint32_t)(stream.uniforms.material[0] + 0.5f)) & 0x80FFu) |
			(((uint32_t)decal.making & 15u) << 8);
	}
	uint32_t rt_eval_frame_at = xgpu_vulkan_rt_eval_frame_at();
	uint32_t vis_counter = xgpu_vulkan_visibility_counter();
	int lt_mode_on = xgpu_vulkan_lt_mode() != 0;

	if ((sky_planet_code | blood_decal_code) != stream.sky_planet_code)
	{
		stream.sky_planet_code = sky_planet_code | blood_decal_code;
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_MATERIAL;
		stream.uniforms_dirty = 1;
	}
	if (effect && stream.uniforms_effect != 1 + effect_flat)
	{
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_EFFECT;
		stream.uniforms_dirty = 1;
	}
	if (refracted && stream.uniforms_effect != UNIFORMS_REFRACTION)
	{
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_EFFECT;
		stream.uniforms_dirty = 1;
	}
	if (depth_bias != stream.depth_bias)
	{
		stream.depth_bias = depth_bias;
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_DEPTH_BIAS;
		stream.uniforms_dirty = 1;
	}
	if (material_fog() != stream.material_fog)
	{
		stream.material_fog = material_fog();
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_MATERIAL;
		stream.uniforms_dirty = 1;
	}
	if (material.flags != stream.material_flags)
	{
		stream.material_flags = material.flags;
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_MATERIAL;
		stream.uniforms_dirty = 1;
	}
	if (material.is_model != stream.material_is_model ||
		(material.is_model && memcmp(material.relief, stream.material_relief, sizeof(material.relief)) != 0))
	{
		stream.material_is_model = material.is_model;
		memcpy(stream.material_relief, material.relief, sizeof(stream.material_relief));
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_MATERIAL;
		stream.uniforms_dirty = 1;
	}
	if (!stream.made_valid || stream.made_is_sky_draw != is_sky_draw ||
		(!is_sky_draw && stream.made_rt_eval_frame_at != rt_eval_frame_at))
	{
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_MATERIAL;
		stream.uniforms_dirty = 1;
	}
	if (stream.made_visibility_counter != vis_counter)
	{
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_VISIBILITY;
		stream.uniforms_dirty = 1;
	}
	if (!stream.tint_valid || stream.tint_valid != 1 + lt_mode_on)
	{
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_BASE;
		stream.uniforms_dirty = 1;
	}
#ifdef HALO_VR
	if (memcmp(stream.made_vr_viewport, stream.dynamic.viewport, sizeof(stream.made_vr_viewport)))
	{
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_VR;
		stream.uniforms_dirty = 1;
	}
#endif
	if (stream.uniforms_dirty || stream.uniforms_uploaded != serial)
	{
		const struct xgpu_stream_draw_uniforms *from = &stream.uniforms;
		struct xgpu_spirv_uniforms *ring = stream_upload(UNIFORMS_RANGE, 256, &stream.uniforms_range);
		/* Incremental shadow copy in stream.made: only re-copy/re-convert
		sections whose dirty bits are set, avoiding full memset + ps_c0/c1 +
		texture_border + model_lights work when only material[] or depth_bias
		changed between consecutive draws. */
		struct xgpu_spirv_uniforms *to = &stream.made;
		uint32_t dirty = stream.uniforms_dirty_mask;
		int stage, light;

		if (!ring)
			return 0;
		if (!stream.made_valid)
		{
			memset(to, 0, sizeof(*to));
			dirty = UNIFORMS_DIRTY_ALL;
			stream.made_valid = 1;
		}
		if (dirty & UNIFORMS_DIRTY_BASE)
		{
			memcpy(to->viewport_scale, from->viewport_scale, sizeof(to->viewport_scale));
			memcpy(to->viewport_offset, from->viewport_offset, sizeof(to->viewport_offset));
			to->point_size = from->point_size;
			to->screen_offset = from->screen_offset;
			to->alpha_reference = from->alpha_reference;
			memcpy(to->ps_c0, from->ps_c0, sizeof(to->ps_c0));
			memcpy(to->ps_c1, from->ps_c1, sizeof(to->ps_c1));
			memcpy(to->ps_final_c0, from->ps_final_c0, sizeof(to->ps_final_c0));
			memcpy(to->ps_final_c1, from->ps_final_c1, sizeof(to->ps_final_c1));
			memcpy(to->fog_color, from->fog_color, sizeof(to->fog_color));
			memcpy(to->fog_parameters, from->fog_parameters, sizeof(to->fog_parameters));
			memcpy(to->bump_matrix, from->bump_matrix, sizeof(to->bump_matrix));
			memcpy(to->bump_luminance, from->bump_luminance, sizeof(to->bump_luminance));
			memcpy(to->texture_scale, from->texture_scale, sizeof(to->texture_scale));
			/* (display.ambient_occlusion "world": the draw's object) */
			to->world_ao[0] = from->world_ao[0];
			to->world_ao[1] = from->world_ao[1];
			to->world_ao[2] = from->world_ao[2];
			to->world_ao[3] = from->world_ao[3];
			/* (the enhanced dynamic lights' tint: in linear light, or, with the
			ray-traced lighting's light model (xgpu_vulkan_lt_mode), gamma, as
			the gel pass multiplies it; worked out again where the colour or the
			model changed) */
			if (!stream.tint_valid || stream.tint_valid != 1 + lt_mode_on ||
				memcmp(stream.tint_from, from->ps_final_c0, sizeof(stream.tint_from)))
			{
				for (stage = 0; stage < 3; stage++)
					stream.tint[stage] = lt_mode_on ? from->ps_final_c0[stage] : powf(from->ps_final_c0[stage], 2.2f);
				memcpy(stream.tint_from, from->ps_final_c0, sizeof(stream.tint_from));
				stream.tint_valid = 1 + lt_mode_on;
			}
			memcpy(to->dynamic_light_tint, stream.tint, 3 * sizeof(to->dynamic_light_tint[0]));
			to->dynamic_light_tint[3] = 1.0f;
		}
#ifdef HALO_VR
		if (dirty & UNIFORMS_DIRTY_VR)
		{
			host_vulkan_vr_uniforms(to, stream.dynamic.viewport);
			memcpy(stream.made_vr_viewport, stream.dynamic.viewport, sizeof(stream.made_vr_viewport));
		}
#endif
		if (dirty & UNIFORMS_DIRTY_VISIBILITY)
		{
			to->visibility_counter = (float)vis_counter;
			stream.made_visibility_counter = vis_counter;
		}
		if (dirty & UNIFORMS_DIRTY_DEPTH_BIAS)
			to->depth_bias = stream.depth_bias;
		if (dirty & UNIFORMS_DIRTY_MATERIAL)
		{
			/* (the material pass's: the draw's material, and where the frame's
			animated values start: lt/material_draw.frag; on sky draws preserve
			from->material[0..7] intact for lt/sky_planet.frag) */
			memcpy(to->material, from->material, sizeof(to->material));
			if (is_sky_draw)
			{
				if (sky_planet_code)
					to->material[0] = (float)sky_planet_code;
			}
			else if (blood_decal_code)
			{
				to->material[0] = (float)blood_decal_code;
			}
			else
			{
				to->material[1] = (float)rt_eval_frame_at;
				to->material[3] = stream.material_fog;
				if (stream.material_is_model)
				{
					to->material[4] = stream.material_relief[0];
					to->material[5] = stream.material_relief[1];
					to->material[6] = stream.material_relief[2];
				}
				to->material[7] = stream.material_flags;
			}
			stream.made_is_sky_draw = is_sky_draw;
			stream.made_rt_eval_frame_at = rt_eval_frame_at;
		}
		if (dirty & UNIFORMS_DIRTY_BLEND)
			memcpy(to->blend_constant, stream.dynamic.blend_color, sizeof(to->blend_constant));
		if (dirty & UNIFORMS_DIRTY_SAMPLERS)
		{
			for (stage = 0; stage < 4; stage++)
			{
				const struct xgpu_stream_sampler *sampler = &stream.stages[stage].stage.sampler;

				color_from_argb(sampler->border_color, to->texture_border[stage]);
				to->texture_border_linear[stage] = sampler->magnify >= _filter_linear || sampler->minify >= _filter_linear ?
					1.0f : 0.0f;
			}
		}
		if (dirty & UNIFORMS_DIRTY_LIGHTS)
		{
			/* the per-pixel lighting's lights: vertex constants (xgpu_backend.h) */
			for (light = 0; light < XGPU_MODEL_LIGHT_COUNT; light++)
				memcpy(to->model_lights[light], stream.constants[XGPU_MODEL_LIGHT_REGISTER(light)], sizeof(to->model_lights[0]));
		}
		stream.uniforms_effect = 0;
		if (effect)
		{
			/* (made again only where what they are made of changed) */
			if (!stream.effect_valid || memcmp(stream.effect_scale, from->viewport_scale, sizeof(stream.effect_scale)) ||
				memcmp(stream.effect_offset, from->viewport_offset, sizeof(stream.effect_offset)) ||
				memcmp(stream.effect_viewport, stream.dynamic.viewport, sizeof(stream.effect_viewport)) ||
				stream.effect_screen_offset != from->screen_offset || stream.effect_flat != effect_flat)
			{
				float projection[6][4];

				memcpy(projection, stream.constants[0], 4 * sizeof(projection[0]));
				memcpy(projection[4], stream.constants[SCREEN_CONVERSION], 2 * sizeof(projection[0]));
				memset(stream.effect_unproject, 0, sizeof(stream.effect_unproject));
				memset(stream.effect_eye, 0, sizeof(stream.effect_eye));
				effect_views(to, (const float (*)[4])projection, from->viewport_scale, from->viewport_offset,
					from->screen_offset, effect_flat, stream.effect_unproject, stream.effect_eye, NULL);
				memcpy(stream.effect_scale, from->viewport_scale, sizeof(stream.effect_scale));
				memcpy(stream.effect_offset, from->viewport_offset, sizeof(stream.effect_offset));
				memcpy(stream.effect_viewport, stream.dynamic.viewport, sizeof(stream.effect_viewport));
				stream.effect_screen_offset = from->screen_offset;
				stream.effect_flat = effect_flat;
				stream.effect_valid = 1;
			}
			memcpy(to->effect_unproject, stream.effect_unproject, sizeof(to->effect_unproject));
			memcpy(to->effect_eye, stream.effect_eye, sizeof(to->effect_eye));
			stream.uniforms_effect = 1 + effect_flat;
			stream.made_has_effect = 1;
		}
		else if (refracted)
		{
			memset(to->effect_unproject, 0, sizeof(to->effect_unproject));
			memset(to->effect_eye, 0, sizeof(to->effect_eye));
			refraction_uniforms(to, from);
			stream.uniforms_effect = UNIFORMS_REFRACTION;
			stream.made_has_effect = 1;
		}
		else if (stream.made_has_effect)
		{
			memset(to->effect_unproject, 0, sizeof(to->effect_unproject));
			memset(to->effect_eye, 0, sizeof(to->effect_eye));
			stream.made_has_effect = 0;
		}
		memcpy(ring, to, sizeof(*to));
		stream.made_count++;
		stream.uniforms_dirty = 0;
		stream.uniforms_dirty_mask = 0;
		stream.uniforms_uploaded = serial;
	}
	if (upload_constants && !constants_update(entry, serial))
		return 0;
	/* (the constants' upload may have begun another submission) */
	return stream.uniforms_uploaded == xgpu_vulkan_serial();
}

/* ---------- vertices */

static struct xgpu_vulkan_buffer *segment_buffer(int32_t segment)
{
	if (segment < 0 || segment >= MIRROR_SEGMENT_MAXIMUM)
		return NULL;
	if (!stream.segments[segment])
		stream.segments[segment] = xgpu_vulkan_buffer_create_mirror(MIRROR_SEGMENT_SIZE);
	return stream.segments[segment];
}

static void stream_mirror_write(void *context, const struct xgpu_stream_mirror_write *record)
{
	(void)context;
	if ((uint64_t)record->offset + record->size > MIRROR_SEGMENT_SIZE)
		return;
	glass_batch_flush();
	coalesced_draw_flush();
	xgpu_vulkan_buffer_write(segment_buffer((int32_t)record->segment), record->offset, host_pointer(record->data),
		record->size, record->unused != 0);
}

/* an element's vertex format; the unnormalized shorts read as integers where
there are no SSCALED formats */
static VkFormat element_format(uint8_t format, int *integers)
{
	int scaled = stream.capabilities.scaled_shorts;

	*integers = 0;
	switch (format)
	{
	case _vertex_float1: return VK_FORMAT_R32_SFLOAT;
	case _vertex_float2: return VK_FORMAT_R32G32_SFLOAT;
	case _vertex_float3: case _vertex_float2h: return VK_FORMAT_R32G32B32_SFLOAT;
	case _vertex_float4: return VK_FORMAT_R32G32B32A32_SFLOAT;
	case _vertex_color: return VK_FORMAT_B8G8R8A8_UNORM;
	case _vertex_short1: *integers = !scaled; return scaled ? VK_FORMAT_R16_SSCALED : VK_FORMAT_R16_SINT;
	case _vertex_short2: *integers = !scaled; return scaled ? VK_FORMAT_R16G16_SSCALED : VK_FORMAT_R16G16_SINT;
	case _vertex_short3: *integers = !scaled; return scaled ? VK_FORMAT_R16G16B16_SSCALED : VK_FORMAT_R16G16B16_SINT;
	case _vertex_short4: *integers = !scaled; return scaled ? VK_FORMAT_R16G16B16A16_SSCALED : VK_FORMAT_R16G16B16A16_SINT;
	case _vertex_normshort1: return VK_FORMAT_R16_SNORM;
	case _vertex_normshort2: return VK_FORMAT_R16G16_SNORM;
	case _vertex_normshort3: return VK_FORMAT_R16G16B16_SNORM;
	case _vertex_normshort4: return VK_FORMAT_R16G16B16A16_SNORM;
	case _vertex_byte1: return VK_FORMAT_R8_UNORM;
	case _vertex_byte2: return VK_FORMAT_R8G8_UNORM;
	case _vertex_byte3: return VK_FORMAT_R8G8B8_UNORM;
	case _vertex_byte4: return VK_FORMAT_R8G8B8A8_UNORM;
	case _vertex_packed3: return VK_FORMAT_R32_UINT;
	default: return VK_FORMAT_UNDEFINED;
	}
}

/* The wire declaration can be redefined in place. Compare its elements, not
the decoder's pointer, before reusing the translated formats and bindings. */
static void vertex_attributes(const struct xgpu_stream_layout_define *layout, uint32_t present)
{
	uint32_t count = layout ? layout->element_count : 0, integers = 0, index;
	size_t bytes = count * sizeof(stream.elements[0]);

	if (stream.present == present && stream.element_count == count &&
		stream.element_scaled_shorts == stream.capabilities.scaled_shorts &&
		(!count || !memcmp(stream.elements, layout->elements, bytes)))
		return;
	stream.element_count = count;
	stream.element_scaled_shorts = stream.capabilities.scaled_shorts;
	if (count)
		memcpy(stream.elements, layout->elements, bytes);
	memset(stream.attributes, 0, sizeof(stream.attributes));
	for (index = 0; index < count; index++)
	{
		const struct xgpu_stream_vertex_element *element = &layout->elements[index];
		int integer;

		if (element->reg >= 16 || element->stream >= 16 || !(present & (1u << element->stream)))
			continue;
		stream.attributes[element->reg].format = (uint32_t)element_format(element->format, &integer);
		stream.attributes[element->reg].binding = element->stream;
		stream.attributes[element->reg].offset = element->offset;
		if (integer)
			integers |= 1u << element->reg;
	}
	stream.integer_attributes = (uint16_t)integers;
}

static void stream_set_vertices(void *context, const struct host_render_vertex_input *input)
{
	uint32_t bits;

	(void)context;
	vertex_attributes(input->layout, input->present);
	/* Rebind every present source, even if the guest address is unchanged:
	the submitted inline bytes or mirror segment may have changed. */
	bits = stream.present | input->present;
	stream.present = input->present;
	for (; bits; bits &= bits - 1u)
	{
		unsigned index = (unsigned)__builtin_ctz(bits);
		const struct xgpu_stream_vertex_stream *source = &input->streams[index];
		struct vertex_source *to = &stream.streams[index];

		memset(to, 0, sizeof(*to));
		to->segment_id = -1;
		if (!(input->present & (1u << index)))
			continue;
		stream.strides[index] = (uint16_t)source->stride;
		if (source->segment >= 0)
		{
			to->segment = segment_buffer(source->segment);
			to->segment_id = source->segment;
			to->offset = source->offset;
		}
		else
		{
			to->data = host_pointer(source->data);
			to->bytes = source->bytes;
		}
	}
	memcpy(stream.constant_attributes, input->attributes, sizeof(stream.constant_attributes));
}

/* a stream's vertices for the draw: the mirror's segment, the zero-copy
command stream ring (VK_EXT_external_memory_host), or the data copied into
the upload ring (once a submission) */
static int source_range(struct vertex_source *source, struct xgpu_vulkan_range *range)
{
	if (source->segment)
	{
		range->buffer = xgpu_vulkan_buffer_handle(source->segment);
		range->offset = source->offset;
		return range->buffer != VK_NULL_HANDLE;
	}
	if (xgpu_vulkan_stream_ring_range(source->data, source->bytes, 16, range))
		return 1;
	if (source->uploaded != xgpu_vulkan_serial())
	{
		void *to;

		if (!source->data || !source->bytes)
			return 0;
		to = stream_upload(source->bytes, 16, &source->range);
		if (!to)
			return 0;
		memcpy(to, source->data, source->bytes);
		source->uploaded = xgpu_vulkan_serial();
	}
	*range = source->range;
	return 1;
}

static uint8_t primitive_class(uint32_t primitive)
{
	return primitive == _primitive_points ? XGPU_VULKAN_CLASS_POINTS : primitive <= _primitive_line_strip ?
		XGPU_VULKAN_CLASS_LINES : XGPU_VULKAN_CLASS_TRIANGLES;
}

static uint8_t primitive_topology(uint32_t primitive)
{
	switch (primitive)
	{
	case _primitive_points: return XGPU_VULKAN_TOPOLOGY_POINTS;
	case _primitive_lines: case _primitive_line_loop: return XGPU_VULKAN_TOPOLOGY_LINES;
	case _primitive_line_strip: return XGPU_VULKAN_TOPOLOGY_LINE_STRIP;
	case _primitive_triangle_strip: return XGPU_VULKAN_TOPOLOGY_TRIANGLE_STRIP;
	case _primitive_triangle_fan: return XGPU_VULKAN_TOPOLOGY_TRIANGLE_FAN;
	default: return XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	}
}

/* a draw's vertices and indices: the layout's attributes and the streams'
strides, the streams (bits of present), the inputs' values; count vertices,
or indices (16-bit: in host memory, copied into the ring, or in a buffer
range already, with their bytes for a loop's) */
struct draw_input
{
	const struct xgpu_vulkan_attribute *attributes;
	const uint16_t *strides;
	uint32_t present;
	struct vertex_source *sources;
	const float (*values)[4];
	uint16_t integers;
	uint32_t primitive, count;
	const uint16_t *indices;
	struct xgpu_vulkan_buffer *index_buffer;
	uint32_t index_offset;
	struct xgpu_vulkan_range index_range;
	int32_t vertex_offset;
};

/* the draw's indices in the ring: as they are, or a line loop made a list
of lines, which Vulkan has not */
static int indices_upload(const struct draw_input *input, struct xgpu_vulkan_draw *draw)
{
	uint16_t *to;
	uint32_t index, count = input->count;

	if (input->primitive == _primitive_line_loop)
	{
		if (count < 2 || count > 65536)
			return 0;
		to = stream_upload(count * 2 * sizeof(*to), 16, &draw->indices);
		if (!to)
			return 0;
		for (index = 0; index < count; index++)
		{
			to[index * 2] = input->indices ? input->indices[index] : (uint16_t)index;
			to[index * 2 + 1] = input->indices ? input->indices[(index + 1) % count] : (uint16_t)((index + 1) % count);
		}
		draw->count = count * 2;
		return 1;
	}
	if (input->index_range.buffer)
	{
		draw->indices = input->index_range;
		return 1;
	}
	if (!input->indices)
		return 1;
	if (xgpu_vulkan_stream_ring_range(input->indices, count * 2, 2, &draw->indices))
		return 1;
	to = stream_upload(count * 2, 16, &draw->indices);
	if (!to)
		return 0;
	memcpy(to, input->indices, count * 2);
	return 1;
}

/* A map's enumeration should exercise every native pipeline before play
(and again as a setting changes them: render_enumerate.c). Keep first-use
misses visible, including the key and layout that need it. A pipeline
missed is made on the compilers and its draws skipped until it is (a frame
or two), as Metal's are, never compiled on the render thread: a pipeline is
a compile of tens of milliseconds, and a burst of them waited for stopped
the frame for 230 ms. */
static void pipeline_missed(const struct xgpu_vulkan_pipeline_description *pipeline, uint64_t vertex_program)
{
	const struct xgpu_stream_pipeline_key *key = &stream.definition->key;

	stream.pipeline_misses++;
	host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: vertex %08x%08x, "
		"views %u/%u, layout %08x/%08x, key %08x (textures %u, coverage %u, threshold %u; lighting %u, "
		"occlusion %u, hdr %x, per-pixel %u, lights %u, samples %u/%u, colour %u, depth %u), total %u",
		(unsigned)(vertex_program >> 32), (unsigned)vertex_program, (unsigned)key->views,
		(unsigned)pipeline->view_mask, bytes_hash(pipeline->attributes, sizeof(pipeline->attributes)),
		bytes_hash(pipeline->strides, sizeof(pipeline->strides)), bytes_hash(key, sizeof(*key)),
		(unsigned)key->pixel.texture_modes, (unsigned)key->pixel.coverage_alpha,
		(unsigned)key->pixel.point_threshold, (unsigned)key->lighting, (unsigned)key->pixel.ambient_occlusion,
		(unsigned)key->pixel.hdr, (unsigned)key->pixel.per_pixel_lighting, (unsigned)key->pixel.dynamic_lights,
		(unsigned)key->samples, (unsigned)key->pixel.alpha_test_samples, (unsigned)key->color_format,
		(unsigned)key->depth_format, stream.pipeline_misses);
}

/* ... and shaders not made as the map was prepared, which a world
pipeline's draws (its stand-in's drawn until they are: world_wait) or a
twin's (nothing drawn) wait for */
static void shaders_missed(const char *whose, const struct xgpu_stream_pipeline_define *definition)
{
	const struct xgpu_stream_pipeline_key *key = &definition->key;

	stream.pipeline_misses++;
	host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: %s shaders, vertex %08x%08x, key %08x "
		"(lighting %u, occlusion %u), total %u", whose, (unsigned)key->vertex_program[1],
		(unsigned)key->vertex_program[0], bytes_hash(key, sizeof(*key)), (unsigned)key->lighting,
		(unsigned)key->pixel.ambient_occlusion, stream.pipeline_misses);
}

/* A native key can depend on backend state absent from the manifest.
Detailed traces retain every newly compiled description for comparison
with a later miss in this process; shader handles are process-local. */
static void pipeline_description_trace(const struct xgpu_vulkan_pipeline_description *pipeline,
	uint64_t vertex_program, const struct variant *variant)
{
	static const char hex[] = "0123456789abcdef";
	const unsigned char *bytes = (const unsigned char *)pipeline;
	char description[sizeof(*pipeline) * 2 + 1];
	size_t index;

	if (!stream.trace_pipeline_descriptions)
		return;
	for (index = 0; index < sizeof(*pipeline); index++)
	{
		description[index * 2] = hex[bytes[index] >> 4];
		description[index * 2 + 1] = hex[bytes[index] & 15];
	}
	description[sizeof(*pipeline) * 2] = 0;
	host_logf(HOST_LOG_INFO, "vulkan: pipeline description: preparing=%d vertex=%08x%08x key=%08x "
		"integers=%x foveated=%u border=%u,%u,%u,%u native=%s", stream.preparing,
		(unsigned)(vertex_program >> 32), (unsigned)vertex_program,
		bytes_hash(&stream.definition->key, sizeof(stream.definition->key)),
		(unsigned)variant->integer_attributes, (unsigned)variant->foveated,
		(unsigned)variant->border[0], (unsigned)variant->border[1], (unsigned)variant->border[2],
		(unsigned)variant->border[3], description);
}

/* a VR effect's textures (xgpu_spirv.h): the stages' and past them the
scene's depth, the views' layers of the depth target drawn into (a copy of
them, target_depth_sampled; a multisampled target's, resolved; or, where
no copy can be made, the target's own in a pass that writes none of it:
returns 1 then, the draw's reads_depth), and its bitmap's thickness (the
texture cache's, baked on the effects' workers: xgpu_vulkan_effects.h, none
until it is back). Before the draw's uploads: the copy and the resolve are
ordered among the stream's work. */
static int effect_textures(struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES])
{
	struct stream_target *depth = target_get(stream.depth);
	struct xgpu_vulkan_sampler_description sampler;
	int reads_depth = 0;

	memcpy(textures, stream.textures, sizeof(stream.textures));
	memset(&sampler, 0, sizeof(sampler));
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
	sampler.mip = XGPU_VULKAN_MIP_NONE;
	sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
	sampler.anisotropy = 1;
	/* (a flat screen's, display.soft_particles: its one layer, as the
	shader samples it: xgpu_spirv.c's effect_depth_arrayed) */
	textures[XGPU_SPIRV_EFFECT_DEPTH_BINDING].kind = stream.definition &&
		stream.definition->key.views == XGPU_MULTIVIEW_NONE ? XGPU_VULKAN_IMAGE_2D : XGPU_VULKAN_IMAGE_2D_ARRAY;
	textures[XGPU_SPIRV_EFFECT_DEPTH_BINDING].sampler = xgpu_vulkan_sampler(&sampler);
	textures[XGPU_SPIRV_EFFECT_DEPTH_BINDING].image = NULL;
	if (depth && depth->depth)
	{
		struct xgpu_vulkan_image *copy = NULL;

		if (depth->multisampled && stream.samples)
			target_resolve(depth);
		else if (!(copy = target_depth_sampled(depth)))
			reads_depth = 1;
		textures[XGPU_SPIRV_EFFECT_DEPTH_BINDING].image = copy ? copy : depth->image;
	}
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_LINEAR;
	textures[XGPU_SPIRV_EFFECT_THICKNESS_BINDING].kind = XGPU_VULKAN_IMAGE_2D;
	textures[XGPU_SPIRV_EFFECT_THICKNESS_BINDING].sampler = xgpu_vulkan_sampler(&sampler);
	if (!stream.thickness_known || stream.thickness_serial != stream.textures_serial ||
		stream.thickness_epoch != xgpu_vulkan_textures_thickness_epoch() ||
		memcmp(&stream.thickness_stage, &stream.stages[0].stage, sizeof(stream.thickness_stage)))
	{
		stream.thickness = xgpu_vulkan_textures_thickness(&stream.stages[0].stage);
		stream.thickness_stage = stream.stages[0].stage;
		stream.thickness_serial = stream.textures_serial;
		/* (after the lookup, which may bake again) */
		stream.thickness_epoch = xgpu_vulkan_textures_thickness_epoch();
		stream.thickness_known = 1;
	}
	textures[XGPU_SPIRV_EFFECT_THICKNESS_BINDING].image = stream.thickness;
	return reads_depth;
}

/* a draw of the current pipeline, made and drawn: its shaders for the
draw's variant, its pipeline for the vertex layout, its textures and
uniforms, its vertices and indices; nothing if it cannot be drawn. Apart
(a world pipeline that has a stand-in): its shaders not made here, its
pipeline made apart from the draws (xgpu_vulkan_pipeline_ready), and FALSE
before anything is done where either is not made yet; else TRUE */
/* ---------- the first-person weapon's depth (xgpu_stream.h, "the depth
buffer's two projections")

The weapon's draws mark its pixels with the stencil's first bit, and
write their depth with its own projection: a draw that marks them gives
the projection (first_person_latch), until the target's stencil is cleared
(stream_clear). A flat screen's soft effect (display.soft_particles) is
drawn where the game tests no stencil in two draws, by that bit: over the
world's pixels as ever, and over the weapon's with the scene's depth it
reads remapped to the world's projection (its uniforms' effect_eye[1]:
xgpu_spirv.c's effect_prelude), so that it fades against the weapon's own
distance, not about 5 times it (its near plane's 0.0117 against the
world's 0.0625). Its hardware test passes more of it than that fade
leaves (the weapon's depth stands for a point farther away): a sprite cut
by it is already faded out, so the cut is not seen. Without the setting,
nothing is drawn apart: as the Xbox drew. */

/* the draw's projection's depth line (xgpu_depth_line): the registers as
they are, in the draw's viewport and depth range */
static int draw_depth_line(float line[2])
{
	float projection[6][4];

	memcpy(projection, stream.constants[0], 4 * sizeof(projection[0]));
	memcpy(projection[4], stream.constants[SCREEN_CONVERSION], 2 * sizeof(projection[0]));
	return xgpu_depth_line((const float (*)[4])projection, stream.uniforms.viewport_scale,
		stream.uniforms.viewport_offset, stream.dynamic.depth_range, line);
}

/* a draw that marks the first-person weapon's pixels (the stencil's first
bit replaced with 1, rasterizer_xbox_models.c's STENCIL_MODE_WRITE): their
depth is of its projection */
static void first_person_latch(const struct xgpu_stream_pipeline_key *key)
{
	if (!key->stencil_test || !(key->stencil_write_mask & 1) || key->stencil_pass != XGPU_STENCIL_REPLACE ||
		!(stream.dynamic.stencil_reference & 1) || !stream.depth || !key->depth_write)
		return;
	if (draw_depth_line(stream.first_person_line))
		stream.first_person_depth = stream.depth;
}

/* the weapon's pixels in the depth target drawn into have a projection of
their own (first_person_latch) */
static int first_person_drawn(void)
{
	return stream.first_person_depth && stream.first_person_depth == stream.depth && !stream.preparing;
}

/* a flat screen's soft effect's uniforms over the weapon's pixels: the
draw's (stream.made) with the remap of its scene's depth to the world's
projection in effect_eye[1] (its scale, its offset, 1), in the ring for
this submission (stream.first_person_range); 0 if not */
static int effect_first_person_uniforms(void)
{
	uint64_t serial = xgpu_vulkan_serial();
	struct xgpu_spirv_uniforms *to;
	float world[2], remap[2];

	if (!draw_depth_line(world) || !xgpu_depth_remap(world, stream.first_person_line, remap))
		return 0;
	if (stream.first_person_uploaded == serial && stream.first_person_made == stream.made_count &&
		!memcmp(remap, stream.first_person_remap, sizeof(remap)))
		return 1;
	to = stream_upload(UNIFORMS_RANGE, 256, &stream.first_person_range);
	if (!to)
		return 0;
	memcpy(to, &stream.made, sizeof(*to));
	to->effect_eye[1][0] = remap[0];
	to->effect_eye[1][1] = remap[1];
	to->effect_eye[1][2] = 1.0f;
	to->effect_eye[1][3] = 0.0f;
	memcpy(stream.first_person_remap, remap, sizeof(remap));
	stream.first_person_made = stream.made_count;
	stream.first_person_uploaded = serial;
	return 1;
}

/* (display.temporal_aa's: below) */
static int motion_tables(void);
static int motion_writer(const struct xgpu_stream_pipeline_define *definition);
static int material_blended(const struct xgpu_stream_pipeline_define *definition);
static int motion_drawn_flush(void);
static int pt_fast_path_on(void);
static int skip_model_motion_replay(void);
static int skip_fp_motion_replay(void);
static int pt_primary_wanted(void);
static int pt_primary_preparing(void);
static int material_fog_needed(void);
static uint8_t material_diffuse_format(void);
static uint8_t material_specular_format(void);
static uint8_t material_emission_format(void);

static int motion_target_matches(void)
{
	struct stream_target *color;

	if (xgpu_vulkan_motion_bound())
		return 1;
	if (!motion.drawn_dirty || !motion.drawn_target_image || stream.views > 1 || stream.base != 0)
		return 0;
	color = target_get(stream.color);
	if (!color || !color->image || (stream.samples && color->multisampled) ||
		color->image != motion.drawn_target_image)
		return 0;
	return color->width == motion.drawn_width && color->height == motion.drawn_height;
}

/* whether a draw now is drawn into the window's motion (display.temporal_aa),
and, the bound pipeline's, with its variant that writes it (motion.entries') */
static int draw_motion_drawn(void)
{
	return (motion.objects && !prepass.drawing && !stream.preparing && !sky.capturing && !sky.deferred &&
		motion_target_matches()) || motion.prepare_variant;
}

static int draw_writes_motion(void)
{
	return draw_motion_drawn() && motion_writer(stream.definition) && motion_tables();
}

/* debug.frame_time (HALO_FRAME_TIME: each frame a fixed game time, for runs
that must draw the same pictures every time: the determinism check,
tools/rt2_clips.py): every pipeline the map's preparation did not make is
made and waited for as it is first drawn, whatever the mode, as the replay's
world pipelines are (wait_world), not drawn apart on the compilers, its draw
skipped (or its stand-in drawn) for as many frames as that takes */
static int frames_fixed(void)
{
	static int fixed = -1;

	if (fixed < 0)
	{
		const char *seconds = getenv("HALO_FRAME_TIME");

		fixed = seconds && atof(seconds) > 0.0;
	}
	return fixed;
}

/* the world's pipelines and twins made now and waited for (the replay in
the light-transport mode, or debug.frame_time) */
static int world_waited(void)
{
	return (stream.wait_world && xgpu_vulkan_lt_mode()) || frames_fixed();
}

static void decal_pipeline(struct xgpu_vulkan_pipeline_description *pipeline);
static void material_bind(int into);

static void surface_synth_before_bake(void)
{
	coalesced_draw_flush();
}

static uint8_t pt_linear_mode_for_draw(int sky_planet)
{
	struct stream_target *color_target;
	const struct xgpu_stream_pipeline_key *key;
	int reads_linear_target = 0, s, hdr_blends;
	uint8_t b_on, b_op, b_src, b_dst;

	if (stream.preparing)
	{
		if (!pt_linear.prepare_variant)
			return XGPU_SPIRV_LINEAR_NONE;
	}
	else if (!stream.pt_linear_3d)
		return XGPU_SPIRV_LINEAR_NONE;
	if (prepass.drawing || material.drawing || material.check_drawing || decal.drawing ||
		glass.drawing || sky.capturing || sky_planet || !stream.definition)
		return XGPU_SPIRV_LINEAR_NONE;
	color_target = target_get(stream.color);
	if (!color_target || color_target->depth || !color_target->image)
		return XGPU_SPIRV_LINEAR_NONE;
	for (s = 0; s < 4; s++)
	{
		if (stream.stages[s].stage.source == _source_target)
		{
			struct stream_target *src = target_get(stream.stages[s].stage.target);

			if (src && (stream.preparing ? (!src->depth && src->format == XGPU_VULKAN_FORMAT_RGBA16F) : src->pt_linear))
			{
				reads_linear_target = 1;
				break;
			}
		}
	}
	if (color_target->format != XGPU_VULKAN_FORMAT_RGBA16F)
	{
		if (!stream.preparing)
			color_target->pt_linear = 0;
		/* Active camo step 1: copying linear HDR primary target into 8-bit scratch target. */
		return reads_linear_target ? XGPU_SPIRV_LINEAR_ENCODE : XGPU_SPIRV_LINEAR_NONE;
	}
	if (reads_linear_target)
	{
		if (!stream.preparing)
			color_target->pt_linear = 1;
		return XGPU_SPIRV_LINEAR_SCREEN;
	}
	if (!stream.preparing && !color_target->pt_linear)
		return XGPU_SPIRV_LINEAR_NONE;
	key = &stream.definition->key;
	hdr_blends = stream.capabilities.color_read && XGPU_HDR_SHADER_BLENDS(key->pixel.hdr) &&
		!XGPU_HDR_IS_FLARE(key->pixel.hdr);
	b_on = hdr_blends ? 1 : stream.pipeline.blend;
	b_op = hdr_blends ? (uint8_t)XGPU_HDR_BLEND_OPERATION(key->pixel.hdr) : stream.pipeline.blend_operation;
	b_src = hdr_blends ? (uint8_t)XGPU_HDR_BLEND_SOURCE(key->pixel.hdr) : stream.pipeline.blend_source;
	b_dst = hdr_blends ? (uint8_t)XGPU_HDR_BLEND_DESTINATION(key->pixel.hdr) : stream.pipeline.blend_destination;
	if (b_on && b_op == XGPU_BLEND_ADD &&
		b_src == XGPU_BLEND_DESTINATION_COLOR && b_dst == XGPU_BLEND_SOURCE_COLOR)
		return XGPU_SPIRV_LINEAR_DOUBLE_MUL;
	/* Halo's alpha_multiply_add (ONE, ONE_MINUS_SOURCE_ALPHA) adds an sRGB RGB
	 * reflection/glow while attenuating the destination by an independent alpha
	 * mask (e.g. a10 cryo glass: smooth cubemap RGB + 4-bit DXT3 smudge alpha).
	 * Linearize RGB directly with pow(rgb, 2.2) instead of un-premultiplying by a. */
	return XGPU_SPIRV_LINEAR_RGB;
}

static int draw_pipeline(const struct draw_input *input, int apart)
{
	struct xgpu_vulkan_pipeline_description pipeline = stream.pipeline;
	struct xgpu_vulkan_draw draw;
	struct xgpu_vulkan_dynamic_state sky_dynamic;
	struct xgpu_vulkan_texture effect_draw_textures[XGPU_VULKAN_TEXTURES];
	struct xgpu_vulkan_range previous_range;
	struct stream_pipeline *entry;
	struct variant variant;
	struct xgpu_vulkan_dynamic_state split_dynamic;
	uint32_t index, attempt;
	int motion_drawn, motion_writes, sky_planet, previous_constants, made, split, first_person;
	int use_pt_linear_table = 0;
	uint8_t pt_linear_mode = XGPU_SPIRV_LINEAR_NONE;
	struct xgpu_vulkan_image *sky_planet_baked = NULL;
	double traced;

	if (!stream.pipeline_id || !stream.definition || !input->count)
		return 1;
	/* (a map prepared with display.temporal_aa on: an object's draw's
	variant into the motion too, as the window's objects draw in play) */
	if (stream.preparing && motion.preparing && !prepass.drawing && !motion.prepare_variant &&
		!pt_linear.prepare_variant && !material.drawing && !decal.drawing && !sky.capturing && !sky.early_z)
	{
		/* In VisBuf PT (Mode 2) with model+FP motion replay skipped and masking
		 * off, VisBuf + lt2_pt_motion computes all opaque model/FP motion vectors
		 * directly and motion.drawn_dirty never flushes; moreover, non-pt_linear
		 * motion variants are dead whenever 3D linear HDR is active. */
		if (pt_primary_preparing() && xgpu_vulkan_lt2_primary_mode() == 2 &&
			skip_model_motion_replay() && skip_fp_motion_replay() &&
			!debug_switch("HALO_LT_MASKING_DRAWN", &material.masking_drawn))
		{
			stream.pt_lean_prepared = 1;
			stream.prepare_skipped++;
		}
		else
		{
			motion.prepare_variant = 1;
			(void)draw_pipeline(input, apart);
			motion.prepare_variant = 0;
		}
	}
	/* Wave 15A: prepare Early-Z sky pipeline variant during map enumeration so
	deferred sky draws against the populated opaque depth buffer never hitch. */
	if (stream.preparing && sky.category == SKY_CATEGORY && !sky.capturing && !sky.early_z &&
		!material.drawing && !prepass.drawing && xgpu_vulkan_lt_mode())
	{
		sky.early_z = 1;
		(void)draw_pipeline(input, apart);
		sky.layer_preparing = 1;
		(void)draw_pipeline(input, apart);
		sky.layer_preparing = 0;
		sky.early_z = 0;
	}
	/* (F8 #8: 4K procedural atmospheric sky planets, moons & Halo ring on both screen & sky_capture;
	require SKY_PLANET_FLAG_MAGIC bit 14 so world_rt material indices never hijack ordinary sky meshes) */
	sky_planet = (sky.category == SKY_CATEGORY || sky.category == SKY_LIGHT_CATEGORY) &&
		!material.drawing && !material.check_drawing && !prepass.drawing && !decal.drawing && !glass.drawing &&
		stream.uniforms.material[0] >= 16384.0f &&
		(((uint32_t)(stream.uniforms.material[0] + 0.5f)) & 0x4000u) != 0u &&
		sky_planet_ready();
	/* Wave 4E: prepare Pure Linear HDR 3D transparent pipeline variants during map
	enumeration so forward transparents, particles, grenades and shields never miss in play. */
	if (stream.preparing && !pt_linear.prepare_variant && !motion.prepare_variant &&
		!prepass.drawing && !material.drawing && !material.check_drawing &&
		!decal.drawing && !glass.drawing && !sky.capturing && !sky.early_z &&
		!sky.layer_preparing && !material.masking && !sky_planet &&
		sky.category != SKY_CATEGORY && sky.category != SKY_LIGHT_CATEGORY &&
		xgpu_vulkan_pt_on() && xgpu_vulkan_rt_has_structure() && !(material.check > 0))
	{
		struct stream_target *ct = target_get(stream.color);
		int can_linear = 0;

		if (ct && !ct->depth && ct->image)
		{
			if (ct->format == XGPU_VULKAN_FORMAT_RGBA16F &&
				stream.pipeline.depth_format != XGPU_VULKAN_FORMAT_NONE)
				can_linear = 1;
			else
			{
				int s;

				for (s = 0; s < 4; s++)
				{
					if (stream.stages[s].stage.source == _source_target)
					{
						struct stream_target *src = target_get(stream.stages[s].stage.target);

						if (src && !src->depth && src->format == XGPU_VULKAN_FORMAT_RGBA16F)
						{
							can_linear = 1;
							break;
						}
					}
				}
			}
		}
		if (can_linear)
		{
			int target_is_hdr_3d = ct && !ct->depth && ct->image &&
				ct->format == XGPU_VULKAN_FORMAT_RGBA16F &&
				stream.pipeline.depth_format != XGPU_VULKAN_FORMAT_NONE &&
				!material_blended(stream.definition) &&
				stream.definition->key.depth_write &&
				!world_definition(stream.definition);

			pt_linear.prepare_variant = 1;
			(void)draw_pipeline(input, apart);
			pt_linear.prepare_variant = 0;
			/* In VisBuf PT, 3D scene draws into RGBA16F+depth always run with
			 * pt_linear=1 (never Classic gamma), so skip the dead gamma twin
			 * while still uploading resident textures and effect thicknesses. */
			if (pt_primary_preparing() && target_is_hdr_3d)
			{
				struct stream_pipeline *le = pt_linear.entries ? &pt_linear.entries[stream.pipeline_id] : NULL;

				stream.pt_lean_prepared = 1;
				stream.prepare_skipped++;
				traced = preparation_start();
				textures_bind();
				if (le && le->effect)
					(void)xgpu_vulkan_textures_thickness(&stream.stages[0].stage);
				preparation_end(0, traced);
				return 1;
			}
		}
	}
	if (sky_planet && stream.preparing && sky.planet_bake_fragment && sky.planet_sample_fragment &&
		sky.planet_bake_vertex)
	{
		struct xgpu_vulkan_pipeline_description bpipe;

		memset(&bpipe, 0, sizeof(bpipe));
		bpipe.vertex_shader = sky.planet_bake_vertex;
		bpipe.pixel_shader = sky.planet_bake_fragment;
		bpipe.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
		bpipe.color_mask = 15;
		bpipe.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
		bpipe.samples = 1;
		(void)xgpu_vulkan_pipeline_prepare(&bpipe);
	}
	if (sky_planet && !stream.preparing && sky.planet_bake_fragment && sky.planet_sample_fragment &&
		sky.planet_bake_vertex)
	{
		uint32_t raw_code = (uint32_t)(stream.uniforms.material[0] + 0.5f);
		uint32_t base_kind = raw_code & 15u;
		uint32_t code_key = raw_code & (15u | 16u | (127u << 15u));
		uint64_t map_gen = xgpu_vulkan_lt2_bake_lamps_generation();
		float params[7];
		int i, slot = -1;
		unsigned long oldest = ~(unsigned long)0;

		if (map_gen != sky.planet_map_gen)
		{
			sky_planet_cache_clear();
			sky.planet_map_gen = map_gen;
		}
		textures_bind();
		if (stream.textures[0].image && base_kind >= 1u && base_kind <= 5u)
		{
			params[0] = stream.uniforms.material[1];
			params[1] = stream.uniforms.material[2];
			params[2] = stream.uniforms.material[3];
			params[3] = stream.uniforms.material[4];
			params[4] = stream.uniforms.material[5];
			params[5] = stream.uniforms.material[6];
			params[6] = stream.uniforms.material[7];
			for (i = 0; i < SKY_PLANET_CACHE_SIZE; i++)
			{
				if (sky.planet_cache[i].baked && sky.planet_cache[i].code_key == code_key &&
					sky.planet_cache[i].src_image == stream.textures[0].image &&
					memcmp(sky.planet_cache[i].params, params, sizeof(params)) == 0)
				{
					sky.planet_cache[i].used_frame = sky.frame;
					sky_planet_baked = sky.planet_cache[i].baked;
					break;
				}
				if (!sky.planet_cache[i].baked)
				{
					if (slot < 0 || sky.planet_cache[slot].baked)
						slot = i;
				}
				else if ((slot < 0 || sky.planet_cache[slot].baked) && sky.planet_cache[i].used_frame < oldest)
				{
					oldest = sky.planet_cache[i].used_frame;
					slot = i;
				}
			}
			if (!sky_planet_baked && slot >= 0)
			{
				uint32_t bw = base_kind == 5u ? (params[0] > 0.5f ? 1024u : 4096u) : 1024u;
				uint32_t bh = base_kind == 5u ? (params[0] > 0.5f ? 4096u : 1024u) : 1024u;
				uint32_t mips = base_kind == 5u ? 13u : 11u;
				struct xgpu_vulkan_image_description idesc;
				struct xgpu_vulkan_image *baked_img;

				memset(&idesc, 0, sizeof(idesc));
				idesc.type = XGPU_VULKAN_IMAGE_2D;
				idesc.format = XGPU_VULKAN_FORMAT_RGBA16F;
				idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
				idesc.width = bw;
				idesc.height = bh;
				idesc.depth_or_layers = 1;
				idesc.levels = mips;
				baked_img = xgpu_vulkan_image_create(&idesc);
				if (baked_img)
				{
					struct xgpu_vulkan_pipeline_description bpipe;
					struct xgpu_vulkan_draw bdraw;
					struct xgpu_vulkan_dynamic_state bdyn;
					struct xgpu_spirv_uniforms *bu;

					memset(&bpipe, 0, sizeof(bpipe));
					bpipe.vertex_shader = sky.planet_bake_vertex;
					bpipe.pixel_shader = sky.planet_bake_fragment;
					bpipe.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
					bpipe.color_mask = 15;
					bpipe.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
					bpipe.samples = 1;
					memset(&bdraw, 0, sizeof(bdraw));
					bdraw.pipeline = xgpu_vulkan_pipeline(&bpipe);
					bu = bdraw.pipeline ? (struct xgpu_spirv_uniforms *)xgpu_vulkan_upload(
						UNIFORMS_RANGE, 256, &bdraw.uniforms) : NULL;
					if (bu)
					{
						memset(bu, 0, UNIFORMS_RANGE);
						bu->texture_scale[0][0] = 1.0f / (float)bw;
						bu->texture_scale[0][1] = 1.0f / (float)bh;
						bu->material[0] = (float)raw_code;
						bu->material[1] = params[0];
						bu->material[2] = params[1];
						bu->material[3] = params[2];
						bu->material[4] = params[3];
						bu->material[5] = params[4];
						bu->material[6] = params[5];
						bu->material[7] = params[6];
						bdraw.constants = bdraw.uniforms;
						bdraw.textures[0] = stream.textures[0];
						bdraw.textures[1] = stream.textures[0];
						memset(&bdyn, 0, sizeof(bdyn));
						bdyn.viewport[2] = bdyn.scissor[2] = (int32_t)bw;
						bdyn.viewport[3] = bdyn.scissor[3] = (int32_t)bh;
						bdyn.depth_range[1] = 1.0f;
						bdraw.dynamic = &bdyn;
						bdraw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
						bdraw.count = 3;
						bdraw.kind[0] = 0xfa;
						bdraw.kind[1] = 'P';
						xgpu_vulkan_set_target_views(baked_img, NULL, 0, 1);
						xgpu_vulkan_draw(&bdraw);
						xgpu_vulkan_image_make_levels(baked_img, 1);
						stream.bound_mode = 0;
						targets_bind();
						if (sky.planet_cache[slot].baked)
							xgpu_vulkan_image_destroy(sky.planet_cache[slot].baked);
						sky.planet_cache[slot].code_key = code_key;
						sky.planet_cache[slot].src_image = stream.textures[0].image;
						memcpy(sky.planet_cache[slot].params, params, sizeof(params));
						sky.planet_cache[slot].baked = baked_img;
						sky.planet_cache[slot].used_frame = sky.frame;
						sky_planet_baked = baked_img;
						if (!sky.planet_sampler)
						{
							struct xgpu_vulkan_sampler_description sdesc;
							memset(&sdesc, 0, sizeof(sdesc));
							sdesc.minify = sdesc.magnify = XGPU_VULKAN_FILTER_LINEAR;
							sdesc.mip = XGPU_VULKAN_MIP_LINEAR;
							sdesc.address[0] = sdesc.address[1] = sdesc.address[2] = XGPU_VULKAN_ADDRESS_WRAP;
							sdesc.anisotropy = 8;
							sky.planet_sampler = xgpu_vulkan_sampler(&sdesc);
						}
					}
					else
					{
						xgpu_vulkan_image_destroy(baked_img);
					}
				}
			}
		}
	}
	/* (display.temporal_aa: a window's objects, into the motion too; those
	that write it with their variant's shaders, the rest through it.
	Sky planets draw in render_sky before motion.objects with depth_write = 0,
	sharing sky_planet.frag's single color output with sky_capture(), so
	lt2_motion_resolve.frag reprojects them at far-plane depth identically to
	the surrounding sky dome.) */
	motion_drawn = !decal.drawing && draw_motion_drawn();
	motion_writes = !sky_planet && motion_drawn && motion_writer(stream.definition) && motion_tables();
	if (motion.drawn_dirty && !motion_writes && !motion.prepare_variant)
		motion_drawn = 0;
	pt_linear_mode = pt_linear_mode_for_draw(sky_planet);
	use_pt_linear_table = !decal.drawing && !glass.drawing && !material.check_drawing &&
		!material.drawing && !prepass.drawing && !sky_planet && !motion_writes &&
		pt_linear_mode != XGPU_SPIRV_LINEAR_NONE && pt_linear_tables();
	entry = decal.drawing ? decal.drawing : glass.drawing ? glass.drawing : material.check_drawing ? material.check_drawing :
		material.drawing ? material.drawing :
		prepass.drawing ? prepass.drawing :
		sky_planet ? &sky.planet_entries[stream.pipeline_id] :
		motion_writes ? &motion.entries[stream.pipeline_id] :
		use_pt_linear_table ? &pt_linear.entries[stream.pipeline_id] :
		&stream.pipelines[stream.pipeline_id];
	variant_current(&stream.definition->key, &variant);
	variant.integer_attributes = stream.definition->key.immediate ? 0 : input->integers;
	variant.linear_target = pt_linear_mode;
	/* (the material check's classic: the classic renderer's shaders) */
	if (material.check_drawing)
		variant.light_transport = 0;
	if (apart && pt_linear_mode == XGPU_SPIRV_LINEAR_NONE &&
		(entry->state != XGPU_STREAM_PIPELINE_MADE || memcmp(&entry->variant, &variant, sizeof(variant)) ||
		(motion_writes && memcmp(&motion.definitions[stream.pipeline_id], stream.definition, sizeof(*stream.definition)))))
		return 0;
	if (motion_writes && memcmp(&motion.definitions[stream.pipeline_id], stream.definition, sizeof(*stream.definition)))
	{
		motion.definitions[stream.pipeline_id] = *stream.definition;
		memset(entry, 0, sizeof(*entry));
	}
	if (use_pt_linear_table && memcmp(&pt_linear.definitions[stream.pipeline_id], stream.definition, sizeof(*stream.definition)))
	{
		pt_linear.definitions[stream.pipeline_id] = *stream.definition;
		memset(entry, 0, sizeof(*entry));
	}
	motion.making = motion_writes;
	made = pipeline_shaders(entry, stream.definition, &variant);
	motion.making = 0;
	if (!made)
		return 1;
	/* (a writer's, or a twin's writing its motion into the guides: the
	frame before's registers too) */
	previous_constants = motion_writes || (prepass.drawing && prepass.motion_drawing) || material.drawing;
	/* (the material pass's: lt/material_draw.frag for its pixels; F8 #8 sky planets: lt/sky_planet.frag;
	procedural path-traced wet blood puddles: lt/decal_blood.frag) */
	if (material.drawing)
		entry->pixel_shader = material.fragment_drawn;
	else if (decal.blood_drawing)
		entry->pixel_shader = decal.blood_fragment;
	else if (sky_planet)
		entry->pixel_shader = sky_planet_baked ? sky.planet_sample_fragment : sky.planet_fragment;
	pipeline.vertex_shader = entry->vertex_shader;
	pipeline.pixel_shader = entry->pixel_shader;
	pipeline.primitive_class = primitive_class(input->primitive);
	memset(&draw, 0, sizeof(draw));
	{
		uint16_t inputs_mask = entry->inputs;

		for (index = 0; index < 16; index++)
		{
			const struct xgpu_vulkan_attribute *attribute = &input->attributes[index];

			if (!(inputs_mask & (1u << index)))
				continue;
			if (attribute->format != VK_FORMAT_UNDEFINED)
			{
				pipeline.attributes[index] = *attribute;
				pipeline.strides[attribute->binding] = input->strides[attribute->binding];
				draw.bindings |= 1u << attribute->binding;
			}
			else
			{
				/* (the input's value, every vertex the same: a NORMPACKED3
				input's, its value's bits) */
				pipeline.attributes[index].format = (stream.definition->key.packed_attributes & (1u << index)) &&
					!stream.definition->key.immediate ? VK_FORMAT_R32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT;
				pipeline.attributes[index].binding = XGPU_VULKAN_BINDING_CONSTANT;
				pipeline.attributes[index].offset = (uint16_t)(index * 16);
				pipeline.strides[XGPU_VULKAN_BINDING_CONSTANT] = 0;
				draw.bindings |= 1u << XGPU_VULKAN_BINDING_CONSTANT;
			}
		}
	}
	/* (a binding the pipeline reads that has no stream: not drawn) */
	for (index = 0; index < 16; index++)
	{
		if ((draw.bindings & (1u << index)) && !(input->present & (1u << index)))
			return 1;
	}
	pipeline.view_mask = stream.views > 1 ? (uint8_t)((1u << stream.views) - 1) : 0;
	if (target_image(stream.color))
		pipeline.color_format = xgpu_vulkan_image_description(target_image(stream.color))->format;
	/* (the sky's faces: one view, one sample, the window's format) */
	if (sky.capturing)
	{
		pipeline.view_mask = 0;
		pipeline.samples = 1;
		if (xgpu_vulkan_lt_sky_atmo_active())
			pipeline.sky_layer_alpha = 1;
	}
	if ((sky.deferred && sky.layer_target && !sky.capturing) || sky.layer_preparing)
	{
		pipeline.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
		pipeline.view_mask = 0;
		pipeline.samples = 1;
		pipeline.sky_layer_alpha = 1;
	}
	/* (display.hdr: the target's half floats read where it is drawn) */
	pipeline.color_read = pipeline.color_format == XGPU_VULKAN_FORMAT_RGBA16F && stream.capabilities.color_read &&
		XGPU_HDR_SHADER_BLENDS(stream.definition->key.pixel.hdr);
	pipeline.color_store = pipeline.color_read && entry->interlocked;
	/* Layer 3 Phase 1: linearize 2x double-multiply (DST_COLOR / SRC_COLOR) via
	 * src = pow(2*c, 2.2) with hardware blend ZERO / SRC_COLOR -> dst * pow(2*c, 2.2). */
	if (pt_linear_mode == XGPU_SPIRV_LINEAR_DOUBLE_MUL && !pipeline.color_read && pipeline.blend &&
		pipeline.blend_operation == XGPU_BLEND_ADD &&
		pipeline.blend_source == XGPU_BLEND_DESTINATION_COLOR &&
		pipeline.blend_destination == XGPU_BLEND_SOURCE_COLOR)
	{
		pipeline.blend_source = XGPU_BLEND_ZERO;
		pipeline.blend_destination = XGPU_BLEND_SOURCE_COLOR;
	}
	if (sky_planet)
	{
		pipeline.color_read = pipeline.color_store = 0;
		/* (Never write finite sky-quad depth into the world depth buffer so
		lt2_motion_resolve.frag always reprojects planets at far-plane sky depth) */
		if (!sky.capturing)
			pipeline.depth_write = 0;
	}
	/* Wave 15A: Hardware Early-Z sky drawn after opaque prepass depth with
	depth_range = {1, 1} and EQUAL depth test against cleared far plane. */
	if (sky.early_z && !sky.capturing)
	{
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
		pipeline.depth_test = 1;
		pipeline.depth_write = 0;
		pipeline.depth_function = XGPU_COMPARE_EQUAL;
	}
	/* (a twin in the pre-pass: into its inputs, one sample, nothing blended) */
	if (prepass.drawing)
	{
		pipeline.color_format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
		pipeline.color_read = pipeline.color_store = 0;
		pipeline.blend = 0;
		pipeline.color_mask = 15;
		pipeline.samples = 1;
		pipeline.view_mask = 0;
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
	}
	/* (the material pass's: into the material's three targets, one sample,
	nothing blended, over the pre-pass's depth, equal, unwritten) */
	if (material.drawing)
	{
		pipeline.color_format = material_diffuse_format();
		pipeline.color_read = pipeline.color_store = 0;
		pipeline.blend = 0;
		pipeline.color_mask = 15;
		pipeline.samples = 1;
		pipeline.view_mask = 0;
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
		pipeline.depth_test = 1;
		/* (in the twins' place: the depth written as the twin writes it, its
		stencil the draw's own (the first-person weapon's mark); checking,
		over the twins' depth, equal) */
		if (material.replaces)
		{
			pipeline.depth_function = material.depth_function;
			pipeline.depth_write = material.depth_write;
		}
		else
		{
			/* (checking, after its twin drew: where its twin wrote, as near or
			nearer: an occluder's strictly nearer test as near too) */
			pipeline.depth_function = material.depth_function == XGPU_COMPARE_LESS ? XGPU_COMPARE_LESS_EQUAL :
				material.depth_function;
			pipeline.depth_write = 0;
			pipeline.stencil_test = 0;
		}
		{
			int fog_needed = material_fog_needed();

			/* (an occluder's guides unwritten, as its twin's; when fog MRT is bound
			under PT, BSP draws leave the unused 6th RGBA16F attachment unwritten via
			colorWriteMask = 0 while model draws keep writing it for ui.map's
			no-lattice model_still_light) */
			pipeline.extra_unwritten = ((unsigned)material.flags & MATERIAL_FLAG_OCCLUDER) ? 1u << 2 : 0;
			if (fog_needed && !material.is_model && xgpu_vulkan_pt_on() && !(material.check > 0) && pt_fast_path_on())
				pipeline.extra_unwritten |= 1u << 3;
			pipeline.motion_format = material_specular_format();
			pipeline.motion_mask = 15;
			memset(pipeline.extra_formats, 0, sizeof(pipeline.extra_formats));
			pipeline.extra_formats[0] = material_emission_format();
			/* (the light pass's inputs and guides) */
			pipeline.extra_formats[1] = XGPU_VULKAN_FORMAT_RGBA32_UINT;
			pipeline.extra_formats[2] = XGPU_VULKAN_FORMAT_RGBA32_UINT;
			/* (a model's fog: the compose's; omitted in PT gameplay so colorAttachmentCount shrinks from 6 to 5) */
			if (fog_needed)
				pipeline.extra_formats[3] = XGPU_VULKAN_FORMAT_RGBA16F;
			/* (HALO_LT_MATERIAL_CHECK: the evaluation's T and M too, and the
			pixel's class) */
			if (material.check > 0)
			{
				pipeline.extra_formats[4] = XGPU_VULKAN_FORMAT_RGBA16F;
				pipeline.extra_formats[5] = XGPU_VULKAN_FORMAT_RGBA16F;
			}
		}
	}
	/* (a deferred decal: into the material pass's targets by its blend
	mode's, one sample, over the window's depth as the decal tests it:
	decal_draw) */
	else if (decal.drawing)
		decal_pipeline(&pipeline);
	/* (HALO_LT_MATERIAL_CHECK: the game's own texture pass, its pixel
	shader's colour and alpha, unblended, over the same depth, equal) */
	else if (material.check_drawing)
	{
		pipeline.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
		pipeline.color_read = pipeline.color_store = 0;
		pipeline.blend = 0;
		pipeline.color_mask = 15;
		pipeline.samples = 1;
		pipeline.view_mask = 0;
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
		pipeline.depth_test = 1;
		pipeline.depth_function = XGPU_COMPARE_EQUAL;
		pipeline.depth_write = 0;
		pipeline.stencil_test = 0;
		pipeline.motion_format = 0;
		pipeline.motion_mask = 0;
	}
	/* (forward glass's layer: its words, unblended, over the window's depth
	as the draw tests it, nothing written but the layer: glass_trace) */
	else if (glass.drawing)
	{
		pipeline.color_format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
		pipeline.color_read = pipeline.color_store = 0;
		pipeline.blend = 0;
		pipeline.color_mask = 15;
		pipeline.depth_write = 0;
		pipeline.stencil_write_mask = 0;
		pipeline.motion_format = 0;
		pipeline.motion_mask = 0;
	}
	/* (the water's refraction: its colour the bent screen's, unblended, in
	the game's own blend's place, which keeps the screen: refraction_textures) */
	else if (!prepass.drawing && refraction_drawn(entry))
	{
		pipeline.blend = 0;
		pipeline.color_read = pipeline.color_store = 0;
	}
	/* (the ray-traced lighting: a twin's guides, its second attachment, xgpu_spirv.h's
	C1; an occluder's attachment unwritten) */
	else if (prepass.drawing && xgpu_vulkan_lt_mode() && prepass.guides)
	{
		pipeline.motion_format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
		pipeline.motion_mask = (stream.definition->pixel_program.ambient_occlusion & 0x10u) ? 15 : 0;
	}
	/* (display.temporal_aa: the motion's attachment, written or not) */
	else if (motion_drawn)
	{
		pipeline.motion_format = XGPU_VULKAN_FORMAT_RGBA32F;
		pipeline.motion_mask = motion_writes ? 15 : 0;
	}
#ifdef HALO_VR
	pipeline.depth_clamp = host_vulkan_vr_sky() != 0;
#endif
	/* (a flat screen's soft effect where the game tests no stencil: drawn
	apart over the world's pixels and the first-person weapon's, by the
	stencil's first bit, its reference the draws' own; "the first-person
	weapon's depth" above) */
	/* (M3: a model's draw the compose lit, without its colour: compose_model) */
	if (material.masking)
	{
		pipeline.color_mask = 0;
		pipeline.blend = 0;
		pipeline.color_read = pipeline.color_store = 0;
	}
	split = !prepass.drawing && entry->effect && stream.definition->key.views == XGPU_MULTIVIEW_NONE &&
		!pipeline.stencil_test && pipeline.depth_format == XGPU_VULKAN_FORMAT_D24S8;
	if (split)
	{
		pipeline.stencil_test = 1;
		pipeline.stencil_function = XGPU_COMPARE_EQUAL;
		pipeline.stencil_fail = pipeline.stencil_depth_fail = pipeline.stencil_pass = XGPU_STENCIL_KEEP;
		pipeline.stencil_read_mask = 1;
		pipeline.stencil_write_mask = 0;
	}
	first_person = split && first_person_drawn();
	{
		uint64_t before = xgpu_vulkan_pipeline_count();
		uint64_t vertex_program = stream.definition->key.vertex_program[0] |
			((uint64_t)stream.definition->key.vertex_program[1] << 32);

		if (stream.preparing)
		{
			(void)xgpu_vulkan_pipeline_prepare(&pipeline);
			if (sky_planet && sky.planet_sample_fragment && pipeline.pixel_shader != sky.planet_sample_fragment)
			{
				struct xgpu_vulkan_pipeline_description sample_pipe = pipeline;

				sample_pipe.pixel_shader = sky.planet_sample_fragment;
				(void)xgpu_vulkan_pipeline_prepare(&sample_pipe);
			}
		}
		else if (stream.world_now || frames_fixed() || sky_planet || sky.early_z || decal.blood_drawing)
			draw.pipeline = xgpu_vulkan_pipeline(&pipeline);
		else if (apart)
			draw.pipeline = xgpu_vulkan_pipeline_ready(&pipeline);
		else if (stream.prepared)
			draw.pipeline = xgpu_vulkan_pipeline_ready(&pipeline);
		else
			draw.pipeline = xgpu_vulkan_pipeline(&pipeline);
		if (xgpu_vulkan_pipeline_count() != before)
			pipeline_description_trace(&pipeline, vertex_program, &variant);
		/* (a world pipeline or a twin made apart too: its stand-in drawn,
		or nothing, until it is made, but missed all the same) */
		if (!stream.preparing && stream.prepared && xgpu_vulkan_pipeline_count() != before &&
			!(stream.pt_lean_prepared && !pt_primary_wanted()))
			pipeline_missed(&pipeline, vertex_program);
		if (apart && !stream.preparing && !draw.pipeline)
			return 0;
	}
	if (stream.preparing)
	{
		if (pt_linear.prepare_variant)
			return 1;
		/* Preparation needs the pipeline and resident textures. Transient
		vertex and uniform uploads cannot survive until play, and drawing
		the enumeration does not make either resource more ready. */
		traced = preparation_start();
		textures_bind();
		/* (an effect's bitmap's thickness asked for now, as the map is
		prepared, not as it is first drawn in play: stream_prepared waits
		for it) */
		if (entry->effect)
			(void)xgpu_vulkan_textures_thickness(&stream.stages[0].stage);
		preparation_end(0, traced);
		return 1;
	}
	if (!stream.preparing && !prepass.drawing && refraction_drawn(entry) &&
		xgpu_vulkan_pt_on() && xgpu_vulkan_lt2_water_under_on())
		return 1;
	if (!draw.pipeline)
		return 1;
	if (!prepass.active && !prepass.drawing && !sky.capturing && !decal.drawing && !glass.drawing &&
		pipeline.depth_test && pipeline.depth_write && !entry->effect_tests_depth)
		prepass_motion_depth_snapshot();
	if (motion_writes && motion.drawn_dirty && !motion_drawn_flush())
		return 1;
	draw.topology = primitive_topology(input->primitive);
	draw.count = input->count;
	draw.vertex_offset = input->vertex_offset;
	/* everything the draw reads of the ring in the same submission: an
	upload that submits the recording to make room begins them again */
	for (attempt = 0; attempt < 3; attempt++)
	{
		uint64_t serial;

		traced = preparation_start();
		textures_bind();
		if (!stream.preparing && material.drawing && material.is_model && xgpu_vulkan_pt_on() &&
			!((unsigned)material.flags & (MATERIAL_FLAG_NORMAL_MAP | MATERIAL_FLAG_ORM_MAP)) &&
			stream.uniforms.material[0] >= 0.5f && stream.textures[0].image)
		{
			uint32_t synth_mat_idx = (uint32_t)(stream.uniforms.material[0] + 0.5f) - 1u;
			struct xgpu_surface_synth_mesh synth_mesh;
			struct xgpu_surface_synth_result synth_res;

			memset(&synth_mesh, 0, sizeof(synth_mesh));
			if ((input->present & 1u) && input->strides[0] > 0 &&
				(input->primitive == _primitive_triangles || input->primitive == _primitive_triangle_strip) &&
				input->attributes[0].format != VK_FORMAT_UNDEFINED && input->attributes[0].binding == 0 &&
				input->attributes[4].format != VK_FORMAT_UNDEFINED && input->attributes[4].binding == 0 &&
				(input->sources[0].segment != NULL || input->sources[0].data != NULL))
			{
				synth_mesh.vertex_buffer = input->sources[0].segment;
				synth_mesh.vertex_data = input->sources[0].data;
				synth_mesh.vertex_offset_bytes = input->sources[0].segment ? input->sources[0].offset : 0u;
				synth_mesh.vertex_limit_bytes = input->sources[0].segment ? MIRROR_SEGMENT_SIZE : input->sources[0].bytes;
				synth_mesh.vertex_stride = input->strides[0];
				synth_mesh.pos_format = input->attributes[0].format;
				synth_mesh.pos_offset = input->attributes[0].offset;
				synth_mesh.uv_format = input->attributes[4].format;
				synth_mesh.uv_offset = input->attributes[4].offset;
				synth_mesh.index_buffer = input->index_buffer;
				synth_mesh.indices = input->indices;
				synth_mesh.index_offset_bytes = input->index_offset;
				synth_mesh.index_count = input->count;
				synth_mesh.primitive = (input->primitive == _primitive_triangle_strip) ?
					XGPU_SURFACE_SYNTH_PRIM_TRI_STRIP : XGPU_SURFACE_SYNTH_PRIM_TRI_LIST;
				synth_mesh.vertex_offset = input->vertex_offset;
				memcpy(synth_mesh.uv_u, stream.constants[XGPU_VERTEX_CONSTANT_BIAS - 83], sizeof(synth_mesh.uv_u));
				memcpy(synth_mesh.uv_v, stream.constants[XGPU_VERTEX_CONSTANT_BIAS - 82], sizeof(synth_mesh.uv_v));
				synth_mesh.valid = 1;
			}
			if (xgpu_vulkan_lt2_material_scenery(synth_mat_idx, NULL) != XGPU_SCENERY_FAMILY_ROCK &&
				xgpu_vulkan_surface_synth_resolve(xgpu_vulkan_lt2_material_name(synth_mat_idx),
				&stream.textures[0], &stream.textures[1], &stream.textures[2],
				&synth_mesh, surface_synth_before_bake, &synth_res))
			{
				if (synth_res.baked_now)
				{
					material.bound = 0;
					material_bind(1);
				}
				if (synth_res.norm_slot && synth_res.orm_slot)
					xgpu_vulkan_lt2_materials_attach_synth(synth_mat_idx,
						synth_res.norm_slot, synth_res.orm_slot);
				material.bump = synth_res.normal_map;
				material.illumination = synth_res.orm_map;
				material.synth_sampler = synth_res.sampler;
				material.flags = (float)((unsigned)material.flags |
					MATERIAL_FLAG_NORMAL_MAP | MATERIAL_FLAG_ORM_MAP |
					MATERIAL_FLAG_PER_PIXEL | MATERIAL_FLAG_SYNTH_PBR);
				material.relief[0] = material.relief[1] = material.relief[2] = 0.0f;
			}
		}
		if (entry->effect)
			draw.reads_depth = (uint8_t)effect_textures(effect_draw_textures);
		else if (refraction_drawn(entry) && !refraction_textures(effect_draw_textures))
		{
			preparation_end(0, traced);
			return 1;
		}
		preparation_end(0, traced);
		serial = xgpu_vulkan_serial();
		traced = preparation_start();
		if (!uniforms_update(entry, !previous_constants) || (first_person && !effect_first_person_uniforms()))
		{
			preparation_end(1, traced);
			continue;
		}
		preparation_end(1, traced);
		traced = preparation_start();
		for (index = 0; index < 16; index++)
		{
			if ((draw.bindings & (1u << index)) && !source_range(&input->sources[index], &draw.vertices[index]))
			{
				preparation_end(2, traced);
				return 1;
			}
		}
		if (draw.bindings & (1u << XGPU_VULKAN_BINDING_CONSTANT))
		{
			void *to = stream_upload(16 * 16, 16, &draw.vertices[XGPU_VULKAN_BINDING_CONSTANT]);

			if (!to)
			{
				preparation_end(2, traced);
				return 1;
			}
			memcpy(to, input->values, 16 * 16);
		}
		if (!indices_upload(input, &draw))
		{
			preparation_end(2, traced);
			return 1;
		}
		/* (display.temporal_aa: a writer's registers, this frame's and the
		frame before's, 384: its own upload, never the others') */
		if (previous_constants)
		{
			if (!constants_both_update(entry, serial))
			{
				preparation_end(2, traced);
				return 1;
			}
			previous_range = stream.constants_both_range;
		}
		preparation_end(2, traced);
		if (serial == xgpu_vulkan_serial())
			break;
	}
	if (attempt == 3)
		return 1;
	memcpy(draw.textures, stream.textures, sizeof(draw.textures));
	if (sky_planet && sky_planet_baked)
	{
		draw.textures[0].image = sky_planet_baked;
		draw.textures[0].kind = XGPU_VULKAN_IMAGE_2D;
		if (sky.planet_sampler)
			draw.textures[0].sampler = sky.planet_sampler;
	}
	/* (a structure's material draw: its bump map at the normal map's
	binding, by its base map's sampler) */
	/* (HALO_LT_MATERIAL_CHECK's classic S: the lightmap pass's lightmap, its
	stage 2, black: material_illumination_check) */
	if (material.check_drawing && material.check_black && material.black)
		draw.textures[2].image = material.black;
	if (material.drawing && material.bump)
	{
		struct xgpu_stream_sampler bump_s = stream.stages[0].stage.sampler;

		/* Decouple BSP bump-map sampling from diffuse albedo's DLSS/FSR negative MIP
		 * LOD bias (-1.58..-2.0): sampling 2001 bump maps 3-4x past Nyquist causes
		 * severe grazing moire/glitter in GGX & DLSS-RR and defeats mipmap Toksvig. */
		if (bump_s.lod_bias < 0.0f)
			bump_s.lod_bias = 0.0f;
		draw.textures[XGPU_SPIRV_BINDING_NORMAL_MAP].image = material.bump;
		draw.textures[XGPU_SPIRV_BINDING_NORMAL_MAP].kind = XGPU_VULKAN_IMAGE_2D;
		draw.textures[XGPU_SPIRV_BINDING_NORMAL_MAP].sampler = material.synth_sampler ?
			material.synth_sampler : sampler_get(&bump_s, border_axes(&bump_s));
	}
	if (material.drawing && material.illumination)
	{
		struct xgpu_stream_sampler orm_s = stream.stages[0].stage.sampler;

		draw.textures[XGPU_SPIRV_BINDING_ORM_MAP].image = material.illumination;
		draw.textures[XGPU_SPIRV_BINDING_ORM_MAP].kind = XGPU_VULKAN_IMAGE_2D;
		if (material.synth_sampler)
		{
			/* Synthesized PBR ORM maps carry micro-roughness/AO/albedo-mod detail:
			 * follow the upscaler's negative MIP LOD bias (gently clamped to [-0.65, 0.0]
			 * with 8x aniso) while NORMAL_MAP stays pinned at lod_bias = 0.0 to prevent
			 * grazing GGX moire and preserve Toksvig mipmap filtering. */
			orm_s.minify = _filter_anisotropic;
			orm_s.magnify = _filter_linear;
			orm_s.mip = _filter_linear;
			orm_s.anisotropy = 8;
			orm_s.address[0] = XGPU_VULKAN_ADDRESS_WRAP;
			orm_s.address[1] = XGPU_VULKAN_ADDRESS_WRAP;
			orm_s.address[2] = XGPU_VULKAN_ADDRESS_WRAP;
			orm_s.first_level = 0;
			if (orm_s.lod_bias < -0.65f)
				orm_s.lod_bias = -0.65f;
			else if (orm_s.lod_bias > 0.0f)
				orm_s.lod_bias = 0.0f;
			draw.textures[XGPU_SPIRV_BINDING_ORM_MAP].sampler = sampler_get(&orm_s, 0u);
		}
		else if (material.illumination_point)
		{
			orm_s.minify = orm_s.magnify = orm_s.mip = _filter_point;
			draw.textures[XGPU_SPIRV_BINDING_ORM_MAP].sampler = sampler_get(&orm_s, border_axes(&orm_s));
		}
		else
		{
			draw.textures[XGPU_SPIRV_BINDING_ORM_MAP].sampler = draw.textures[0].sampler;
		}
	}
	draw.constants = previous_constants ? previous_range : stream.constants_range;
	draw.uniforms = stream.uniforms_range;
	draw.dynamic = &stream.dynamic;
	if (sky.early_z && !sky.capturing)
	{
		sky_dynamic = stream.dynamic;
		sky_dynamic.depth_range[0] = 1.0f;
		sky_dynamic.depth_range[1] = 1.0f;
		draw.dynamic = &sky_dynamic;
	}
	draw.dynamic_lights = stream.definition->pixel_program.dynamic_lights != 0 || entry->lt_light;
	/* (the light grid's transparents: how many pipelines, said as they come
	to the first few, checking: HALO_LT_GRID_LOG=1) */
	if (stream.definition->pixel_program.dynamic_lights == XGPU_DYNAMIC_LIGHTS_GRID ||
		stream.definition->pixel_program.dynamic_lights == XGPU_DYNAMIC_LIGHTS_GRID_LIT)
	{
		xgpu_vulkan_lt2_lights_air_mark_used();
		if (debug_switch("HALO_LT_GRID_LOG", &debug_grid_log))
		{
			static uint8_t *said;
			static int count;

			if ((said || (said = calloc(XGPU_STREAM_PIPELINES, 1))) && stream.pipeline_id < XGPU_STREAM_PIPELINES &&
				!said[stream.pipeline_id])
			{
				said[stream.pipeline_id] = 1;
				host_logf(HOST_LOG_WARN, "vulkan: light grid: pipeline %u lit by it (%d so far; blend %u, hdr %x)",
					(unsigned)stream.pipeline_id, ++count, (unsigned)stream.definition->key.blend,
					(unsigned)stream.definition->pixel_program.hdr);
			}
		}
	}
	draw.ambient_occlusion = stream.definition->pixel_program.ambient_occlusion != 0;
	/* (display.rt_reflections: the ray-traced scene, built for the frame
	before its first draw that traces it, and its hit set: the occlusion's
	sets) */
	if (entry->rt_reflection)
	{
		/* (with the light-transport pass on, the scene its pass built this
		frame, not built again: below) */
		if (!xgpu_vulkan_lt_mode())
		{
			coalesced_draw_flush();
			(void)xgpu_vulkan_rt_build();
		}
		draw.ambient_occlusion = 1;
	}
	/* (the light-transport pass on: a draw lit by the dynamic lights reads
	the pass's light table and traces its visibility (the one light model's
	forward receivers, xgpu_spirv.h's XGPU_SPIRV_BINDING_LT_TABLE): the
	occlusion's sets and the hit set, the scene as the pass built it this
	frame (not built again here: a build between the pass and the surfaces
	finds the hits' textures again, which moved the reflections' hits
	between a held frame's plays)) */
	if (draw.dynamic_lights && xgpu_vulkan_lt_mode())
		draw.ambient_occlusion = 1;
	/* (the volumetric fog in its fog register's place: the light grid, the
	occlusion's sets) */
	if (entry->lt_fog)
		draw.ambient_occlusion = 1;
	/* (the material pass's: the hit set, its materials' records and maps) */
	if (material.drawing)
		draw.ambient_occlusion = 1;
	draw.reads_color = pipeline.color_read;
	draw.stores_color = pipeline.color_store;
	{
		const struct xgpu_stream_pipeline_key *key = &stream.definition->key;

		draw.kind[0] = stream.definition->pixel_program.ambient_occlusion;
		draw.kind[1] = key->lighting;
		draw.kind[2] = stream.definition->pixel_program.per_pixel_lighting;
		draw.kind[3] = (uint8_t)(XGPU_VULKAN_DRAW_GAME | (key->depth_write ? 1 : 0) | (key->blend ? 2 : 0) |
			(stream.definition->pixel_program.dynamic_lights ? 4 : 0));

		draw.writes_depth = (key->depth_test && key->depth_write && !entry->effect_tests_depth) ||
			(key->stencil_test && key->stencil_write_mask &&
			(key->stencil_fail != XGPU_STENCIL_KEEP || key->stencil_depth_fail != XGPU_STENCIL_KEEP ||
			key->stencil_pass != XGPU_STENCIL_KEEP));
	}
	if (entry->effect || refraction_drawn(entry))
		memcpy(draw.textures, effect_draw_textures, sizeof(draw.textures));
	/* (a multisampled depth target written: resolved again for the
	effects that sample it; none of the game's targets by the pre-pass) */
	if (!prepass.drawing && draw.writes_depth && stream.samples && target_get(stream.depth) &&
		target_get(stream.depth)->multisampled)
		target_get(stream.depth)->unresolved = 1;
	/* (its depth written: copied again for the draws that sample it) */
	if (!prepass.drawing && target_get(stream.depth) && stream.definition->key.depth_test &&
		stream.definition->key.depth_write && !entry->effect_tests_depth)
		target_get(stream.depth)->depth_writes++;
	if (!prepass.drawing && target_get(stream.color))
	{
		struct stream_target *color_target = target_get(stream.color);

		color_target->written++;
		if (refraction_drawn(entry) && color_target->image == refraction.copied_from &&
			refraction.copied_serial == xgpu_vulkan_serial() &&
			refraction.copied_written + 1u == color_target->written)
			refraction.copied_written = color_target->written;
	}
	/* (the weapon's pixels' projection, where they are marked) */
	first_person_latch(&stream.definition->key);
	traced = preparation_start();
	{
		struct stream_target *depth_target = !prepass.drawing ? target_get(stream.depth) : NULL;
		int slope_scale = depth_target && depth_target->depth_upsample_scale > 1.0f &&
			stream.definition->key.depth_bias;

		if (split || slope_scale)
		{
			split_dynamic = stream.dynamic;
			if (slope_scale)
				split_dynamic.depth_bias[0] *= depth_target->depth_upsample_scale;
			if (split)
				split_dynamic.stencil_reference = 0;
			draw.dynamic = &split_dynamic;
		}
	}
	if (material.drawing)
		material.recorded = ((unsigned)material.flags & MATERIAL_FLAG_INPUTS) ? 3 : 1;
	if (pending_clear.active && !stream.preparing)
	{
		int hit_c, hit_d;

		if (stream.bound_mode < 0)
			targets_bind();
		hit_c = pending_clear.has_color && stream.bound_color == pending_clear.color_image;
		hit_d = pending_clear.has_depth && stream.bound_depth == pending_clear.depth_image;
		if (hit_c || hit_d)
		{
			coalesced_draw_flush();
			pending_clear_flush(hit_c, hit_d, 1);
		}
	}
	{
		int coalescable = draw_coalesce_enabled() && !ids_target &&
			!stream.definition->key.immediate &&
			!entry->effect && !refraction_drawn(entry) && !sky_planet &&
			!draw.reads_color && !draw.stores_color &&
			!split && !first_person &&
			draw.topology == XGPU_VULKAN_TOPOLOGY_TRIANGLES &&
			draw.indices.buffer != VK_NULL_HANDLE &&
			draw.first_index == 0 &&
			!(draw.bindings & (1u << XGPU_VULKAN_BINDING_CONSTANT));
		int merged = 0;

		if (coalescable && coalesced.active && coalesced.serial == xgpu_vulkan_serial() &&
			draw.pipeline == coalesced.draw.pipeline &&
			draw.topology == coalesced.draw.topology &&
			draw.bindings == coalesced.draw.bindings &&
			draw.vertex_offset == coalesced.draw.vertex_offset &&
			draw.constants.buffer == coalesced.draw.constants.buffer &&
			draw.constants.offset == coalesced.draw.constants.offset &&
			draw.uniforms.buffer == coalesced.draw.uniforms.buffer &&
			draw.uniforms.offset == coalesced.draw.uniforms.offset &&
			draw.indices.buffer == coalesced.draw.indices.buffer &&
			draw.indices.offset == coalesced.draw.indices.offset + (VkDeviceSize)coalesced.draw.count * sizeof(uint16_t) &&
			draw.ambient_occlusion == coalesced.draw.ambient_occlusion &&
			draw.dynamic_lights == coalesced.draw.dynamic_lights &&
			draw.writes_depth == coalesced.draw.writes_depth &&
			draw.reads_depth == coalesced.draw.reads_depth &&
			coalesced.draw.count <= UINT32_MAX - draw.count &&
			!memcmp(draw.kind, coalesced.draw.kind, sizeof(draw.kind)) &&
			!memcmp(draw.dynamic, &coalesced.dynamic, sizeof(coalesced.dynamic)) &&
			!memcmp(draw.textures, coalesced.draw.textures, sizeof(draw.textures)))
		{
			uint32_t mask = draw.bindings & ((1u << XGPU_VULKAN_BINDINGS) - 1u);

			merged = 1;
			for (; mask; mask &= mask - 1u)
			{
				uint32_t b = (uint32_t)__builtin_ctz(mask);

				if (draw.vertices[b].buffer != coalesced.draw.vertices[b].buffer ||
					draw.vertices[b].offset != coalesced.draw.vertices[b].offset)
				{
					merged = 0;
					break;
				}
			}
		}
		if (merged)
		{
			coalesced.draw.count += draw.count;
		}
		else
		{
			coalesced_draw_flush();
			if (coalescable)
			{
				coalesced.active = 1;
				coalesced.serial = xgpu_vulkan_serial();
				coalesced.draw = draw;
				coalesced.dynamic = *draw.dynamic;
				coalesced.draw.dynamic = &coalesced.dynamic;
			}
			else
			{
				xgpu_vulkan_draw(&draw);
				if (first_person)
				{
					split_dynamic.stencil_reference = 1;
					draw.uniforms = stream.first_person_range;
					xgpu_vulkan_draw(&draw);
				}
			}
		}
	}
	preparation_end(3, traced);
	return 1;
}

/* a world pipeline's entry: its own, or (motion_variant) its variant that
writes the window's motion (display.temporal_aa), NULL where there is none */
static struct stream_pipeline *world_entry(uint32_t id, int motion_variant)
{
	if (!motion_variant)
		return &stream.pipelines[id];
	return motion_tables() ? &motion.entries[id] : NULL;
}

/* display.ambient_occlusion "world": a world pipeline's shaders to be made
after the load, in this variant, its own or the motion's (once: a draw
waiting finds it waiting, and one whose shaders cannot be made draws its
stand-in) */
static void world_wait(uint32_t id, const struct variant *variant, int motion_variant)
{
	struct stream_pipeline *entry = world_entry(id, motion_variant);
	uint32_t index;

	if (!entry || entry->state == XGPU_STREAM_PIPELINE_FAILED)
		return;
	/* (its shaders made in this variant, for its definition: its pipeline
	is what is not made yet, on the compilers, missed once as it was asked
	for (pipeline_missed); its stand-in draws until it is. Waited for here,
	each of its draws in each frame of the compile was a miss of its
	shaders again, which world_make_some, finding them made, never made: a
	cold compile of 1.5 s logged 950 of them) */
	if (entry->state == XGPU_STREAM_PIPELINE_MADE && !memcmp(&entry->variant, variant, sizeof(*variant)) &&
		(!motion_variant || (stream.definitions[id] &&
		!memcmp(&motion.definitions[id], stream.definitions[id], sizeof(motion.definitions[id])))))
		return;
	for (index = 0; index < stream.world_waiting_count; index++)
	{
		if (stream.world_waiting[index].id == id && stream.world_waiting[index].motion == motion_variant &&
			!memcmp(&stream.world_waiting[index].variant, variant, sizeof(*variant)))
		{
			return;
		}
	}
	if (stream.world_waiting_count == WORLD_WAITING_MOST)
		return;
	/* (its shaders not made as the map was prepared: a miss, as a
	pipeline's) */
	if (stream.prepared && !stream.preparing)
		shaders_missed(motion_variant ? "a world pipeline's motion" : "a world pipeline's", stream.definition);
	stream.world_waiting[stream.world_waiting_count].id = (uint16_t)id;
	stream.world_waiting[stream.world_waiting_count].variant = *variant;
	stream.world_waiting[stream.world_waiting_count].motion = (uint8_t)(motion_variant != 0);
	stream.world_waiting_count++;
}

/* (each frame, never while a map is prepared) a few of the world
pipelines' shaders made; their pipelines are made apart from the draws as
they are next drawn (draw_pipeline) */
static void world_make_some(void)
{
	uint32_t made = 0;

	while (stream.world_waiting_count && made < WORLD_MADE_A_FRAME && !stream.preparing)
	{
		uint32_t id = stream.world_waiting[0].id;
		struct variant variant = stream.world_waiting[0].variant;
		int motion_variant = stream.world_waiting[0].motion;
		struct stream_pipeline *entry = world_entry(id, motion_variant);
		const struct xgpu_stream_pipeline_define *definition = stream.definitions[id];

		memmove(&stream.world_waiting[0], &stream.world_waiting[1],
			(stream.world_waiting_count - 1) * sizeof(stream.world_waiting[0]));
		stream.world_waiting_count--;
		if (!entry || !stream.stand_ins[id] || !definition)
			continue;
		/* (the motion's variant: as draw_pipeline makes it, again where its
		pipeline's definition is another) */
		if (motion_variant && memcmp(&motion.definitions[id], definition, sizeof(*definition)))
		{
			motion.definitions[id] = *definition;
			memset(entry, 0, sizeof(*entry));
		}
		if (entry->state == XGPU_STREAM_PIPELINE_FAILED ||
			(entry->state == XGPU_STREAM_PIPELINE_MADE && !memcmp(&entry->variant, &variant, sizeof(variant))))
		{
			continue;
		}
		motion.making = motion_variant;
		pipeline_shaders(entry, definition, &variant);
		motion.making = 0;
		made++;
	}
}

/* a draw: with a world pipeline that has a stand-in, the world's where it
is made, else the stand-in's (and the world's made after the load); every
other with its own */
static void prepass_draw(const struct draw_input *input);

static int material_preparing(void);

/* (a map prepared, where its draws are the pre-pass's in play: the draw's
twin made too) */
static void prepass_twin_prepare(const struct draw_input *input)
{
	/* (M7: none where the material draw is drawn in its place: a model's,
	its material draw compose_prepare's; draw_input) */
	if (material_preparing() && MATERIAL_TAGGED() && (MATERIAL_KIND() == MATERIAL_KIND_MODEL ||
		MATERIAL_KIND() == MATERIAL_KIND_FIRST_PERSON || MATERIAL_KIND() == MATERIAL_KIND_LIGHTMAP))
		return;
	if (pt_primary_preparing() && prepass.twins)
	{
		if (stream.definition)
		{
			struct xgpu_stream_pipeline_define twin = *stream.definition;

			if (xgpu_stream_world_ao_twin(&twin))
			{
				stream.pt_lean_prepared = 1;
				stream.prepare_skipped++;
			}
		}
		return;
	}
	if (stream.preparing && prepass.twins)
		prepass_draw(input);
}

/* (M3) a draw of the structure's passes whose light the compose applies
(the game's XGPU_WORLD_RT_PASS_*, its uniforms' material[1]: the lightmaps,
 the diffuse textures, the dynamic lights, the specular lightmaps, the
reflections' masks and the reflections) */
static int compose_pass(void)
{
	int pass;

	if (sky.category == SKY_CATEGORY || sky.category == SKY_LIGHT_CATEGORY)
		return 0;
	pass = (int)(stream.uniforms.material[1] + 0.5f);
	return pass >= (int)XGPU_WORLD_RT_PASS_LIGHTMAP && pass <= (int)XGPU_WORLD_RT_PASS_REFLECTION;
}

/* ... in a view the material pass owns (composed, or its compose failed:
never the classic passes in its place, M7) */
static int compose_skips(void)
{
	return material.owned && compose_pass();
}

/* a window's fog as the game made it (xgpu_stream.h's FOG): the light
pass's medium, exact and this frame's (a recording without it: the window's
fog constants and the fog pass's colours, fog_pass_take) */
static void stream_fog(void *context, const struct xgpu_stream_fog *record)
{
	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	xgpu_vulkan_lt_fog_record(record->plane, record->atmospheric, record->planar, record->colours,
		record->classic);
}

/* the game's structure fog pass (rasterizer_xbox_environment_fog.c's
_rasterizer_environment_fog_begin: its combiners, which no other draw's
pixel shader has; the combiner states by xdk_pdb.h's D3DRS_PS* order:
PSALPHAINPUTS0 0, PSFINALCOMBINERINPUTSABCD 8, EFG 9, PSRGBINPUTS0 34).
With the ray-traced lighting the fog is the light pass's medium
(lt/fog.glsl, applied by the compose and integrated over the light grid),
so in a view the material pass owns this pass is left out (fog_pass_take),
and never prepared then */
static int fog_pass(const struct xgpu_stream_pipeline_define *definition)
{
	const uint32_t *state = definition ? definition->key.pixel.combiner_state : NULL;

	return state && state[34] == 0x11180118u && state[0] == 0x02191209u && state[8] == 0x0C3D000Fu &&
		state[9] == 0x0D243C00u;
}

/* ... its fogs' colours (its stage 1's constants: c0 the atmospheric fog's,
c1 the planar fog's, 8 bits each as the game made them) handed to the
light pass's medium for the next frame's light (the pass comes after this
frame's compose), and c0's alpha, the atmospheric fog's eye share (1 where
the fog's atmosphere is dominant: xgpu_vulkan_lt_fog_eye_share); TRUE where
the draw is the fog pass, then left out */
static int fog_pass_take(void)
{
	uint32_t colours[2];
	int which, axis;

	if (!fog_pass(stream.definition))
		return 0;
	for (which = 0; which < 2; which++)
	{
		const float *c = which ? stream.uniforms.ps_c1[1] : stream.uniforms.ps_c0[1];

		colours[which] = 0;
		for (axis = 0; axis < 3; axis++)
		{
			float v = c[axis] < 0.0f ? 0.0f : c[axis] > 1.0f ? 1.0f : c[axis];

			colours[which] = colours[which] << 8 | (uint32_t)(v * 255.0f + 0.5f);
		}
	}
	xgpu_vulkan_lt_fog_colours(colours[0], colours[1]);
	xgpu_vulkan_lt_fog_eye_share(stream.uniforms.ps_c0[1][3]);
	return 1;
}

/* Halo's fog screen (rasterizer_xbox_environment_fog.c's
_rasterizer_environment_fog_screen_begin, _draw and _end), with the
ray-traced lighting a medium of the light pass's (lt/fog.glsl's
fog_screen_ramp, lt/compose.frag's fog_screen_noise), read from its own
draws in a view the material pass owns: what the window's draws gave this
frame (taking: xgpu_vulkan_lt.h's struct xgpu_vulkan_lt_fog_screen; its
layers' stages; whether its depth ramp was drawn), handed to the light pass
at the next frame's (fog_screen_give: the screen's draws come after the
compose) */
static struct
{
	struct xgpu_vulkan_lt_fog_screen taking;
	struct xgpu_stream_texture_stage stages[XGPU_VULKAN_RT_FOG_SCREEN_LAYERS];
	int ramp_seen;
} fog_screen;
/* (said once, the first fog screen taken) */
static int fog_screen_said;

/* its depth ramp's draw (its begin's alpha pre-pass, of the level's
surfaces and of the models in front of it: the planar fog density bitmap
at (z - near) / (far - near), its combiner's alpha (1 - t) c0.a + t, the
near density over the far, written as 1 less it, the final combiner's G
1 - r0.a; the combiner states by xdk_pdb.h's D3DRS_PS* order:
PSALPHAINPUTS0 0, PSALPHAOUTPUTS0 26, PSFINALCOMBINERINPUTSEFG 9) */
static int fog_screen_ramp_draw(const struct xgpu_stream_pipeline_define *definition)
{
	const uint32_t *state = definition ? definition->key.pixel.combiner_state : NULL;

	return state && state[0] == 0x28110820u && state[26] == 0xC00u && state[9] == 0x3C00u;
}

/* ... its layers' draw (its end's: one triangle fan over the window, four
combiners whose first two take each layer's map by its stage's constant in
dot products, PSRGBINPUTS0 34 (t0, c0, t1, c1), PSRGBOUTPUTS0 45 and 1 46,
PSFINALCOMBINERINPUTSABCD 8 (t0, c0, the EF product, zero): xdk_d3d8.h's
check of 0x3089 and 0x30ab) */
static int fog_screen_layers_draw(const struct xgpu_stream_pipeline_define *definition)
{
	const uint32_t *state = definition ? definition->key.pixel.combiner_state : NULL;

	return state && state[34] == 0x08010902u && state[45] == 0x3089u && state[46] == 0x30abu &&
		state[8] == 0x08010f00u;
}

/* an 8-bit colour (0 to 1 each) as r << 16 | g << 8 | b */
static uint32_t fog_screen_colour(const float *c)
{
	uint32_t packed = 0;
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		float v = c[axis] < 0.0f ? 0.0f : c[axis] > 1.0f ? 1.0f : c[axis];

		packed = packed << 8 | (uint32_t)(v * 255.0f + 0.5f);
	}
	return packed;
}

static int pt_fast_path_on(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *fast = getenv("HALO_PT_FAST_PATH");
		const char *skip = getenv("HALO_LT2_SKIP_CLASSIC_PASSES");

		enabled = !(fast && *fast && atoi(fast) == 0) &&
			!(skip && *skip && atoi(skip) == 0);
	}
	return enabled;
}

static int skip_model_motion_replay(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *skip = getenv("HALO_LT2_SKIP_MODEL_MOTION_REPLAY");

		enabled = !(skip && *skip && atoi(skip) == 0);
	}
	return enabled;
}

static int skip_fp_motion_replay(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *skip = getenv("HALO_LT2_SKIP_FP_MOTION_REPLAY");

		enabled = !(skip && *skip && atoi(skip) == 0);
	}
	return enabled;
}

static int skip_d3d8_models(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *skip = getenv("HALO_PT_SKIP_D3D8_MODELS");

		enabled = !(skip && *skip && atoi(skip) == 0);
	}
	return enabled;
}

static VkShaderModule motion_resolve_lt2_shader(void)
{
	unsigned gen = xgpu_vulkan_lt_kernels_generation();
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();

	if ((motion.resolve_lt2 || motion.resolve_lt2_failed) &&
		(motion.resolve_lt2_gen != gen || motion.resolve_lt2_reloads != reloads))
	{
		motion.resolve_lt2 = VK_NULL_HANDLE;
		motion.resolve_lt2_failed = 0;
	}
	if (motion.resolve_lt2_failed)
		return VK_NULL_HANDLE;
	if (!motion.resolve_lt2)
	{
		motion.resolve_lt2 = xgpu_vulkan_lt2_kernel("lt2_motion_resolve.frag");
		motion.resolve_lt2_gen = gen;
		motion.resolve_lt2_reloads = reloads;
		if (!motion.resolve_lt2)
			motion.resolve_lt2_failed = 1;
	}
	return motion.resolve_lt2;
}

/* the draw's part of the fog screen taken (in a view the material pass
owns); TRUE where it is its layers' draw, then left out: the compose applies
them. Its depth ramp's draws are drawn as before (alpha and depth alone,
which the layers' draw no longer reads) except in PT fast-path mode where
redundant alpha-only ramp rasterization is dropped once the ramp is read */
static int fog_screen_take(void)
{
	const struct xgpu_stream_pipeline_define *definition = stream.definition;
	struct xgpu_vulkan_lt_fog_screen *taking = &fog_screen.taking;

	if (fog_screen_ramp_draw(definition))
	{
		/* (its texture coordinate, the vertex constant -84: the eye's
		forward by 1 / (far - near), and w -(eye . forward + near) / (far -
		near); the eye the pass's, this frame's) */
		const float *row = stream.constants[XGPU_VERTEX_CONSTANT_BIAS - 84];
		const float *eye = decal.pass.camera[0];
		float k = sqrtf(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);

		if (k > 0.0f)
		{
			taking->ramp[0] = -row[3] / k - (eye[0] * row[0] + eye[1] * row[1] + eye[2] * row[2]) / k;
			taking->ramp[1] = taking->ramp[0] + 1.0f / k;
			taking->ramp[2] = stream.uniforms.ps_c0[0][3];
			fog_screen.ramp_seen = 1;
		}
		if (xgpu_vulkan_pt_on() && pt_fast_path_on() &&
			(!definition->key.depth_write || !fog_screen_depth_cleared))
			return 1;
		return 0;
	}
	if (!fog_screen_layers_draw(definition))
		return 0;
	{
		const uint32_t *state = definition->key.pixel.combiner_state;
		int layer, layers;

		/* (its layers: the second, third and fourth read where its
		combiners take them, 1 - t1 in the second's alpha B, 1 - t2 and
		1 - t3 in the third's A and B; ONE where there is none) */
		layers = 1 + ((state[1] >> 16 & 0xffu) == 0x29u) + ((state[2] >> 24 & 0xffu) == 0x2au) +
			((state[2] >> 16 & 0xffu) == 0x2bu);
		/* (each layer's map's weights: stage 0's c0 and c1, stage 1's;
		its texture coordinates' rows, the vertex constants -81 to -74) */
		for (layer = 0; layer < layers; layer++)
		{
			const float *c = layer & 1 ? stream.uniforms.ps_c1[layer >> 1] : stream.uniforms.ps_c0[layer >> 1];

			memcpy(taking->colours[layer], c, sizeof(taking->colours[layer]));
			memcpy(taking->transforms[layer], stream.constants[XGPU_VERTEX_CONSTANT_BIAS - 81 + 2 * layer],
				sizeof(taking->transforms[layer]));
			fog_screen.stages[layer] = stream.stages[layer].stage;
		}
		taking->layers = (float)layers;
		/* (its colour: the final combiner's c0, the screen's or the planar
		fog's) */
		taking->ramp[3] = (float)fog_screen_colour(stream.uniforms.ps_final_c0);
		/* (drawn over the window's colour: its begin's pass with a depth
		ramp draws its layers into alpha alone first) */
		if (definition->key.color_mask & 7u)
			taking->fans += 1.0f;
	}
	return 1;
}

/* the fog screen the window's last frame drew handed to the light pass
(before its light), and taken again from this frame's draws: no ramp drawn,
its layers over the window from the eye on (R 1) */
static void fog_screen_give(void)
{
	struct xgpu_vulkan_lt_fog_screen *taking = &fog_screen.taking;

	if (!fog_screen.ramp_seen)
	{
		taking->ramp[0] = taking->ramp[1] = 0.0f;
		taking->ramp[2] = 1.0f;
	}
	if (taking->layers > 0.0f && taking->fans > 0.0f && !fog_screen_said)
	{
		fog_screen_said = 1;
		host_logf(HOST_LOG_INFO, "vulkan: light transport: the fog screen is the light pass's medium (%d layers, "
			"drawn %d times; ramp %g to %g, near density %g of the far)", (int)taking->layers, (int)taking->fans,
			taking->ramp[0], taking->ramp[1], taking->ramp[2]);
	}
	xgpu_vulkan_rt_fog_screen_maps(fog_screen.stages, (uint32_t)taking->layers);
	xgpu_vulkan_lt_fog_screen(taking);
	memset(&fog_screen, 0, sizeof(fog_screen));
	fog_screen_depth_cleared = 0;
}

/* (M7) the light pass's material draws in their twins' place: the light
pass on and not checking (HALO_LT_MATERIAL_CHECK=1), read again with the
pass's settings (a replay's setting applies); the pre-pass's, and a map's
preparation's, which makes the pipelines of that pass alone */
static int material_replacing(void)
{
	if (!xgpu_vulkan_lt_mode())
		return 0;
	if (material.check < 0 || material.check_generation != xgpu_vulkan_lt_settings_generation())
	{
		material.check_generation = xgpu_vulkan_lt_settings_generation();
		material.check = getenv("HALO_LT_MATERIAL_CHECK") && atoi(getenv("HALO_LT_MATERIAL_CHECK")) == 1;
	}
	return material.check <= 0;
}

static int material_fog_needed(void)
{
	(void)material_replacing();
	return !xgpu_vulkan_pt_on() || !pt_fast_path_on() || material.check > 0 || !xgpu_vulkan_rt_has_structure();
}

static uint8_t material_diffuse_format(void)
{
	(void)material_replacing();
	if (material.check > 0)
		return XGPU_VULKAN_FORMAT_RGBA16F;
	if (stream.capabilities.rgb10a2_material)
		return XGPU_VULKAN_FORMAT_RGB10A2;
	if (stream.capabilities.rgba8_material)
		return XGPU_VULKAN_FORMAT_RGBA8;
	return XGPU_VULKAN_FORMAT_RGBA16F;
}

static uint8_t material_specular_format(void)
{
	(void)material_replacing();
	if (material.check > 0)
		return XGPU_VULKAN_FORMAT_RGBA16F;
	if (stream.capabilities.rgba8_material)
		return XGPU_VULKAN_FORMAT_RGBA8;
	return XGPU_VULKAN_FORMAT_RGBA16F;
}

static uint8_t material_emission_format(void)
{
	if (!material_fog_needed() && stream.capabilities.r11g11b10f_material)
		return XGPU_VULKAN_FORMAT_R11G11B10F;
	return XGPU_VULKAN_FORMAT_RGBA16F;
}

static int pt_prep_all_pipelines(void)
{
	static int all = -1;

	if (all < 0)
	{
		const char *env = getenv("HALO_PT_PREP_ALL_PIPELINES");

		all = env && *env && strcmp(env, "0") != 0;
	}
	return all;
}

static int pt_primary_wanted(void)
{
	return xgpu_vulkan_lt_mode() && xgpu_vulkan_lt2_primary_mode() > 0 &&
		xgpu_vulkan_pt_on() && pt_fast_path_on() &&
		xgpu_vulkan_rt_has_structure() && xgpu_vulkan_lt2_pt_native_gbuffer_wanted() &&
		material.replaces && !(material.check > 0);
}

static int pt_primary_preparing(void)
{
	return stream.preparing && !pt_prep_all_pipelines() && pt_primary_wanted();
}

static int pt_primary_active(void)
{
	return xgpu_vulkan_lt2_primary_mode() > 0 && xgpu_vulkan_pt_on() && pt_fast_path_on() &&
		xgpu_vulkan_rt_has_structure() && xgpu_vulkan_lt2_pt_native_gbuffer() &&
		material.replaces && !(material.check > 0);
}

/* (M7) a map prepared with the material pass in the twins' place: a draw
of the view the pre-pass finds (prepass.twins: the primary view's span,
whose structure the compose lights in play) */
static int material_preparing(void)
{
	return stream.preparing && prepass.twins && material_replacing();
}

/* a model's draw whose surface the material pass draws as one opaque
surface (M3): a model's or the first-person weapon's tagged draw, its
material a model's (the evaluation the material pass makes:
lt/material_draw.frag), opaque (nothing blended: a blended draw is drawn
over the surface behind it, its own pass, R5), with a twin in the pre-pass
(the material draw in its place). Its colour is then the compose's */
static int material_blended(const struct xgpu_stream_pipeline_define *definition)
{
	return definition->key.blend || definition->key.pixel.source_blend || !definition->key.color_mask ||
		XGPU_HDR_SHADER_BLENDS(definition->key.pixel.hdr);
}

static int material_model_drawn(const struct xgpu_stream_pipeline_define *definition)
{
	struct xgpu_stream_pipeline_define twin;
	uint32_t index = (uint32_t)(stream.uniforms.material[0] + 0.5f);

	if (!definition || !MATERIAL_TAGGED() || (MATERIAL_KIND() != MATERIAL_KIND_MODEL &&
		MATERIAL_KIND() != MATERIAL_KIND_FIRST_PERSON) || material_blended(definition) ||
		(xgpu_vulkan_rt_material_class(index - 1u) & XGPU_WORLD_RT_EVAL_CLASS_MASK) != XGPU_WORLD_RT_EVAL_CLASS_MODEL)
		return 0;
	twin = *definition;
	return xgpu_stream_world_ao_twin(&twin);
}

/* (M3) a model's draw the compose lit, in a view composed: drawn without
its colour (masking) */
static int compose_model(void)
{
	return material.owned && material.replaces && material_model_drawn(stream.definition);
}

/* (the pre-pass: its next model draw's material draw drawn or not, as
material.models_drawn keeps it; 2 bits per draw: bit 0 drawn, bit 1 wrote
MATERIAL_FLAG_INPUTS / prepass.guides.w motion) */
static void model_drawn_note(int drawn)
{
	uint32_t index = material.models_seen;
	uint32_t byte_index = index / 4;
	unsigned shift = (index % 4) * 2;

	if (byte_index >= material.models_room)
	{
		uint32_t room = material.models_room ? material.models_room * 2 : 256;
		uint8_t *grown = realloc(material.models_drawn, room);

		/* (no room: this and the later ones as not drawn, their masking
		draws drawn: past models_room) */
		if (!grown)
		{
			material.models_seen = index + 1;
			return;
		}
		memset(grown + material.models_room, 0, room - material.models_room);
		material.models_drawn = grown;
		material.models_room = room;
	}
	material.models_drawn[byte_index] = (uint8_t)((material.models_drawn[byte_index] & ~(3u << shift)) |
		(((unsigned)drawn & 3u) << shift));
	material.models_seen = index + 1;
}

/* (M3) a model's masking draw (compose_model) that changes nothing read
after it, left out: the walk played over the window's depth as the
pre-pass's end copied it (material.walk_depth: depth and stencil, its
image unchanged since, not cleared), into which the draw's material draw
(drawn: its place in the walk, walked, as model_drawn_note kept it; in
its twin's place, the same vertex program, constants, depth function and
stencil state) already wrote the depth and stencil the masking draw would
write; its colour is masked; and its motion (display.temporal_aa's,
draw_motion_drawn) is either not drawn or unpacked from prepass.guides.w in
lt2_motion_resolve.frag (HALO_LT2_SKIP_MODEL_MOTION_REPLAY).
A world model's alone: the first-person weapon's are drawn as before
(left out, the effects drawn after them, the muzzle flash, came out over
the weapon: what they test of the window's depth and stencil there is not
the copy's). HALO_LT_MASKING_DRAWN=1 draws them all, as before. */
static int masking_left_out(uint32_t walked)
{
	struct stream_target *depth;
	int kind = MATERIAL_KIND();
	int pt_visbuf_model = skip_d3d8_models() && pt_primary_active() &&
		xgpu_vulkan_lt2_primary_mode() == 2 && prepass.primary_drawn &&
		kind == MATERIAL_KIND_MODEL;
	unsigned bits = 0u;

	if (debug_switch("HALO_LT_MASKING_DRAWN", &material.masking_drawn) || stream.preparing || !material.walk_depth ||
		stream.depth != material.walk_depth || stream.views > 1 ||
		!(kind == MATERIAL_KIND_MODEL ||
		(kind == MATERIAL_KIND_FIRST_PERSON && prepass.direct_depth && skip_fp_motion_replay())))
		return 0;
	if (!pt_visbuf_model)
	{
		if (walked >= material.models_seen || walked / 4 >= material.models_room)
			return 0;
		bits = (material.models_drawn[walked / 4] >> ((walked % 4) * 2)) & 3u;
		if (!(bits & 1u))
			return 0;
	}
	depth = target_get(stream.depth);
	if (!depth || depth->image != material.walk_depth_image)
		return 0;
	if (!draw_motion_drawn())
		return 1;
	if ((pt_visbuf_model || (bits & 2u)) && skip_model_motion_replay() && xgpu_vulkan_lt_mode() && material.replaces &&
		!(material.check > 0) && material.prepass_motion_ready &&
		prepass.inputs && prepass.guides && (prepass.direct_depth || prepass.depth) &&
		motion_resolve_lt2_shader() != VK_NULL_HANDLE)
	{
		material.models_motion_skipped++;
		return 1;
	}
	return 0;
}

/* (M3) a surface the compose did not light, in a composed view: one that
reads the world's light (its twin XGPU_STREAM_WORLD_AO_SAMPLED's), opaque,
neither a structure pass the compose lit nor a model it composed: a
shader the game sent no material for (its log names it, #1537), or one
whose material's class is not its draw's. It has no light then, as there
is no other: an error, said once per material (or per pipeline untagged),
never a fallback to the classic light */
static void compose_unlit(void)
{
	const struct xgpu_stream_pipeline_define *definition = stream.definition;
	uint32_t index = (uint32_t)(stream.uniforms.material[0] + 0.5f), id = stream.pipeline_id;
	uint32_t said = MATERIAL_TAGGED() ? index - 1u : id;

	if (!material.composed || !definition || material_blended(definition) ||
		(definition->pixel_program.ambient_occlusion & 0x80u) ||
		(definition->pixel_program.ambient_occlusion & XGPU_STREAM_WORLD_AO_SAMPLED) != XGPU_STREAM_WORLD_AO_SAMPLED)
		return;
	if (!material.unlit_said)
		material.unlit_said = calloc(XGPU_STREAM_PIPELINES + XGPU_WORLD_RT_MATERIALS, 1);
	if (MATERIAL_TAGGED())
		said += XGPU_STREAM_PIPELINES;
	if (!material.unlit_said || said >= XGPU_STREAM_PIPELINES + XGPU_WORLD_RT_MATERIALS || material.unlit_said[said])
		return;
	material.unlit_said[said] = 1;
	if (MATERIAL_TAGGED())
		host_logf(HOST_LOG_ERROR, "vulkan: material pass: a surface with no light (material %u, kind %d, class %u, "
			"pass %d, pipeline %u): its material is not its draw's, so the compose cannot light it", index - 1u,
			MATERIAL_KIND(), (unsigned)(xgpu_vulkan_rt_material_class(index - 1u) & XGPU_WORLD_RT_EVAL_CLASS_MASK),
			(int)(stream.uniforms.material[1] + 0.5f), (unsigned)id);
	else
		host_logf(HOST_LOG_ERROR, "vulkan: material pass: a surface with no light (pipeline %u, no material): the "
			"game sent no material for its shader (its log names it), so the compose cannot light it", (unsigned)id);
}

static int material_draw(const struct draw_input *input);
static void material_illumination_check(const struct draw_input *input);
static int decal_categories(uint32_t category);
static void decal_compose_again(void);
static int decal_draw(const struct draw_input *input);
static void draw_walk(const struct draw_input *input);
static void sky_capture(const struct draw_input *input);
static int sky_capture_would_skip(void);
static void sky_deferred_begin(void);
static void sky_deferred_end(void);
static void decal_run_end(void);
static void stream_pt_primary_flush(const struct xgpu_world_ao_pass *end_pass);

static void sky_deferred_begin(void)
{
	struct xgpu_vulkan_image *depth_img;

	if (sky.deferred)
		return;
	glass_batch_flush();
	decal_run_end();
	if (pt_pass_trace.active)
		pt_pass_trace_mark("pre_sky_deferred", stream.bound_color, stream.bound_depth, sky.category);
	if (material.bound)
	{
		coalesced_draw_flush();
		xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
		material.bound = 0;
		stream.bound_mode = -1;
	}
	else
	{
		coalesced_draw_flush();
		stream.bound_mode = -1;
	}
	/* Wave 3A: in Mode 2 (VisBuf), execute World+FP VisBuf, Primary Shade, and GPU-indirect
	 * 3D terrain clutter BEFORE deferred sky begins so sky gets 80-95% Hardware Early-Z rejection! */
	if (prepass.active && xgpu_vulkan_lt2_primary_mode() == 2 && pt_primary_active() &&
		!prepass.primary_drawn && prepass.world_camera_captured && prepass.begin_camera_valid)
		stream_pt_primary_flush(NULL);
	depth_img = target_image(stream.depth);
	sky.deferred = 1;
	sky.early_z = prepass.direct_depth && !stream.preparing && depth_img &&
		xgpu_vulkan_image_description(depth_img)->format == XGPU_VULKAN_FORMAT_D24S8;
	xgpu_vulkan_pass_owner(NULL);
	targets_bind();
}

static uint32_t sky_part_role_now(void)
{
	uint32_t code;

	if (stream.uniforms.material[0] < 16384.0f)
		return SKY_PART_ROLE_SCENERY;
	code = (uint32_t)(stream.uniforms.material[0] + 0.5f);
	if ((code & SKY_PART_ROLE_MAGIC) != 0u)
		return (code >> SKY_PART_ROLE_SHIFT) & 7u;
	if ((code & 0x4000u) != 0u)
		return SKY_PART_ROLE_CELESTIAL;
	return SKY_PART_ROLE_SCENERY;
}

static int sky_atmo_layering_on(void)
{
	struct stream_target *color = target_get(stream.color);

	return prepass.active && !stream.preparing && xgpu_vulkan_lt2_on() &&
		xgpu_vulkan_lt_sky_atmo_active() && !xgpu_vulkan_lt2_bake_holding() &&
		xgpu_vulkan_lt2_bake_lattice() && color && color->image &&
		xgpu_vulkan_image_storage(color->image) && stream.samples <= 1 && stream.views <= 1;
}

static int sky_ensure_layers(void)
{
	struct stream_target *color = target_get(stream.color);
	const struct xgpu_vulkan_image_description *cdesc;
	uint32_t w, h;

	if (!color || !color->image)
		return 0;
	cdesc = xgpu_vulkan_image_description(color->image);
	w = cdesc->width;
	h = cdesc->height;
	if (!sky.celestial || xgpu_vulkan_image_description(sky.celestial)->width != w ||
		xgpu_vulkan_image_description(sky.celestial)->height != h ||
		!sky.scenery || xgpu_vulkan_image_description(sky.scenery)->width != w ||
		xgpu_vulkan_image_description(sky.scenery)->height != h)
	{
		struct xgpu_vulkan_image_description idesc;

		xgpu_vulkan_lt_sky_atmo_set_layers(NULL, NULL, 0, 0);
		xgpu_vulkan_image_destroy(sky.celestial);
		xgpu_vulkan_image_destroy(sky.scenery);
		memset(&idesc, 0, sizeof(idesc));
		idesc.type = XGPU_VULKAN_IMAGE_2D;
		idesc.format = XGPU_VULKAN_FORMAT_RGBA16F;
		idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET | XGPU_VULKAN_USAGE_INPUT;
		idesc.width = w;
		idesc.height = h;
		idesc.depth_or_layers = 1;
		idesc.levels = 1;
		sky.celestial = xgpu_vulkan_image_create(&idesc);
		sky.scenery = xgpu_vulkan_image_create(&idesc);
		sky.celestial_cleared_frame = 0;
		sky.scenery_cleared_frame = 0;
		sky.layer_has_celestial = 0;
		sky.layer_has_scenery = 0;
	}
	if (!sky.celestial || !sky.scenery)
		return 0;
	return 1;
}

static void sky_deferred_end(void)
{
	if (!sky.deferred)
		return;
	coalesced_draw_flush();
	if (pt_pass_trace.active)
		pt_pass_trace_mark(sky.layer_target == sky.celestial ? "sky_layer_celestial" :
			sky.layer_target == sky.scenery ? "sky_layer_scenery" : "sky_deferred",
			stream.bound_color, stream.bound_depth, sky.category);
	if (sky.layer_target)
	{
		xgpu_vulkan_lt_sky_atmo_set_layers(sky.celestial, sky.scenery,
			sky.layer_has_celestial, sky.layer_has_scenery);
		sky.layer_target = NULL;
		stream.bound_mode = -1;
	}
	sky.early_z = 0;
	sky.deferred = 0;
	if (prepass.active)
		xgpu_vulkan_pass_owner(PASS_OWNER_AO);
}

static void draw_input(const struct draw_input *input)
{
	uint32_t walked;

	/* (lt2's effects: an effect group's bitmap, the stage 0 of its draw,
	which follows its LT_EFFECTS record; the draw left out for the lane's
	debug view alone) */
	if (xgpu_vulkan_lt2_effects_drawn(&stream.stages[0].stage))
		return;
	/* (the sky drawn for the light alone: into the sky's faces, nothing
	else; with the pass off, nothing) */
	if (sky.category == SKY_LIGHT_CATEGORY)
	{
		if (xgpu_vulkan_lt_sky_atmo_active() && !stream.preparing)
		{
			uint32_t role = sky_part_role_now();

			if (role == SKY_PART_ROLE_DOME || role == SKY_PART_ROLE_CLOUD ||
				(role == SKY_PART_ROLE_STARS && xgpu_vulkan_lt_sky_atmo_night_factor() < 0.22f))
				return;
		}
		if (!stream.preparing && sky_capture_would_skip())
			return;
		glass_batch_flush();
		decal_run_end();
		sky_capture(input);
		return;
	}
	/* Wave 15A: deferred visible sky drawn right after opaque prepass depth
	before WORLD_AO_PREPASS_END. All sky draws stay in ONE single render pass
	with Hardware Early-Z (depth == 1.0) via sky_deferred_begin/end. */
	if (sky.category == SKY_CATEGORY && prepass.active)
	{
		if (sky_atmo_layering_on())
		{
			uint32_t role = sky_part_role_now();

			sky.window_drawn = 1;
			sky.window_color = stream.color;
			if (role == SKY_PART_ROLE_DOME || role == SKY_PART_ROLE_CLOUD ||
				(role == SKY_PART_ROLE_STARS && xgpu_vulkan_lt_sky_atmo_night_factor() < 0.22f))
				return;
			if (sky_ensure_layers())
			{
				int is_celestial = (role == SKY_PART_ROLE_CELESTIAL || role == SKY_PART_ROLE_STARS);
				struct xgpu_vulkan_image *want_layer = is_celestial ? sky.celestial : sky.scenery;
				unsigned long *cleared_frame = is_celestial ?
					&sky.celestial_cleared_frame : &sky.scenery_cleared_frame;

				if (!sky.deferred)
					sky_deferred_begin();
				if (pt_pass_trace.active && sky.layer_target && sky.layer_target != want_layer)
					pt_pass_trace_mark(sky.layer_target == sky.celestial ?
						"sky_layer_celestial" : "sky_layer_scenery",
						stream.bound_color, stream.bound_depth, sky.category);
				sky.layer_target = want_layer;
				targets_bind();
				/* Lazy per-layer clear on the already-bound (layer, depth) targets so
				   LOAD_OP_CLEAR fuses directly into the sky draw pass (saves 2 empty
				   clear passes + 2 4K RGBA16F loads/frame, and skips unused layers). */
				if (*cleared_frame != sky.frame + 1)
				{
					static const float clear_trans[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
					const struct xgpu_vulkan_image_description *ldesc =
						xgpu_vulkan_image_description(want_layer);
					int32_t whole[1][4] = { { 0, 0, (int32_t)ldesc->width, (int32_t)ldesc->height } };

					xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
						XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS,
						clear_trans, 1.0f, 0);
					*cleared_frame = sky.frame + 1;
					pt_pass_trace.sky_clears_saved++;
				}
				(void)draw_pipeline(input, 0);
				if (is_celestial)
					sky.layer_has_celestial = 1;
				else
					sky.layer_has_scenery = 1;
				sky_capture(input);
				return;
			}
		}
		if (!sky.deferred)
			sky_deferred_begin();
		sky.window_drawn = 1;
		sky.window_color = stream.color;
		(void)draw_pipeline(input, 0);
		sky_capture(input);
		return;
	}
	/* (a sky drawn into a window this frame: its pixels no surface covers
	are the sky's, not the clear's; xgpu_vulkan_lt_compose_clear) */
	if (sky.category == SKY_CATEGORY && !prepass.active)
	{
		sky.window_drawn = 1;
		sky.window_color = stream.color;
	}
	/* (the pre-pass: the twins of the draws with the world's light, read
	from their pixels, alone) */
	if (prepass.active)
	{
		int model = MATERIAL_TAGGED() && (MATERIAL_KIND() == MATERIAL_KIND_MODEL ||
			MATERIAL_KIND() == MATERIAL_KIND_FIRST_PERSON);

		glass_batch_flush();
		decal_run_end();

		/* (where the draw puts the picture: the light pass's camera's, at
		the END) */
		memcpy(prepass.drawn_conversion, stream.constants[SCREEN_CONVERSION], sizeof(prepass.drawn_conversion));
		memcpy(prepass.drawn_scale, stream.uniforms.viewport_scale, sizeof(prepass.drawn_scale));
		memcpy(prepass.drawn_offset, stream.uniforms.viewport_offset, sizeof(prepass.drawn_offset));
		prepass.drawn_screen_offset = stream.uniforms.screen_offset;
		memcpy(prepass.drawn_viewport, stream.dynamic.viewport, sizeof(prepass.drawn_viewport));
		prepass.drawn_set = 1;

		/* Stage 3 primary-ray / visbuf mode: skip world BSP and opaque model
		rasterization (captured world camera drives primary rays / visbuf before
		deferred sky or at PREPASS_END); in Mode 2 (VisBuf), also capture FP
		camera/depth range and bypass opaque D3D8 FP weapon rasterization. */
		if (pt_primary_active() && MATERIAL_TAGGED())
		{
			int kind = MATERIAL_KIND();

			if (kind == MATERIAL_KIND_STRUCTURE || kind == MATERIAL_KIND_MODEL || kind == MATERIAL_KIND_LIGHTMAP)
			{
				if (!prepass.world_camera_captured && draw_depth_line(prepass.world_depth_line))
				{
					memcpy(prepass.world_to_clip, stream.constants[XGPU_VERTEX_CONSTANT_BIAS - 96],
						sizeof(prepass.world_to_clip));
					prepass.world_depth_range[0] = stream.dynamic.depth_range[0];
					prepass.world_depth_range[1] = stream.dynamic.depth_range[1];
					prepass.world_camera_captured = 1;
				}
				if (kind == MATERIAL_KIND_LIGHTMAP)
				{
					if (prepass.direct_depth && !compose_pass())
						prepass.replay_needed++;
					return;
				}
				if (kind == MATERIAL_KIND_STRUCTURE)
					return;
				if (material_model_drawn(stream.definition))
				{
					model_drawn_note(3);
					if (prepass.direct_depth)
					{
						int can_skip = !debug_switch("HALO_LT_MASKING_DRAWN", &material.masking_drawn) &&
							(!motion.on || (skip_model_motion_replay() &&
								material.prepass_motion_ready == motion.on &&
								motion_resolve_lt2_shader() != VK_NULL_HANDLE));

						if (!can_skip)
							prepass.replay_needed++;
					}
					return;
				}
			}
			else if (kind == MATERIAL_KIND_FIRST_PERSON && xgpu_vulkan_lt2_primary_mode() == 2 &&
				material_model_drawn(stream.definition))
			{
				if (!prepass.fp_camera_captured && draw_depth_line(stream.first_person_line))
				{
					memcpy(prepass.fp_world_to_clip, stream.constants[XGPU_VERTEX_CONSTANT_BIAS - 96],
						sizeof(prepass.fp_world_to_clip));
					prepass.fp_depth_range[0] = stream.dynamic.depth_range[0];
					prepass.fp_depth_range[1] = stream.dynamic.depth_range[1];
					prepass.fp_camera_captured = 1;
					if (stream.depth)
						stream.first_person_depth = stream.depth;
				}
				if (prepass.fp_camera_captured && !prepass.fp_d3d8_drawn)
				{
					model_drawn_note(3);
					if (prepass.direct_depth)
					{
						int can_skip = !debug_switch("HALO_LT_MASKING_DRAWN", &material.masking_drawn) &&
							skip_fp_motion_replay() &&
							(!motion.on || (skip_model_motion_replay() &&
								material.prepass_motion_ready == motion.on &&
								motion_resolve_lt2_shader() != VK_NULL_HANDLE));

						if (!can_skip)
							prepass.replay_needed++;
					}
					return;
				}
			}
		}

		/* Frame 1 after lean PT map preparation, before PREPASS_END calls
		 * lt2_bake_begin() to latch bake.present: skip dead raster material_draw
		 * (whose pipelines were intentionally omitted) so Frame 1 never triggers
		 * false pipeline-miss stalls; Frame 1 PREPASS_END still runs lt_draw ->
		 * lt2_bake_begin(), and Frame 2 enters full VisBuf PT immediately. */
		if (prepass.pt_wait_lattice && MATERIAL_TAGGED())
		{
			int kind = MATERIAL_KIND();

			if (kind == MATERIAL_KIND_STRUCTURE || kind == MATERIAL_KIND_LIGHTMAP ||
				(kind == MATERIAL_KIND_MODEL && material_model_drawn(stream.definition)) ||
				(kind == MATERIAL_KIND_FIRST_PERSON && xgpu_vulkan_lt2_primary_mode() == 2 &&
					material_model_drawn(stream.definition)))
			{
				if (kind == MATERIAL_KIND_MODEL || kind == MATERIAL_KIND_FIRST_PERSON)
					model_drawn_note(3);
				return;
			}
		}

		/* (the material draws in the twins' place: a surface's lightmap pass
		none, its material draw its inputs; a model's material draw alone) */
		if (material.replaces && MATERIAL_TAGGED() && MATERIAL_KIND() == MATERIAL_KIND_LIGHTMAP)
		{
			if (prepass.direct_depth && !compose_pass())
				prepass.replay_needed++;
			return;
		}
		if (material.replaces && model)
		{
			material.recorded = 0;
			(void)material_draw(input);
			if (MATERIAL_KIND() == MATERIAL_KIND_FIRST_PERSON && material.recorded)
				prepass.fp_d3d8_drawn = 1;
			model_drawn_note(material.recorded);
			if (prepass.direct_depth)
			{
				int can_skip = material_model_drawn(stream.definition) &&
					(material.recorded & 1) &&
					!debug_switch("HALO_LT_MASKING_DRAWN", &material.masking_drawn) &&
					(MATERIAL_KIND() == MATERIAL_KIND_MODEL || skip_fp_motion_replay()) &&
					(!motion.on || ((material.recorded & 2) && skip_model_motion_replay() &&
						material.prepass_motion_ready == motion.on &&
						motion_resolve_lt2_shader() != VK_NULL_HANDLE));

				if (!can_skip)
					prepass.replay_needed++;
			}
			return;
		}
		if (prepass.direct_depth && !(MATERIAL_TAGGED() && MATERIAL_KIND() == MATERIAL_KIND_STRUCTURE) &&
			!compose_pass())
			prepass.replay_needed++;
		prepass_draw(input);
		/* (checking: a model's draw its material's evaluation too, after its
		twin; a structure's lightmap pass its classic self-illumination) */
		if (model)
			(void)material_draw(input);
		else if (material.check > 0 && MATERIAL_TAGGED() && MATERIAL_KIND() == MATERIAL_KIND_LIGHTMAP)
			material_illumination_check(input);
		return;
	}
	/* (the walk played again: its model draws' places, as the pre-pass
	counted them) */
	walked = material.walk_depth && material.replaces && MATERIAL_TAGGED() &&
		(MATERIAL_KIND() == MATERIAL_KIND_MODEL || MATERIAL_KIND() == MATERIAL_KIND_FIRST_PERSON) ?
		material.models_walked++ : UINT32_MAX;
	/* (the decals' categories ended without a category of their own after
	them: the compose again at their pixels, before this draw) */
	if (decal.pending && !decal_categories(sky.category))
	{
		glass_batch_flush();
		if (material.pt_deferred)
			pt_deferred_flush();
		else
			decal_compose_again();
	}
	/* (M3: a structure pass the compose lit, left out; M7: and not
	prepared, its pipeline nor its twin — except diffuse texture passes
	during preparation, which prepare MATERIAL_KIND_STRUCTURE's material_draw
	pipeline for every single/double-sided BSP shader before play) */
	if (sky.category != SKY_CATEGORY && sky.category != SKY_LIGHT_CATEGORY &&
		(material_preparing() || pt_primary_preparing()) &&
		(int)(stream.uniforms.material[1] + 0.5f) == (int)XGPU_WORLD_RT_PASS_DIFFUSE_TEXTURE)
	{
		if (pt_primary_preparing())
		{
			stream.pt_lean_prepared = 1;
			stream.prepare_skipped += material_preparing() ? (stream.pipeline.cull ? 2u : 1u) : 1u;
			textures_bind();
			return;
		}
		float saved_m0 = stream.uniforms.material[0], saved_m2 = stream.uniforms.material[2];
		uint8_t saved_cull = stream.pipeline.cull;

		stream.uniforms.material[0] = 1.0f;
		stream.uniforms.material[2] = (float)MATERIAL_KIND_STRUCTURE;
		(void)material_draw(input);
		if (saved_cull)
		{
			stream.pipeline.cull = 0;
			(void)material_draw(input);
			stream.pipeline.cull = saved_cull;
		}
		stream.uniforms.material[0] = saved_m0;
		stream.uniforms.material[2] = saved_m2;
		return;
	}
	if (compose_skips() || ((material_preparing() || pt_primary_preparing()) && compose_pass()))
	{
		if (pt_primary_preparing() && !material_preparing())
		{
			stream.pt_lean_prepared = 1;
			stream.prepare_skipped++;
		}
		return;
	}
	/* (the fog pass, in a view the material pass owns: the light pass's
	medium in its place, fog_pass_take; nor prepared) */
	if ((material.owned && fog_pass_take()) ||
		((material_preparing() || pt_primary_preparing()) && fog_pass(stream.definition)))
	{
		if (pt_primary_preparing() && !material_preparing())
		{
			stream.pt_lean_prepared = 1;
			stream.prepare_skipped++;
		}
		return;
	}
	/* (the fog screen's layers, in a view the material pass owns: the light
	pass's medium in their place, fog_screen_take; nor prepared; in PT fast-path,
	non-depth-writing fog screen depth ramps are also skipped at runtime) */
	if ((material.owned && fog_screen_take()) ||
		((material_preparing() || pt_primary_preparing()) && fog_screen_layers_draw(stream.definition)) ||
		(pt_primary_preparing() && fog_screen_ramp_draw(stream.definition) && !stream.definition->key.depth_write))
	{
		if (pt_primary_preparing() && (!material_preparing() || fog_screen_ramp_draw(stream.definition)))
		{
			stream.pt_lean_prepared = 1;
			stream.prepare_skipped++;
		}
		return;
	}
	/* (M3: a model's draw the compose lit, drawn without its colour: never
	its forward colour in the compose's place; the map's preparation makes
	it, draw_walk. One it did not (a model first lit by a variant of the
	dynamic lights in play) is made on the compilers and the draw left out
	until it is, a frame or two, as every missed pipeline: made now and
	waited for, a burst of them stopped b30's play for a second (13 at 80
	ms). Waited for only where frames are fixed: a replay's, exact) */
	if (compose_model())
	{
		glass_batch_flush();
		decal_run_end();
		if (material.pt_wait_lattice || masking_left_out(walked))
			return;
		material.masking = 1;
		(void)draw_pipeline(input, 0);
		material.masking = 0;
		return;
	}
	/* (a level's decal in a composed view: into the material pass's
	targets; a map prepared, its variants made too) */
	if (decal_draw(input))
		return;
	/* (not a decal's: into the targets the stream set, a run of decals'
	ended) */
	decal_run_end();
	/* Flush deferred PT before the first non-decal color/depth draw (ignoring
	depth-only lens-flare occlusion tests), and before non-affine MIN/MAX
	decals inside DECAL_CATEGORY_* that fell through decal_draw(). */
	if (material.pt_deferred &&
		sky.category != LENS_FLARE_OCCLUSION_SUBMIT_CATEGORY &&
		(stream.pipeline.color_mask != 0 || stream.pipeline.depth_write != 0))
		pt_deferred_flush();
	compose_unlit();
	draw_walk(input);
	if (sky.category == SKY_CATEGORY || sky.category == SKY_LIGHT_CATEGORY)
		glass_batch_flush();
	sky_capture(input);
}

/* (M3) a map's preparation, with the light pass: a model's draw the
compose may light gets its two pipelines made with the rest, never first at
a frame (a hitch; a replay without the preparation compiled them then, for
minutes on b30's firefight): its material draw's (material_draw, its
evaluation in the pre-pass) and its colourless one (compose_model). Every
opaque model draw with a twin, whatever its material's class is yet: one
pipeline too many costs less than one made at a frame. Whether the compose
lights it in play (M7: its own colour's pipeline not made then, the view's
the pre-pass finds and its material's class a model's, compose_model) */
static int compose_prepare(const struct draw_input *input)
{
	const struct xgpu_stream_pipeline_define *definition = stream.definition;
	struct xgpu_stream_pipeline_define twin;

	if (!stream.preparing || !xgpu_vulkan_lt_mode() || !definition || !MATERIAL_TAGGED() ||
		(MATERIAL_KIND() != MATERIAL_KIND_MODEL && MATERIAL_KIND() != MATERIAL_KIND_FIRST_PERSON) ||
		material_blended(definition))
		return 0;
	twin = *definition;
	if (!xgpu_stream_world_ao_twin(&twin))
		return 0;
	if (pt_primary_preparing() &&
		(MATERIAL_KIND() == MATERIAL_KIND_MODEL || xgpu_vulkan_lt2_primary_mode() == 2))
	{
		stream.pt_lean_prepared = 1;
		stream.prepare_skipped++;
		textures_bind();
		if (debug_switch("HALO_LT_MASKING_DRAWN", &material.masking_drawn) ||
			!skip_model_motion_replay() ||
			(MATERIAL_KIND() == MATERIAL_KIND_FIRST_PERSON && !skip_fp_motion_replay()))
		{
			material.masking = 1;
			(void)draw_pipeline(input, 0);
			material.masking = 0;
		}
		else
		{
			stream.prepare_skipped++;
		}
		/* Mirrors are disabled in LT/PT (render.c: !lt_lights_pass_on()), so skip
		 * classic forward model pipelines even when prepass.twins == 0 (_part_mirror). */
		return material_model_drawn(definition);
	}
	(void)material_draw(input);
	material.masking = 1;
	(void)draw_pipeline(input, 0);
	material.masking = 0;
	return material_preparing() && material_model_drawn(definition);
}

static struct xgpu_vulkan_image *prepass_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height, int storage);

/* forward glass (the struct glass above): whether the draw being drawn
reflects its own mirror ray, with the light pass on (xgpu_spirv.c's
lt_glass): glass (its key's class: GLASS, or MIRROR, the level's glass of a
recording made before that class), the level's water (WATER), or a model's draw the pre-pass did not
draw (a blended pass of a model: xgpu_spirv_lt_reflection_pass_model) */
static int glass_draw(void)
{
	struct xgpu_pixel_program pixel;
	unsigned long reflection;

	if (!xgpu_vulkan_lt_mode() || !stream.definition || !stream.capabilities.ray_queries ||
		stream.definition->key.views != XGPU_MULTIVIEW_NONE)
		return 0;
	reflection = XGPU_RT_REFLECTION_OF(stream.definition->key.pixel.texture_modes);
	if (reflection == XGPU_RT_REFLECTION_GLASS || reflection == XGPU_RT_REFLECTION_MIRROR ||
		reflection == XGPU_RT_REFLECTION_WATER)
		return 1;
	if (reflection != XGPU_RT_REFLECTION_MODEL)
		return 0;
	pixel_program_convert(&stream.definition->pixel_program, &pixel);
	return !xgpu_spirv_lt_reflection_pass_model(&pixel);
}

/* a glass draw's layer's variant drawn (or, a map prepared, made) with
the draw's own state, its entry the layer's (made again where its pipeline
id's definition changed) */
static int glass_layer_draw(const struct draw_input *input)
{
	uint32_t id = stream.pipeline_id;

	if (!glass.entries)
	{
		glass.entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*glass.entries));
		glass.definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*glass.definitions));
		if (!glass.entries || !glass.definitions)
		{
			free(glass.entries);
			free(glass.definitions);
			glass.entries = NULL;
			glass.definitions = NULL;
			return 0;
		}
	}
	if (!id || id >= XGPU_STREAM_PIPELINES)
		return 0;
	if (memcmp(&glass.definitions[id], stream.definition, sizeof(*stream.definition)))
	{
		glass.definitions[id] = *stream.definition;
		memset(&glass.entries[id], 0, sizeof(glass.entries[id]));
	}
	glass.drawing = &glass.entries[id];
	glass.making = 1;
	/* (made asynchronously on worker threads if a runtime miss occurs, unless
	exact/replay mode requires waiting: avoids 42-61 ms render-thread stalls) */
	stream.world_now = !stream.preparing && world_waited();
	(void)draw_pipeline(input, 0);
	stream.world_now = 0;
	glass.making = 0;
	glass.drawing = NULL;
	return glass.entries[id].state == XGPU_STREAM_PIPELINE_MADE;
}

/* (lt2's glass layer: a target, sampled, and a storage image lt2's kernels
write, each texel they take cleared, so that it is cleared whole once a
submission, not at each glass or water draw: glass_trace's lt2 branch) */
static struct xgpu_vulkan_image *glass_layer_image(struct xgpu_vulkan_image *image, uint32_t width, uint32_t height)
{
	struct xgpu_vulkan_image_description description;

	if (image && xgpu_vulkan_image_description(image)->width == width &&
		xgpu_vulkan_image_description(image)->height == height)
		return image;
	xgpu_vulkan_image_destroy(image);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET | XGPU_VULKAN_USAGE_COMPUTE;
	description.width = width;
	description.height = height;
	description.depth_or_layers = 1;
	description.levels = 1;
	image = xgpu_vulkan_image_create(&description);
	/* (a device without storage on it: as before, a target alone) */
	return image ? image : prepass_image(NULL, XGPU_VULKAN_FORMAT_RGBA32_UINT, width, height, 0);
}

/* the window's colour's storage copy (traced.screen: its format and size),
made again where it is another; NULL where this device has none */
static struct xgpu_vulkan_image *traced_screen(const struct xgpu_vulkan_image_description *size)
{
	if (!traced.screen || xgpu_vulkan_image_description(traced.screen)->width != size->width ||
		xgpu_vulkan_image_description(traced.screen)->height != size->height ||
		xgpu_vulkan_image_description(traced.screen)->format != size->format)
	{
		struct xgpu_vulkan_image_description description;

		xgpu_vulkan_image_destroy(traced.screen);
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = size->format;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED | XGPU_VULKAN_USAGE_COMPUTE;
		description.width = size->width;
		description.height = size->height;
		description.depth_or_layers = 1;
		description.levels = 1;
		traced.screen = xgpu_vulkan_image_create(&description);
	}
	return traced.screen && xgpu_vulkan_image_storage(traced.screen) ? traced.screen : NULL;
}

/* lt_reflection_texel reads alpha 2 as a multiplier on the authored cube.
Its fetch clamps to the image extent, so one texel serves the whole pane. */
static struct xgpu_vulkan_image *glass_fallback(uint32_t kind)
{
	static const float identity[4] = { 1.0f, 1.0f, 1.0f, 2.0f };

	if (kind != XGPU_RT_REFLECTION_GLASS)
		return NULL;
	if (!glass.cube_ratio)
	{
		struct xgpu_vulkan_image_description description = { 0 };

		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA32F;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = description.depth_or_layers = description.levels = 1;
		glass.cube_ratio = xgpu_vulkan_image_create(&description);
		if (glass.cube_ratio)
			xgpu_vulkan_image_upload(glass.cube_ratio, 0, 0, 0, 0, 0, 1, 1, 1, identity,
				sizeof(identity), sizeof(identity));
	}
	return glass.cube_ratio;
}

/* When xgpu_vulkan_lt2_reflect_glass_own_rects() composites shader_transparent_glass's
   Fresnel reflection directly onto color in place and returns a 1x1 zero image, a pure
   additive RGB-only no-depth/stencil-write reflection draw adds (0,0,0) — a mathematical
   no-op. Skipping it avoids reopening a (color, depth) render pass and 3x 4K loads. */
static int glass_own_forward_is_noop(const struct xgpu_stream_pipeline_define *definition)
{
	static int refl_view = -1;
	const struct xgpu_stream_pipeline_key *key;

	if (!definition || debug_switch("HALO_RT_REFLECTIONS_VIEW", &refl_view))
		return 0;
	key = &definition->key;
	if (!key->blend || key->blend_operation != XGPU_BLEND_ADD ||
		key->blend_destination != XGPU_BLEND_ONE)
		return 0;
	if ((key->color_mask & 8u) != 0u)
		return 0;
	if (key->depth_test && key->depth_write)
		return 0;
	if (key->stencil_test && key->stencil_write_mask &&
		(key->stencil_fail != XGPU_STENCIL_KEEP || key->stencil_depth_fail != XGPU_STENCIL_KEEP ||
		key->stencil_pass != XGPU_STENCIL_KEEP))
		return 0;
	if (motion_writer(definition))
		return 0;
	return 1;
}

/* A glass draw reads the reflection traced from its layer. When the current
view has no such result, its original cube supplies the reflection. Returns 1
when glass's own reflection was already composited in place and the caller's
forward additive draw is a mathematical no-op. */
static int glass_trace(const struct draw_input *input)
{
	struct stream_target *depth;
	struct xgpu_vulkan_image *color;
	const struct xgpu_vulkan_image_description *size;
	static const float zero[4];
	int32_t whole[1][4], rectangle[4], viewport[4];
	uint32_t kind;
	int axis, own_glass_done = 0;

	if (!glass_draw())
		return 0;
	if (stream.preparing)
	{
		(void)glass_layer_draw(input);
		return 0;
	}
	if (pending_clear.active)
		pending_clear_flush(1, 1, 0);
	kind = XGPU_RT_REFLECTION_OF(stream.definition->key.pixel.texture_modes);
	color = target_image(stream.color);
	depth = target_get(stream.depth);
	if (!color || !depth || !depth->image || depth->multisampled || stream.samples > 1 || stream.views > 1 ||
		!xgpu_vulkan_lt2_reflect_glass_ready())
	{
		xgpu_vulkan_lt_glass_set(glass_fallback(kind));
		return 0;
	}
	size = xgpu_vulkan_image_description(color);
	whole[0][0] = whole[0][1] = 0;
	whole[0][2] = (int32_t)size->width;
	whole[0][3] = (int32_t)size->height;
	if (!glass.layer || xgpu_vulkan_image_description(glass.layer)->width != size->width ||
		xgpu_vulkan_image_description(glass.layer)->height != size->height)
	{
		glass.layer = glass_layer_image(glass.layer, size->width, size->height);
		glass.clean = 0;
	}
	if (!glass.layer)
	{
		xgpu_vulkan_lt_glass_set(glass_fallback(kind));
		return 0;
	}
	xgpu_vulkan_lt_glass_set(NULL);
	/* (the pass's window corners, within the window) */
	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = whole[0][axis + 2];

		rectangle[axis] = glass.corners[axis] < 0 ? 0 : glass.corners[axis] > extent ? extent : glass.corners[axis];
		rectangle[axis + 2] = glass.corners[axis + 2] < rectangle[axis] ? rectangle[axis] :
			glass.corners[axis + 2] > extent ? extent : glass.corners[axis + 2];
	}
	memcpy(viewport, rectangle, sizeof(viewport));
	/* (the glass's own mirror ray, lit from lt2's current frame) */
	{
		struct xgpu_vulkan_image *light = NULL;
		int keeps_clean = xgpu_vulkan_image_storage(glass.layer);

		/* (the draw's own scissor, where the game bounds it (halo_draw_bounds):
		the layer cleared, drawn and traced there alone) */
		if (stream.dynamic.scissor[2] > 0 && stream.dynamic.scissor[3] > 0)
		{
			int32_t bound[4];

			bound[0] = stream.dynamic.scissor[0];
			bound[1] = stream.dynamic.scissor[1];
			bound[2] = stream.dynamic.scissor[0] + stream.dynamic.scissor[2];
			bound[3] = stream.dynamic.scissor[1] + stream.dynamic.scissor[3];
			for (axis = 0; axis < 2; axis++)
			{
				if (bound[axis] > rectangle[axis])
					rectangle[axis] = bound[axis];
				if (bound[axis + 2] < rectangle[axis + 2])
					rectangle[axis + 2] = bound[axis + 2];
			}
		}
		if (rectangle[2] > rectangle[0] && rectangle[3] > rectangle[1])
		{
			coalesced_draw_flush();
			if (pt_pass_trace.active)
				pt_pass_trace_mark("pre_glass_trace", stream.bound_color, stream.bound_depth, sky.category);
			stream.bound_mode = -1;
			xgpu_vulkan_set_target_views(glass.layer, depth->image, 0, 1);
			/* (cleared whole once a submission: after, lt2's kernel clears each
			texel it takes, and a draw writes the layer nowhere else) */
			if (!keeps_clean || !glass.clean || glass.clean_serial != xgpu_vulkan_serial())
				xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS,
					zero, 1.0f, 0);
			glass.clean = 0;
			/* (the level's water its own kernel: a ray a block of the
			lighting's resolution, no reflection scale) */
			/* (a glass's and a model's blended pass's anchored to classic's
			cube texel, as the opaque reflections are; not a mirror's, whose
			traced view is classic's own second view) */
			if (glass_layer_draw(input))
			{
				int water_under = kind == XGPU_RT_REFLECTION_WATER && xgpu_vulkan_pt_on() &&
					xgpu_vulkan_lt2_water_under_on();
				int can_in_place = (kind == XGPU_RT_REFLECTION_GLASS || water_under) &&
					size->samples <= 1 && size->depth_or_layers <= 1 && xgpu_vulkan_image_storage(color);
				struct xgpu_vulkan_image *screen = can_in_place ? color :
					((kind == XGPU_RT_REFLECTION_GLASS || water_under) &&
						size->samples <= 1 && size->depth_or_layers <= 1 ? traced_screen(size) : NULL);

				coalesced_draw_flush();
				if (pt_pass_trace.active)
					pt_pass_trace_mark("glass_trace_layer", glass.layer, depth->image, sky.category);

				/* (glass's own (shader_transparent_glass): its reflection by
				glass's Fresnel added to the window here, the draw's own then
				none: xgpu_vulkan_lt2_reflect_glass_own; water in pure PT:
				physical underwater Beer-Lambert absorption + sunlit caustics
				applied right before water reflections are traced; runs in-place
				on color when color has STORAGE_BIT to save 2x 4K RGBA16F copies) */
				if (screen && kind == XGPU_RT_REFLECTION_GLASS)
				{
					int32_t one[1][4];

					memcpy(one[0], rectangle, sizeof(one[0]));
					if (xgpu_vulkan_dlss_rr_linear_pending())
						xgpu_vulkan_dlss_rr_flush_linear(color);
					if (!can_in_place)
						xgpu_vulkan_image_copy_rectangle(color, 0, screen, rectangle);
					light = xgpu_vulkan_lt2_reflect_glass_own_rects(glass.layer, (const int32_t (*)[4])one, 1u,
						viewport, screen);
					if (light)
					{
						own_glass_done = 1;
						if (!can_in_place)
							xgpu_vulkan_image_copy_rectangle(screen, 0, color, rectangle);
					}
					refraction.copied_from = NULL;
				}
				else if (screen && water_under)
				{
					struct xgpu_vulkan_image *refract_src = NULL;

					if (!can_in_place)
						xgpu_vulkan_image_copy_rectangle(color, 0, screen, rectangle);
					refract_src = refraction_screen_copy_rect(screen, size, rectangle);
					light = xgpu_vulkan_lt2_reflect_water_pt(glass.layer, rectangle, screen, refract_src);
					if (light && !can_in_place)
						xgpu_vulkan_image_copy_rectangle(screen, 0, color, rectangle);
					refraction.copied_from = NULL;
				}
				else if (kind == XGPU_RT_REFLECTION_WATER)
					light = xgpu_vulkan_lt2_reflect_water(glass.layer, rectangle);
				else
				{
					int32_t one[1][4];

					memcpy(one[0], rectangle, sizeof(one[0]));
					light = xgpu_vulkan_lt2_reflect_glass_rects(glass.layer, (const int32_t (*)[4])one, 1u,
						viewport, kind != XGPU_RT_REFLECTION_MIRROR);
				}
			}
			/* (the kernel took and cleared what the draw wrote: the layer
			clean for the next, in this submission) */
			glass.clean = light && keeps_clean;
			glass.clean_serial = xgpu_vulkan_serial();
		}
		xgpu_vulkan_lt_glass_set(light ? light : glass_fallback(kind));
	}
	if (own_glass_done && glass_own_forward_is_noop(stream.definition))
	{
		if (target_get(stream.color))
			target_get(stream.color)->written++;
		stream.bound_mode = -1;
		pt_pass_trace.glass_passes_skipped++;
		return 1;
	}
	targets_bind();
	return 0;
}

/* ---------- batched single-pass frosted-glass & Covenant shield reflections

Consecutive alpha-sort-safe XGPU_RT_REFLECTION_GLASS or blended
XGPU_RT_REFLECTION_MODEL (Covenant shield / visor) draws that share the same
kind, target, depth test, and either have non-overlapping screen bounds or
belong to the same multi-part glass/shield object are queued here (up to
GLASS_BATCH_MAX, gated by HALO_GLASS_BATCH, default 1). On flush:
  Phase 1: bind (glass.layer, depth) ONCE, clear once if needed, record all N
           glass_layer_draw() calls in ONE render pass;
  Phase 2: run ONE LT2 reflection dispatch over the union batch_rect[4];
  Phase 3: rebind (color, depth) ONCE, bind glass_set, record all N forward
           draw_pipeline() calls in ONE render pass, then restore stream state. */
#define GLASS_BATCH_MAX 64u
#define GLASS_BATCH_ARENA_LIMIT (16u << 20)

struct glass_batch_entry
{
	uint32_t pipeline_id;
	const struct xgpu_stream_pipeline_define *definition;
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_stream_draw_uniforms uniforms;
	uint32_t uniforms_serial;
	float constants[2 * XGPU_STREAM_PREVIOUS_CONSTANTS][4];
	uint8_t has_previous_constants;
	struct host_render_texture_stage stages[XGPU_STREAM_TEXTURE_STAGES];
	uint8_t border[XGPU_STREAM_TEXTURE_STAGES];
	struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES];
	uint32_t textures_serial;
	struct xgpu_vulkan_attribute attributes[16];
	uint16_t strides[16];
	uint32_t present;
	struct vertex_source sources[16];
	uint32_t stream_data_offset[16];
	uint8_t stream_has_data[16];
	float values[16][4];
	uint16_t integers;
	uint32_t primitive, count;
	uint8_t has_indices;
	uint32_t indices_offset;
	struct xgpu_vulkan_range index_range;
	int32_t vertex_offset;
	int32_t rectangle[4];
	uint8_t is_glass;
};

struct glass_batch_saved
{
	uint32_t pipeline_id;
	const struct xgpu_stream_pipeline_define *definition;
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_stream_draw_uniforms uniforms;
	uint32_t uniforms_serial;
	int uniforms_set, uniforms_dirty;
	uint32_t uniforms_dirty_mask;
	float constants[2 * XGPU_STREAM_PREVIOUS_CONSTANTS][4];
	struct host_render_texture_stage stages[XGPU_STREAM_TEXTURE_STAGES];
	uint8_t border[XGPU_STREAM_TEXTURE_STAGES];
	struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES];
	unsigned int textures_dirty;
	int feedback_bound;
	uint32_t textures_serial;
	uint32_t color, depth, samples, views, base;
	int hud_group;
	uint32_t sky_category;
	int motion_objects;
};

static struct
{
	struct glass_batch_entry *entries;
	struct glass_batch_saved *saved;
	unsigned char *arena;
	uint32_t arena_used, arena_capacity;
	uint32_t count;
	uint32_t kind;
	uint32_t color_id, depth_id, samples, views, base;
	int hud_group;
	struct xgpu_vulkan_image *color_image, *depth_image;
	uint8_t depth_test, depth_function;
	uint32_t category;
	int motion_objects;
	int32_t rect[4], viewport[4];
} glass_batch;

/* Merge overlapping (or within pad pixels) entry rectangles into strictly disjoint
clusters so batched distant panes do not trace/scan the empty gap between them. */
static uint32_t glass_batch_cluster_rects(const struct glass_batch_entry *entries, uint32_t count,
	int32_t pad, int32_t out[][4])
{
	uint32_t n = 0, i, j;
	int merged;

	for (i = 0; i < count && n < GLASS_BATCH_MAX; i++)
	{
		if (!entries[i].is_glass ||
			entries[i].rectangle[2] <= entries[i].rectangle[0] ||
			entries[i].rectangle[3] <= entries[i].rectangle[1])
			continue;
		memcpy(out[n++], entries[i].rectangle, sizeof(out[0]));
	}
	do
	{
		merged = 0;
		for (i = 0; i < n; i++)
		{
			for (j = i + 1; j < n; j++)
			{
				if (out[i][0] - pad < out[j][2] && out[j][0] - pad < out[i][2] &&
					out[i][1] - pad < out[j][3] && out[j][1] - pad < out[i][3])
				{
					if (out[j][0] < out[i][0])
						out[i][0] = out[j][0];
					if (out[j][1] < out[i][1])
						out[i][1] = out[j][1];
					if (out[j][2] > out[i][2])
						out[i][2] = out[j][2];
					if (out[j][3] > out[i][3])
						out[i][3] = out[j][3];
					memcpy(out[j], out[n - 1], sizeof(out[0]));
					n--;
					merged = 1;
					break;
				}
			}
			if (merged)
				break;
		}
	} while (merged);
	return n;
}

static int glass_batch_enabled(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *env = getenv("HALO_GLASS_BATCH");

		enabled = !env || !*env || strcmp(env, "0") != 0;
	}
	return enabled;
}

static int glass_batch_arena_push(const void *data, uint32_t bytes, uint32_t *offset_out)
{
	uint32_t aligned = (glass_batch.arena_used + 15u) & ~15u;
	uint32_t needed;

	if (!bytes)
	{
		*offset_out = aligned;
		return 1;
	}
	if (bytes > GLASS_BATCH_ARENA_LIMIT || aligned > GLASS_BATCH_ARENA_LIMIT - bytes)
		return 0;
	needed = aligned + bytes;
	if (needed > glass_batch.arena_capacity)
	{
		uint32_t cap = glass_batch.arena_capacity ? glass_batch.arena_capacity : 65536u;
		unsigned char *grown;

		while (cap < needed)
		{
			if (cap >= GLASS_BATCH_ARENA_LIMIT)
			{
				cap = GLASS_BATCH_ARENA_LIMIT;
				break;
			}
			cap *= 2u;
		}
		if (cap < needed)
			return 0;
		grown = realloc(glass_batch.arena, cap);
		if (!grown)
			return 0;
		glass_batch.arena = grown;
		glass_batch.arena_capacity = cap;
	}
	memcpy(glass_batch.arena + aligned, data, bytes);
	glass_batch.arena_used = needed;
	*offset_out = aligned;
	return 1;
}

static void glass_batch_apply(const struct glass_batch_entry *entry, const struct glass_batch_entry *prev)
{
	size_t const_bytes = entry->has_previous_constants ? sizeof(stream.constants) :
		(size_t)XGPU_STREAM_PREVIOUS_CONSTANTS * sizeof(stream.constants[0]);

	stream.pipeline_id = entry->pipeline_id;
	stream.definition = entry->definition;
	stream.pipeline = entry->pipeline;
	if (!prev || memcmp(&stream.dynamic, &entry->dynamic, sizeof(stream.dynamic)) != 0)
	{
		stream.dynamic = entry->dynamic;
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_BLEND | UNIFORMS_DIRTY_VR | UNIFORMS_DIRTY_DEPTH_BIAS;
		stream.uniforms_dirty = 1;
		stream.effect_valid = 0;
		stream.uniforms_effect = 0;
	}
	if (!prev || stream.uniforms_serial != entry->uniforms_serial ||
		memcmp(&stream.uniforms, &entry->uniforms, sizeof(stream.uniforms)) != 0)
	{
		stream.uniforms = entry->uniforms;
		stream.uniforms_serial = entry->uniforms_serial;
		stream.uniforms_set = 1;
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_BASE | UNIFORMS_DIRTY_MATERIAL | UNIFORMS_DIRTY_DEPTH_BIAS;
		stream.uniforms_dirty = 1;
	}
	if (!prev || prev->has_previous_constants != entry->has_previous_constants ||
		memcmp(stream.constants, entry->constants, const_bytes) != 0)
	{
		memcpy(stream.constants, entry->constants, const_bytes);
		stream.constants_changed[0] = stream.constants_changed[1] = stream.constants_changed[2] = ~(uint64_t)0;
		stream.constants_both_uploaded = 0;
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_LIGHTS;
		stream.uniforms_dirty = 1;
		stream.effect_valid = 0;
	}
	if (!prev || stream.textures_serial != entry->textures_serial ||
		memcmp(stream.stages, entry->stages, sizeof(stream.stages)) != 0 ||
		memcmp(stream.border, entry->border, sizeof(stream.border)) != 0)
	{
		memcpy(stream.stages, entry->stages, sizeof(stream.stages));
		memcpy(stream.border, entry->border, sizeof(stream.border));
		memcpy(stream.textures, entry->textures, sizeof(stream.textures));
		stream.textures_dirty = 0;
		stream.feedback_bound = 0;
		stream.textures_serial = entry->textures_serial;
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_SAMPLERS;
		stream.uniforms_dirty = 1;
	}
}

static void glass_batch_make_input(struct glass_batch_entry *entry, struct draw_input *input)
{
	uint32_t s;

	memset(input, 0, sizeof(*input));
	for (s = 0; s < 16; s++)
	{
		if (entry->stream_has_data[s])
			entry->sources[s].data = glass_batch.arena + entry->stream_data_offset[s];
	}
	input->attributes = entry->attributes;
	input->strides = entry->strides;
	input->present = entry->present;
	input->sources = entry->sources;
	input->values = (const float (*)[4])entry->values;
	input->integers = entry->integers;
	input->primitive = entry->primitive;
	input->count = entry->count;
	input->indices = entry->has_indices ? (const uint16_t *)(glass_batch.arena + entry->indices_offset) : NULL;
	input->index_range = entry->index_range;
	input->vertex_offset = entry->vertex_offset;
}

static void glass_batch_flush(void)
{
	uint32_t count = glass_batch.count;
	uint32_t kind = glass_batch.kind;
	struct xgpu_vulkan_image *color = glass_batch.color_image;
	struct xgpu_vulkan_image *depth_image = glass_batch.depth_image;
	struct xgpu_vulkan_image *light = NULL;
	const struct xgpu_vulkan_image_description *size;
	struct glass_batch_saved *saved = glass_batch.saved;
	static const float zero[4];
	int32_t whole[1][4], batch_rect[4], batch_viewport[4];
	int keeps_clean, any_layer = 0, own_glass_done = 0;
	uint32_t i;

	if (!count)
		return;
	if (pending_clear.active)
		pending_clear_flush(1, 1, 0);
	glass_batch.count = 0;
	memcpy(batch_rect, glass_batch.rect, sizeof(batch_rect));
	memcpy(batch_viewport, glass_batch.viewport, sizeof(batch_viewport));

	/* Snapshot live stream state (may already hold the next non-glass draw's state)
	so replaying the batch never clobbers subsequent draws. */
	saved->pipeline_id = stream.pipeline_id;
	saved->definition = stream.definition;
	saved->pipeline = stream.pipeline;
	saved->dynamic = stream.dynamic;
	saved->uniforms = stream.uniforms;
	saved->uniforms_serial = stream.uniforms_serial;
	saved->uniforms_set = stream.uniforms_set;
	saved->uniforms_dirty = stream.uniforms_dirty;
	saved->uniforms_dirty_mask = stream.uniforms_dirty_mask;
	memcpy(saved->constants, stream.constants, sizeof(saved->constants));
	memcpy(saved->stages, stream.stages, sizeof(saved->stages));
	memcpy(saved->border, stream.border, sizeof(saved->border));
	memcpy(saved->textures, stream.textures, sizeof(saved->textures));
	saved->textures_dirty = stream.textures_dirty;
	saved->feedback_bound = stream.feedback_bound;
	saved->textures_serial = stream.textures_serial;
	saved->color = stream.color;
	saved->depth = stream.depth;
	saved->samples = stream.samples;
	saved->views = stream.views;
	saved->base = stream.base;
	saved->hud_group = stream.hud_group;
	saved->sky_category = sky.category;
	saved->motion_objects = motion.objects;

	stream.color = glass_batch.color_id;
	stream.depth = glass_batch.depth_id;
	stream.samples = glass_batch.samples;
	stream.views = glass_batch.views;
	stream.base = glass_batch.base;
	stream.hud_group = glass_batch.hud_group;
	sky.category = glass_batch.category;
	motion.objects = glass_batch.motion_objects;

	size = xgpu_vulkan_image_description(color);
	whole[0][0] = whole[0][1] = 0;
	whole[0][2] = (int32_t)size->width;
	whole[0][3] = (int32_t)size->height;
	keeps_clean = glass.layer && xgpu_vulkan_image_storage(glass.layer);

	xgpu_vulkan_lt_glass_set(NULL);

	/* Phase 1: bind (glass.layer, depth) ONCE, clear once if needed, record all N
	glass_layer_draw() calls in ONE single render pass. */
	if (glass.layer && batch_rect[2] > batch_rect[0] && batch_rect[3] > batch_rect[1])
	{
		coalesced_draw_flush();
		if (pt_pass_trace.active)
			pt_pass_trace_mark("pre_glass_batch", stream.bound_color, stream.bound_depth, sky.category);
		stream.bound_mode = 3;
		stream.bound_color = glass.layer;
		stream.bound_depth = depth_image;
		stream.bound_base = 0;
		stream.bound_views = 1;
		xgpu_vulkan_set_target_views(glass.layer, depth_image, 0, 1);
		if (!keeps_clean || !glass.clean || glass.clean_serial != xgpu_vulkan_serial())
			xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS,
				zero, 1.0f, 0);
		glass.clean = 0;
		{
			const struct glass_batch_entry *prev_applied = NULL;

			for (i = 0; i < count; i++)
			{
				struct draw_input input;

				if (!glass_batch.entries[i].is_glass)
					continue;
				glass_batch_apply(&glass_batch.entries[i], prev_applied);
				prev_applied = &glass_batch.entries[i];
				glass_batch_make_input(&glass_batch.entries[i], &input);
				if (glass_layer_draw(&input))
					any_layer = 1;
			}
		}
		coalesced_draw_flush();
		if (pt_pass_trace.active)
			pt_pass_trace_mark("glass_batch_p1", glass.layer, depth_image, glass_batch.category);

		/* Phase 2: ONE single LT2 reflection section over disjoint cluster rects (or union batch_rect). */
		if (any_layer)
		{
			int can_in_place = kind == XGPU_RT_REFLECTION_GLASS &&
				size->samples <= 1 && size->depth_or_layers <= 1 && xgpu_vulkan_image_storage(color);
			struct xgpu_vulkan_image *screen = can_in_place ? color :
				(kind == XGPU_RT_REFLECTION_GLASS && size->samples <= 1 && size->depth_or_layers <= 1 ?
					traced_screen(size) : NULL);
			int32_t clusters[GLASS_BATCH_MAX][4];
			int32_t pad = (screen && kind == XGPU_RT_REFLECTION_GLASS) ? 4 : 16;
			uint32_t rect_count = 1u, c;

			if (count > 1u)
			{
				uint32_t cn = glass_batch_cluster_rects(glass_batch.entries, count, pad, clusters);
				uint64_t union_area = (uint64_t)(batch_rect[2] - batch_rect[0]) *
					(uint64_t)(batch_rect[3] - batch_rect[1]);
				uint64_t sum_area = 0;

				for (c = 0; c < cn; c++)
					sum_area += (uint64_t)(clusters[c][2] - clusters[c][0]) *
						(uint64_t)(clusters[c][3] - clusters[c][1]);
				if (cn > 1u && sum_area * 4u < union_area * 3u)
					rect_count = cn;
			}
			if (rect_count == 1u)
				memcpy(clusters[0], batch_rect, sizeof(clusters[0]));

			if (screen && kind == XGPU_RT_REFLECTION_GLASS)
			{
				if (xgpu_vulkan_dlss_rr_linear_pending())
					xgpu_vulkan_dlss_rr_flush_linear(color);
				if (!can_in_place)
				{
					for (c = 0; c < rect_count; c++)
						xgpu_vulkan_image_copy_rectangle(color, 0, screen, clusters[c]);
				}
				light = xgpu_vulkan_lt2_reflect_glass_own_rects(glass.layer, (const int32_t (*)[4])clusters,
					rect_count, batch_viewport, screen);
				if (light)
				{
					own_glass_done = 1;
					if (!can_in_place)
					{
						for (c = 0; c < rect_count; c++)
							xgpu_vulkan_image_copy_rectangle(screen, 0, color, clusters[c]);
					}
				}
				refraction.copied_from = NULL;
			}
			else
			{
				light = xgpu_vulkan_lt2_reflect_glass_rects(glass.layer, (const int32_t (*)[4])clusters,
					rect_count, batch_viewport, 1);
			}
		}
		glass.clean = light && keeps_clean;
		glass.clean_serial = xgpu_vulkan_serial();
	}

	/* Phase 3: rebind (color, depth) ONCE, bind glass_set, record non-noop forward
	draw_pipeline() calls in ONE single render pass. When Phase 2 already composited
	all XGPU_RT_REFLECTION_GLASS panes in place and no interleaved diffuse draws remain,
	skip Phase 3 entirely (saves 1 full render pass + 3x 4K attachment loads). */
	xgpu_vulkan_lt_glass_set(light ? light : glass_fallback(kind));
	{
		uint32_t phase3_draws = 0;

		for (i = 0; i < count; i++)
		{
			if (own_glass_done && glass_batch.entries[i].is_glass &&
				glass_own_forward_is_noop(glass_batch.entries[i].definition))
				continue;
			phase3_draws++;
		}
		if (phase3_draws == 0)
		{
			if (target_get(glass_batch.color_id))
				target_get(glass_batch.color_id)->written++;
			stream.bound_mode = -1;
			pt_pass_trace.glass_passes_skipped++;
		}
		else
		{
			const struct glass_batch_entry *prev_applied = NULL;

			stream.bound_mode = -1;
			targets_bind();
			for (i = 0; i < count; i++)
			{
				struct draw_input input;

				if (own_glass_done && glass_batch.entries[i].is_glass &&
					glass_own_forward_is_noop(glass_batch.entries[i].definition))
					continue;
				glass_batch_apply(&glass_batch.entries[i], prev_applied);
				prev_applied = &glass_batch.entries[i];
				glass_batch_make_input(&glass_batch.entries[i], &input);
				(void)draw_pipeline(&input, 0);
			}
			coalesced_draw_flush();
			if (pt_pass_trace.active)
				pt_pass_trace_mark("glass_batch_p3", color, depth_image, glass_batch.category);
		}
	}

	/* Restore stream's exact pre-flush state so subsequent draws never see stale state. */
	stream.pipeline_id = saved->pipeline_id;
	stream.definition = saved->definition;
	stream.pipeline = saved->pipeline;
	stream.dynamic = saved->dynamic;
	stream.uniforms = saved->uniforms;
	stream.uniforms_serial = saved->uniforms_serial;
	stream.uniforms_set = saved->uniforms_set;
	stream.uniforms_dirty = 1;
	stream.uniforms_dirty_mask = UNIFORMS_DIRTY_ALL;
	memcpy(stream.constants, saved->constants, sizeof(stream.constants));
	stream.constants_changed[0] = stream.constants_changed[1] = stream.constants_changed[2] = ~(uint64_t)0;
	stream.constants_both_uploaded = 0;
	stream.effect_valid = 0;
	stream.uniforms_effect = 0;
	memcpy(stream.stages, saved->stages, sizeof(stream.stages));
	memcpy(stream.border, saved->border, sizeof(stream.border));
	memcpy(stream.textures, saved->textures, sizeof(stream.textures));
	stream.feedback_bound = saved->feedback_bound;
	stream.textures_dirty = stream.textures_serial != saved->textures_serial ? TEXTURES_ALL : saved->textures_dirty;
	stream.textures_serial = saved->textures_serial;
	stream.color = saved->color;
	stream.depth = saved->depth;
	stream.samples = saved->samples;
	stream.views = saved->views;
	stream.base = saved->base;
	stream.hud_group = saved->hud_group;
	sky.category = saved->sky_category;
	motion.objects = saved->motion_objects;
	if (saved->color != glass_batch.color_id || saved->depth != glass_batch.depth_id ||
		saved->samples != glass_batch.samples || saved->views != glass_batch.views ||
		saved->base != glass_batch.base || saved->hud_group != glass_batch.hud_group)
		stream.bound_mode = -1;
	glass_batch.arena_used = 0;
}

static int glass_batch_can_append(uint32_t kind, struct xgpu_vulkan_image *color,
	struct xgpu_vulkan_image *depth_image, const int32_t rectangle[4])
{
	uint32_t i;

	if (glass_batch.count >= GLASS_BATCH_MAX || glass_batch.kind != kind)
		return 0;
	if (glass_batch.color_id != stream.color || glass_batch.depth_id != stream.depth ||
		glass_batch.color_image != color || glass_batch.depth_image != depth_image ||
		glass_batch.samples != stream.samples || glass_batch.views != stream.views ||
		glass_batch.base != stream.base || glass_batch.hud_group != stream.hud_group ||
		glass_batch.category != sky.category || glass_batch.motion_objects != motion.objects)
		return 0;
	if (glass_batch.depth_test != stream.definition->key.depth_test ||
		glass_batch.depth_function != stream.definition->key.depth_function)
		return 0;
	/* Consecutive forward glass panes (XGPU_RT_REFLECTION_GLASS) draw into glass.layer with
	their own per-entry state and composite reflections in one batched LT2 dispatch, avoiding
	4-6 redundant full-screen lt2_reflect_glass.comp dispatches when Halo omits per-pane scissors. */
	if (kind == XGPU_RT_REFLECTION_GLASS)
		return 1;
	for (i = 0; i < glass_batch.count; i++)
	{
		const struct glass_batch_entry *prev = &glass_batch.entries[i];
		int overlaps = rectangle[0] < prev->rectangle[2] && prev->rectangle[0] < rectangle[2] &&
			rectangle[1] < prev->rectangle[3] && prev->rectangle[1] < rectangle[3];

		if (!overlaps)
			continue;
		/* Overlapping bounds: only batch if both draws belong to the same multi-part
		glass/shield object (never merge two distinct overlapping translucent panes). */
		if (stream.uniforms.world_ao[2] > 0.5f && stream.uniforms.world_ao[2] == prev->uniforms.world_ao[2])
			continue;
		if (stream.pipeline_id == prev->pipeline_id &&
			!memcmp(stream.dynamic.scissor, prev->dynamic.scissor, sizeof(stream.dynamic.scissor)) &&
			!memcmp(&stream.uniforms, &prev->uniforms, sizeof(stream.uniforms)))
			continue;
		if (kind == XGPU_RT_REFLECTION_MODEL && stream.pipeline_id == prev->pipeline_id &&
			!memcmp(stream.dynamic.scissor, prev->dynamic.scissor, sizeof(stream.dynamic.scissor)) &&
			!memcmp(stream.uniforms.material, prev->uniforms.material, sizeof(stream.uniforms.material)) &&
			!memcmp(stream.constants[0], prev->constants[0], 4 * sizeof(stream.constants[0])))
			continue;
		return 0;
	}
	return 1;
}

static int glass_batch_enqueue(const struct draw_input *input)
{
	struct stream_target *depth;
	struct xgpu_vulkan_image *color;
	const struct xgpu_vulkan_image_description *size;
	const struct xgpu_stream_pipeline_key *key;
	struct glass_batch_entry *entry;
	int32_t rectangle[4], viewport[4];
	uint32_t kind, saved_arena, s;
	int axis;

	if (!glass_batch_enabled() || stream.preparing || !glass_draw() ||
		!stream.pipeline_id || stream.pipeline_id >= XGPU_STREAM_PIPELINES || !stream.definition || !input->count)
		return 0;
	key = &stream.definition->key;
	kind = XGPU_RT_REFLECTION_OF(key->pixel.texture_modes);
	if (kind != XGPU_RT_REFLECTION_GLASS && kind != XGPU_RT_REFLECTION_MODEL)
		return 0;
	/* Never batch draws that modify depth or stencil (Phase 1 disables depth/stencil writes). */
	if (key->depth_test && key->depth_write)
		return 0;
	if (key->stencil_test && key->stencil_write_mask &&
		(key->stencil_fail != XGPU_STENCIL_KEEP || key->stencil_depth_fail != XGPU_STENCIL_KEEP ||
		key->stencil_pass != XGPU_STENCIL_KEEP))
		return 0;
	/* Never batch draws that sample a render target (e.g. feedback copy of color). */
	for (s = 0; s < XGPU_STREAM_TEXTURE_STAGES; s++)
	{
		if (stream.stages[s].stage.source == _source_target)
			return 0;
	}
	color = target_image(stream.color);
	depth = target_get(stream.depth);
	if (!color || !depth || !depth->image || depth->multisampled || stream.samples > 1 || stream.views > 1 ||
		!xgpu_vulkan_lt2_reflect_glass_ready())
		return 0;
	size = xgpu_vulkan_image_description(color);
	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? size->height : size->width);

		rectangle[axis] = glass.corners[axis] < 0 ? 0 : glass.corners[axis] > extent ? extent : glass.corners[axis];
		rectangle[axis + 2] = glass.corners[axis + 2] < rectangle[axis] ? rectangle[axis] :
			glass.corners[axis + 2] > extent ? extent : glass.corners[axis + 2];
	}
	memcpy(viewport, rectangle, sizeof(viewport));
	if (stream.dynamic.scissor[2] > 0 && stream.dynamic.scissor[3] > 0)
	{
		int32_t bound[4];

		bound[0] = stream.dynamic.scissor[0];
		bound[1] = stream.dynamic.scissor[1];
		bound[2] = stream.dynamic.scissor[0] + stream.dynamic.scissor[2];
		bound[3] = stream.dynamic.scissor[1] + stream.dynamic.scissor[3];
		for (axis = 0; axis < 2; axis++)
		{
			if (bound[axis] > rectangle[axis])
				rectangle[axis] = bound[axis];
			if (bound[axis + 2] < rectangle[axis + 2])
				rectangle[axis + 2] = bound[axis + 2];
		}
	}
	if (rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
		return 0;
	if (!glass_batch.entries)
	{
		glass_batch.entries = calloc(GLASS_BATCH_MAX, sizeof(*glass_batch.entries));
		glass_batch.saved = calloc(1, sizeof(*glass_batch.saved));
		if (!glass_batch.entries || !glass_batch.saved)
		{
			free(glass_batch.entries);
			free(glass_batch.saved);
			glass_batch.entries = NULL;
			glass_batch.saved = NULL;
			return 0;
		}
	}
	if (glass_batch.count && !glass_batch_can_append(kind, color, depth->image, rectangle))
		glass_batch_flush();
	if (!glass.layer || xgpu_vulkan_image_description(glass.layer)->width != size->width ||
		xgpu_vulkan_image_description(glass.layer)->height != size->height)
	{
		glass.layer = glass_layer_image(glass.layer, size->width, size->height);
		glass.clean = 0;
	}
	if (!glass.layer)
		return 0;

	/* Resolve textures now (before Phase 1's render pass) so mid-pass uploads never split Phase 1. */
	textures_bind();
	if (stream.feedback_bound)
		return 0;

	saved_arena = glass_batch.arena_used;
	entry = &glass_batch.entries[glass_batch.count];
	entry->pipeline_id = stream.pipeline_id;
	entry->definition = stream.definition;
	entry->pipeline = stream.pipeline;
	entry->dynamic = stream.dynamic;
	entry->uniforms = stream.uniforms;
	entry->uniforms_serial = stream.uniforms_serial;
	entry->has_previous_constants = (uint8_t)(motion.on != 0);
	memcpy(entry->constants, stream.constants, entry->has_previous_constants ? sizeof(stream.constants) :
		(size_t)XGPU_STREAM_PREVIOUS_CONSTANTS * sizeof(stream.constants[0]));
	memcpy(entry->stages, stream.stages, sizeof(entry->stages));
	memcpy(entry->border, stream.border, sizeof(entry->border));
	memcpy(entry->textures, stream.textures, sizeof(entry->textures));
	entry->textures_serial = stream.textures_serial;
	memcpy(entry->attributes, input->attributes, sizeof(entry->attributes));
	memcpy(entry->strides, input->strides, sizeof(entry->strides));
	entry->present = input->present;
	memcpy(entry->values, input->values, sizeof(entry->values));
	entry->integers = input->integers;
	entry->primitive = input->primitive;
	entry->count = input->count;
	entry->index_range = input->index_range;
	entry->vertex_offset = input->vertex_offset;
	entry->has_indices = 0;
	entry->indices_offset = 0;
	if (input->indices)
	{
		uint64_t index_bytes = (uint64_t)input->count * sizeof(uint16_t);

		if (index_bytes > GLASS_BATCH_ARENA_LIMIT ||
			!glass_batch_arena_push(input->indices, (uint32_t)index_bytes, &entry->indices_offset))
		{
			glass_batch.arena_used = saved_arena;
			if (glass_batch.count)
			{
				glass_batch_flush();
				return glass_batch_enqueue(input);
			}
			return 0;
		}
		entry->has_indices = 1;
	}
	for (s = 0; s < 16; s++)
	{
		entry->sources[s] = input->sources[s];
		entry->stream_has_data[s] = 0;
		entry->stream_data_offset[s] = 0;
		if ((input->present & (1u << s)) && !input->sources[s].segment &&
			input->sources[s].data && input->sources[s].bytes)
		{
			if (!glass_batch_arena_push(input->sources[s].data, input->sources[s].bytes, &entry->stream_data_offset[s]))
			{
				glass_batch.arena_used = saved_arena;
				if (glass_batch.count)
				{
					glass_batch_flush();
					return glass_batch_enqueue(input);
				}
				return 0;
			}
			entry->stream_has_data[s] = 1;
			entry->sources[s].data = NULL;
			entry->sources[s].uploaded = 0;
		}
	}
	memcpy(entry->rectangle, rectangle, sizeof(entry->rectangle));
	entry->is_glass = 1;

	if (!glass_batch.count)
	{
		glass_batch.kind = kind;
		glass_batch.color_id = stream.color;
		glass_batch.depth_id = stream.depth;
		glass_batch.samples = stream.samples;
		glass_batch.views = stream.views;
		glass_batch.base = stream.base;
		glass_batch.hud_group = stream.hud_group;
		glass_batch.color_image = color;
		glass_batch.depth_image = depth->image;
		glass_batch.depth_test = key->depth_test;
		glass_batch.depth_function = key->depth_function;
		glass_batch.category = sky.category;
		glass_batch.motion_objects = motion.objects;
		memcpy(glass_batch.rect, rectangle, sizeof(glass_batch.rect));
		memcpy(glass_batch.viewport, viewport, sizeof(glass_batch.viewport));
	}
	else
	{
		if (rectangle[0] < glass_batch.rect[0])
			glass_batch.rect[0] = rectangle[0];
		if (rectangle[1] < glass_batch.rect[1])
			glass_batch.rect[1] = rectangle[1];
		if (rectangle[2] > glass_batch.rect[2])
			glass_batch.rect[2] = rectangle[2];
		if (rectangle[3] > glass_batch.rect[3])
			glass_batch.rect[3] = rectangle[3];
	}
	glass_batch.count++;
	return 1;
}

/* Handle non-glass transparent draws interleaved between XGPU_RT_REFLECTION_GLASS panes
(Halo's shader_transparent_glass emits Tint -> Reflection -> Diffuse per pane, which
otherwise flushes glass_batch after every single pane):
  returns 2: background tint multiply pass (DST_COLOR/ZERO), safe to draw straight to color
             BEFORE Phase 2 composites reflections (no flush needed);
  returns 1: post-reflection blended draw (Diffuse/detail/alpha/additive), queued into
             glass_batch with is_glass=0 so Phase 3 replays it in exact order after Phase 2;
  returns 0: not interleave-safe (caller flushes glass_batch first). */
static int glass_batch_interleave(const struct draw_input *input)
{
	const struct xgpu_stream_pipeline_key *key;
	struct glass_batch_entry *entry;
	struct xgpu_vulkan_image *color;
	struct stream_target *depth;
	uint32_t saved_arena, s;

	if (!glass_batch.count || glass_batch.kind != XGPU_RT_REFLECTION_GLASS ||
		stream.preparing || glass_draw() || !stream.pipeline_id ||
		stream.pipeline_id >= XGPU_STREAM_PIPELINES || !stream.definition || !input->count)
		return 0;
	if (glass_batch.color_id != stream.color || glass_batch.depth_id != stream.depth ||
		glass_batch.samples != stream.samples || glass_batch.views != stream.views ||
		glass_batch.base != stream.base || glass_batch.hud_group != stream.hud_group ||
		glass_batch.category != sky.category || glass_batch.motion_objects != motion.objects)
		return 0;
	key = &stream.definition->key;
	if (!key->blend || (key->depth_test && key->depth_write))
		return 0;
	if (key->stencil_test && key->stencil_write_mask &&
		(key->stencil_fail != XGPU_STENCIL_KEEP || key->stencil_depth_fail != XGPU_STENCIL_KEEP ||
		key->stencil_pass != XGPU_STENCIL_KEEP))
		return 0;
	if (XGPU_RT_REFLECTION_OF(key->pixel.texture_modes) != 0u)
		return 0;
	if (stream.pipelines[stream.pipeline_id].effect)
		return 0;
	for (s = 0; s < XGPU_STREAM_TEXTURE_STAGES; s++)
	{
		if (stream.stages[s].stage.source == _source_target)
			return 0;
	}
	color = target_image(stream.color);
	depth = target_get(stream.depth);
	if (!color || !depth || color != glass_batch.color_image || depth->image != glass_batch.depth_image)
		return 0;
	/* Tint pass (DST_COLOR / ZERO or Halo's shader_transparent_glass ZERO / SRC_COLOR)
	darkens the background before reflection: draw immediately onto the already-bound
	color target without flushing glass_batch so Phase 3 never multiplies away Phase 2 reflections. */
	if (key->blend_operation == XGPU_BLEND_ADD &&
		((key->blend_source == XGPU_BLEND_DESTINATION_COLOR && key->blend_destination == XGPU_BLEND_ZERO) ||
		(key->blend_source == XGPU_BLEND_ZERO && key->blend_destination == XGPU_BLEND_SOURCE_COLOR)))
		return 2;
	/* Only queue safe post-reflection alpha/additive passes (e.g. glass diffuse SRC_ALPHA /
	INV_SRC_ALPHA, premultiplied, or additive) into Phase 3; flush on any other darkening,
	multiplicative, or subtractive blend so it cannot wipe out Phase 2 reflections. */
	if (key->blend_operation != XGPU_BLEND_ADD ||
		(key->blend_destination != XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA &&
		key->blend_destination != XGPU_BLEND_ONE))
		return 0;
	if (glass_batch.count >= GLASS_BATCH_MAX)
		return 0;
	textures_bind();
	if (stream.feedback_bound)
		return 0;
	saved_arena = glass_batch.arena_used;
	entry = &glass_batch.entries[glass_batch.count];
	entry->pipeline_id = stream.pipeline_id;
	entry->definition = stream.definition;
	entry->pipeline = stream.pipeline;
	entry->dynamic = stream.dynamic;
	entry->uniforms = stream.uniforms;
	entry->uniforms_serial = stream.uniforms_serial;
	entry->has_previous_constants = (uint8_t)(motion.on != 0);
	memcpy(entry->constants, stream.constants, entry->has_previous_constants ? sizeof(stream.constants) :
		(size_t)XGPU_STREAM_PREVIOUS_CONSTANTS * sizeof(stream.constants[0]));
	memcpy(entry->stages, stream.stages, sizeof(entry->stages));
	memcpy(entry->border, stream.border, sizeof(entry->border));
	memcpy(entry->textures, stream.textures, sizeof(entry->textures));
	entry->textures_serial = stream.textures_serial;
	memcpy(entry->attributes, input->attributes, sizeof(entry->attributes));
	memcpy(entry->strides, input->strides, sizeof(entry->strides));
	entry->present = input->present;
	memcpy(entry->values, input->values, sizeof(entry->values));
	entry->integers = input->integers;
	entry->primitive = input->primitive;
	entry->count = input->count;
	entry->index_range = input->index_range;
	entry->vertex_offset = input->vertex_offset;
	entry->has_indices = 0;
	entry->indices_offset = 0;
	if (input->indices)
	{
		uint64_t index_bytes = (uint64_t)input->count * sizeof(uint16_t);

		if (index_bytes > GLASS_BATCH_ARENA_LIMIT ||
			!glass_batch_arena_push(input->indices, (uint32_t)index_bytes, &entry->indices_offset))
		{
			glass_batch.arena_used = saved_arena;
			return 0;
		}
		entry->has_indices = 1;
	}
	for (s = 0; s < 16; s++)
	{
		entry->sources[s] = input->sources[s];
		entry->stream_has_data[s] = 0;
		entry->stream_data_offset[s] = 0;
		if ((input->present & (1u << s)) && !input->sources[s].segment &&
			input->sources[s].data && input->sources[s].bytes)
		{
			if (!glass_batch_arena_push(input->sources[s].data, input->sources[s].bytes, &entry->stream_data_offset[s]))
			{
				glass_batch.arena_used = saved_arena;
				return 0;
			}
			entry->stream_has_data[s] = 1;
			entry->sources[s].data = NULL;
			entry->sources[s].uploaded = 0;
		}
	}
	memset(entry->rectangle, 0, sizeof(entry->rectangle));
	entry->is_glass = 0;
	glass_batch.count++;
	return 1;
}

/* the traced glass (the struct traced above), as the view's queued
transparents begin: the glass over what the view has drawn, in the
window's colour, before the transparents in front of it are drawn over it */
static void traced_glass(void)
{
	struct xgpu_vulkan_image *color;
	const struct xgpu_vulkan_image_description *size;
	int32_t rectangle[4];
	int axis;

	glass_batch_flush();

	if (stream.preparing || !xgpu_vulkan_lt_mode() || !stream.capabilities.ray_queries || stream.samples > 1 ||
		stream.views > 1 || !xgpu_vulkan_lt2_reflect_glass_ready() || !xgpu_vulkan_rt_glass_count())
		return;
	color = target_image(stream.color);
	if (!color)
		return;
	size = xgpu_vulkan_image_description(color);
	if (size->samples > 1 || size->depth_or_layers > 1)
		return;
	{
		int can_in_place = xgpu_vulkan_image_storage(color);
		struct xgpu_vulkan_image *screen = can_in_place ? color : traced_screen(size);

		if (!screen)
		{
			if (!traced.said)
				host_logf(HOST_LOG_WARN, "vulkan: lt2: traced glass not drawn: the window's colour (format %u) has no "
					"storage copy on this device", (unsigned)size->format);
			traced.said = 1;
			return;
		}
		/* (the pre-pass's window corners, within the window) */
		for (axis = 0; axis < 2; axis++)
		{
			int32_t extent = (int32_t)(axis ? size->height : size->width);

			rectangle[axis] = glass.corners[axis] < 0 ? 0 : glass.corners[axis] > extent ? extent : glass.corners[axis];
			rectangle[axis + 2] = glass.corners[axis + 2] < rectangle[axis] ? rectangle[axis] :
				glass.corners[axis + 2] > extent ? extent : glass.corners[axis + 2];
		}
		if (rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
			return;
		coalesced_draw_flush();
		if (pending_clear.active && pending_clear.color_image == color)
			pending_clear_flush(1, 0, 0);
		if (xgpu_vulkan_dlss_rr_linear_pending())
			xgpu_vulkan_dlss_rr_flush_linear(color);
		if (!can_in_place)
			xgpu_vulkan_image_copy_rectangle(color, 0, screen, rectangle);
		if (xgpu_vulkan_lt2_reflect_traced_glass(screen, rectangle, glass.corners))
		{
			if (!can_in_place)
				xgpu_vulkan_image_copy_rectangle(screen, 0, color, rectangle);
			refraction.copied_from = NULL;
			if (traced.said != 2)
				host_logf(HOST_LOG_INFO, "vulkan: lt2: traced glass drawn over the view (%dx%d)",
					(int)(rectangle[2] - rectangle[0]), (int)(rectangle[3] - rectangle[1]));
			traced.said = 2;
		}
		targets_bind();
	}
}

/* the water's refraction's textures (the struct refraction above): the
stages' and in textures 1 and 2 the window's colour and depth as they are
now, copied (in the stream's order, before the draw: the screen the pass
reads is the one it is drawn over). 0 where they cannot be: an error that
fails the run (xgpu_vulkan_fail), the pass not drawn (the screen as it
was, unbent), never another draw's screen */
static struct xgpu_vulkan_image *refraction_screen_copy_rect(struct xgpu_vulkan_image *src,
	const struct xgpu_vulkan_image_description *size, const int32_t rectangle[4])
{
	if (!src || !size || !rectangle || rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
		return NULL;
	if (!refraction.screen || xgpu_vulkan_image_description(refraction.screen)->width != size->width ||
		xgpu_vulkan_image_description(refraction.screen)->height != size->height ||
		xgpu_vulkan_image_description(refraction.screen)->format != size->format)
	{
		struct xgpu_vulkan_image_description description;

		xgpu_vulkan_image_destroy(refraction.screen);
		refraction.copied_from = NULL;
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = size->format;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
		description.width = size->width;
		description.height = size->height;
		description.depth_or_layers = 1;
		description.levels = 1;
		refraction.screen = xgpu_vulkan_image_create(&description);
		if (!refraction.screen)
			return NULL;
	}
	xgpu_vulkan_image_copy_rectangle(src, 0, refraction.screen, rectangle);
	return refraction.screen;
}

static int refraction_textures(struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES])
{
	struct stream_target *color_target = target_get(stream.color), *depth = target_get(stream.depth);
	struct xgpu_vulkan_image *color = color_target ? color_target->image : NULL, *depth_copy = NULL;
	const struct xgpu_vulkan_image_description *size = color ? xgpu_vulkan_image_description(color) : NULL;
	struct xgpu_vulkan_sampler_description sampler;
	const char *why = NULL;

	memcpy(textures, stream.textures, sizeof(stream.textures));
	if (!size)
		why = "no window colour";
	else if (stream.samples > 1 || !depth || !depth->depth || !depth->image || depth->multisampled)
		why = "no single-sampled window depth";
	else if (!(depth_copy = target_depth_sampled(depth)))
		why = "its depth cannot be copied";
	if (!why && (!refraction.screen || xgpu_vulkan_image_description(refraction.screen)->width != size->width ||
		xgpu_vulkan_image_description(refraction.screen)->height != size->height ||
		xgpu_vulkan_image_description(refraction.screen)->format != size->format))
	{
		struct xgpu_vulkan_image_description description;

		xgpu_vulkan_image_destroy(refraction.screen);
		refraction.copied_from = NULL;
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = size->format;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
		description.width = size->width;
		description.height = size->height;
		description.depth_or_layers = 1;
		description.levels = 1;
		refraction.screen = xgpu_vulkan_image_create(&description);
		if (!refraction.screen)
			why = "its screen's copy cannot be made";
	}
	if (why)
	{
		xgpu_vulkan_fail("water refraction: not drawn (pipeline %u): %s", (unsigned)stream.pipeline_id, why);
		return 0;
	}
	/* Reuse the pre-refraction screen snapshot across consecutive water refraction clusters
	so multi-cluster ocean draws stay in one render pass without redundant full-screen copies
	or double-refracting adjacent cluster seams. */
	if (refraction.copied_from != color || refraction.copied_serial != xgpu_vulkan_serial() ||
		refraction.copied_written != color_target->written)
	{
		coalesced_draw_flush();
		xgpu_vulkan_image_copy(color, 0, 0, refraction.screen, 0, 0);
		refraction.copied_from = color;
		refraction.copied_serial = xgpu_vulkan_serial();
		refraction.copied_written = color_target->written;
	}
	memset(&sampler, 0, sizeof(sampler));
	sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
	sampler.anisotropy = 1;
	sampler.mip = XGPU_VULKAN_MIP_NONE;
	/* (the screen between its pixels, as the bent point falls; the depth
	by texel) */
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_LINEAR;
	textures[REFRACTION_SCREEN_BINDING].kind = XGPU_VULKAN_IMAGE_2D;
	textures[REFRACTION_SCREEN_BINDING].sampler = xgpu_vulkan_sampler(&sampler);
	textures[REFRACTION_SCREEN_BINDING].image = refraction.screen;
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
	textures[REFRACTION_DEPTH_BINDING].kind = XGPU_VULKAN_IMAGE_2D;
	textures[REFRACTION_DEPTH_BINDING].sampler = xgpu_vulkan_sampler(&sampler);
	textures[REFRACTION_DEPTH_BINDING].image = depth_copy;
	if (!refraction.said)
	{
		refraction.said = 1;
		host_logf(HOST_LOG_INFO, "vulkan: water refraction: the screen under the water bent by its ripples "
			"(pipeline %u first)", (unsigned)stream.pipeline_id);
	}
	return 1;
}

/* ---------- the ray-traced lighting's deferred decals (the struct decal above) */

/* the game's categories of the level's decals (and the diffuse texture
pass between them, which the compose lit) */
static int decal_categories(uint32_t category)
{
	return category >= DECAL_CATEGORY_LIGHT && category <= DECAL_CATEGORY_SECONDARY;
}

/* a decal's blend mode on the material pass's targets (xgpu_spirv.h's
XGPU_SPIRV_DECAL_*) from its own blend (rasterizer_xbox.c's
rasterizer_set_framebuffer_blend_function's), drawn before the diffuse
texture pass (under) or after it; 0 none (unblended, min, max: not affine) */
static int decal_mode(const struct xgpu_stream_pipeline_key *key, int under)
{
	int source = key->blend_source, destination = key->blend_destination, operation = key->blend_operation;

	if (!key->blend)
		return XGPU_SPIRV_DECAL_NONE;
	if (operation == XGPU_BLEND_ADD && source == XGPU_BLEND_DESTINATION_COLOR && destination == XGPU_BLEND_ZERO)
		return XGPU_SPIRV_DECAL_MULTIPLY;
	if (operation == XGPU_BLEND_ADD && source == XGPU_BLEND_DESTINATION_COLOR &&
		destination == XGPU_BLEND_SOURCE_COLOR)
		return XGPU_SPIRV_DECAL_DOUBLE_MULTIPLY;
	if (operation == XGPU_BLEND_ADD && source == XGPU_BLEND_SOURCE_ALPHA &&
		destination == XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA)
		return under ? XGPU_SPIRV_DECAL_UNDER : XGPU_SPIRV_DECAL_OVER;
	if (operation == XGPU_BLEND_ADD && source == XGPU_BLEND_ONE && destination == XGPU_BLEND_ONE)
		return under ? XGPU_SPIRV_DECAL_LIGHT : XGPU_SPIRV_DECAL_EMISSION;
	if (operation == XGPU_BLEND_REVERSE_SUBTRACT && source == XGPU_BLEND_ONE && destination == XGPU_BLEND_ONE)
		return under ? XGPU_SPIRV_DECAL_LIGHT_SUBTRACT : XGPU_SPIRV_DECAL_EMISSION;
	if (operation == XGPU_BLEND_ADD && source == XGPU_BLEND_ONE && destination == XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA)
		return under ? XGPU_SPIRV_DECAL_PREMULTIPLIED_LIGHT : XGPU_SPIRV_DECAL_PREMULTIPLIED;
	return XGPU_SPIRV_DECAL_NONE;
}

/* (a map prepared, where the game's categories are not sent) a draw whose
pixel shader is the game's decal shader (rasterizer_xbox_decals.c's
_rasterizer_decals_begin and blend function's: one texture times the
vertex colour into r0, the final combiner r0; the combiner states by
xdk_pdb.h's D3DRS_PS* order: ALPHAOUTPUTS0 26, FINALCOMBINERINPUTSABCD 8,
EFG 9, RGBINPUTS0 34, RGBOUTPUTS0 45) */
static int decal_shader(const struct xgpu_stream_pipeline_define *definition)
{
	const uint32_t *state = definition->key.pixel.combiner_state;

	return definition->key.blend && state[8] == 0x0000000Cu && state[9] == 0x00001C00u && state[45] == 0xC00u &&
		state[46] == 0xC00u && state[27] == 0xC00u && (state[34] == 0x08040000u || state[34] == 0x28240820u ||
		state[34] == 0xA8240820u);
}

/* the pipeline of the decal's variant being drawn or made (draw_pipeline):
its attachments the diffuse albedo, the emission, the specular albedo
(blended as the first, its rgb alone; the specular written by a multiply
after the diffuse texture pass alone, the reflection's mask Halo's multiply
writes) and the decals' light (added to) */
static void decal_pipeline(struct xgpu_vulkan_pipeline_description *pipeline)
{
	int mode = decal.making;
	int pt_native_decal = stream.preparing ?
		(xgpu_vulkan_lt_mode() && xgpu_vulkan_lt2_pt_native_gbuffer_wanted() && !(material.check > 0) &&
			xgpu_vulkan_lt2_primary_mode() > 0 && pt_fast_path_on() && xgpu_vulkan_rt_has_structure()) :
		(prepass.pt_native || !material.targets[1]);
	uint8_t window_format = pipeline->color_format;

	pipeline->color_format = material_diffuse_format();
	pipeline->color_read = pipeline->color_store = 0;
	pipeline->color_mask = 7;
	pipeline->samples = 1;
	pipeline->view_mask = 0;
	pipeline->depth_write = 0;
	pipeline->blend = 1;
	pipeline->blend_operation = XGPU_BLEND_ADD;
	switch (mode)
	{
	case XGPU_SPIRV_DECAL_MULTIPLY:
	case XGPU_SPIRV_DECAL_DOUBLE_MULTIPLY:
	case XGPU_SPIRV_DECAL_UNDER:
		pipeline->blend_source = XGPU_BLEND_DESTINATION_COLOR;
		pipeline->blend_destination = XGPU_BLEND_ZERO;
		break;
	case XGPU_SPIRV_DECAL_OVER:
		pipeline->blend_source = XGPU_BLEND_SOURCE_ALPHA;
		pipeline->blend_destination = XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA;
		break;
	case XGPU_SPIRV_DECAL_PREMULTIPLIED:
	case XGPU_SPIRV_DECAL_PREMULTIPLIED_LIGHT:
		pipeline->blend_source = XGPU_BLEND_ONE;
		pipeline->blend_destination = XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA;
		break;
	default:
		/* (EMISSION: its own operation, add or reverse subtract; the light's
		added to (its subtraction's negative)) */
		pipeline->blend_source = XGPU_BLEND_ONE;
		pipeline->blend_destination = XGPU_BLEND_ONE;
		if (mode == XGPU_SPIRV_DECAL_EMISSION)
			pipeline->blend_operation = stream.definition->key.blend_operation;
		break;
	}
	pipeline->motion_format = material_emission_format();
	pipeline->motion_mask = 7;
	pipeline->motion_blended = 1;
	memset(pipeline->extra_formats, 0, sizeof(pipeline->extra_formats));
	if (pt_native_decal)
	{
		/* PT-native mode omits material.targets[1]: bind the window colour target
		unwritten at attachment 2 so location 3 (decal.light) stays at attachment 3
		with zero extra VRAM allocation. */
		pipeline->extra_formats[0] = window_format ? window_format :
			(decal.format ? decal.format : material_specular_format());
		pipeline->extra_formats[1] = XGPU_VULKAN_FORMAT_RGBA16F;
		pipeline->extra_blended = 0;
		pipeline->extra_added = 2;
		pipeline->extra_unwritten = 1;
	}
	else
	{
		pipeline->extra_formats[0] = material_specular_format();
		pipeline->extra_formats[1] = XGPU_VULKAN_FORMAT_RGBA16F;
		pipeline->extra_blended = 1;
		pipeline->extra_added = 2;
		pipeline->extra_unwritten = (mode == XGPU_SPIRV_DECAL_MULTIPLY || mode == XGPU_SPIRV_DECAL_DOUBLE_MULTIPLY) &&
			!decal.under ? 0 : 1;
	}
}

/* a decal's variant drawn (or, a map prepared, made) with the draw's own
state, its entry the variant's (made again where its pipeline id's
definition changed); made now and waited for where the preparation left
it out: never a decal over the lit picture in its place */
static int decal_blood_ready(void)
{
	unsigned gen = xgpu_vulkan_lt_kernels_generation();
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();

	if ((decal.blood_entries[0] || decal.blood_entries[1]) &&
		(decal.blood_generation != gen || decal.blood_reloads != reloads))
	{
		if (decal.blood_entries[0])
			memset(decal.blood_entries[0], 0, XGPU_STREAM_PIPELINES * sizeof(*decal.blood_entries[0]));
		if (decal.blood_entries[1])
			memset(decal.blood_entries[1], 0, XGPU_STREAM_PIPELINES * sizeof(*decal.blood_entries[1]));
		decal.blood_fragment = VK_NULL_HANDLE;
		decal.blood_failed = 0;
	}
	if (decal.blood_failed)
		return 0;
	if (decal.blood_fragment == VK_NULL_HANDLE)
	{
		decal.blood_fragment = xgpu_vulkan_lt_kernel("decal_blood.frag");
		decal.blood_generation = gen;
		decal.blood_reloads = reloads;
		if (decal.blood_fragment == VK_NULL_HANDLE)
		{
			decal.blood_failed = 1;
			return 0;
		}
	}
	return 1;
}

static int decal_blood_mode(int mode)
{
	return mode == XGPU_SPIRV_DECAL_OVER || mode == XGPU_SPIRV_DECAL_MULTIPLY ||
		mode == XGPU_SPIRV_DECAL_DOUBLE_MULTIPLY || mode == XGPU_SPIRV_DECAL_UNDER ||
		mode == XGPU_SPIRV_DECAL_EMISSION || mode == XGPU_SPIRV_DECAL_PREMULTIPLIED;
}

static int decal_variant_draw_kind(const struct draw_input *input, int under, int mode, int use_blood)
{
	uint32_t id = stream.pipeline_id;
	int made;
	struct stream_pipeline **entries_slot = use_blood ? &decal.blood_entries[under] : &decal.entries[under];
	struct xgpu_stream_pipeline_define **defs_slot = use_blood ? &decal.blood_definitions[under] : &decal.definitions[under];

	if (!*entries_slot)
	{
		*entries_slot = calloc(XGPU_STREAM_PIPELINES, sizeof(**entries_slot));
		*defs_slot = calloc(XGPU_STREAM_PIPELINES, sizeof(**defs_slot));
		if (!*entries_slot || !*defs_slot)
		{
			free(*entries_slot);
			free(*defs_slot);
			*entries_slot = NULL;
			*defs_slot = NULL;
			return 0;
		}
	}
	if (!id || id >= XGPU_STREAM_PIPELINES)
		return 0;
	if (memcmp(&(*defs_slot)[id], stream.definition, sizeof(*stream.definition)))
	{
		(*defs_slot)[id] = *stream.definition;
		memset(&(*entries_slot)[id], 0, sizeof((*entries_slot)[id]));
	}
	decal.drawing = &(*entries_slot)[id];
	decal.making = mode;
	decal.under = under;
	decal.blood_drawing = use_blood;
	stream.world_now = !stream.preparing && world_waited();
	(void)draw_pipeline(input, 0);
	stream.world_now = 0;
	made = (*entries_slot)[id].state == XGPU_STREAM_PIPELINE_MADE;
	decal.blood_drawing = 0;
	decal.making = 0;
	decal.drawing = NULL;
	return made;
}

static int decal_variant_draw(const struct draw_input *input, int under, int mode)
{
	int use_blood = !stream.preparing && stream.uniforms.material[0] >= 32768.0f &&
		(((uint32_t)(stream.uniforms.material[0] + 0.5f)) & 0x8000u) != 0u &&
		decal_blood_mode(mode) && decal_blood_ready();

	return decal_variant_draw_kind(input, under, mode, use_blood);
}

/* a draw of the level's decals in a view the compose lit: drawn into the
material pass's targets (the struct decal above); TRUE where it was, the
draw then done. A map prepared with the light pass: a decal shader's
variants made, both (after and before the diffuse texture pass), FALSE
(its own pipeline made too, for a view the compose does not light) */
static int decal_draw(const struct draw_input *input)
{
	struct stream_target *color, *depth;
	struct xgpu_vulkan_image *extras[3];
	uint32_t category = sky.category;
	int under, mode;

	if (!stream.definition)
		return 0;
	if (stream.preparing)
	{
		if (xgpu_vulkan_lt_mode() && material_replacing() && decal_shader(stream.definition))
			for (under = 0; under < 2; under++)
			{
				mode = decal_mode(&stream.definition->key, under);
				if (mode)
				{
					(void)decal_variant_draw_kind(input, under, mode, 0);
					if (decal_blood_mode(mode) && decal_blood_ready())
						(void)decal_variant_draw_kind(input, under, mode, 1);
				}
			}
		return 0;
	}
	if (!material.owned || !(material.composed || material.pt_deferred) || !material.drawn || !decal.light ||
		!decal_categories(category) || category == DECAL_CATEGORY_TEXTURES)
		return 0;
	under = category == DECAL_CATEGORY_LIGHT || category == DECAL_CATEGORY_ALPHA_TESTED;
	mode = decal_mode(&stream.definition->key, under);
	if (!mode)
		return 0;
	color = target_get(stream.color);
	depth = target_get(stream.depth);
	if (!color || color->image != decal.color || !depth || !depth->image || stream.samples > 1 || stream.views > 1)
		return 0;
	glass_batch_flush();
	if (!decal.cleared)
	{
		static const float zero[4];
		int32_t whole[1][4] = { { 0, 0, (int32_t)prepass.width, (int32_t)prepass.height } };

		coalesced_draw_flush();
		if (pt_pass_trace.active)
			pt_pass_trace_mark("pre_decal_clear", stream.bound_color, stream.bound_depth, sky.category);
		stream.bound_mode = -1;
		xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
		xgpu_vulkan_set_target_views(decal.light, NULL, 0, 1);
		xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR |
			XGPU_VULKAN_CLEAR_CHANNELS, zero, 1.0f, 0);
		if (pt_pass_trace.active)
			pt_pass_trace_mark("decal_light_clear", decal.light, NULL, sky.category);
		decal.cleared = 1;
	}
	if (stream.bound_mode != 2 || stream.bound_color != material.targets[0] || stream.bound_depth != depth->image)
	{
		coalesced_draw_flush();
		stream.bound_mode = 2;
		stream.bound_color = material.targets[0];
		stream.bound_depth = depth->image;
		stream.bound_base = 0;
		stream.bound_views = 1;
	}
	if (!prepass.pt_native && !material.targets[1])
	{
		material.targets[1] = prepass_image(material.targets[1], material_specular_format(), prepass.width, prepass.height, 0);
		if (!material.targets[1])
			return 0;
	}
	extras[0] = material.targets[2];
	extras[1] = (!prepass.pt_native && material.targets[1]) ? material.targets[1] : decal.color;
	extras[2] = decal.light;
	xgpu_vulkan_set_extra_targets(extras, 3, material.targets[0]);
	xgpu_vulkan_set_target_views(material.targets[0], depth->image, 0, 1);
	decal.depth = depth->image;
	if (!decal_variant_draw(input, under, mode))
	{
		xgpu_vulkan_fail("deferred decals: a decal's variant could not be made (pipeline %u)",
			(unsigned)stream.pipeline_id);
		decal.depth = NULL;
		decal.run = 0;
		xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
		targets_bind();
	}
	else
	{
		/* (the targets left bound for the next decal, a run of them one pass:
		decal_run_end, or targets_bind binding any others, ends it) */
		decal.pending = 1;
		decal.run = 1;
	}
	if (!decal.said)
	{
		decal.said = 1;
		host_logf(HOST_LOG_INFO, "vulkan: deferred decals: the level's decals drawn into the material pass's targets, "
			"lit by the compose (pipeline %u first)", (unsigned)stream.pipeline_id);
	}
	return 1;
}

/* a run of decals ended (decal.run): the targets the stream set bound again
(targets_bind ends it), before a draw that is not a decal's draws */
static void decal_run_end(void)
{
	if (decal.run)
	{
		if (pt_pass_trace.active)
			pt_pass_trace_mark("decal_run_draw", material.targets[0], decal.depth, sky.category);
		targets_bind();
	}
}

/* the compose drawn again at the decals' pixels, into the window it drew,
after the decals' categories (pending) */
static void decal_compose_again(void)
{
	coalesced_draw_flush();
	decal_run_end();
	if (!decal.pending)
		return;
	decal.pending = 0;
	xgpu_vulkan_pass_owner("DECALS COMPOSE");
	if (!xgpu_vulkan_lt_compose(decal.color, decal.format, decal.rectangle, &decal.pass, prepass.inputs, decal.light,
		1))
		xgpu_vulkan_fail("deferred decals: the compose not drawn again at their pixels");
	xgpu_vulkan_pass_owner(NULL);
	if (pt_pass_trace.active)
		pt_pass_trace_mark("decal_compose_again", decal.color, NULL, sky.category);
	targets_bind();
}

/* a face's view (sky_capture): the game's (c[-96] to c[-93], rows x, y, z
and w of its world to clip) taken apart into its camera, its axes and its
clip depth's row, and put together again about the face's axes. The face's
x and y rows are its right and up at the game's w scale, so that x / w and
y / w are the face's tangents; its z row the game's as a function of w, so
the depth test and range are the game's. Each face's axes have the game's
handedness (its triangles' winding, so its culling, the game's). 0 where
the view has no camera (no perspective) */
static int sky_face_views(const float game[4][4], float faces[6][4][4], float basis[6][3][3])
{
	static const float forwards[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 },
		{ 0, 0, -1 } };
	double w[3], x[3], y[3], camera[3], scale, determinant, alpha, beta, handed, length, along;
	int axis, face;

	for (axis = 0; axis < 3; axis++)
	{
		w[axis] = game[3][axis];
		x[axis] = game[0][axis];
		y[axis] = game[1][axis];
	}
	scale = sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
	if (!(scale > 0.0))
		return 0;
	/* (the camera: where clip x, y and w are 0) */
	determinant = x[0] * (y[1] * w[2] - y[2] * w[1]) - x[1] * (y[0] * w[2] - y[2] * w[0]) +
		x[2] * (y[0] * w[1] - y[1] * w[0]);
	if (fabs(determinant) < 1.0e-12)
		return 0;
	{
		double b[3] = { -game[0][3], -game[1][3], -game[3][3] };

		camera[0] = (b[0] * (y[1] * w[2] - y[2] * w[1]) - x[1] * (b[1] * w[2] - y[2] * b[2]) +
			x[2] * (b[1] * w[1] - y[1] * b[2])) / determinant;
		camera[1] = (x[0] * (b[1] * w[2] - y[2] * b[2]) - b[0] * (y[0] * w[2] - y[2] * w[0]) +
			x[2] * (y[0] * b[2] - b[1] * w[0])) / determinant;
		camera[2] = (x[0] * (y[1] * b[2] - b[1] * w[1]) - x[1] * (y[0] * b[2] - b[1] * w[0]) +
			b[0] * (y[0] * w[1] - y[1] * w[0])) / determinant;
	}
	/* (the axes: forward w's, right x's less its forward share, up y's less
	both: a jittered or off-centre projection's forward shares dropped) */
	for (axis = 0; axis < 3; axis++)
		w[axis] /= scale;
	along = x[0] * w[0] + x[1] * w[1] + x[2] * w[2];
	for (axis = 0; axis < 3; axis++)
		x[axis] -= along * w[axis];
	length = sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
	if (!(length > 0.0))
		return 0;
	for (axis = 0; axis < 3; axis++)
		x[axis] /= length;
	along = y[0] * w[0] + y[1] * w[1] + y[2] * w[2];
	for (axis = 0; axis < 3; axis++)
		y[axis] -= along * w[axis];
	along = y[0] * x[0] + y[1] * x[1] + y[2] * x[2];
	for (axis = 0; axis < 3; axis++)
		y[axis] -= along * x[axis];
	length = sqrt(y[0] * y[0] + y[1] * y[1] + y[2] * y[2]);
	if (!(length > 0.0))
		return 0;
	for (axis = 0; axis < 3; axis++)
		y[axis] /= length;
	/* (right . (up x forward): the game's handedness) */
	handed = x[0] * (y[1] * w[2] - y[2] * w[1]) + x[1] * (y[2] * w[0] - y[0] * w[2]) + x[2] * (y[0] * w[1] - y[1] * w[0]);
	handed = handed < 0.0 ? -1.0 : 1.0;
	/* (clip z = alpha w + beta) */
	alpha = (game[2][0] * game[3][0] + game[2][1] * game[3][1] + game[2][2] * game[3][2]) / (scale * scale);
	beta = game[2][3] - alpha * game[3][3];
	for (face = 0; face < 6; face++)
	{
		const float *f = forwards[face];
		float u[3], r[3];
		float const *rows[3];
		int row;

		/* (up: +z, or +x for the faces along z) */
		u[0] = face >= 4 ? 1.0f : 0.0f;
		u[1] = 0.0f;
		u[2] = face >= 4 ? 0.0f : 1.0f;
		r[0] = (float)(handed * (u[1] * f[2] - u[2] * f[1]));
		r[1] = (float)(handed * (u[2] * f[0] - u[0] * f[2]));
		r[2] = (float)(handed * (u[0] * f[1] - u[1] * f[0]));
		rows[0] = r;
		rows[1] = u;
		rows[2] = f;
		for (row = 0; row < 3; row++)
		{
			const float *v = rows[row];
			int to = row == 2 ? 3 : row;

			faces[face][to][0] = (float)(scale * v[0]);
			faces[face][to][1] = (float)(scale * v[1]);
			faces[face][to][2] = (float)(scale * v[2]);
			faces[face][to][3] = (float)(-scale * (v[0] * camera[0] + v[1] * camera[1] + v[2] * camera[2]));
			memcpy(basis[face][row], v, sizeof(basis[face][row]));
		}
		for (axis = 0; axis < 4; axis++)
			faces[face][2][axis] = (float)(alpha * faces[face][3][axis]);
		faces[face][2][3] += (float)beta;
	}
	return 1;
}

static uint64_t sky_pt_cap_gen, sky_pt_cap_frame = UINT64_MAX;

static int sky_capture_would_skip(void)
{
	if (!xgpu_vulkan_lt_mode())
		return 1;
	if (xgpu_vulkan_pt_sources_only() && xgpu_vulkan_lt_sky_image())
	{
		uint64_t gen = xgpu_vulkan_lt2_bake_lamps_generation();

		if (gen == sky_pt_cap_gen && sky.frame != sky_pt_cap_frame &&
			(xgpu_vulkan_lt_sky_atmo_active() || (sky.frame & 127u) != 0u))
			return 1;
	}
	return 0;
}

/* a draw of the sky, with the light pass: drawn again into the six faces
of the sky's atlas (the struct sky above). The game's view restored after,
as its registers were */
static void sky_capture(const struct draw_input *input)
{
	struct xgpu_vulkan_dynamic_state dynamic = stream.dynamic;
	struct stream_target *color = target_get(stream.color), *depth = target_get(stream.depth);
	float game[4][4], faces[6][4][4], basis[6][3][3];
	uint8_t format, depth_format;
	int face;

	if ((sky.category != SKY_CATEGORY && sky.category != SKY_LIGHT_CATEGORY) || !xgpu_vulkan_lt_mode() ||
		(prepass.active && !sky.deferred) ||
		!stream.pipeline_id || !stream.definition || !color || !color->image || !depth || !depth->image)
		return;
	/* In pure PT, only water/glass reflections read LT2_IMAGE_SKY (PT uses lt2_sky_tag).
	When physical sky atmosphere is active, sky_capture() captures only static preserved
	celestials/scenery (clouds drift live in lt2_sky_atmo_env.comp), so capture once per
	map/BSP load (gen != sky_pt_cap_gen) and avoid redundant 6-face cubemap re-captures
	and table rebuilds mid-playback. */
	if (xgpu_vulkan_pt_sources_only() && xgpu_vulkan_lt_sky_image())
	{
		uint64_t gen = xgpu_vulkan_lt2_bake_lamps_generation();

		if (gen != sky_pt_cap_gen)
		{
			sky_pt_cap_gen = gen;
			sky_pt_cap_frame = sky.frame;
		}
		else if (sky.frame != sky_pt_cap_frame &&
			(xgpu_vulkan_lt_sky_atmo_active() || (sky.frame & 127u) != 0u))
			return;
	}
	if (stream.samples > 1 || stream.views > 1 || color->multisampled || depth->multisampled)
	{
		if (!sky.said)
			host_logf(HOST_LOG_ERROR, "vulkan: the sky map: a multisampled or multiview window, not drawn");
		sky.said = 1;
		return;
	}
	memcpy(game, stream.constants[0], sizeof(game));
	if (!sky_face_views((const float (*)[4])game, faces, basis))
		return;
	format = xgpu_vulkan_image_description(color->image)->format;
	depth_format = xgpu_vulkan_image_description(depth->image)->format;
	if (!sky.atlas || xgpu_vulkan_image_description(sky.atlas)->format != format ||
		xgpu_vulkan_image_description(sky.depth)->format != depth_format)
	{
		struct xgpu_vulkan_image_description description;

		xgpu_vulkan_lt_sky_atlas(NULL, NULL);
		xgpu_vulkan_image_destroy(sky.atlas);
		xgpu_vulkan_image_destroy(sky.depth);
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = format;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
		if (description.format == XGPU_VULKAN_FORMAT_RGBA16F)
			description.usage |= XGPU_VULKAN_USAGE_INPUT;
		description.width = 3 * SKY_FACE;
		description.height = 2 * SKY_FACE;
		description.depth_or_layers = 1;
		description.levels = 1;
		sky.atlas = xgpu_vulkan_image_create(&description);
		description.format = depth_format;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
		sky.depth = xgpu_vulkan_image_create(&description);
		sky.cleared_frame = 0;
		if (!sky.atlas || !sky.depth)
		{
			xgpu_vulkan_fail("the sky map: its faces' images cannot be made");
			return;
		}
	}
	sky.capturing = 1;
	if (!stream.preparing)
	{
		targets_bind();
		if (sky.cleared_frame != sky.frame + 1)
		{
			static const float black[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			static const float trans[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
			int32_t whole[1][4] = { { 0, 0, 3 * SKY_FACE, 2 * SKY_FACE } };

			xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS |
				XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL,
				xgpu_vulkan_lt_sky_atmo_active() ? trans : black, 1.0f, 0);
			sky.cleared_frame = sky.frame + 1;
		}
	}
	stream.world_now = !stream.preparing;
	for (face = 0; face < (stream.preparing ? 1 : 6); face++)
	{
		memcpy(stream.constants[0], faces[face], sizeof(faces[face]));
		stream.constants_changed[0] |= 15u;
		stream.constants_both_uploaded = 0;
		stream.dynamic.viewport[0] = stream.dynamic.scissor[0] = (face % 3) * SKY_FACE;
		stream.dynamic.viewport[1] = stream.dynamic.scissor[1] = (face / 3) * SKY_FACE;
		stream.dynamic.viewport[2] = stream.dynamic.scissor[2] = SKY_FACE;
		stream.dynamic.viewport[3] = stream.dynamic.scissor[3] = SKY_FACE;
		(void)draw_pipeline(input, 0);
	}
	stream.world_now = 0;
	memcpy(stream.constants[0], game, sizeof(game));
	stream.constants_changed[0] |= 15u;
	stream.constants_both_uploaded = 0;
	stream.dynamic = dynamic;
	sky.capturing = 0;
	if (stream.preparing)
		return;
	if (pt_pass_trace.active)
		pt_pass_trace_mark("sky_capture", sky.atlas, sky.depth, sky.category);
	targets_bind();
	memcpy(sky.basis, basis, sizeof(sky.basis));
	xgpu_vulkan_lt_sky_atlas(sky.atlas, (const float (*)[3][3])sky.basis);
}

/* a draw of the surfaces' walk, or another outside the pre-pass */
static void draw_walk(const struct draw_input *input)
{
	uint32_t id = stream.pipeline_id, stand_in = id ? stream.stand_ins[id] : 0;
	const struct xgpu_stream_pipeline_define *definition = stream.definition;
	struct xgpu_vulkan_pipeline_description pipeline;

	/* Wave 15A: if walk_replay() runs after a deferred Early-Z sky draw,
	do not re-draw the sky a second time over the composed window. */
	if (sky.category == SKY_CATEGORY && !stream.preparing && sky.window_drawn && sky.window_color == stream.color)
		return;
	/* (the structure's material draws are the pre-pass's alone: a walk
	played as the surfaces' too leaves them out; prepared as the pre-pass's.
	A model's draw is its own surface too, drawn as ever) */
	if (MATERIAL_TAGGED() && MATERIAL_KIND() == MATERIAL_KIND_STRUCTURE)
	{
		if (stream.preparing)
		{
			if (pt_primary_preparing())
			{
				stream.pt_lean_prepared = 1;
				stream.prepare_skipped++;
				textures_bind();
			}
			else
				(void)material_draw(input);
		}
		return;
	}
	if (!stand_in || !definition || !world_definition(definition) || !stream.definitions[stand_in])
	{
		if (!compose_prepare(input))
		{
			int interleave;

			if (glass_batch_enqueue(input))
				return;
			interleave = glass_batch_interleave(input);
			if (interleave == 1)
				return;
			if (interleave == 2)
			{
				draw_pipeline(input, 0);
				return;
			}
			glass_batch_flush();
			if (!glass_trace(input))
				draw_pipeline(input, 0);
		}
		prepass_twin_prepare(input);
		return;
	}
	glass_batch_flush();
	/* (a map prepared: the world's pipeline made as the others, and its
	twin; its stand-in only where its shaders cannot be made; with the light
	pass, a model's material and colourless ones too: compose_prepare) */
	if (stream.preparing)
	{
		if (compose_prepare(input))
		{
			prepass_twin_prepare(input);
			return;
		}
		draw_pipeline(input, 0);
		if (stream.pipelines[id].state != XGPU_STREAM_PIPELINE_FAILED)
		{
			prepass_twin_prepare(input);
			return;
		}
	}
	else if (draw_pipeline(input, 1))
	{
		return;
	}
	/* (the replay, the ray-traced lighting: the world's made now and waited for, not its
	stand-in drawn: a stand-in has the game's own lights, not the
	light-transport pass's, and a replay played from the start has no map
	preparation's pipelines, so its first frames would show the classic
	lights; deterministic for its checks. The game draws the stand-in, a
	frame or two, never waiting: its map's preparation makes this mode's
	pipelines (render_prepared.c's derivation counts the mode)) */
	else if (world_waited() && stream.pipelines[id].state != XGPU_STREAM_PIPELINE_FAILED)
	{
		stream.world_now = 1;
		draw_pipeline(input, 0);
		stream.world_now = 0;
		if (stream.pipelines[id].state != XGPU_STREAM_PIPELINE_FAILED)
			return;
	}
	{
		struct variant variant;

		variant_current(&definition->key, &variant);
		variant.integer_attributes = definition->key.immediate ? 0 : input->integers;
		world_wait(id, &variant, draw_writes_motion());
	}
	pipeline = stream.pipeline;
	if (stream_pipeline(NULL, stand_in, stream.definitions[stand_in]))
		draw_pipeline(input, 0);
	stream.pipeline_id = id;
	stream.definition = definition;
	stream.pipeline = pipeline;
}

/* the draws of set_vertices's input */
static void input_streams(struct draw_input *input, uint32_t primitive, uint32_t count)
{
	memset(input, 0, sizeof(*input));
	input->attributes = stream.attributes;
	input->strides = stream.strides;
	input->present = stream.present;
	input->sources = stream.streams;
	input->values = (const float (*)[4])stream.constant_attributes;
	input->integers = stream.integer_attributes;
	input->primitive = primitive;
	input->count = count;
}

static void stream_draw(void *context, const struct xgpu_stream_draw *record)
{
	struct draw_input input;

	(void)context;
	input_streams(&input, record->primitive, record->count);
	draw_input(&input);
}

static void stream_draw_indices(void *context, const struct xgpu_stream_draw_indices *record)
{
	struct draw_input input;

	(void)context;
	input_streams(&input, record->primitive, record->count);
	input.indices = host_pointer(record->indices);
	if (!input.indices)
		return;
	draw_input(&input);
}

static void stream_draw_indexed(void *context, const struct xgpu_stream_draw_indexed *record)
{
	struct draw_input input;

	(void)context;
	input_streams(&input, record->primitive, record->count);
	if (record->segment >= 0)
	{
		struct xgpu_vulkan_buffer *buffer = segment_buffer(record->segment);

		if ((uint64_t)record->offset + record->count * 2 > MIRROR_SEGMENT_SIZE || !buffer || (record->offset & 1))
			return;
		input.index_buffer = buffer;
		input.index_offset = record->offset;
		input.index_range.buffer = xgpu_vulkan_buffer_handle(buffer);
		input.index_range.offset = record->offset;
		/* (a loop's indices, made into a list, are read from the mirror's
		bytes; others are not read) */
		if (record->primitive == _primitive_line_loop)
			input.indices = (const uint16_t *)((const unsigned char *)xgpu_vulkan_buffer_contents(buffer) +
				record->offset);
	}
	else
	{
		input.indices = host_pointer(record->indices);
		if (!input.indices)
			return;
	}
	/* (the streams start at vertex minimum) */
	input.vertex_offset = -(int32_t)record->minimum;
	draw_input(&input);
}

static void stream_draw_immediate(void *context, const struct xgpu_stream_draw_immediate *record,
	const float (*attributes)[4])
{
	struct xgpu_vulkan_attribute layout[16];
	uint16_t strides[16];
	struct vertex_source sources[16];
	struct draw_input input;
	uint32_t index, written = 0;

	(void)context;
	memset(layout, 0, sizeof(layout));
	memset(strides, 0, sizeof(strides));
	memset(sources, 0, sizeof(sources));
	/* the registers written, a vec4 each, in order; the rest from their
	values */
	for (index = 0; index < 16; index++)
	{
		if (record->written & (1u << index))
		{
			layout[index].format = VK_FORMAT_R32G32B32A32_SFLOAT;
			layout[index].binding = 0;
			layout[index].offset = (uint16_t)(written++ * 16);
		}
	}
	if (!written || !record->count)
		return;
	strides[0] = (uint16_t)(written * 16);
	sources[0].data = host_pointer(record->vertices);
	sources[0].bytes = record->count * written * 16;
	memset(&input, 0, sizeof(input));
	input.attributes = layout;
	input.strides = strides;
	input.present = 1;
	input.sources = sources;
	input.values = attributes;
	input.primitive = record->primitive;
	if (record->indices && record->index_count)
	{
		input.indices = host_pointer(record->indices);
		input.count = record->index_count;
	}
	else
	{
		input.count = record->count;
	}
	draw_input(&input);
}

/* ---------- the enhanced dynamic lights (display.dynamic_lights; xgpu.h)

The front end works out the frame's lights and the grid's cells
(d3d8_device.c); the block and the cells are the draw set's (xgpu_vulkan.c),
written in the stream's order, and the glows are drawn here. */

#define DYNAMIC_LIGHTS_CELLS_SIZE XGPU_DYNAMIC_LIGHTS_CELLS_BYTES

_Static_assert(XGPU_DYNAMIC_LIGHTS_GRID_X == 32 && XGPU_DYNAMIC_LIGHTS_GRID_Y == 32 &&
	XGPU_DYNAMIC_LIGHTS_GRID_Z + 1 == XGPU_STREAM_DYNAMIC_LIGHTS_CELL_SLICES &&
	XGPU_DYNAMIC_LIGHTS_WORLD_SLICES == XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_SLICES &&
	XGPU_DYNAMIC_LIGHTS_WORLD_TEXELS == XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_TEXELS, "the dynamic lights' texture");

_Static_assert(sizeof(struct xgpu_stream_dynamic_lights_block) == sizeof(struct xgpu_dynamic_lights_block),
	"the dynamic lights' block");

/* a glow's vertex: its light's middle and the glow's size, its color, the
corner (xgpu_spirv.h) */
struct halo_vertex
{
	float middle[4];
	float color[4];
	float corner[2];
};

static int stream_dynamic_lights_prepare(void *context)
{
	(void)context;
	/* (made with the device: xgpu_vulkan.c draw_set_make) */
	return 1;
}

/* the world as the GPU has it (xgpu_dynamic_lights_world.h), and the
cells as the GPU has them: the stream's changes applied, with the lights
the world is walked for (made each frame) */
static struct xgpu_dynamic_lights_world lights_world;
static unsigned char *lights_cells;
/* (and the frame's block, for the ray-traced lighting: xgpu_vulkan_lt.c) */
static struct xgpu_dynamic_lights_block lights_block;

/* when the world last came (seconds of the monotonic clock) */
static double lights_world_given;

static void lights_world_publish_pvs_boxes(void)
{
	float boxes[XGPU_DYNAMIC_LIGHTS_CLUSTERS][6];
	uint32_t c;

	if (!lights_world.bounded || !lights_world.box)
		return;
	for (c = 0u; c < XGPU_DYNAMIC_LIGHTS_CLUSTERS; c++)
	{
		boxes[c][0] = lights_world.box[c].lower[0];
		boxes[c][1] = lights_world.box[c].lower[1];
		boxes[c][2] = lights_world.box[c].lower[2];
		boxes[c][3] = lights_world.box[c].upper[0];
		boxes[c][4] = lights_world.box[c].upper[1];
		boxes[c][5] = lights_world.box[c].upper[2];
	}
	pt_cluster_pvs_set_world_tree(NULL, 0u, XGPU_DYNAMIC_LIGHTS_CLUSTERS, (const float (*)[6])boxes);
}

/* the world's boxes and groups, once their thread has made them
(stream_dynamic_lights_world's convert_later): until then every light is
walked */
static void lights_world_take(void)
{
	if (xgpu_dynamic_lights_world_take(&lights_world) && lights_world.bounded)
	{
		host_logf(HOST_LOG_INFO, "vulkan: the dynamic lights' world: %u boxes in %u groups (%u bytes), taken %.3f ms "
			"after it came %s", lights_world.first[XGPU_DYNAMIC_LIGHTS_CLUSTERS],
			lights_world.group_count, lights_world.group_bytes,
			(host_load_trace_clock(CLOCK_MONOTONIC) - lights_world_given) * 1000.0,
			lights_world.from_cache ? "(loaded from disk cache)" : "(made on a thread of their own)");
		lights_world_publish_pvs_boxes();
	}
}

/* HALO_LIGHTS_WORLD_VERIFY: each frame's walk mask found again by testing
each cluster's boxes in turn (without their groups), and a difference
logged; the updates compared and the differences, logged now and then (-1
until read) */
static int lights_verify = -1;
static unsigned long long lights_verified, lights_verify_differences;

typedef uint64_t __attribute__((may_alias)) lights_word;

/* whether bytes bytes (a multiple of 16) at a and b are the same: their
words' differences or'd, which the compiler makes vector instructions of
(a C library's memcmp may go a byte at a time) */
static int lights_same(const void *a, const void *b, uint32_t bytes)
{
	const lights_word *x = a, *y = b;
	uint64_t difference = 0;
	uint32_t index;

	for (index = 0; index < bytes / 8; index++)
		difference |= x[index] ^ y[index];
	return !difference;
}

/* the bytes from *low to *high of the cells kept, and of the frame's (b,
which starts at base), narrowed to those from the first texel that differs
to the last (none: *low == *high), a row of 32 texels at a time first */
static void lights_changed(const unsigned char *b, uint32_t base, uint32_t *low, uint32_t *high)
{
	uint32_t from = *low, to = *high;

	while (from + 512 <= to && lights_same(lights_cells + from, b + from - base, 512))
		from += 512;
	while (from < to && lights_same(lights_cells + from, b + from - base, 16))
		from += 16;
	while (to >= from + 512 && lights_same(lights_cells + to - 512, b + to - 512 - base, 512))
		to -= 512;
	while (to > from && lights_same(lights_cells + to - 16, b + to - 16 - base, 16))
		to -= 16;
	*low = from;
	*high = to;
}

/* the frame's cells (the bytes from offset, size of them, as they are
now: the stream's version 22's the whole, a change only those that
changed) into the GPU's: only the bytes from the first texel that changed
to the last that did copied and uploaded, the walk's texels (made here,
not sent) left out of the comparison and made again */
static void dynamic_lights_cells(const struct xgpu_stream_dynamic_lights_block *block, uint32_t count,
	uint32_t offset, uint32_t size, const unsigned char *cells)
{
	enum
	{
		WALK = XGPU_DYNAMIC_LIGHTS_WORLD_WALK_TEXEL * 16,
		WALK_END = WALK + 8 * sizeof(uint32_t),
	};
	uint32_t first = DYNAMIC_LIGHTS_CELLS_SIZE, end = 0, part;
	uint32_t walk[8];

	memcpy(&lights_block, block, sizeof(lights_block));
	if (!lights_cells)
		lights_cells = calloc(1, DYNAMIC_LIGHTS_CELLS_SIZE);
	if (!lights_cells)
	{
		/* (as they come, without the world's walk) */
		if (!offset && size == DYNAMIC_LIGHTS_CELLS_SIZE)
			xgpu_vulkan_dynamic_lights_upload(block, sizeof(*block), cells, 0, DYNAMIC_LIGHTS_CELLS_SIZE);
		return;
	}
	/* (the parts before and after the walk's texels) */
	for (part = 0; part < 2 && size; part++)
	{
		uint32_t low = part ? (offset > WALK_END ? offset : WALK_END) : offset;
		uint32_t high = part ? offset + size : (offset + size < WALK ? offset + size : WALK);

		if (low >= high)
			continue;
		lights_changed(cells, offset, &low, &high);
		if (low < high)
		{
			memcpy(lights_cells + low, cells + low - offset, high - low);
			if (low < first)
				first = low;
			if (high > end)
				end = high;
		}
	}
	lights_world_take();
	xgpu_dynamic_lights_world_walked(&lights_world, (const float (*)[4])block, count, lights_cells, walk);
	if (host_load_trace_switch("HALO_LIGHTS_WORLD_VERIFY", &lights_verify))
	{
		uint32_t scanned[8];

		xgpu_dynamic_lights_world_walked_scan(&lights_world, (const float (*)[4])block, count, lights_cells, scanned);
		lights_verified++;
		if (memcmp(scanned, walk, sizeof(walk)) && lights_verify_differences++ < 32)
			host_logf(HOST_LOG_WARN, "vulkan: lights world verify: update %llu differs: groups %08x %08x %08x %08x "
				"%08x %08x %08x %08x, each box %08x %08x %08x %08x %08x %08x %08x %08x", lights_verified, walk[0],
				walk[1], walk[2], walk[3], walk[4], walk[5], walk[6], walk[7], scanned[0], scanned[1], scanned[2],
				scanned[3], scanned[4], scanned[5], scanned[6], scanned[7]);
		if (!(lights_verified & 4095))
			host_logf(HOST_LOG_INFO, "vulkan: lights world verify: %llu updates compared, %llu differ",
				lights_verified, lights_verify_differences);
	}
	if (memcmp(lights_cells + WALK, walk, sizeof(walk)))
	{
		memcpy(lights_cells + WALK, walk, sizeof(walk));
		if (WALK < first)
			first = WALK;
		if (WALK_END > end)
			end = WALK_END;
	}
	xgpu_vulkan_dynamic_lights_upload(&lights_block, sizeof(lights_block), lights_cells, first < end ? first : 0,
		first < end ? end : 0);
}

/* the enhanced flashlight's shadow map, as the frame's lights name a
shadowed slot (xgpu_vulkan_light_shadows.c), the stream's targets bound
again after it; not while a map is prepared */
static void dynamic_lights_flashlight(void)
{
	/* (the ray-traced lighting: its traced pass casts the flashlight's shadow) */
	if (stream.preparing || !stream.capabilities.ray_queries || !lights_cells || xgpu_vulkan_lt_mode())
		return;
	if (xgpu_vulkan_flashlight_draw(lights_cells))
		targets_bind();
}

/* the light pass's restart generation the stream's lights were kept in
(xgpu_vulkan_lt_restart_generation: 0 not yet; a replay's reload, never a
live set's) */
static unsigned lights_generation;

/* a reload (a replay played from its start again: the generation raised)
lets go of every light kept, as at the stream's start, so that the frames
are drawn as the game drew them: the cells and the block (none until the
first that comes: the light pass draws nothing before it), the GPU's cells
and block zero again, the world and its boxes; the pre-pass's guides made
again (they keep the sky's pixels of the frames before); the ray-traced
scene's textures' slots given again. Never in the game (no reload). Called by
each record the light pass's state is made from (the lights, the pre-pass,
the ray-traced scene's), so that it comes before the first of them */
static void lights_restart(void)
{
	unsigned generation = xgpu_vulkan_lt_restart_generation();

	if (lights_generation == generation)
		return;
	if (lights_generation)
	{
		unsigned char *zero = calloc(1, DYNAMIC_LIGHTS_CELLS_SIZE);

		free(lights_cells);
		lights_cells = NULL;
		memset(&lights_block, 0, sizeof(lights_block));
		if (zero)
			xgpu_vulkan_dynamic_lights_upload(&lights_block, sizeof(lights_block), zero, 0, DYNAMIC_LIGHTS_CELLS_SIZE);
		free(zero);
		xgpu_dynamic_lights_world_free(&lights_world);
		pt_cluster_pvs_set_world_tree(NULL, 0u, 0u, NULL);
		lights_world_given = 0.0;
		if (prepass.guides)
		{
			xgpu_vulkan_lt_guides(NULL);
			if (!prepass.inputs_aliased)
				xgpu_vulkan_image_destroy(prepass.guides);
			prepass.guides = NULL;
		}
		if (prepass.inputs_aliased)
		{
			prepass.inputs = NULL;
			prepass.inputs_aliased = 0;
			prepass.pt_native = 0;
		}
		xgpu_vulkan_rt_textures_again();
	}
	lights_generation = generation;
}

static void stream_dynamic_lights_upload(void *context, const struct xgpu_stream_dynamic_lights_upload *record)
{
	const void *cells = host_pointer(record->cells);

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	lights_restart();
	if (!cells || record->size != DYNAMIC_LIGHTS_CELLS_SIZE)
		return;
	dynamic_lights_cells(&record->block, record->count, 0, DYNAMIC_LIGHTS_CELLS_SIZE, cells);
	dynamic_lights_flashlight();
}

static void stream_dynamic_lights_change(void *context, const struct xgpu_stream_dynamic_lights_change *record)
{
	const void *cells = record->size ? host_pointer(record->cells) : NULL;

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	lights_restart();
	if (record->size && !cells)
		return;
	dynamic_lights_cells(&record->block, record->count, record->offset, record->size, cells);
	dynamic_lights_flashlight();
}

static void stream_dynamic_lights_world(void *context, const struct xgpu_stream_dynamic_lights_world *record)
{
	const void *texels = host_pointer(record->texels);

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	lights_restart();
	if (!texels || !record->count || record->count > XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_TEXELS)
		return;
	if (host_load_trace_switch("HALO_LIGHTS_WORLD_VERIFY", &lights_verify))
		host_logf(HOST_LOG_INFO, "vulkan: lights world verify: %llu updates compared, %llu differ (a new world)",
			lights_verified, lights_verify_differences);
	/* (its clusters' boxes, in groups that a light's test of them walks,
	made on a thread of their own: a large world's held the frame for 80 ms
	as a structure was switched to; lights_world_take) */
	lights_world_given = host_load_trace_clock(CLOCK_MONOTONIC);
	if (!xgpu_dynamic_lights_world_convert_later(&lights_world, (const uint32_t (*)[4])texels, record->count))
		host_logf(HOST_LOG_WARN, "vulkan: the dynamic lights' world (%u texels) could not be made: its lights reach "
			"every cluster", record->count);
	else if (lights_world.game_nodes)
		host_logf(HOST_LOG_INFO, "vulkan: the dynamic lights' world: %u nodes, %u deep (the game's %u, %u deep)",
			lights_world.nodes, lights_world.depth, lights_world.game_nodes, lights_world.game_depth);
	if (lights_world.count)
		xgpu_vulkan_dynamic_lights_world(lights_world.texels, lights_world.count);
	if (lights_world.texels && lights_world.count > 0u &&
		!(lights_world.texels[0][0] == 0u && lights_world.texels[0][1] == XGPU_DYNAMIC_LIGHTS_WORLD_NONE))
	{
		pt_cluster_pvs_set_world_tree((const float *)lights_world.texels, lights_world.count,
			XGPU_DYNAMIC_LIGHTS_CLUSTERS, NULL);
		if (lights_world.bounded)
			lights_world_publish_pvs_boxes();
	}
	else
	{
		pt_cluster_pvs_set_world_tree(NULL, 0u, 0u, NULL);
	}
}

/* a glow's shaders for its layers' slot (0: the screen's target, 1: the VR
mode's eyes, 2: its eyes foveated: there, the light the bolt scatters toward
each eye), made the first time; 0 if they cannot be */
static int halo_shaders(int slot)
{
	static const char *const names[3] = { "halo", "glow_view1", "glow_view1_fovea1" };
	struct xgpu_spirv_options options;
	struct xgpu_spirv_module module;
	char name[32];

	if (stream.halo_vertex[slot] && stream.halo_pixel[slot])
		return 1;
	if (stream.halo_failed[slot])
		return 0;
	stream.halo_failed[slot] = 1;
	memset(&options, 0, sizeof(options));
	options.multiview = slot ? XGPU_MULTIVIEW_EYES : XGPU_MULTIVIEW_NONE;
	options.foveated = slot == 2;
	options.effect = slot ? XGPU_SPIRV_EFFECT_SOFT : XGPU_SPIRV_EFFECT_NONE;
	options.reversed_depth = XGPU_VULKAN_REVERSED_DEPTH;
	if (xgpu_spirv_halo_vertex_shader(&options, &module))
	{
		snprintf(name, sizeof(name), "%s_vertex", names[slot]);
		shader_dump(name, &module);
		stream.halo_vertex[slot] = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
	}
	if (xgpu_spirv_halo_pixel_shader(&options, &module))
	{
		snprintf(name, sizeof(name), "%s_pixel", names[slot]);
		shader_dump(name, &module);
		stream.halo_pixel[slot] = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
	}
	if (!stream.halo_vertex[slot] || !stream.halo_pixel[slot])
	{
		host_logf(HOST_LOG_WARN, "vulkan: the dynamic lights' glows' shaders cannot be made");
		return 0;
	}
	stream.halo_failed[slot] = 0;
	return 1;
}

/* the depth buffer's value for a distance from the camera, alpha + beta /
distance (beta less than 0: nearer, less), from two points ahead; and the
softness, world units */
static void halo_depth_parameters(const struct xgpu_stream_dynamic_lights_halos *record, float parameters[4])
{
	const float (*c)[4] = (const float (*)[4])record->projection;
	float forward[3], z[2], w[2], a, b, scale_z, near_z, far_z, length;
	int point, axis;

	/* (the camera's forward: the projection's w row) */
	for (axis = 0; axis < 3; axis++)
		forward[axis] = c[3][axis];
	length = sqrtf(forward[0] * forward[0] + forward[1] * forward[1] + forward[2] * forward[2]);
	for (point = 0; point < 2; point++)
	{
		float t = point ? 64.0f : 1.0f;
		float p[3];

		for (axis = 0; axis < 3; axis++)
			p[axis] = record->camera[axis] + forward[axis] / (length > 0.0f ? length : 1.0f) * t;
		z[point] = c[2][0] * p[0] + c[2][1] * p[1] + c[2][2] * p[2] + c[2][3];
		w[point] = c[3][0] * p[0] + c[3][1] * p[1] + c[3][2] * p[2] + c[3][3];
	}
	b = (z[0] / w[0] - z[1] / w[1]) / (1.0f / w[0] - 1.0f / w[1]);
	a = z[0] / w[0] - b / w[0];
	scale_z = record->viewport_scale[2] != 0.0f ? record->viewport_scale[2] : 1.0f;
	near_z = stream.dynamic.depth_range[0] >= 0.0f && stream.dynamic.depth_range[0] <= 1.0f ?
		stream.dynamic.depth_range[0] : 0.0f;
	far_z = stream.dynamic.depth_range[1] >= 0.0f && stream.dynamic.depth_range[1] <= 1.0f ?
		stream.dynamic.depth_range[1] : 1.0f;
	parameters[0] = near_z + (far_z - near_z) * (a * c[4][2] + c[5][2] - record->viewport_offset[2]) / scale_z;
	parameters[1] = (far_z - near_z) * b * c[4][2] / scale_z;
	parameters[2] = record->softness;
	parameters[3] = 0.0f;
}

/* the VR mode's glows' constants and uniforms (xgpu_spirv.h): each view's
clip transform, unprojection and eye; the head's centre and the distance
ahead of it of the quad drawn with the head in a glow (three times the near
plane's), its right, up and forward (the world's projection's w row). 0 if
the views cannot be made. */
static int glow_constants(const struct xgpu_stream_dynamic_lights_halos *record, struct xgpu_spirv_uniforms *uniforms,
	float (*constants)[4])
{
	float clip[4][4][4], forward[3], length, near_point[4], ahead = 0.0f;
	const float (*unproject)[4] = (const float (*)[4])uniforms->effect_unproject[0];
	int views = effect_views(uniforms, (const float (*)[4])record->projection, record->viewport_scale,
		record->viewport_offset, record->screen_offset, 0, uniforms->effect_unproject, uniforms->effect_eye, clip), view, row,
		axis;

	if (!views)
		return 0;
	for (view = 0; view < views; view++)
		for (row = 0; row < 4; row++)
			memcpy(constants[XGPU_SPIRV_GLOW_CLIP + view * 4 + row], clip[view][row], sizeof(clip[0][0]));
	/* the near plane's distance: the middle pixel at the least depth */
	for (axis = 0; axis < 4; axis++)
		near_point[axis] = unproject[0][axis] * ((float)stream.dynamic.viewport[0] + 0.5f * stream.dynamic.viewport[2]) +
			unproject[1][axis] * ((float)stream.dynamic.viewport[1] + 0.5f * stream.dynamic.viewport[3]) +
			unproject[2][axis] * (stream.dynamic.depth_range[0] >= 0.0f && stream.dynamic.depth_range[0] <= 1.0f ?
			stream.dynamic.depth_range[0] : 0.0f) + unproject[3][axis];
	if (near_point[3] != 0.0f)
	{
		for (axis = 0; axis < 3; axis++)
		{
			float offset = near_point[axis] / near_point[3] - uniforms->effect_eye[0][axis];

			ahead += offset * offset;
		}
		ahead = sqrtf(ahead);
	}
	ahead = 3.0f * ahead > 0.01f ? 3.0f * ahead : 0.01f;
	memcpy(constants[XGPU_SPIRV_GLOW_HEAD], record->camera, sizeof(record->camera));
	constants[XGPU_SPIRV_GLOW_HEAD][3] = ahead;
	memcpy(constants[XGPU_SPIRV_GLOW_AXES], record->camera_right, sizeof(record->camera_right));
	memcpy(constants[XGPU_SPIRV_GLOW_AXES + 1], record->camera_up, sizeof(record->camera_up));
	for (axis = 0; axis < 3; axis++)
		forward[axis] = record->projection[3][axis];
	length = sqrtf(forward[0] * forward[0] + forward[1] * forward[1] + forward[2] * forward[2]);
	for (axis = 0; axis < 3; axis++)
		constants[XGPU_SPIRV_GLOW_AXES + 2][axis] = length > 0.0f ? forward[axis] / length : 0.0f;
	return 1;
}

/* the glows of the frame's bolts' lights, into the 3D view, after its
transparent geometry: added to what is there (not its alpha), into the
target without its depth, which the shader samples (resolved, where it is
multisampled), in each of the target's layers (the VR mode's eyes and
insets, in one multiview pass). In the VR mode's eyes the depth stays bound,
untested and unwritten, so that the glows are drawn in the pass the effects
sample the depth in (xgpu_vulkan_draw's reads_depth), where they were drawn
last, without a pass of their own (on a tiled GPU, the target's pixels
written out and read back) */
static void stream_dynamic_lights_halos(void *context, const struct xgpu_stream_dynamic_lights_halos *record)
{
	static const float corners[6][2] =
	{
		{ -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f },
	};
	struct stream_target *color = target_get(record->color), *depth = target_get(record->depth);
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_sampler_description sampler;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	uint32_t layers = record->layers > 1 ? (uint32_t)record->layers : 1, attempt;
	int slot = layers == 1 ? 0 : layers == 2 ? 1 : 2, halo, corner, merged, split, first_person, reads_depth;
	struct xgpu_vulkan_image *copy;
	struct xgpu_vulkan_range first_person_constants;
	uint64_t before;

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	if (!color || !depth || color->depth || !depth->depth || record->count <= 0 ||
		(layers != 1 && layers != 2 && layers != 4) || color->layers != layers || depth->layers != layers ||
		!halo_shaders(slot))
		return;
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.vertex_shader = stream.halo_vertex[slot];
	pipeline.pixel_shader = stream.halo_pixel[slot];
	pipeline.attributes[XGPU_SPIRV_HALO_MIDDLE].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	pipeline.attributes[XGPU_SPIRV_HALO_MIDDLE].offset = (uint16_t)offsetof(struct halo_vertex, middle);
	pipeline.attributes[XGPU_SPIRV_HALO_COLOR].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	pipeline.attributes[XGPU_SPIRV_HALO_COLOR].offset = (uint16_t)offsetof(struct halo_vertex, color);
	pipeline.attributes[XGPU_SPIRV_HALO_CORNER].format = VK_FORMAT_R32G32_SFLOAT;
	pipeline.attributes[XGPU_SPIRV_HALO_CORNER].offset = (uint16_t)offsetof(struct halo_vertex, corner);
	pipeline.strides[0] = (uint16_t)sizeof(struct halo_vertex);
	pipeline.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	pipeline.blend = 1;
	pipeline.blend_source = pipeline.blend_destination = XGPU_BLEND_ONE;
	pipeline.blend_operation = XGPU_BLEND_ADD;
	pipeline.color_mask = 7;
	pipeline.color_format = xgpu_vulkan_image_description(color->image)->format;
	pipeline.samples = (uint8_t)(color->multisampled ? color->samples : 1);
	pipeline.view_mask = layers > 1 ? (uint8_t)((1u << layers) - 1) : 0;
	/* (the VR mode's eyes: drawn with the depth attachment bound, untested
	and unwritten, which the shader samples, as the effects draw: in their
	pass where they were the last drawn, not one of its own) */
	merged = layers > 1 && !color->multisampled && !depth->multisampled;
	if (merged)
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
	/* (a flat screen's: with the depth attachment bound too, untested and
	unwritten, its stencil tested: drawn apart over the world's pixels and
	the first-person weapon's, by the stencil's first bit, each with its
	projection's depth: "the first-person weapon's depth" above) */
	split = layers == 1 && !color->multisampled == !depth->multisampled;
	if (split)
	{
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
		pipeline.stencil_test = 1;
		pipeline.stencil_function = XGPU_COMPARE_EQUAL;
		pipeline.stencil_fail = pipeline.stencil_depth_fail = pipeline.stencil_pass = XGPU_STENCIL_KEEP;
		pipeline.stencil_read_mask = 1;
		pipeline.stencil_write_mask = 0;
	}
	first_person = split && stream.first_person_depth && stream.first_person_depth == record->depth;
	before = xgpu_vulkan_pipeline_count();
	if (stream.preparing)
	{
		/* (made as the map loads, as the game's pipelines are) */
		(void)xgpu_vulkan_pipeline_prepare(&pipeline);
		return;
	}
	memset(&draw, 0, sizeof(draw));
	/* (one the map's preparation missed: made on the compilers, this pass
	left out until it is, never made on the render thread in play) */
	draw.pipeline = stream.prepared ? xgpu_vulkan_pipeline_ready(&pipeline) : xgpu_vulkan_pipeline(&pipeline);
	if (stream.prepared && xgpu_vulkan_pipeline_count() != before)
	{
		stream.pipeline_misses++;
		host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: the dynamic lights' glows, views %u, "
			"samples %u, total %u", (unsigned)layers, (unsigned)pipeline.samples, stream.pipeline_misses);
	}
	if (!draw.pipeline)
		return;
	/* the depth the scene was drawn with, in its texture (its own sampler:
	no filter) */
	target_resolve(depth);
	memset(&sampler, 0, sizeof(sampler));
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
	sampler.mip = XGPU_VULKAN_MIP_NONE;
	sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
	sampler.anisotropy = 1;
	draw.textures[0].image = depth->image;
	/* (where the depth is their attachment too: its copy, target_depth_sampled) */
	reads_depth = merged || (split && !depth->multisampled);
	if (reads_depth && (copy = target_depth_sampled(depth)) != NULL)
	{
		draw.textures[0].image = copy;
		reads_depth = 0;
	}
	draw.textures[0].kind = layers > 1 ? XGPU_VULKAN_IMAGE_2D_ARRAY : XGPU_VULKAN_IMAGE_2D;
	draw.textures[0].sampler = xgpu_vulkan_sampler(&sampler);
	/* (the viewport and depth range the 3D view was drawn with, and no
	scissor) */
	dynamic = stream.dynamic;
	memset(dynamic.scissor, 0, sizeof(dynamic.scissor));
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = (uint32_t)record->count * 6;
	draw.bindings = 1;
	/* the glows' corners, the world's projection, the camera's axes and the
	depth's parameters, and the uniforms, all in the same submission */
	for (attempt = 0; attempt < 3; attempt++)
	{
		uint64_t serial = xgpu_vulkan_serial();
		struct halo_vertex *vertices = stream_upload(draw.count * (uint32_t)sizeof(*vertices), 16, &draw.vertices[0]);
		float (*constants)[4] = stream_upload(CONSTANTS_RANGE, 256, &draw.constants);
		struct xgpu_spirv_uniforms *uniforms = stream_upload(UNIFORMS_RANGE, 256, &draw.uniforms);
		/* (and the weapon's pixels' own: their depth's line) */
		float (*weapon)[4] = first_person ? stream_upload(CONSTANTS_RANGE, 256, &first_person_constants) : NULL;

		if (!vertices || !constants || !uniforms || (first_person && !weapon))
			return;
		if (serial != xgpu_vulkan_serial())
			continue;
		for (halo = 0; halo < record->count; halo++)
		{
			for (corner = 0; corner < 6; corner++)
			{
				struct halo_vertex *vertex = &vertices[halo * 6 + corner];

				memcpy(vertex->middle, record->halos[halo * 2], sizeof(vertex->middle));
				memcpy(vertex->color, record->halos[halo * 2 + 1], sizeof(vertex->color));
				if (stream.pt_linear_3d && color->pt_linear)
				{
					int c;

					for (c = 0; c < 3; c++)
						vertex->color[c] = vertex->color[c] > 0.0f ? powf(vertex->color[c], 2.2f) : 0.0f;
				}
				vertex->corner[0] = corners[corner][0];
				vertex->corner[1] = corners[corner][1];
			}
		}
		memset(constants, 0, CONSTANTS_RANGE);
		memcpy(constants[XGPU_SPIRV_HALO_PROJECTION], record->projection, sizeof(record->projection));
		memcpy(constants[XGPU_SPIRV_HALO_CAMERA_AXES], record->camera_right, sizeof(record->camera_right));
		memcpy(constants[XGPU_SPIRV_HALO_CAMERA_AXES + 1], record->camera_up, sizeof(record->camera_up));
		halo_depth_parameters(record, constants[XGPU_SPIRV_HALO_DEPTH]);
		if (weapon)
		{
			memset(weapon, 0, CONSTANTS_RANGE);
			memcpy(weapon[XGPU_SPIRV_HALO_PROJECTION], record->projection, sizeof(record->projection));
			memcpy(weapon[XGPU_SPIRV_HALO_CAMERA_AXES], record->camera_right, sizeof(record->camera_right));
			memcpy(weapon[XGPU_SPIRV_HALO_CAMERA_AXES + 1], record->camera_up, sizeof(record->camera_up));
			halo_depth_parameters(record, weapon[XGPU_SPIRV_HALO_DEPTH]);
			weapon[XGPU_SPIRV_HALO_DEPTH][0] = stream.first_person_line[0];
			weapon[XGPU_SPIRV_HALO_DEPTH][1] = stream.first_person_line[1];
		}
		memset(uniforms, 0, sizeof(*uniforms));
		memcpy(uniforms->viewport_scale, record->viewport_scale, sizeof(uniforms->viewport_scale));
		memcpy(uniforms->viewport_offset, record->viewport_offset, sizeof(uniforms->viewport_offset));
		uniforms->screen_offset = record->screen_offset;
#ifdef HALO_VR
		host_vulkan_vr_uniforms(uniforms, dynamic.viewport);
#endif
		if (layers > 1 && !glow_constants(record, uniforms, constants))
			return;
		break;
	}
	if (attempt == 3)
		return;
	if (color->multisampled)
		color->unresolved = 1;
	color->written++;
	coalesced_draw_flush();
	if (pending_clear.active)
		pending_clear_flush(1, 1, 0);
	stream.bound_mode = -1;
	xgpu_vulkan_set_target_views(color->multisampled ? color->multisampled : color->image, merged ? depth->image :
		split ? (depth->multisampled ? depth->multisampled : depth->image) : NULL, 0, layers);
	draw.reads_depth = (uint8_t)reads_depth;
	dynamic.stencil_reference = 0;
	xgpu_vulkan_draw(&draw);
	if (first_person)
	{
		dynamic.stencil_reference = 1;
		draw.constants = first_person_constants;
		xgpu_vulkan_draw(&draw);
	}
	if (pt_pass_trace.active)
		pt_pass_trace_mark("dynamic_lights_halos", color->image, merged || split ? depth->image : NULL, sky.category);
	/* (the stream's targets again, for what follows) */
	targets_bind();
}

/* ---------- display.shadows "ray_traced" (xgpu_backend.h's
xgpu_backend_rt_shadows)

A window's casters' shadows on the level: one triangle over the 3D view's
viewport, after its lightmap pass, its pixel shader (xgpu_spirv_rt_shadows_pass)
tracing each pixel's rays through the ray-traced scene (xgpu_vulkan_rt.c,
built first) and its colour multiplied into the pixel (the classic
receivers' blend). The stencil's first bit, the models' (rasterizer_xbox_models.c's
STENCIL_MODE_WRITE), leaves their pixels, as the classic receivers' stencil
test does; the depth, sampled where it is drawn into (xgpu_vulkan_draw's
reads_depth) or resolved from its samples, finds each pixel's point. The
pipeline is made as a map is prepared, for each of its targets, once the
front end says the setting is on (a record of no casters). */

static struct
{
	VkShaderModule vertex, pixel;
	VkSampler sampler;
	int failed;
	/* the map being prepared makes the pipeline for its targets */
	int preparing;
	/* (said as the pass begins) */
	int drawn;
} rt_shadows;

static int rt_shadows_shaders(void)
{
	struct xgpu_spirv_options options;
	struct xgpu_spirv_module module;

	if (rt_shadows.failed || !stream.capabilities.ray_queries)
		return 0;
	if (rt_shadows.vertex && rt_shadows.pixel && rt_shadows.sampler)
		return 1;
	memset(&options, 0, sizeof(options));
	options.reversed_depth = XGPU_VULKAN_REVERSED_DEPTH;
	options.ray_queries = TRUE;
	if (!rt_shadows.vertex && xgpu_spirv_world_ao_pass(XGPU_SPIRV_WORLD_AO_VERTEX, &options, &module))
	{
		rt_shadows.vertex = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
	}
	if (!rt_shadows.pixel && xgpu_spirv_rt_shadows_pass(&options, &module))
	{
		shader_dump("rt_shadows", &module);
		rt_shadows.pixel = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
	}
	if (!rt_shadows.sampler)
	{
		struct xgpu_vulkan_sampler_description sampler;

		memset(&sampler, 0, sizeof(sampler));
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
		sampler.mip = XGPU_VULKAN_MIP_NONE;
		sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
		sampler.anisotropy = 1;
		rt_shadows.sampler = xgpu_vulkan_sampler(&sampler);
	}
	if (!rt_shadows.vertex || !rt_shadows.pixel || !rt_shadows.sampler)
	{
		host_logf(HOST_LOG_WARN, "vulkan: display.shadows \"ray_traced\"'s pass cannot be made: no shadows drawn");
		rt_shadows.failed = 1;
		return 0;
	}
	return 1;
}

/* the pass's pipeline into these targets (0: none can be) */
static int rt_shadows_pipeline(const struct stream_target *color, const struct stream_target *depth, int samples,
	struct xgpu_vulkan_pipeline_description *pipeline)
{
	if (!color || !depth || color->depth || !depth->depth || color->layers > 1 || !color->image || !depth->image ||
		!rt_shadows_shaders())
	{
		return 0;
	}
	memset(pipeline, 0, sizeof(*pipeline));
	pipeline->vertex_shader = rt_shadows.vertex;
	pipeline->pixel_shader = rt_shadows.pixel;
	pipeline->primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	pipeline->blend = 1;
	pipeline->blend_source = XGPU_BLEND_ZERO;
	pipeline->blend_destination = XGPU_BLEND_SOURCE_COLOR;
	pipeline->blend_operation = XGPU_BLEND_ADD;
	pipeline->color_mask = 7;
	/* (not the first-person weapon's pixels: they have the stencil's first bit) */
	pipeline->stencil_test = 1;
	pipeline->stencil_function = XGPU_COMPARE_EQUAL;
	pipeline->stencil_fail = pipeline->stencil_depth_fail = pipeline->stencil_pass = XGPU_STENCIL_KEEP;
	pipeline->stencil_read_mask = 1;
	pipeline->stencil_write_mask = 0;
	pipeline->color_format = xgpu_vulkan_image_description(color->image)->format;
	pipeline->depth_format = xgpu_vulkan_image_description(depth->image)->format;
	pipeline->samples = (uint8_t)(samples && color->multisampled && depth->multisampled ? color->samples : 1);
	return 1;
}

/* (a map prepared: the pipeline for the targets its draws go to) */
static void rt_shadows_prepare(void)
{
	struct xgpu_vulkan_pipeline_description pipeline;

	if (rt_shadows.preparing &&
		rt_shadows_pipeline(target_get(stream.color), target_get(stream.depth), stream.samples, &pipeline))
	{
		(void)xgpu_vulkan_pipeline_prepare(&pipeline);
	}
}

/* the 4x4 inverse of a (rows), into inverse (rows); 0 if it has none */
static int rt_shadows_invert(const double a[4][4], double inverse[4][4])
{
	double m[4][8];
	int row, column, pivot, other;

	for (row = 0; row < 4; row++)
	{
		for (column = 0; column < 4; column++)
		{
			m[row][column] = a[row][column];
			m[row][column + 4] = row == column ? 1.0 : 0.0;
		}
	}
	for (column = 0; column < 4; column++)
	{
		pivot = column;
		for (row = column + 1; row < 4; row++)
		{
			if (fabs(m[row][column]) > fabs(m[pivot][column]))
				pivot = row;
		}
		if (fabs(m[pivot][column]) < 1.0e-300)
			return 0;
		if (pivot != column)
		{
			for (other = 0; other < 8; other++)
			{
				double swap = m[column][other];

				m[column][other] = m[pivot][other];
				m[pivot][other] = swap;
			}
		}
		{
			double scale = 1.0 / m[column][column];

			for (other = 0; other < 8; other++)
				m[column][other] *= scale;
		}
		for (row = 0; row < 4; row++)
		{
			double factor = m[row][column];

			if (row == column || factor == 0.0)
				continue;
			for (other = 0; other < 8; other++)
				m[row][other] -= factor * m[column][other];
		}
	}
	for (row = 0; row < 4; row++)
	{
		for (column = 0; column < 4; column++)
			inverse[row][column] = m[row][column + 4];
	}
	return 1;
}

/* the framebuffer's (x, y, depth, 1), times w, of a world point (rows),
as the game's programs place it (the glows' vertex shader: the world's
projection, the screen conversion and the viewport's scale and offset,
then Vulkan's viewport and depth range, rows from the top) into project
(NULL: not wanted), its inverse into unproject; the ray-traced and the
contact shadows' passes' (xgpu_vulkan_contact_shadows.h). 0 if it has none */
int xgpu_vulkan_shadows_window(const struct xgpu_stream_rt_shadows *record,
	const struct xgpu_vulkan_dynamic_state *dynamic, float project[4][4], float unproject[4][4])
{
	const float (*c)[4] = (const float (*)[4])record->projection;
	const float offsets[3] = { 0.5f + record->screen_offset, 0.5f, 0.0f };
	double ndc[3][4], window[4][4], inverse[4][4];
	double near_z = dynamic->depth_range[0], far_z = dynamic->depth_range[1];
	int axis, column;

	for (axis = 0; axis < 3; axis++)
	{
		double scale = record->viewport_scale[axis] != 0.0f ? record->viewport_scale[axis] : 1.0f;
		double shift = (double)c[5][axis] + offsets[axis] - record->viewport_offset[axis];

		for (column = 0; column < 4; column++)
			ndc[axis][column] = ((double)c[4][axis] * c[axis][column] + shift * c[3][column]) / scale;
	}
	for (column = 0; column < 4; column++)
	{
		double w = c[3][column];

		window[0][column] = dynamic->viewport[0] * w + (ndc[0][column] + w) * 0.5 * dynamic->viewport[2];
		/* (y down: the programs' y negated) */
		window[1][column] = dynamic->viewport[1] * w + (w - ndc[1][column]) * 0.5 * dynamic->viewport[3];
		window[2][column] = near_z * w + ndc[2][column] * (far_z - near_z);
		window[3][column] = w;
	}
	if (!rt_shadows_invert((const double (*)[4])window, inverse))
		return 0;
	for (axis = 0; axis < 4; axis++)
	{
		for (column = 0; column < 4; column++)
		{
			unproject[axis][column] = (float)inverse[axis][column];
			if (project)
				project[axis][column] = (float)window[axis][column];
		}
	}
	return 1;
}

/* display.rt_bounce: a window's lights that bounce (xgpu_vulkan_gi.c) */
static void stream_rt_bounce(void *context, const struct xgpu_stream_rt_bounce *record)
{
	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	if (stream.preparing || !stream.capabilities.ray_queries)
		return;
	xgpu_vulkan_rt_bounce_lights(record);
}

static void stream_rt_shadows(void *context, const struct xgpu_stream_rt_shadows *record)
{
	struct stream_target *color, *depth;
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	float (*header)[4], (*casters)[4];
	uint64_t before, serial;
	int multisampled, attempt, reads_depth;
	struct xgpu_vulkan_image *copy;

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	if (!stream.capabilities.ray_queries)
		return;
	if (stream.preparing)
	{
		if (pt_primary_preparing())
		{
			stream.pt_lean_prepared = 1;
			stream.prepare_skipped++;
			return;
		}
		rt_shadows.preparing = 1;
		rt_shadows_prepare();
		/* (and the dynamic lights' shadows' passes: xgpu_vulkan_light_shadows.c) */
		xgpu_vulkan_light_shadows_prepare(stream.capabilities.ray_queries);
		return;
	}
	if (record->count <= 0)
		return;
	color = target_get(record->color);
	depth = target_get(record->depth);
	if (!rt_shadows_pipeline(color, depth, stream.samples, &pipeline))
		return;
	before = xgpu_vulkan_pipeline_count();
	memset(&draw, 0, sizeof(draw));
	/* (one the map's preparation missed: made on the compilers, this pass
	left out until it is, never made on the render thread in play) */
	draw.pipeline = stream.prepared ? xgpu_vulkan_pipeline_ready(&pipeline) : xgpu_vulkan_pipeline(&pipeline);
	if (stream.prepared && xgpu_vulkan_pipeline_count() != before &&
		!(stream.pt_lean_prepared && !pt_primary_wanted()))
	{
		stream.pipeline_misses++;
		host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: display.shadows \"ray_traced\"'s pass, "
			"samples %u, total %u", (unsigned)pipeline.samples, stream.pipeline_misses);
	}
	/* (the scene built first, in the early commands; none yet: no shadows) */
	if (!draw.pipeline || !xgpu_vulkan_rt_build())
		return;
	if (!rt_shadows.drawn)
	{
		rt_shadows.drawn = 1;
		host_logf(HOST_LOG_INFO, "vulkan: display.shadows \"ray_traced\": the shadows traced by ray queries");
	}
	dynamic = stream.dynamic;
	memset(dynamic.scissor, 0, sizeof(dynamic.scissor));
	dynamic.stencil_reference = 0;
	multisampled = stream.samples && color->multisampled && depth->multisampled;
	/* (the depth the level was drawn with, in its texture: resolved where it
	is drawn with samples, its first's) */
	if (multisampled)
		target_resolve(depth);
	draw.textures[0].image = depth->image;
	/* (the depth their attachment too: its copy, target_depth_sampled) */
	reads_depth = !multisampled;
	if (reads_depth && (copy = target_depth_sampled(depth)) != NULL)
	{
		draw.textures[0].image = copy;
		reads_depth = 0;
	}
	draw.textures[0].kind = XGPU_VULKAN_IMAGE_2D;
	draw.textures[0].sampler = rt_shadows.sampler;
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	draw.ambient_occlusion = 1;
	/* (HALO_VULKAN_DRAW_TIMES: the pass's own kind) */
	draw.kind[0] = 0xfd;
	for (attempt = 0; attempt < 3; attempt++)
	{
		serial = xgpu_vulkan_serial();
		header = stream_upload(UNIFORMS_RANGE, 256, &draw.uniforms);
		casters = stream_upload(CONSTANTS_RANGE, 256, &draw.constants);
		if (!header || !casters)
			return;
		if (serial == xgpu_vulkan_serial())
			break;
	}
	if (attempt == 3)
		return;
	memset(header, 0, UNIFORMS_RANGE);
	if (!xgpu_vulkan_shadows_window(record, &dynamic, NULL, (float (*)[4])header))
		return;
	memcpy(header[4], record->camera, sizeof(record->camera));
	header[4][3] = (float)record->count;
	/* (checking: each volume's pixels red, its rays' hits less blue) */
	{
		const char *view = getenv("HALO_VULKAN_RT_SHADOWS_VIEW");

		header[5][0] = view && *view && strcmp(view, "0") ? 1.0f : 0.0f;
	}
	memset(casters, 0, CONSTANTS_RANGE);
	memcpy(casters, record->casters, (size_t)record->count * sizeof(record->casters[0]));
	if (multisampled)
		color->unresolved = 1;
	color->written++;
	coalesced_draw_flush();
	if (pending_clear.active)
		pending_clear_flush(1, 1, 0);
	stream.bound_mode = -1;
	xgpu_vulkan_set_target_views(multisampled ? color->multisampled : color->image,
		multisampled ? depth->multisampled : depth->image, 0, 1);
	draw.reads_depth = (uint8_t)reads_depth;
	xgpu_vulkan_draw(&draw);
	/* (the stream's targets again, for what follows) */
	targets_bind();
}

/* ---------- display.contact_shadows (xgpu_backend.h's
xgpu_backend_contact_shadows; xgpu_vulkan_contact_shadows.c)

The casters' contact shadows on the level, from the depth alone: drawn
as the ray-traced shadows' pass is (after the lightmap pass, multiplied
in, the models' stencil left), with any device. */

static struct
{
	int preparing;
	int drawn;
	/* the window's light before the classic receivers (a copy of its
	target's view, one sample a pixel), of the target taken (0: none),
	which the pass after them reads */
	struct xgpu_vulkan_image *light;
	uint32_t light_target;
} contact_shadows;

/* the window's light taken into contact_shadows.light: the target's
viewport copied (resolved first where it is multisampled) */
static void contact_shadows_light(uint32_t number, struct stream_target *color)
{
	const struct xgpu_vulkan_image_description *source = xgpu_vulkan_image_description(color->image);
	const struct xgpu_vulkan_image_description *description =
		contact_shadows.light ? xgpu_vulkan_image_description(contact_shadows.light) : NULL;
	int32_t rectangle[4];

	contact_shadows.light_target = 0;
	if (!description || description->width != color->width || description->height != color->height ||
		description->format != source->format)
	{
		struct xgpu_vulkan_image_description made;

		xgpu_vulkan_image_destroy(contact_shadows.light);
		memset(&made, 0, sizeof(made));
		made.type = XGPU_VULKAN_IMAGE_2D;
		made.format = source->format;
		made.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
		made.width = color->width;
		made.height = color->height;
		made.depth_or_layers = 1;
		made.levels = 1;
		contact_shadows.light = xgpu_vulkan_image_create(&made);
		if (!contact_shadows.light)
			return;
	}
	rectangle[0] = stream.dynamic.viewport[0] > 0 ? stream.dynamic.viewport[0] : 0;
	rectangle[1] = stream.dynamic.viewport[1] > 0 ? stream.dynamic.viewport[1] : 0;
	rectangle[2] = stream.dynamic.viewport[0] + stream.dynamic.viewport[2];
	rectangle[3] = stream.dynamic.viewport[1] + stream.dynamic.viewport[3];
	if (rectangle[2] > (int32_t)color->width)
		rectangle[2] = (int32_t)color->width;
	if (rectangle[3] > (int32_t)color->height)
		rectangle[3] = (int32_t)color->height;
	if (rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
		return;
	/* (its samples kept: the level's later passes draw over them, #1882) */
	if (stream.samples && color->multisampled)
		target_resolve_kept(color);
	xgpu_vulkan_image_copy_rectangle(color->image, 0, contact_shadows.light, rectangle);
	contact_shadows.light_target = number;
	/* (the stream's targets again, for the receivers) */
	targets_bind();
}

static int contact_shadows_pipeline(const struct stream_target *color, const struct stream_target *depth, int samples,
	struct xgpu_vulkan_pipeline_description *pipeline)
{
	if (!color || !depth || color->depth || !depth->depth || color->layers > 1 || !color->image || !depth->image)
		return 0;
	return xgpu_vulkan_contact_shadows_pipeline(xgpu_vulkan_image_description(color->image)->format,
		xgpu_vulkan_image_description(depth->image)->format,
		(uint8_t)(samples && color->multisampled && depth->multisampled ? color->samples : 1), pipeline);
}

static void contact_shadows_prepare(void)
{
	struct xgpu_vulkan_pipeline_description pipeline;

	if (contact_shadows.preparing &&
		contact_shadows_pipeline(target_get(stream.color), target_get(stream.depth), stream.samples, &pipeline))
	{
		(void)xgpu_vulkan_pipeline_prepare(&pipeline);
	}
}

static void stream_contact_shadows(void *context, const struct xgpu_stream_rt_shadows *record)
{
	struct stream_target *color, *depth;
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	void *block;
	uint64_t before, serial;
	int multisampled, attempt, reads_depth;
	struct xgpu_vulkan_image *copy;

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	if (stream.preparing)
	{
		if (pt_primary_preparing())
		{
			stream.pt_lean_prepared = 1;
			stream.prepare_skipped++;
			return;
		}
		contact_shadows.preparing = 1;
		contact_shadows_prepare();
		return;
	}
	color = target_get(record->color);
	depth = target_get(record->depth);
	if (!contact_shadows_pipeline(color, depth, stream.samples, &pipeline))
		return;
	/* (no casters: the window's light, before the classic receivers; the
	casters, after them: the pass, which reads that light) */
	if (record->count <= 0)
	{
		contact_shadows_light(record->color, color);
		return;
	}
	if (contact_shadows.light_target != record->color || !contact_shadows.light)
		return;
	contact_shadows.light_target = 0;
	before = xgpu_vulkan_pipeline_count();
	memset(&draw, 0, sizeof(draw));
	/* (one the map's preparation missed: made on the compilers, this pass
	left out until it is, never made on the render thread in play) */
	draw.pipeline = stream.prepared ? xgpu_vulkan_pipeline_ready(&pipeline) : xgpu_vulkan_pipeline(&pipeline);
	if (stream.prepared && xgpu_vulkan_pipeline_count() != before &&
		!(stream.pt_lean_prepared && !pt_primary_wanted()))
	{
		stream.pipeline_misses++;
		host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: display.contact_shadows' pass, samples %u, "
			"total %u", (unsigned)pipeline.samples, stream.pipeline_misses);
	}
	if (!draw.pipeline)
		return;
	if (!contact_shadows.drawn)
	{
		contact_shadows.drawn = 1;
		host_logf(HOST_LOG_INFO, "vulkan: display.contact_shadows: the casters' contact shadows found from the depth");
	}
	dynamic = stream.dynamic;
	memset(dynamic.scissor, 0, sizeof(dynamic.scissor));
	dynamic.stencil_reference = 0;
	multisampled = stream.samples && color->multisampled && depth->multisampled;
	if (multisampled)
		target_resolve(depth);
	draw.textures[0].image = depth->image;
	/* (the depth their attachment too: its copy, with the stencil,
	target_stencil_sampled) */
	reads_depth = !multisampled;
	if (reads_depth && (copy = target_stencil_sampled(depth)) != NULL)
	{
		draw.textures[0].image = copy;
		reads_depth = 0;
	}
	draw.textures[0].kind = XGPU_VULKAN_IMAGE_2D;
	draw.textures[0].sampler = xgpu_vulkan_contact_shadows_sampler();
	draw.textures[1].image = contact_shadows.light;
	draw.textures[1].kind = XGPU_VULKAN_IMAGE_2D;
	draw.textures[1].sampler = xgpu_vulkan_contact_shadows_sampler();
	/* (and the stencil of the depth read: the first-person weapon's pixels,
	whose depth is of its own projection, marked by its first bit; a
	multisampled target's resolved with its depth) */
	draw.textures[2].image = draw.textures[0].image;
	draw.textures[2].kind = XGPU_VULKAN_IMAGE_2D_STENCIL;
	draw.textures[2].sampler = xgpu_vulkan_contact_shadows_sampler();
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	/* (HALO_VULKAN_DRAW_TIMES: the pass's own kind) */
	draw.kind[0] = 0xfc;
	for (attempt = 0; attempt < 3; attempt++)
	{
		serial = xgpu_vulkan_serial();
		block = stream_upload(UNIFORMS_RANGE, 256, &draw.uniforms);
		if (!block)
			return;
		if (serial == xgpu_vulkan_serial())
			break;
	}
	if (attempt == 3 || !xgpu_vulkan_contact_shadows_block(record, &dynamic, block))
		return;
	if (multisampled)
		color->unresolved = 1;
	color->written++;
	coalesced_draw_flush();
	if (pending_clear.active)
		pending_clear_flush(1, 1, 0);
	stream.bound_mode = -1;
	xgpu_vulkan_set_target_views(multisampled ? color->multisampled : color->image,
		multisampled ? depth->multisampled : depth->image, 0, 1);
	draw.reads_depth = (uint8_t)reads_depth;
	xgpu_vulkan_draw(&draw);
	/* (the stream's targets again, for what follows) */
	targets_bind();
}

/* ---------- anti-aliasing (display.anti_aliasing; xgpu_vulkan_post.c) */

/* where a post pass may put the image it drew a target's view into in the
target's place (xgpu_vulkan_post_anti_alias's moved): a target's own image,
not one borrowed */
static struct xgpu_vulkan_image **target_movable(struct stream_target *target)
{
	return target->borrowed ? NULL : &target->image;
}

/* after a post pass: where the target's image is another than it was, the
textures looked up again */
static void target_moved(const struct stream_target *target, const struct xgpu_vulkan_image *was)
{
	if (target->image != was)
		stream.textures_dirty = TEXTURES_ALL;
}

static void stream_anti_aliasing_prepare(void *context, uint32_t smaa)
{
	(void)context;
	/* (made as the setting is chosen: the front end chooses it between
	frames; queued as a map is prepared; logged if they cannot be; for
	display.hdr's half floats too, while the frames are HDR) */
	(void)xgpu_vulkan_post_prepare(smaa != 0, XGPU_VULKAN_FORMAT_BGRA8, stream.preparing);
	if (stream.capabilities.deep_sdr)
		(void)xgpu_vulkan_post_prepare(smaa != 0, XGPU_VULKAN_FORMAT_RGBA16, stream.preparing);
	if (stream.hdr_active)
		(void)xgpu_vulkan_post_prepare(smaa != 0, XGPU_VULKAN_FORMAT_RGBA16F, stream.preparing);
}

/* FXAA or SMAA over a window's 3D view, before the HUD and menus are drawn
over it: the target's texture, its first layer (the front end no longer
multisamples the target, from just before the record: a target still
multisampled would have its pixels resolved over the passes') */
static void stream_anti_alias(void *context, const struct xgpu_stream_anti_alias *record)
{
	struct stream_target *target = target_get(record->target);
	struct xgpu_vulkan_image *was;

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	if (pending_clear.active && pending_clear.color_id == record->target)
		pending_clear_flush(1, 0, 0);
	if (!target || target->depth)
		return;
	if (stream.preparing)
	{
		/* (made as the map loads, as the game's pipelines are) */
		(void)xgpu_vulkan_post_prepare(record->smaa != 0, target->format, 1);
		return;
	}
	if (target->multisampled)
		return;
	target->written++;
	xgpu_vulkan_pass_owner(record->smaa ? PASS_OWNER_SMAA : PASS_OWNER_FXAA);
	was = target->image;
	xgpu_vulkan_post_anti_alias(record->smaa != 0, target->image, 0, record->corners, target_movable(target));
	xgpu_vulkan_pass_owner(NULL);
	target_moved(target, was);
	if (pt_pass_trace.active)
		pt_pass_trace_mark(record->smaa ? "post_smaa" : "post_fxaa", target->image, NULL, sky.category);
	/* (the stream's targets again, for what follows) */
	targets_bind();
}

/* display.panini over a window's 3D view, after its anti-aliasing and
before the HUD: the target's texture, its first layer. A multisampled
target stays multisampled, the HUD's draws going on into its samples: its
pixels resolved for the pass to read, and the pass drawn into its samples,
which the frame's end resolves (the front end changes a target's samples
only between frames: an attachment made again mid-frame would lose the
view) */
static void stream_panini(void *context, const struct xgpu_stream_panini *record)
{
	struct stream_target *target = target_get(record->target);
	struct xgpu_vulkan_image *into, *was;

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	if (pending_clear.active && pending_clear.color_id == record->target)
		pending_clear_flush(1, 0, 0);
	if (!target || target->depth || target->layers > 1)
		return;
	into = target->multisampled ? target->multisampled : target->image;
	if (stream.preparing)
	{
		/* (made as the map loads, as the game's pipelines are) */
		(void)xgpu_vulkan_post_panini_prepare(target->format, xgpu_vulkan_image_description(into)->samples, 1);
		return;
	}
	xgpu_vulkan_pass_owner(PASS_OWNER_PANINI);
	target_resolve(target);
	target->written++;
	was = target->image;
	if (xgpu_vulkan_post_panini(target->image, into, 0, record->corners, record->projection, target_movable(target)) &&
		into == target->multisampled)
		target->unresolved = 1;
	xgpu_vulkan_pass_owner(NULL);
	target_moved(target, was);
	if (pt_pass_trace.active)
		pt_pass_trace_mark("post_panini", target->image, NULL, sky.category);
	/* (display.frame_generation: the frame before its HUD is this one) */
	xgpu_vulkan_framegen_view_redrawn(target->image);
	/* (the stream's targets again, for what follows) */
	targets_bind();
}

/* ---------- display.ambient_occlusion "world" (docs/world-ao.md)

The structure's distance field's slices (the decoder has checked their
bounds and size) and each window's block, kept by xgpu_vulkan_world_ao.c
for the occlusion set the draws that light by it bind. */

static void stream_world_ao_cascades(void *context, const struct xgpu_stream_world_ao_cascades *record)
{
	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	xgpu_vulkan_world_ao_cascades(record->x, record->y, record->z, record->width, record->height, record->depth,
		record->width && record->size ? host_pointer(record->data) : NULL);
}

static void stream_world_ao_field(void *context, const struct xgpu_stream_world_ao_field *record)
{
	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	xgpu_vulkan_world_ao_field(record->part, record->width, record->height, record->depth, record->z_first,
		record->z_count, record->width && record->size ? host_pointer(record->data) : NULL);
}

static void stream_world_ao_window(void *context, const struct xgpu_stream_world_ao_window *record)
{
	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	xgpu_vulkan_world_ao_window(record->active ? &record->block : NULL);
}

static void stream_world_ao_mesh(void *context, const struct xgpu_stream_world_ao_mesh *record)
{
	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	lights_restart();
	if (record->kind == XGPU_WORLD_AO_MESH_RELEASE)
		xgpu_vulkan_rt_mesh_release(record->id);
	else if (record->kind == XGPU_WORLD_AO_MESH_INDEXED || record->kind == XGPU_WORLD_AO_MESH_SKINNED)
		xgpu_vulkan_rt_mesh_indexed(record->id, record->size ? host_pointer(record->data) : NULL, record->size,
			record->kind == XGPU_WORLD_AO_MESH_SKINNED);
	else if (record->kind == XGPU_WORLD_AO_MESH_SKINNED_PARTS)
		xgpu_vulkan_rt_skinned_parts(record->id, record->size ?
			(const struct xgpu_world_rt_skinned_part *)host_pointer(record->data) : NULL, record->count);
	else if (record->kind == XGPU_WORLD_AO_MESH_POSES)
		xgpu_vulkan_rt_poses(record->size ? host_pointer(record->data) : NULL, record->count);
	else if (record->kind == XGPU_WORLD_AO_MESH_TEXTURES)
		xgpu_vulkan_rt_textures(record->size ? host_pointer(record->data) : NULL, record->count);
	else if (record->kind == XGPU_WORLD_AO_MESH_MATERIALS)
		xgpu_vulkan_rt_material_evals(record->size ? host_pointer(record->data) : NULL, record->count);
	else if (record->kind == XGPU_WORLD_AO_MESH_MATERIAL_FRAME)
		xgpu_vulkan_rt_material_frame(record->size ? host_pointer(record->data) : NULL, record->count);
	else if (record->kind == XGPU_WORLD_AO_MESH_INSTANCE_COLOURS)
		xgpu_vulkan_rt_instance_colours(record->size ? host_pointer(record->data) : NULL, record->count);
	else if (record->kind == XGPU_WORLD_AO_MESH_INSTANCE_MOVES)
		xgpu_vulkan_rt_instance_moves(record->size ? host_pointer(record->data) : NULL, record->count);
	else if (record->kind == XGPU_WORLD_AO_MESH_GLOWS)
		xgpu_vulkan_rt_glows(record->size ? host_pointer(record->data) : NULL, record->count);
	else if (record->kind == XGPU_WORLD_AO_MESH_INSTANCE_FACTS)
		xgpu_vulkan_rt_instance_facts(record->size ? host_pointer(record->data) : NULL, record->count);
	else if (record->kind == XGPU_WORLD_AO_MESH_TEXTURE_FACTS)
		xgpu_vulkan_rt_texture_facts(record->size ? host_pointer(record->data) : NULL, record->count);
	else if (record->kind == XGPU_WORLD_AO_MESH_WATER_WAKES)
		xgpu_vulkan_lt2_reflect_water_wakes(record->size ? host_pointer(record->data) : NULL, record->count);
	else if (record->kind == XGPU_WORLD_AO_MESH_WEATHER)
		xgpu_vulkan_lt2_weather_set(record->size ? host_pointer(record->data) : NULL);
	else if (record->kind == XGPU_WORLD_AO_MESH_BLASTS)
		xgpu_vulkan_lt2_blasts_set(record->size ? host_pointer(record->data) : NULL, record->count);
	else if (record->kind == XGPU_WORLD_AO_MESH_VOL_EFFECTS)
		xgpu_vulkan_lt2_vol_effects_set(record->size ? host_pointer(record->data) : NULL, record->count);
	else if (record->kind == XGPU_WORLD_AO_MESH_CLUSTER_PVS)
		pt_cluster_pvs_receive(record->size ? host_pointer(record->data) : NULL, record->size);
	else if (record->kind == XGPU_WORLD_AO_MESH_SKY_ATMO)
		xgpu_vulkan_lt_sky_atmo_set(record->size ? host_pointer(record->data) : NULL);
	else if (record->kind == XGPU_WORLD_AO_MESH_BLOOD_DECALS)
		xgpu_vulkan_lt2_blood_decals_set(record->size ? host_pointer(record->data) : NULL, record->count);
	else if (record->kind == XGPU_WORLD_AO_MESH_SIM_AGENTS)
		xgpu_vulkan_sim_world_set(record->size ?
			(const struct xgpu_world_rt_sim_agent *)host_pointer(record->data) : NULL, record->count);
	else
	{
		if (record->id == 0 && record->count == 0)
		{
			prepass.prev_world_camera_valid = 0;
			prepass.fp_prev_camera_valid = 0;
			prepass.structure_mesh = 0u;
			xgpu_vulkan_lt2_reflect_water_wakes(NULL, 0);
			xgpu_vulkan_lt2_weather_set(NULL);
			xgpu_vulkan_lt2_blasts_set(NULL, 0);
			xgpu_vulkan_lt2_vol_effects_set(NULL, 0);
			xgpu_vulkan_lt_sky_atmo_set(NULL);
			xgpu_vulkan_lt2_blood_decals_set(NULL, 0);
			xgpu_vulkan_sim_world_clear();
			if (record->kind == XGPU_WORLD_AO_MESH_TRIANGLES)
				pt_cluster_pvs_reset();
		}
		xgpu_vulkan_rt_mesh(record->id, record->count, record->size ? host_pointer(record->data) : NULL);
	}
}

static void stream_world_ao_instances(void *context, const struct xgpu_stream_world_ao_instances *record)
{
	static const float identity[3][4] = {
		{ 1.0f, 0.0f, 0.0f, 0.0f },
		{ 0.0f, 1.0f, 0.0f, 0.0f },
		{ 0.0f, 0.0f, 1.0f, 0.0f }
	};
	const struct xgpu_world_ao_instance *insts = record->size ? host_pointer(record->data) : NULL;
	uint32_t i, found = 0u;

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	lights_restart();
	if (insts)
	{
		for (i = 0; i < record->count; i++)
		{
			if (insts[i].kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE &&
				!(insts[i].pad & XGPU_WORLD_AO_INSTANCE_GLASS) &&
				insts[i].mesh > 0u && insts[i].mesh < XGPU_STREAM_WORLD_AO_MESHES &&
				!memcmp(insts[i].transform, identity, sizeof(identity)))
			{
				found = insts[i].mesh;
				break;
			}
		}
	}
	prepass.structure_mesh = found;
	xgpu_vulkan_rt_instances(insts, record->count);
}

static void stream_world_rt_keyframes(void *context, const struct xgpu_stream_world_rt_keyframes *record)
{
	const unsigned char *payload;
	const struct xgpu_world_rt_keyframe_header *headers;
	const struct xgpu_world_rt_trs *trs;

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	lights_restart();
	if (!record->count || !record->size)
		return;
	payload = host_pointer(record->data);
	headers = (const struct xgpu_world_rt_keyframe_header *)payload;
	trs = record->trs_count ? (const struct xgpu_world_rt_trs *)(payload +
		(size_t)record->count * sizeof(*headers)) : NULL;
	xgpu_vulkan_rt_keyframes(headers, record->count, trs, record->trs_count);
}

static void stream_photo_mode(void *context, const struct xgpu_stream_photo_mode *record)
{
	(void)context;
	xgpu_vulkan_lt2_photo_mode(record->active, record->sample_index, record->bounces, record->flags);
}

/* ---------- display.temporal_aa's motion (xgpu_stream.h's MOTION)

A window's objects draw their motion beside their colour: the targets' pass
has the objects' image as its second attachment (xgpu_vulkan_set_motion_
target), each draw that writes depth and blends nothing with its
pipeline's variant whose shaders write it (xgpu_spirv_options' motion: its
vertex program run again on the previous frame's registers, uploaded with
this frame's), the others through it, writing none. The window whole, its
motion is resolved over its corners (tools/vulkan_post_shaders.py's
MOTION_RESOLVE_SOURCE): an object's where its depth is still the pixel's
(nothing drew over it since), the camera's from the depth elsewhere (the
level, the sky, whatever drew over an object). debug.motion_vectors then
draws it over the view (MOTION_VIEW_SOURCE). With multisampling, or views
(VR's eyes), no motion is drawn: the objects' attachment is the target's
own image's, one sample, one layer. */

/* the variants' tables, made once (0: none can be) */
static int motion_tables(void)
{
	if (motion.entries)
		return 1;
	motion.entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*motion.entries));
	motion.definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*motion.definitions));
	if (motion.entries && motion.definitions)
		return 1;
	free(motion.entries);
	free(motion.definitions);
	motion.entries = NULL;
	motion.definitions = NULL;
	return 0;
}

/* whether a pipeline's draws write the motion: opaque (depth tested and
written, nothing blended, in the fixed function or the shader) and of no
views */
static int motion_writer(const struct xgpu_stream_pipeline_define *definition)
{
	const struct xgpu_stream_pipeline_key *key = &definition->key;

	return key->depth_test && key->depth_write && !key->blend && key->color_mask && !key->pixel.source_blend &&
		key->views <= 1 && !key->pixel.vr_effect && !XGPU_HDR_SHADER_BLENDS(key->pixel.hdr);
}

static struct xgpu_vulkan_image *motion_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height)
{
	struct xgpu_vulkan_image_description description;

	if (image && xgpu_vulkan_image_description(image)->width == width &&
		xgpu_vulkan_image_description(image)->height == height)
		return image;
	xgpu_vulkan_image_destroy(image);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
	description.width = width;
	description.height = height;
	description.depth_or_layers = 1;
	description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

/* 1x1 RGBA32F zero image bound as objects_texture in XGPU_MOTION_RESOLVE when
no draw wrote motion.drawn (avoids clearing 132 MB 4K RGBA32F on frames where
all opaque models/FP weapons were skipped in Pass 2) */
static struct xgpu_vulkan_image *motion_zero_image(void)
{
	static const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

	if (!motion.zero)
	{
		struct xgpu_vulkan_image_description description;

		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA32F;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = description.depth_or_layers = description.levels = 1;
		motion.zero = xgpu_vulkan_image_create(&description);
		if (motion.zero)
			xgpu_vulkan_image_upload(motion.zero, 0, 0, 0, 0, 0, 1, 1, 1, zero, sizeof(zero), sizeof(zero));
	}
	return motion.zero;
}

/* flush the deferred motion.drawn clear and bind it as the extra motion
attachment on the first unskipped motion-writing draw */
static int motion_drawn_flush(void)
{
	static const float none[4];
	int32_t whole[1][4];

	if (!motion.drawn_dirty)
		return 1;
	if (!motion.drawn_target_image || !motion.drawn_width || !motion.drawn_height)
		return 0;
	xgpu_vulkan_pass_owner(PASS_OWNER_MOTION);
	motion.drawn = motion_image(motion.drawn, XGPU_VULKAN_FORMAT_RGBA32F, motion.drawn_width, motion.drawn_height);
	if (!motion.drawn)
	{
		xgpu_vulkan_pass_owner(NULL);
		return 0;
	}
	coalesced_draw_flush();
	if (pt_pass_trace.active)
		pt_pass_trace_mark("pre_motion_drawn", stream.bound_color, stream.bound_depth, sky.category);
	stream.bound_mode = -1;
	/* (nothing drawn: alpha 0) */
	xgpu_vulkan_set_target_views(motion.drawn, NULL, 0, 1);
	whole[0][0] = whole[0][1] = 0;
	whole[0][2] = (int32_t)motion.drawn_width;
	whole[0][3] = (int32_t)motion.drawn_height;
	xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS, none,
		1.0f, 0);
	if (pt_pass_trace.active)
		pt_pass_trace_mark("motion_drawn_clear", motion.drawn, NULL, sky.category);
	xgpu_vulkan_pass_owner(NULL);
	xgpu_vulkan_set_motion_target(motion.drawn, motion.drawn_target_image);
	motion.drawn_dirty = 0;
	motion.drawn_written = 1;
	targets_bind();
	return 1;
}

/* the passes' shaders and sampler (0 if they cannot be made) */
static int motion_passes(void)
{
	struct xgpu_vulkan_sampler_description sampler;

	if (motion.failed)
		return 0;
	if (!motion.vertex)
		motion.vertex = xgpu_vulkan_shader(xgpu_vulkan_post_vertex.words, xgpu_vulkan_post_vertex.count);
	if (!motion.resolve)
		motion.resolve = xgpu_vulkan_shader(xgpu_vulkan_post_programs[XGPU_VULKAN_POST_MOTION_RESOLVE].words,
			xgpu_vulkan_post_programs[XGPU_VULKAN_POST_MOTION_RESOLVE].count);
	if (!motion.view)
		motion.view = xgpu_vulkan_shader(xgpu_vulkan_post_programs[XGPU_VULKAN_POST_MOTION_VIEW].words,
			xgpu_vulkan_post_programs[XGPU_VULKAN_POST_MOTION_VIEW].count);
	if (!motion.sampler)
	{
		memset(&sampler, 0, sizeof(sampler));
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
		sampler.mip = XGPU_VULKAN_MIP_NONE;
		sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
		sampler.anisotropy = 1;
		motion.sampler = xgpu_vulkan_sampler(&sampler);
	}
	if (motion.vertex && motion.resolve && motion.view && motion.sampler)
		return 1;
	host_logf(HOST_LOG_WARN, "vulkan: display.temporal_aa's motion passes cannot be made: no motion is found");
	motion.failed = 1;
	return 0;
}

/* a pass's triangle over the rectangle into an image, sampling up to five */
static void motion_pass_draw(VkShaderModule pixel_shader, struct xgpu_vulkan_image *into, uint8_t color_mask,
	const int32_t rectangle[4], struct xgpu_vulkan_image *image0, struct xgpu_vulkan_image *image1,
	struct xgpu_vulkan_image *image2, struct xgpu_vulkan_image *image3, struct xgpu_vulkan_image *image4,
	const struct xgpu_vulkan_post_uniforms *uniforms)
{
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	struct xgpu_vulkan_image *images[5] = { image0, image1, image2, image3, image4 };
	void *bytes;
	int stage;

	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.vertex_shader = motion.vertex;
	pipeline.pixel_shader = pixel_shader;
	pipeline.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	pipeline.color_mask = color_mask;
	pipeline.color_format = xgpu_vulkan_image_description(into)->format;
	pipeline.samples = 1;
	memset(&draw, 0, sizeof(draw));
	draw.pipeline = xgpu_vulkan_pipeline(&pipeline);
	if (!draw.pipeline)
		return;
	for (stage = 0; stage < 5; stage++)
	{
		draw.textures[stage].image = images[stage];
		draw.textures[stage].kind = XGPU_VULKAN_IMAGE_2D;
		draw.textures[stage].sampler = motion.sampler;
	}
	/* (the draw set's constants' range, which the uniforms' share) */
	bytes = stream_upload(192 * 16, 256, &draw.uniforms);
	if (!bytes)
		return;
	memset(bytes, 0, 192 * 16);
	memcpy(bytes, uniforms, sizeof(*uniforms));
	draw.constants = draw.uniforms;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.viewport[0] = dynamic.scissor[0] = rectangle[0];
	dynamic.viewport[1] = dynamic.scissor[1] = rectangle[1];
	dynamic.viewport[2] = dynamic.scissor[2] = rectangle[2] - rectangle[0];
	dynamic.viewport[3] = dynamic.scissor[3] = rectangle[3] - rectangle[1];
	dynamic.depth_range[1] = 1.0f;
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	coalesced_draw_flush();
	stream.bound_mode = -1;
	xgpu_vulkan_set_target_views(into, NULL, 0, 1);
	xgpu_vulkan_draw(&draw);
}

/* corners (left, top, right, bottom) inside a target's pixels; 0 if
nothing is left */
static int motion_rectangle(const struct stream_target *target, const int32_t corners[4], int32_t rectangle[4])
{
	int axis;

	for (axis = 0; axis < 2; axis++)
	{
		int32_t size = (int32_t)(axis ? target->height : target->width);

		rectangle[axis] = corners[axis] < 0 ? 0 : corners[axis] > size ? size : corners[axis];
		rectangle[axis + 2] = corners[axis + 2] < rectangle[axis] ? rectangle[axis] :
			corners[axis + 2] > size ? size : corners[axis + 2];
	}
	return rectangle[2] > rectangle[0] && rectangle[3] > rectangle[1];
}

/* display.render_scale's view stretched (MOTION's _UPSCALE, technique 0: no
upscaler, nor any motion) over the destination's rectangle: its pixels
resolved where it is multisampled, then nearest by whole multiples and
linear, as a smaller frame is presented (xgpu_vulkan_image_stretch) */
static void view_stretch(const struct xgpu_stream_motion *record)
{
	struct stream_target *target = target_get(record->target), *destination = target_get(record->pad);
	struct xgpu_temporal_pass pass;
	int32_t from[4], to[4];

	memcpy(&pass, &record->pass, sizeof(pass));
	if (stream.preparing || !target || target->depth || target->layers > 1 || !destination || destination->depth ||
		destination->samples > 1 || target->format != destination->format ||
		!motion_rectangle(target, pass.corners, from) || !motion_rectangle(destination, pass.destination, to))
		return;
	xgpu_vulkan_pass_owner(PASS_OWNER_VIEW_STRETCH);
	target_resolve(target);
	destination->written++;
	destination->pt_linear = target->pt_linear;
	xgpu_vulkan_image_stretch(target->image, from, destination->image, to);
	xgpu_vulkan_pass_owner(NULL);
	if (pt_pass_trace.active)
		pt_pass_trace_mark("view_stretch", destination->image, NULL, sky.category);
	targets_bind();
}

static void stream_motion(void *context, const struct xgpu_stream_motion *record)
{
	struct stream_target *target = target_get(record->target);
	struct xgpu_temporal_pass upscale;

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	/* (display.render_scale's stretch: no motion's) */
	memcpy(&upscale, &record->pass, sizeof(upscale));
	if (record->phase == XGPU_MOTION_UPSCALE && upscale.technique == 0)
	{
		view_stretch(record);
		return;
	}
	/* (the upscaled view whole, its lens flares over its tone map:
	display.frame_generation's frame before its HUD is this one) */
	if (record->phase == XGPU_MOTION_NONE && record->pad == XGPU_MOTION_NONE_VIEW_DRAWN)
	{
		pt_deferred_flush();
		if (pending_clear.active)
			pending_clear_flush(1, 1, 0);
		if (!stream.preparing && target && !target->depth && !target->multisampled)
		{
			/* Fallback for SDR (when stream_tone_map did not run): apply PT sun flare / RT weather / blasts once. */
			xgpu_vulkan_lt2_air_async_kick();
			if ((xgpu_vulkan_pt_on() || (xgpu_vulkan_lt2_on() &&
				(xgpu_vulkan_lt2_weather_kind() != 0 || xgpu_vulkan_lt2_blasts_get(NULL) > 0u))) &&
				stream.samples <= 1 && stream.views <= 1)
			{
				const struct xgpu_vulkan_image_description *desc = xgpu_vulkan_image_description(target->image);
				int32_t full_rect[4] = { 0, 0, (int32_t)desc->width, (int32_t)desc->height };
				if (xgpu_vulkan_image_storage(target->image))
					xgpu_vulkan_lt2_sun_flare(target->image, full_rect);
				else
				{
					struct xgpu_vulkan_image *scratch = traced_screen(desc);
					if (scratch)
					{
						xgpu_vulkan_image_copy_rectangle(target->image, 0, scratch, full_rect);
						if (xgpu_vulkan_lt2_sun_flare(scratch, full_rect))
							xgpu_vulkan_image_copy_rectangle(scratch, 0, target->image, full_rect);
					}
				}
				xgpu_vulkan_dlss_rr_flush_linear(target->image);
				targets_bind();
			}
			xgpu_vulkan_framegen_view_redrawn(target->image);
		}
		stream.pt_linear_3d = 0;
		if (target)
			target->pt_linear = 0;
		return;
	}
	/* (the previous frame's registers this frame's, from the first: the
	game sets some of them once) */
	if (!motion.on)
	{
		memcpy(stream.constants[XGPU_STREAM_PREVIOUS_CONSTANTS], stream.constants[0],
			XGPU_STREAM_PREVIOUS_CONSTANTS * sizeof(stream.constants[0]));
		stream.constants_both_uploaded = 0;
	}
	motion.on = 1;
	if (stream.preparing)
	{
		/* (the objects' draws' variants that write their motion, or draw
		through it, made with the map's other pipelines: draw_pipeline; and
		display.temporal_aa "fsr"'s passes and motion resolve pipelines) */
		motion.preparing = record->phase == XGPU_MOTION_OBJECTS_BEGIN;
		if (record->phase == XGPU_MOTION_RESOLVE)
		{
			if (stream.capabilities.temporal_fsr)
				xgpu_vulkan_fsr_prepare();
			if (motion_passes())
			{
				struct xgpu_vulkan_pipeline_description mp;
				VkShaderModule resolve_lt2;

				memset(&mp, 0, sizeof(mp));
				mp.vertex_shader = motion.vertex;
				mp.pixel_shader = motion.resolve;
				mp.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
				mp.color_mask = 15;
				mp.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
				mp.samples = 1;
				(void)xgpu_vulkan_pipeline_prepare(&mp);
				if (xgpu_vulkan_lt_mode())
				{
					resolve_lt2 = motion_resolve_lt2_shader();
					if (resolve_lt2 != VK_NULL_HANDLE)
					{
						mp.pixel_shader = resolve_lt2;
						(void)xgpu_vulkan_pipeline_prepare(&mp);
					}
				}
			}
		}
		return;
	}
	if (record->phase == XGPU_MOTION_OBJECTS_BEGIN)
	{
		if (!target || target->depth || target->samples > 1 || !motion_tables())
			return;
		xgpu_vulkan_set_motion_target(NULL, NULL);
		motion.objects = 1;
		motion.drawn_dirty = 1;
		motion.drawn_written = 0;
		motion.drawn_target_image = target->image;
		motion.drawn_width = target->width;
		motion.drawn_height = target->height;
		return;
	}
	if (record->phase == XGPU_MOTION_OBJECTS_END || record->phase == XGPU_MOTION_NONE)
	{
		motion.objects = 0;
		motion.drawn_dirty = 0;
		motion.drawn_target_image = NULL;
		if (record->phase == XGPU_MOTION_NONE)
			motion.drawn_written = 0;
		xgpu_vulkan_set_motion_target(NULL, NULL);
		return;
	}
	if (record->phase == XGPU_MOTION_RESOLVE)
	{
		struct stream_target *depth = target_get(stream.depth);
		struct xgpu_vulkan_image *objects_image;
		struct xgpu_vulkan_post_uniforms uniforms;
		int32_t rectangle[4];
		int axis;

		pt_deferred_flush();
		if (pending_clear.active)
			pending_clear_flush(1, 1, 0);
		decal_compose_again();
		if (pt_pass_trace.active)
			pt_pass_trace_mark("pre_motion_resolve", stream.bound_color, stream.bound_depth, sky.category);
		motion.objects = 0;
		motion.drawn_dirty = 0;
		motion.drawn_target_image = NULL;
		xgpu_vulkan_set_motion_target(NULL, NULL);
		/* (the technique's history begun again: milestone 2's) */
		motion.reset = record->pass.motion[3] == 0.0f;
		memcpy(motion.reproject, record->pass.reproject, sizeof(motion.reproject));
		motion.jitter[0] = record->pass.jitter[0];
		motion.jitter[1] = record->pass.jitter[1];
		if (!target || target->depth || target->samples > 1 || !depth || !depth->depth || depth->samples > 1 ||
			!motion_passes())
		{
			motion.drawn_written = 0;
			return;
		}
		if (motion.drawn_written)
		{
			if (!motion.drawn || xgpu_vulkan_image_description(motion.drawn)->width != target->width ||
				xgpu_vulkan_image_description(motion.drawn)->height != target->height)
			{
				motion.drawn_written = 0;
				return;
			}
			objects_image = motion.drawn;
		}
		else
		{
			objects_image = motion_zero_image();
			if (!objects_image)
				return;
		}
		for (axis = 0; axis < 2; axis++)
		{
			int32_t size = (int32_t)(axis ? target->height : target->width);
			const int32_t *corners = record->pass.corners;

			rectangle[axis] = corners[axis] < 0 ? 0 : corners[axis] > size ? size : corners[axis];
			rectangle[axis + 2] = corners[axis + 2] < rectangle[axis] ? rectangle[axis] :
				corners[axis + 2] > size ? size : corners[axis + 2];
		}
		if (rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
		{
			motion.drawn_written = 0;
			return;
		}
		xgpu_vulkan_pass_owner(PASS_OWNER_MOTION);
		motion.motion = motion_image(motion.motion, XGPU_VULKAN_FORMAT_RGBA16F, target->width, target->height);
		if (motion.motion)
		{
			memset(&uniforms, 0, sizeof(uniforms));
			uniforms.metrics[0] = 1.0f / (float)target->width;
			uniforms.metrics[1] = 1.0f / (float)target->height;
			uniforms.metrics[2] = (float)target->width;
			uniforms.metrics[3] = (float)target->height;
			uniforms.window[0] = (float)record->pass.corners[0];
			uniforms.window[1] = (float)record->pass.corners[1];
			uniforms.window[2] = (float)(record->pass.corners[2] - record->pass.corners[0]);
			uniforms.window[3] = (float)(record->pass.corners[3] - record->pass.corners[1]);
			memcpy(uniforms.reproject, record->pass.reproject, sizeof(uniforms.reproject));
			memcpy(uniforms.motion, record->pass.motion, sizeof(uniforms.motion));
			uniforms.motion[2] = XGPU_VULKAN_REVERSED_DEPTH ? 1.0f : 0.0f;
			target_resolve(depth);
			{
				VkShaderModule resolve_lt2 = VK_NULL_HANDLE;
				struct xgpu_vulkan_image *resolve_prepass_depth =
					prepass.direct_depth && !prepass.motion_depth_snapshotted ? depth->image : prepass.depth;

				if (material.models_motion_skipped && prepass.inputs && prepass.guides && resolve_prepass_depth &&
					xgpu_vulkan_image_description(prepass.inputs)->width == target->width &&
					xgpu_vulkan_image_description(prepass.inputs)->height == target->height &&
					xgpu_vulkan_image_description(prepass.guides)->width == target->width &&
					xgpu_vulkan_image_description(prepass.guides)->height == target->height &&
					xgpu_vulkan_image_description(resolve_prepass_depth)->width == target->width &&
					xgpu_vulkan_image_description(resolve_prepass_depth)->height == target->height)
					resolve_lt2 = motion_resolve_lt2_shader();
				if (resolve_lt2 != VK_NULL_HANDLE)
					motion_pass_draw(resolve_lt2, motion.motion, 15, rectangle, objects_image, depth->image,
						prepass.inputs, prepass.guides, resolve_prepass_depth, &uniforms);
				else
					motion_pass_draw(motion.resolve, motion.motion, 15, rectangle, objects_image, depth->image,
						NULL, NULL, NULL, &uniforms);
			}
			material.models_motion_skipped = 0;
			/* (debug.motion_vectors: drawn over the view) */
			if (record->pass.jitter[2] != 0.0f)
			{
				target->written++;
				motion_pass_draw(motion.view, target->image, 7, rectangle, motion.motion, NULL,
					NULL, NULL, NULL, &uniforms);
			}
		}
		motion.drawn_written = 0;
		if (pt_pass_trace.active)
			pt_pass_trace_mark("motion_resolve", motion.motion, NULL, sky.category);
		xgpu_vulkan_pass_owner(NULL);
		targets_bind();
		return;
	}
	/* (display.temporal_aa "fsr": the window's opaque colour, for the
	reactive mask: xgpu_vulkan_fsr.c) */
	if (record->phase == XGPU_MOTION_OPAQUE)
	{
		int32_t rectangle[4];

		pt_deferred_flush();
		if (pending_clear.active)
			pending_clear_flush(1, 1, 0);
		if (!target || target->depth || target->samples > 1 || !motion_rectangle(target, record->pass.corners, rectangle))
			return;
		xgpu_vulkan_fsr_opaque((int)record->pass.motion[0], target->image, rectangle);
		if (pt_pass_trace.active)
			pt_pass_trace_mark("motion_opaque", target->image, NULL, sky.category);
		targets_bind();
		return;
	}
	if (record->phase == XGPU_MOTION_UPSCALE)
	{
		struct xgpu_temporal_pass pass;
		struct xgpu_vulkan_fsr_frame frame;
		struct stream_target *depth, *dest_depth, *destination = target_get(record->pad);

		pt_deferred_flush();
		if (pending_clear.active)
			pending_clear_flush(1, 1, 0);
		decal_compose_again();
		memcpy(&pass, &record->pass, sizeof(pass));
		depth = target_get(pass.depth);
		if (!target || target->depth || target->samples > 1 || !destination || destination->depth ||
			destination->samples > 1 || !depth || !depth->depth || depth->samples > 1 || !motion.motion ||
			xgpu_vulkan_image_description(motion.motion)->width != target->width ||
			xgpu_vulkan_image_description(motion.motion)->height != target->height)
			return;
		memset(&frame, 0, sizeof(frame));
		frame.color = target->image;
		frame.depth = depth->image;
		frame.motion = motion.motion;
		frame.destination = destination->image;
		if (!motion_rectangle(target, pass.corners, frame.source) ||
			!motion_rectangle(destination, pass.destination, frame.destination_rectangle))
			return;
		frame.jitter[0] = pass.jitter[0];
		frame.jitter[1] = pass.jitter[1];
		frame.near_plane = pass.camera[0];
		frame.far_plane = pass.camera[1];
		frame.field_of_view = pass.camera[2];
		frame.meters = pass.camera[3];
		frame.reset = pass.reset != 0 || motion.reset;
		frame.hdr = pass.hdr != 0;
		frame.sharpness = pass.sharpness > 0.0f ? pass.sharpness : 0.0f;
		destination->written++;
		/* (the technique: 2 NVIDIA DLSS, else AMD FSR) */
		xgpu_vulkan_lt2_upscaler_seen();
		/* Overlap volumetric air RT queries on vk.async_queue with DLSS-RR or FSR 4. */
		xgpu_vulkan_lt2_air_async_kick();
		{
			int upscale_rc = 0;

			if (pass.technique == 2)
				upscale_rc = xgpu_vulkan_dlss_upscale((int)pass.window, &frame);
			else
				(void)xgpu_vulkan_fsr_upscale((int)pass.window, &frame);
			if (((pass.technique == 2 && upscale_rc == 2) ||
				(pass.technique != 2 && target->pt_linear && pass.hdr)) &&
				destination->format == XGPU_VULKAN_FORMAT_RGBA16F)
			{
				destination->pt_linear = 1;
				stream.pt_linear_3d = 1;
			}
			else
			{
				destination->pt_linear = 0;
				stream.pt_linear_3d = 0;
			}
		}
		/* (display.frame_generation: the view's depth, motion and camera,
		and the back buffer before the HUD, xgpu_vulkan_framegen.c) */
		{
			struct xgpu_vulkan_framegen_view view;

			memset(&view, 0, sizeof(view));
			view.depth = frame.depth;
			view.motion = frame.motion;
			view.destination = frame.destination;
			memcpy(view.source, frame.source, sizeof(view.source));
			memcpy(view.destination_rectangle, frame.destination_rectangle, sizeof(view.destination_rectangle));
			view.near_plane = frame.near_plane;
			view.far_plane = frame.far_plane;
			view.field_of_view = frame.field_of_view;
			memcpy(view.reproject, motion.reproject, sizeof(view.reproject));
			view.jitter[0] = frame.jitter[0];
			view.jitter[1] = frame.jitter[1];
			view.reset = frame.reset;
			xgpu_vulkan_framegen_view(&view);
		}
		dest_depth = pass.destination_depth ? target_get(pass.destination_depth) : NULL;
		if (dest_depth && dest_depth->depth && dest_depth->samples <= 1 && dest_depth != depth)
		{
			if (depth_upsample_make(depth->image, dest_depth->image, frame.source, frame.destination_rectangle,
				frame.jitter, stream.first_person_depth == pass.depth))
			{
				float sx = (float)(frame.destination_rectangle[2] - frame.destination_rectangle[0]) /
					(float)(frame.source[2] - frame.source[0]);
				float sy = (float)(frame.destination_rectangle[3] - frame.destination_rectangle[1]) /
					(float)(frame.source[3] - frame.source[1]);

				dest_depth->depth_writes++;
				dest_depth->stencil_clears++;
				dest_depth->depth_cleared = NULL;
				dest_depth->depth_upsample_scale = sx > sy ? sx : sy;
				if (stream.first_person_depth == pass.depth)
					stream.first_person_depth = pass.destination_depth;
			}
		}
		if (stream.color == record->target)
			stream.color = record->pad;
		if (material.away && material.away_color == record->target)
			material.away_color = record->pad;
		if (dest_depth && dest_depth != depth && stream.depth == pass.depth)
			stream.depth = pass.destination_depth;
		memcpy(glass.corners, pass.destination, sizeof(glass.corners));
		stream.dynamic.viewport[0] = stream.dynamic.scissor[0] = frame.destination_rectangle[0];
		stream.dynamic.viewport[1] = stream.dynamic.scissor[1] = frame.destination_rectangle[1];
		stream.dynamic.viewport[2] = stream.dynamic.scissor[2] = frame.destination_rectangle[2] -
			frame.destination_rectangle[0];
		stream.dynamic.viewport[3] = stream.dynamic.scissor[3] = frame.destination_rectangle[3] -
			frame.destination_rectangle[1];
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_VR;
		stream.uniforms_dirty = 1;
		stream.effect_valid = 0;
		motion.jitter[0] = motion.jitter[1] = 0.0f;
		if (pass.technique == 2)
		{
			xgpu_vulkan_lt2_reflect_post_rr(pass.jitter, (uint32_t)(frame.source[2] - frame.source[0]),
				(uint32_t)(frame.source[3] - frame.source[1]));
			xgpu_vulkan_lt2_volume_set_corners(frame.destination_rectangle);
		}
		targets_bind();
	}
}

/* ---------- display.ambient_occlusion "world" found once a pixel

xgpu_stream.h's WORLD_AO_PREPASS: the window's opaque surfaces drawn first
as their twins (prepass_draw) into the pre-pass's inputs and depth, the
others skipped, the clears and the game's targets with them; then the
occlusion found from them at each 2x2 block's nearest pixel (or each
pixel's: the pass's camera[3].w), one draw of xgpu_spirv_world_ao_pass's
shaders, which the surfaces then read and upsample (the occlusion set's
pixels: xgpu_vulkan_world_ao_set_pixels) until the window is done. The
pass's pipeline is made as a map's are (prepass_prepare);
a twin's on the compilers, never waited for, its shaders a few a frame as
first drawn: until they are, its pixels have no inputs (an occlusion of
1). */

_Static_assert(XGPU_STREAM_FORMAT_WORLD_AO_INPUTS == XGPU_FORMAT_WORLD_AO_INPUTS &&
	XGPU_STREAM_WORLD_AO_SAMPLED == (XGPU_AMBIENT_OCCLUSION_WORLD | XGPU_AMBIENT_OCCLUSION_WORLD_SAMPLED) &&
	XGPU_STREAM_WORLD_AO_INPUTS == (XGPU_AMBIENT_OCCLUSION_WORLD | XGPU_AMBIENT_OCCLUSION_WORLD_INPUTS),
	"the pre-pass's twins (xgpu_stream.h)");

/* the passes' shaders and pipelines' descriptions; 0 if they cannot be made */
static int prepass_shaders(void)
{
	struct xgpu_spirv_options options;
	struct xgpu_spirv_module module;
	int index;

	if (prepass.failed)
		return 0;
	if (prepass.shaders[0] && prepass.shaders[1])
		return 1;
	memset(&options, 0, sizeof(options));
	options.subgroups = stream.capabilities.subgroups;
	options.reversed_depth = XGPU_VULKAN_REVERSED_DEPTH;
	for (index = 0; index < 2; index++)
	{
		if (prepass.shaders[index])
			continue;
		if (!xgpu_spirv_world_ao_pass(index, &options, &module))
			break;
		shader_dump(index == XGPU_SPIRV_WORLD_AO_VERTEX ? "world_ao_vertex" : "world_ao_occlusion", &module);
		prepass.shaders[index] = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
		if (!prepass.shaders[index])
			break;
	}
	if (!prepass.sampler)
	{
		struct xgpu_vulkan_sampler_description sampler;

		memset(&sampler, 0, sizeof(sampler));
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
		sampler.mip = XGPU_VULKAN_MIP_NONE;
		sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
		sampler.anisotropy = 1;
		prepass.sampler = xgpu_vulkan_sampler(&sampler);
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_LINEAR;
		prepass.linear = xgpu_vulkan_sampler(&sampler);
	}
	if (index < 2 || !prepass.sampler || !prepass.linear)
	{
		host_logf(HOST_LOG_WARN, "vulkan: display.ambient_occlusion \"world\"'s pass cannot be made: its surfaces read 1");
		prepass.failed = 1;
		return 0;
	}
	memset(&prepass.pass, 0, sizeof(prepass.pass));
	prepass.pass.vertex_shader = prepass.shaders[XGPU_SPIRV_WORLD_AO_VERTEX];
	prepass.pass.pixel_shader = prepass.shaders[XGPU_SPIRV_WORLD_AO_OCCLUSION];
	prepass.pass.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	prepass.pass.color_mask = 15;
	prepass.pass.color_format = XGPU_VULKAN_FORMAT_RGBA32F;
	prepass.pass.samples = 1;
	/* (and with ray queries, where the device has them) */
	if (stream.capabilities.ray_queries && !prepass.rays_shader)
	{
		options.ray_queries = TRUE;
		if (xgpu_spirv_world_ao_pass(XGPU_SPIRV_WORLD_AO_OCCLUSION, &options, &module))
		{
			shader_dump("world_ao_rays", &module);
			prepass.rays_shader = xgpu_vulkan_shader(module.words, module.count);
			free(module.words);
		}
		if (!prepass.rays_shader)
			host_logf(HOST_LOG_WARN, "vulkan: display.ambient_occlusion \"ray_traced\"'s pass cannot be made: drawn as "
				"\"world\"");
		stream.capabilities.ray_queries = prepass.rays_shader != VK_NULL_HANDLE;
	}
	prepass.rays = prepass.pass;
	prepass.rays.pixel_shader = prepass.rays_shader;
	/* (the rays' filter; without it the surfaces read the rays' texels as
	they are) */
	if (prepass.rays_shader && !prepass.filter_shader)
	{
		options.ray_queries = FALSE;
		if (xgpu_spirv_world_ao_pass(XGPU_SPIRV_WORLD_AO_FILTER, &options, &module))
		{
			shader_dump("world_ao_filter", &module);
			prepass.filter_shader = xgpu_vulkan_shader(module.words, module.count);
			free(module.words);
		}
	}
	prepass.filter = prepass.pass;
	prepass.filter.pixel_shader = prepass.filter_shader;
	return 1;
}

static void prepass_prepare(void)
{
	if (xgpu_vulkan_lt_mode() || !prepass_shaders())
		return;
	(void)xgpu_vulkan_pipeline_prepare(&prepass.pass);
	if (prepass.rays_shader)
		(void)xgpu_vulkan_pipeline_prepare(&prepass.rays);
	if (prepass.filter_shader)
		(void)xgpu_vulkan_pipeline_prepare(&prepass.filter);
}

static struct xgpu_vulkan_image *prepass_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height, int storage)
{
	struct xgpu_vulkan_image_description description;
	int want_storage = (format != XGPU_VULKAN_FORMAT_D24S8 && storage) ? 1 : 0;

	if (image && xgpu_vulkan_image_description(image)->width == width &&
		xgpu_vulkan_image_description(image)->height == height &&
		xgpu_vulkan_image_description(image)->format == format &&
		(xgpu_vulkan_image_storage(image) != 0) == want_storage)
		return image;
	xgpu_vulkan_image_destroy(image);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET |
		(want_storage ? XGPU_VULKAN_USAGE_COMPUTE : 0);
	description.width = width;
	description.height = height;
	description.depth_or_layers = 1;
	description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

static void prepass_release_image(struct xgpu_vulkan_image **image)
{
	xgpu_vulkan_image_destroy(*image);
	*image = NULL;
}

/* the twins' definitions and entries, made once (0: none can be) */
static int prepass_tables(void)
{
	if (prepass.definitions)
		return 1;
	prepass.definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*prepass.definitions));
	prepass.entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*prepass.entries));
	if (prepass.definitions && prepass.entries)
		return 1;
	free(prepass.definitions);
	free(prepass.entries);
	prepass.definitions = NULL;
	prepass.entries = NULL;
	return 0;
}

/* an occluder's twin (xgpu_stream_world_ao_twin) of a lit model (a
surface lighting itself, the first-person weapon's among them: the pass
lights its pixels as any model's, by its own projection, the old light pass), made
one that writes its pixel's inputs as a model with the world's light would
(its light the model's, or the vertices' where it is lit for each), its
depth test the draw's own; nonzero where it was */
static int lt_model_twin(struct xgpu_stream_pipeline_define *twin, const struct xgpu_stream_pipeline_define *definition)
{
	const struct xgpu_stream_pipeline_key *key = &definition->key;
	uint8_t light;

	if (twin->pixel_program.ambient_occlusion != XGPU_STREAM_WORLD_AO_OCCLUDER ||
		(key->lighting != _lighting_model && key->lighting != _lighting_model_point &&
		key->lighting != _lighting_model_split))
		return 0;
	light = key->lighting == _lighting_model_split ? XGPU_AMBIENT_OCCLUSION_LIGHT_VERTEX :
		XGPU_AMBIENT_OCCLUSION_LIGHT_MODEL;
	twin->key.pixel.ambient_occlusion = twin->pixel_program.ambient_occlusion =
		(uint8_t)(XGPU_STREAM_WORLD_AO_INPUTS | light);
	twin->key.depth_function = key->depth_function;
	return 1;
}

/* HALO_LT_TWINS_LOG=1 (checking): each pipeline the pre-pass draws, once,
what its twin is (inputs, an occluder, none) and why */
static void prepass_twin_log(uint32_t id, const struct xgpu_stream_pipeline_define *definition, uint8_t twin)
{
	static int on = -1;
	static uint8_t *said;
	const struct xgpu_stream_pipeline_key *key = &definition->key;

	if (on < 0)
		on = getenv("HALO_LT_TWINS_LOG") && atoi(getenv("HALO_LT_TWINS_LOG")) > 0;
	if (!on || (!said && !(said = calloc(XGPU_STREAM_PIPELINES, 1))) || said[id])
		return;
	said[id] = 1;
	host_logf(HOST_LOG_WARN, "vulkan: twin: pipeline %u: %s (occlusion %02x, lighting %u, depth test %u write %u "
		"function %u, blend %u source %u, colour mask %x)", id, !twin ? "none" : (twin & 0x10u) ?
		"inputs" : "occluder", definition->pixel_program.ambient_occlusion, key->lighting, key->depth_test,
		key->depth_write, key->depth_function, key->blend, key->pixel.source_blend, key->color_mask);
}

/* a draw of the pre-pass: its pipeline's twin's (xgpu_stream_world_ao_twin:
where it has the world's light read from its pixels, or is an occluder; its
shaders made now, a few a frame); else none */
/* the material pass's targets bound: the material's (into, then cleared
where first bound this frame) or the pre-pass's own again */
static void material_bind(int into)
{
	static const float zero[4];
	int32_t whole[1][4];
	int k, fog_needed;

	if (into == material.bound)
		return;
	fog_needed = material_fog_needed();
	coalesced_draw_flush();
	stream.bound_mode = -1;
	whole[0][0] = whole[0][1] = 0;
	whole[0][2] = (int32_t)prepass.width;
	whole[0][3] = (int32_t)prepass.height;
	xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
	if (into && !material.cleared)
	{
		if (prepass.pt_native)
		{
			struct xgpu_vulkan_image *clear_extras[1] = { material.targets[2] };

			xgpu_vulkan_set_extra_targets(clear_extras, 1, material.targets[0]);
			xgpu_vulkan_set_target_views(material.targets[0], NULL, 0, 1);
			xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
				XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS | XGPU_VULKAN_CLEAR_EXTRAS, zero, 1.0f, 0);
			xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
		}
		else
		{
			/* Collapse the material.targets[0..2] (or [0..3] when fog MRT is needed) clear passes
			 * into a single LOAD_OP_CLEAR multi-attachment pass. */
			struct xgpu_vulkan_image *clear_extras[3] = {
				material.targets[1], material.targets[2], material.targets[3]
			};

			xgpu_vulkan_set_extra_targets(clear_extras, fog_needed ? 3 : 2, material.targets[0]);
			xgpu_vulkan_set_target_views(material.targets[0], NULL, 0, 1);
			xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
				XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS | XGPU_VULKAN_CLEAR_EXTRAS, zero, 1.0f, 0);
			xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
			for (k = 4; k < 6 + (material.check > 0 ? 4 : 0); k++)
			{
				/* (the pre-pass's own inputs and guides as they are: cleared with
				it) */
				if ((k == 4 || k == 5) && material.replaces)
					continue;
				xgpu_vulkan_set_target_views(k < 6 ? material.words[k - 4] :
					material.check_images[k - 6], NULL, 0, 1);
				xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS, zero,
					1.0f, 0);
			}
		}
		material.cleared = 1;
	}
	material.bound = into;
	if (into)
	{
		if (prepass.pt_native)
		{
			struct xgpu_vulkan_image *extras[3] = { material.targets[2], prepass.inputs, prepass.guides };

			xgpu_vulkan_set_extra_targets(extras, 3, material.targets[0]);
			xgpu_vulkan_set_target_views(material.targets[0], prepass_depth_image(), 0, 1);
		}
		else
		{
			struct xgpu_vulkan_image *extras[7] = { material.targets[1], material.targets[2],
				material.replaces ? prepass.inputs : material.words[0], material.replaces ? prepass.guides : material.words[1],
				material.targets[3], material.check_images[0], material.check_images[2] };

			xgpu_vulkan_set_extra_targets(extras, material.check > 0 ? 7 : fog_needed ? 5 : 4, material.targets[0]);
			xgpu_vulkan_set_target_views(material.targets[0], prepass_depth_image(), 0, 1);
		}
	}
	else
	{
		if (xgpu_vulkan_lt_mode() && prepass.guides)
			xgpu_vulkan_set_motion_target(prepass.guides, prepass.inputs);
		xgpu_vulkan_set_target_views(prepass.inputs, prepass_depth_image(), 0, 1);
	}
}

/* the flags of the light pass's words a material draw writes, as its
twin's (lt/material_draw.frag's MATERIAL_FLAG_*): the structure's the
lightmap pass's twin's (its inputs, its stage 3 the incident direction's
cube: rasterizer_xbox_environment.c's texture modes 0x00018401); a model's
its own twin's (prepass_draw: inputs, an occluder or none; its per-pixel
shading and material maps, its reflection's cube) */
static float material_flags(const struct xgpu_stream_pipeline_define *definition, int model)
{
	struct xgpu_stream_pipeline_define twin;
	struct xgpu_pixel_program pixel;
	unsigned flags = 0, maps;

	/* (the lightmap pass's depth test: rasterizer_xbox_environment.c's
	D3DCMP_LESSEQUAL) */
	material.depth_function = XGPU_COMPARE_LESS_EQUAL;
	material.depth_write = 1;
	if (!model)
		return (float)(MATERIAL_FLAG_INPUTS | MATERIAL_FLAG_CUBE);
	twin = *definition;
	if (!xgpu_stream_world_ao_twin(&twin))
		return 0.0f;
	if (xgpu_vulkan_lt_mode())
		(void)lt_model_twin(&twin, definition);
	/* (its twin's depth test: an occluder's strictly nearer; and the
	draw's alpha test, its program's D3DCMP_* function (the Xbox's, from
	D3DCMP_NEVER 0x200) as 1 to 8: MATERIAL_ALPHA_SHIFT) */
	material.depth_function = twin.key.depth_function;
	material.depth_write = twin.key.depth_write;
	flags = definition->pixel_program.alpha_test >= D3DCMP_NEVER && definition->pixel_program.alpha_test <= D3DCMP_ALWAYS ?
		(unsigned)(definition->pixel_program.alpha_test - D3DCMP_NEVER + 1) << MATERIAL_ALPHA_SHIFT : 0u;
	if (!(twin.pixel_program.ambient_occlusion & 0x10u))
		return (float)(flags | MATERIAL_FLAG_OCCLUDER);
	flags |= MATERIAL_FLAG_INPUTS;
	/* (its shading the dynamic lights' as a model's: prepass_draw) */
	twin.pixel_program.dynamic_lights = XGPU_DYNAMIC_LIGHTS_MODEL;
	pixel_program_convert(&twin.pixel_program, &pixel);
	if (pixel.per_pixel_lighting)
	{
		flags |= MATERIAL_FLAG_PER_PIXEL;
		maps = (unsigned)xgpu_pixel_program_material_maps(&pixel, twin.key.pixel.texture_modes);
		if (maps & XGPU_TEXTURE_MODES_NORMAL_MAP)
			flags |= MATERIAL_FLAG_NORMAL_MAP;
		if (maps & XGPU_TEXTURE_MODES_ORM_MAP)
			flags |= MATERIAL_FLAG_ORM_MAP;
	}
	if (pixel.stages[3].mode == XGPU_TEXTURE_CUBEMAP)
		flags |= MATERIAL_FLAG_CUBE;
	return (float)flags;
}

/* a draw of the material pass's (its uniforms' material[0]: the game's
structure_render_materials) drawn as its material's evaluation; nonzero
where it was one (drawn or not) */
static int material_draw(const struct draw_input *input)
{
	uint32_t id = stream.pipeline_id;
	const struct xgpu_stream_pipeline_define *definition = stream.definition;
	struct xgpu_vulkan_pipeline_description pipeline = stream.pipeline;
	struct stream_pipeline *entry;
	uint32_t gen;
	int model;

	if (!MATERIAL_TAGGED() || MATERIAL_KIND() == MATERIAL_KIND_LIGHTMAP)
		return 0;
	if (!xgpu_vulkan_lt_mode() || !id || id >= XGPU_STREAM_PIPELINES || !definition || material.failed ||
		(!stream.preparing && prepass.pt_native))
		return 1;
	if (!material.definitions)
	{
		material.definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*material.definitions));
		material.entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*material.entries));
		material.check_entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*material.check_entries));
		material.check_definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*material.check_definitions));
		material.fragment = xgpu_vulkan_lt_kernel("material_draw.frag");
		material.fragment_model = xgpu_vulkan_lt_kernel("material_draw_model.frag");
		material.fragment_opaque = xgpu_vulkan_lt_kernel("material_draw_opaque.frag");
		material.fragment_model_opaque = xgpu_vulkan_lt_kernel("material_draw_model_opaque.frag");
		material.fragment_check = xgpu_vulkan_lt_kernel("material_draw_check.frag");
		material.fragment_model_check = xgpu_vulkan_lt_kernel("material_draw_model_check.frag");
		material.check_made = material.check > 0;
		if (!material.definitions || !material.entries || !material.check_entries || !material.check_definitions ||
			!material.fragment || !material.fragment_model || !material.fragment_check || !material.fragment_model_check)
		{
			material.failed = 1;
			return 1;
		}
	}
	if (!stream.preparing && (!material.targets[0] || !material.targets[1] || !material.targets[2] ||
		(material_fog_needed() && !material.targets[3]) ||
		(material.replaces ? !prepass.inputs || !prepass.guides : !material.words[0] || !material.words[1])))
		return 1;
	/* (the structure's lit as the structure's: its vertex shader hands on
	the world's normal, binormal, tangent and position; a model's lit as
	it is, its light and reflection's tint its vertex colours) */
	model = MATERIAL_KIND() == MATERIAL_KIND_MODEL || MATERIAL_KIND() == MATERIAL_KIND_FIRST_PERSON;
	/* (the check toggled: every pipeline made again) */
	if (material.check_made != (material.check > 0))
	{
		material.check_made = material.check > 0;
		memset(material.entries, 0, XGPU_STREAM_PIPELINES * sizeof(*material.entries));
		memset(material.check_entries, 0, XGPU_STREAM_PIPELINES * sizeof(*material.check_entries));
		memset(material.definitions, 0, XGPU_STREAM_PIPELINES * sizeof(*material.definitions));
	}
	gen = stream.pipeline_gen[id];
	if (!gen)
		gen = stream.pipeline_gen[id] = 1;
	entry = &material.entries[id];
	if (entry->defined_gen != gen || entry->defined_model != (uint8_t)model)
	{
		struct xgpu_stream_pipeline_define lit = *definition;

		if (!model)
			lit.key.lighting = XGPU_LIGHTING_ENVIRONMENT;
		/* (its vertex colours the whole vertex light, as the check's classic
		takes it: no light left to its pixels; the evaluation reads none of it
		but the check's reproduction) */
		lit.key.pixel.per_pixel_lighting = lit.pixel_program.per_pixel_lighting = 0;
		material.definitions[id] = lit;
		memset(entry, 0, sizeof(*entry));
		entry->defined_gen = gen;
		entry->defined_model = (uint8_t)model;
		memset(&material.check_entries[id], 0, sizeof(material.check_entries[id]));
		/* (the check's classic: the game's own pixel shader as the
		classic renderer makes it, without the enhanced dynamic lights,
		display.hdr's tags or a traced reflection; its variant without the
		light transport: draw_pipeline) */
		material.check_definitions[id] = *definition;
		material.check_definitions[id].key.pixel.dynamic_lights = 0;
		material.check_definitions[id].pixel_program.dynamic_lights = 0;
		/* (the program's too, which the translation reads: a key's alone
		left display.hdr's self-illumination past white in the classic) */
		material.check_definitions[id].key.pixel.hdr = 0;
		material.check_definitions[id].pixel_program.hdr = 0;
		/* (and its light the vertices', as the evaluation's v0: no light
		found again at each pixel) */
		material.check_definitions[id].key.pixel.per_pixel_lighting = 0;
		material.check_definitions[id].pixel_program.per_pixel_lighting = 0;
		material.check_definitions[id].key.pixel.texture_modes &= ~XGPU_TEXTURE_MODES_RT_REFLECTION;
	}
	material.flags = material_flags(definition, model);
	if (material.replaces && xgpu_vulkan_pt_on())
		material.flags = (float)((unsigned)material.flags | MATERIAL_FLAG_PT);
	if (!material_fog_needed())
		material.flags = (float)((unsigned)material.flags | MATERIAL_FLAG_NO_FOG);
	{
		int alpha_tested;

		if (model)
			alpha_tested = ((((unsigned)material.flags) >> MATERIAL_ALPHA_SHIFT) & 15u) != 0u;
		else
		{
			uint32_t midx = stream.uniforms.material[0] >= 0.5f ? (uint32_t)(stream.uniforms.material[0] + 0.5f) - 1u : UINT32_MAX;
			alpha_tested = midx == UINT32_MAX || xgpu_vulkan_rt_material_alpha_tested(midx);
		}
		material.fragment_drawn = material.check > 0 ? (model ? material.fragment_model_check : material.fragment_check) :
			(!alpha_tested && (model ? material.fragment_model_opaque : material.fragment_opaque)) ?
				(model ? material.fragment_model_opaque : material.fragment_opaque) :
				(model ? material.fragment_model : material.fragment);
	}
	if (!stream.preparing)
		material_bind(1);
	if (!material.logged && !stream.preparing)
	{
		material.logged = 1;
		host_logf(HOST_LOG_WARN, "vulkan: material pass: its first draw (material %u)",
			(unsigned)(stream.uniforms.material[0] + 0.5f) - 1u);
	}
	material.is_model = model;
	material.relief[0] = material.relief[1] = material.relief[2] = 0.0f;
	if (model && stream.uniforms.material[0] >= 0.5f)
	{
		uint32_t mat_index = (uint32_t)(stream.uniforms.material[0] + 0.5f) - 1u;

		(void)xgpu_vulkan_lt2_material_relief(mat_index, &material.relief[0], &material.relief[1],
			&material.relief[2]);
	}
	if (material.check > 0 && !model && material.counted &&
		(uint32_t)(stream.uniforms.material[0] + 0.5f) - 1u < XGPU_WORLD_RT_MATERIALS)
		material.counted[(uint32_t)(stream.uniforms.material[0] + 0.5f) - 1u][3]++;
	/* (the evaluation record's bump map: its map 4) */
	material.bump = model ? NULL : xgpu_vulkan_rt_material_map((uint32_t)(stream.uniforms.material[0] + 0.5f) - 1u, 4);
	material.illumination = model ? NULL :
		xgpu_vulkan_rt_material_map((uint32_t)(stream.uniforms.material[0] + 0.5f) - 1u, 5);
	material.illumination_point = !model && (xgpu_vulkan_rt_material_class((uint32_t)(stream.uniforms.material[0] +
		0.5f) - 1u) & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION_UNFILTERED) != 0;
	/* (in the twins' place, a model whose twin is none, or a blended one,
	drawn over the surface behind it, whose material it then keeps (R5;
	material_blended): none) */
	if (material.replaces && model && (!((unsigned)material.flags & (MATERIAL_FLAG_INPUTS | MATERIAL_FLAG_OCCLUDER)) ||
		material_blended(definition)))
	{
		material.flags = 0.0f;
		material.is_model = 0;
		material.relief[0] = material.relief[1] = material.relief[2] = 0.0f;
		return 1;
	}
	material.drawing = entry;
	material.making = 1;
	if (!stream.preparing)
		material.drawn = 1;
	stream.definition = &material.definitions[id];
	/* (the map's preparation makes its pipeline first, as the rest; one it
	did not (a model first lit by a variant of the dynamic lights in play)
	made on the compilers and the draw left out until it is, a frame or
	two: a frame of other guides for that model costs less than the frame
	a compile on the render thread stops (80 ms each, a burst of them a
	second on b30). Waited for only where frames are fixed: a replay's,
	exact) */
	(void)draw_pipeline(input, 0);
	material.drawing = NULL;
	material.making = 0;
	material.flags = 0.0f;
	material.is_model = 0;
	material.relief[0] = material.relief[1] = material.relief[2] = 0.0f;
	material.bump = NULL;
	material.illumination = NULL;
	material.synth_sampler = VK_NULL_HANDLE;
	stream.definition = definition;
	stream.pipeline = pipeline;
	stream.pipeline_id = id;
	/* (HALO_LT_MATERIAL_CHECK: the game's own texture pass of it, into the
	check's classic image, then the material's targets again) */
	if (material.check > 0 && !stream.preparing && material.check_images[1])
	{
		coalesced_draw_flush();
		stream.bound_mode = -1;
		xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
		xgpu_vulkan_set_target_views(material.check_images[1], prepass.depth, 0, 1);
		material.check_drawing = &material.check_entries[id];
		stream.definition = &material.check_definitions[id];
		(void)draw_pipeline(input, 0);
		coalesced_draw_flush();
		material.check_drawing = NULL;
		stream.definition = definition;
		stream.pipeline = pipeline;
		stream.pipeline_id = id;
		material.bound = 0;
		material_bind(1);
	}
	stream.world_now = 0;
	return 1;
}

/* HALO_LT_MATERIAL_CHECK (M3's classic reproduction of S): a structure's
lightmap pass drawn as the game's own (its pixel shader as the classic
renderer makes it: no enhanced dynamic lights, occlusion or display.hdr
tags), unblended into check_images[3] over the twins' depth, equal, with its
lightmap (stage 2) black: its final combiner, L b material_color + r0
(rasterizer_xbox_environment.c's lightmap pass), is then r0 alone, the
self-illumination S, beside the evaluation's (lt/material_draw.frag's
class image's gba: Material's illumination); compared in
material_words_check */
static void material_illumination_check(const struct draw_input *input)
{
	static const float zero[4];
	uint32_t id = stream.pipeline_id;
	const struct xgpu_stream_pipeline_define *definition = stream.definition;
	struct xgpu_vulkan_pipeline_description pipeline = stream.pipeline;
	struct xgpu_stream_pipeline_define classic;

	if (stream.preparing || !id || id >= XGPU_STREAM_PIPELINES || !definition || !material.check_images[3] ||
		!material.check_entries || !material.check_definitions)
		return;
	if (!material.black)
	{
		int32_t one[1][4] = { { 0, 0, 1, 1 } };

		material.black = prepass_image(NULL, XGPU_VULKAN_FORMAT_RGBA16F, 1, 1, 0);
		if (!material.black)
			return;
		coalesced_draw_flush();
		stream.bound_mode = -1;
		xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
		xgpu_vulkan_set_target_views(material.black, NULL, 0, 1);
		xgpu_vulkan_clear((const int32_t (*)[4])one, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS, zero,
			1.0f, 0);
	}
	classic = *definition;
	classic.key.pixel.dynamic_lights = classic.pixel_program.dynamic_lights = 0;
	classic.key.pixel.hdr = classic.pixel_program.hdr = 0;
	classic.key.pixel.per_pixel_lighting = classic.pixel_program.per_pixel_lighting = 0;
	classic.key.pixel.ambient_occlusion = classic.pixel_program.ambient_occlusion = 0;
	classic.key.pixel.texture_modes &= ~XGPU_TEXTURE_MODES_RT_REFLECTION;
	if (memcmp(&classic, &material.check_definitions[id], sizeof(classic)))
	{
		material.check_definitions[id] = classic;
		memset(&material.check_entries[id], 0, sizeof(material.check_entries[id]));
	}
	coalesced_draw_flush();
	stream.bound_mode = -1;
	xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
	xgpu_vulkan_set_target_views(material.check_images[3], prepass.depth, 0, 1);
	material.check_drawing = &material.check_entries[id];
	material.check_black = 1;
	stream.definition = &material.check_definitions[id];
	stream.world_now = 1;
	(void)draw_pipeline(input, 0);
	coalesced_draw_flush();
	stream.bound_mode = -1;
	stream.world_now = 0;
	material.check_black = 0;
	material.check_drawing = NULL;
	stream.definition = definition;
	stream.pipeline = pipeline;
	stream.pipeline_id = id;
	/* (the pre-pass's own targets again: material_bind's) */
	if (xgpu_vulkan_lt_mode() && prepass.guides)
		xgpu_vulkan_set_motion_target(prepass.guides, prepass.inputs);
	xgpu_vulkan_set_target_views(prepass.inputs, prepass.depth, 0, 1);
}

/* the material pass's targets this frame, where it drew (lt's guides:
xgpu_vulkan_lt.h); 0 none */
int xgpu_vulkan_stream_material_targets(struct xgpu_vulkan_image *out[3])
{
	coalesced_draw_flush();
	if (!material.drawn)
		return 0;
	out[0] = material.targets[0];
	out[1] = material.targets[1] ? material.targets[1] : material.targets[0];
	out[2] = material.targets[2];
	return 1;
}

/* a model's fog the material pass wrote this frame (lt/material_draw.frag's
fog: the compose's); NULL none */
struct xgpu_vulkan_image *xgpu_vulkan_stream_material_fog(void)
{
	return material.drawn ? (material.targets[3] ? material.targets[3] : material.targets[0]) : NULL;
}

static void prepass_draw(const struct draw_input *input)
{
	uint32_t id = stream.pipeline_id;
	const struct xgpu_stream_pipeline_define *definition = stream.definition;
	struct xgpu_stream_pipeline_define twin;
	struct xgpu_vulkan_pipeline_description pipeline = stream.pipeline;
	struct stream_pipeline *entry;
	struct variant variant;
	int made, motion;

	/* (the structure's material draws its own; a twin after them into the
	pre-pass's targets again; a model's draw its twin first, draw_input) */
	if (MATERIAL_KIND() == MATERIAL_KIND_STRUCTURE && material_draw(input))
		return;
	if (!id || id >= XGPU_STREAM_PIPELINES || !definition || !prepass_tables())
		return;
	twin = *definition;
	made = xgpu_stream_world_ao_twin(&twin);
	/* (the ray-traced lighting: a lit model drawn as an occluder, a character or a
	moving object without the world's light (the Flood), its inputs and
	guides written all the same, so that the pass and its denoiser see it:
	its normal, owner, distance and motion; the first-person weapon's too) */
	if (made && xgpu_vulkan_lt_mode())
		(void)lt_model_twin(&twin, definition);
	prepass_twin_log(id, definition, made ? twin.pixel_program.ambient_occlusion : 0);
	/* (checking: each structure material's lightmap passes' twins) */
	if (material.check > 0 && MATERIAL_TAGGED() && MATERIAL_KIND() == MATERIAL_KIND_LIGHTMAP &&
		(material.counted || (material.counted = calloc(XGPU_WORLD_RT_MATERIALS, sizeof(*material.counted)))))
	{
		uint32_t at = (uint32_t)(stream.uniforms.material[0] + 0.5f) - 1u;

		if (at < XGPU_WORLD_RT_MATERIALS)
			material.counted[at][!made ? 2 : (twin.pixel_program.ambient_occlusion & 0x10u) ? 0 : 1]++;
	}
	/* (checking: a twin with inputs of a draw without a material) */
	if (made && (twin.pixel_program.ambient_occlusion & 0x10u) && material.check > 0 && !MATERIAL_TAGGED() &&
		(material.untagged || (material.untagged = calloc(XGPU_STREAM_PIPELINES, sizeof(uint32_t)))))
		material.untagged[id]++;
	if (!made)
		return;
	/* Only switch out of the 6-MRT material pass when a draw actually emits a
	 * pre-pass twin (prevents non-twin draws from splitting the 6-MRT pass). */
	if (material.bound)
		material_bind(0);
	/* (the ray-traced lighting: a twin with the world's light is drawn with the dynamic
	lights' shading, so it shades its bump or normal map's normal for the
	guides: the structure's as the structure's, the rest as a model's,
	whether or not lights reach the draw now, so that one twin serves both
	and the map's preparation makes it) */
	if (xgpu_vulkan_lt_mode() && (twin.pixel_program.ambient_occlusion & 0x10u))
		twin.key.pixel.dynamic_lights = twin.pixel_program.dynamic_lights = twin.key.lighting ==
			XGPU_LIGHTING_ENVIRONMENT ? XGPU_DYNAMIC_LIGHTS_ENVIRONMENT : XGPU_DYNAMIC_LIGHTS_MODEL;
	/* (the ray-traced lighting: a twin with inputs writes its motion into the guides) */
	motion = xgpu_vulkan_lt_mode() && (twin.pixel_program.ambient_occlusion & 0x10u);
	entry = &prepass.entries[id];
	if (memcmp(&twin, &prepass.definitions[id], sizeof(twin)))
	{
		prepass.definitions[id] = twin;
		memset(entry, 0, sizeof(*entry));
	}
	variant_current(&twin.key, &variant);
	variant.integer_attributes = twin.key.immediate ? 0 : input->integers;
	if (entry->state != XGPU_STREAM_PIPELINE_MADE || memcmp(&entry->variant, &variant, sizeof(variant)))
	{
		/* (the replay, the ray-traced lighting: every twin made as it is first drawn,
		its pipeline waited for: a pixel without its inputs has none of the
		pass's light) */
		if (entry->state == XGPU_STREAM_PIPELINE_FAILED ||
			(!stream.preparing && prepass.twins_made >= WORLD_AO_TWINS_A_FRAME &&
			!world_waited()))
			return;
		/* (not made as the map was prepared: a miss, as a pipeline's; none
		limited while it is) */
		if (!stream.preparing)
		{
			if (stream.prepared && !(stream.pt_lean_prepared && !pt_primary_wanted()))
				shaders_missed("a twin's", &twin);
			prepass.twins_made++;
		}
		if (entry->state == XGPU_STREAM_PIPELINE_MADE)
			entry->state = XGPU_STREAM_PIPELINE_UNKNOWN;
		prepass.motion_making = motion;
		made = pipeline_shaders(entry, &prepass.definitions[id], &variant);
		prepass.motion_making = 0;
		if (!made)
			return;
	}
	prepass.motion_drawing = motion;
	stream.definition = &prepass.definitions[id];
	/* (an occluder's: strictly nearer) */
	stream.pipeline.depth_function = twin.key.depth_function;
	prepass.drawing = entry;
	stream.world_now = world_waited() && !stream.preparing;
	(void)draw_pipeline(input, 1);
	stream.world_now = 0;
	prepass.drawing = NULL;
	prepass.motion_drawing = 0;
	stream.definition = definition;
	stream.pipeline = pipeline;
	stream.pipeline_id = id;
}

/* the pass's triangle over a rectangle of the occlusion's image, reading
the inputs, the history (the last pass's occlusion; the filter's, this
one's) and the occlusion's set */
/* (the rays' pass's changes after the struct: xgpu_spirv.c's
WORLD_AO_PASS_CHANGES_OFFSET, within the uniforms' range) */
_Static_assert(sizeof(struct xgpu_world_ao_pass) == 176 + 16 * XGPU_WORLD_CASCADES, "the AO pass's changes' offset");
_Static_assert(sizeof(struct xgpu_world_ao_pass) + 16 * (1 + XGPU_WORLD_AO_CHANGES) <= 192 * 16,
	"the AO pass's changes within its uniforms");

static void prepass_pass_draw(struct xgpu_vulkan_image *into, const int32_t rectangle[4],
	const struct xgpu_world_ao_pass *uniforms, const struct xgpu_vulkan_pipeline_description *pass,
	struct xgpu_vulkan_image *history)
{
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	void *bytes;
	int stage;

	memset(&draw, 0, sizeof(draw));
	draw.pipeline = xgpu_vulkan_pipeline_ready(pass);
	if (!draw.pipeline)
		return;
	for (stage = 0; stage < 4; stage++)
	{
		draw.textures[stage].image = stage == XGPU_SPIRV_WORLD_AO_PASS_INPUTS ? prepass.inputs : NULL;
		draw.textures[stage].kind = XGPU_VULKAN_IMAGE_2D;
		draw.textures[stage].sampler = prepass.sampler;
	}
	/* (the history; the distance-field scene's cascades, linear) */
	draw.textures[XGPU_SPIRV_WORLD_AO_PASS_HISTORY].image = history;
	draw.textures[XGPU_SPIRV_WORLD_AO_PASS_CASCADES].image = xgpu_vulkan_world_ao_cascades_image();
	draw.textures[XGPU_SPIRV_WORLD_AO_PASS_CASCADES].kind = XGPU_VULKAN_IMAGE_3D;
	draw.textures[XGPU_SPIRV_WORLD_AO_PASS_CASCADES].sampler = prepass.linear;
	/* (the draw set's uniforms' range, which the constants' share) */
	bytes = stream_upload(192 * 16, 256, &draw.uniforms);
	if (!bytes)
		return;
	memset(bytes, 0, 192 * 16);
	memcpy(bytes, uniforms, sizeof(*uniforms));
	/* (the rays' pass's: after them, the objects changed, their count and
	spheres: xgpu_spirv.c's WORLD_AO_PASS_CHANGES) */
	if (pass == &prepass.rays)
	{
		float *changes = (float *)((unsigned char *)bytes + sizeof(*uniforms));

		changes[0] = (float)prepass.change_count;
		if (prepass.change_count > 0)
			memcpy(changes + 4, prepass.changes, (size_t)prepass.change_count * 4u * sizeof(float));
	}
	draw.constants = draw.uniforms;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.viewport[0] = dynamic.scissor[0] = rectangle[0];
	dynamic.viewport[1] = dynamic.scissor[1] = rectangle[1];
	dynamic.viewport[2] = dynamic.scissor[2] = rectangle[2] - rectangle[0];
	dynamic.viewport[3] = dynamic.scissor[3] = rectangle[3] - rectangle[1];
	dynamic.depth_range[1] = 1.0f;
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	draw.ambient_occlusion = 1;
	/* (HALO_VULKAN_DRAW_TIMES: the pass's own kind, "aofe") */
	draw.kind[0] = 0xfe;
	coalesced_draw_flush();
	stream.bound_mode = -1;
	xgpu_vulkan_set_target_views(into, NULL, 0, 1);
	xgpu_vulkan_draw(&draw);
}

/* The surfaces' walk from the pre-pass's depth. Where the walk is played
twice (the BEGIN's and END's replay), its second playing draws the very
records the pre-pass drew: the same pipelines' vertex programs (their
positions invariant: xgpu_spirv.c), constants, viewports, depth ranges and
biases, alpha tests and discards (xgpu_stream_world_ao_twin keeps them).
So the pre-pass, begun from the window's depth as it was before the walk,
ends with the depth the walk writes, and the window's depth target is
given it before the walk is played again: each opaque draw's own depth is
then there before it draws, its test (the game's are less or equal, or
equal) passes where it is the nearest and fails where a nearer surface
hides it, and the GPU's early depth test leaves the hidden pixels
unshaded. The draws' states are as they were: their writes write what is
there, and a draw the pre-pass did not draw (blended, or its twin not made
yet) writes its own. The stencil is never copied: the window's is its own,
the walk writes its marks again as it did. Where the window's depth is
multisampled, transient, layered, of another format or size, or the walk
is not played twice (the game walks the surfaces again, which need not be
the same draws), the pre-pass's depth is cleared as before and nothing is
handed on. HALO_WORLD_AO_DEPTH_UNSHARED=1 (for comparing) never hands it
on.
Where the window's depth was cleared whole and nothing has written it
since (depth_writes counts every write: the draws that write depth, the
clears, the copies into it, as the soft effects' copy trusts), it holds the
clear's depth alone: the pre-pass's is cleared to that depth (*cleared 1,
*value it), the same clear of the same value into the same format the
game's was, so the same texels as the copy, with no copy. */
static uint32_t prepass_prime_begin(int *cleared, float *value)
{
	static int unshared = -1, said = -1;
	struct stream_target *depth = target_get(stream.depth);
	const struct xgpu_vulkan_image_description *window, *mine;

	*cleared = 0;
	if (debug_switch("HALO_WORLD_AO_DEPTH_UNSHARED", &unshared) || !depth || !depth->depth || depth->multisampled || depth->layers > 1 || !depth->image ||
		!prepass.depth)
		return 0;
	window = xgpu_vulkan_image_description(depth->image);
	mine = xgpu_vulkan_image_description(prepass.depth);
	/* (depth_copy_make's conditions, which the copy back at the END needs
	too) */
	if (depth->depth_cleared == depth->image && depth->depth_cleared_writes == depth->depth_writes &&
		window->format == mine->format && window->width == mine->width && window->height == mine->height &&
		window->samples <= 1 && mine->samples <= 1 && window->depth_or_layers == mine->depth_or_layers)
	{
		*cleared = 1;
		*value = depth->depth_cleared_value;
	}
	else if (!depth_copy_make_ex(depth->image, prepass.depth, 0))
		return 0;
	/* (said as it changes) */
	if (said != *cleared)
	{
		said = *cleared;
		host_logf(HOST_LOG_INFO, "vulkan: display.ambient_occlusion \"world\": the pre-pass's depth begun %s",
			*cleared ? "from the window's clear (no copy)" : "as a copy of the window's (drawn into before the pre-pass)");
	}
	return stream.depth;
}

static void prepass_prime_end(uint32_t replay)
{
	struct stream_target *depth = target_get(prepass.primed_depth);

	if (replay && prepass.depth && depth && depth->image && depth == target_get(stream.depth) &&
		depth_copy_make_ex(prepass.depth, depth->image, 0))
	{
		depth->written++;
		depth->depth_writes++;
		material.walk_depth = prepass.primed_depth;
		material.walk_depth_image = depth->image;
		material.models_walked = 0;
		if (!prepass.primed_logged)
		{
			prepass.primed_logged = 1;
			host_logf(HOST_LOG_INFO, "vulkan: display.ambient_occlusion \"world\": the surfaces drawn from the "
				"pre-pass's depth");
		}
	}
	prepass.primed_depth = 0;
}

/* HALO_LT_MATERIAL_CHECK=1 with HALO_LT_MATERIAL_CHECK_REPORT=<file>
(checking; M2b's gate): at the pre-pass's end, the inputs and guides the
material draws wrote (material.words) against the twins' (the pre-pass's
own), word for word, by each pixel's class (the check's class image: the
structure's, a model's, the first-person weapon's; none, a pixel no
material draw drew), into the file: each class's pixels, the twins'
pixels with inputs (PRESENT) and the material draws', the mismatches of
each word (the guides where the twin's inputs are PRESENT alone: an
occluder writes none), their largest difference (the normals' in snorm
steps, the distance's relative), and the first mismatches' words */
/* a half float's value (the check's images: read as halves) */
static double check_half(uint16_t h)
{
	int exponent = (h >> 10) & 31;
	double mantissa = (double)(h & 1023), value;

	value = !exponent ? ldexp(mantissa, -24) : exponent == 31 ? (mantissa ? NAN : INFINITY) :
		ldexp(1.0 + mantissa / 1024.0, exponent - 15);
	return (h & 0x8000) ? -value : value;
}

static void material_words_check(void)
{
	static const char *const class_names[4] = { "none", "structure", "model", "first-person weapon" };
	static const char *const word_names[8] = { "inputs.normal", "inputs.flags", "inputs.distance", "inputs.owner",
		"guides.shaded", "guides.normal", "guides.material", "guides.motion" };
	const char *path = getenv("HALO_LT_MATERIAL_CHECK_REPORT");
	uint32_t *twin_inputs = NULL, *twin_guides = NULL, *mine_inputs = NULL, *mine_guides = NULL;
	uint16_t *classes = NULL, *illumination = NULL;
	unsigned long pixels[4] = { 0 }, present[4] = { 0 }, mine_present[4] = { 0 }, wrong[4][8] = { { 0 } };
	/* (the structure's S: its pixels with classic's, those whose 8-bit
	operand differs, the most it differs by, in steps) */
	unsigned long lit_pixels = 0, lit_wrong = 0, lit_none = 0, lit_by[4] = { 0 };
	int lit_largest = 0, lit_shown = 0;
	/* (a model's reflection tint v1, a ray's hit's from the record against
	the draw's own: the pixels, those apart by an 8-bit step or more, the
	most, in steps; the class's green, lt/material_draw.frag) */
	unsigned long tint_pixels = 0, tint_wrong = 0;
	int tint_largest = 0;
	double largest[4][8] = { { 0 } };
	uint32_t width = prepass.width, height = prepass.height, x, y;
	int shown[4][8] = { { 0 } }, c, w;
	FILE *out = NULL;

	if (!path || !*path || material.check <= 0 || !material.drawn || !prepass.guides || !material.check_images[2])
		return;
	coalesced_draw_flush();
	if (xgpu_vulkan_read_words(prepass.inputs, 0, &twin_inputs) != 1 ||
		xgpu_vulkan_read_words(prepass.guides, 0, &twin_guides) != 1 ||
		xgpu_vulkan_read_words(material.words[0], 0, &mine_inputs) != 1 ||
		xgpu_vulkan_read_words(material.words[1], 0, &mine_guides) != 1 ||
		xgpu_vulkan_read_halves(material.check_images[2], 0, &classes) != 1 || !(out = fopen(path, "w")))
		goto done;
	/* (classic's S, where it was drawn this frame) */
	if (material.check_images[3] && xgpu_vulkan_read_halves(material.check_images[3], 0, &illumination) != 1)
	{
		free(illumination);
		illumination = NULL;
	}
	for (y = 0; y < height; y++)
	{
		for (x = 0; x < width; x++)
		{
			size_t at = ((size_t)y * width + x) * 4;
			/* (the class's half: 0.25 0x3400, 0.5 0x3800, 0.75 0x3A00) */
			uint16_t half = classes[at];
			int is = half == 0x3400 ? 1 : half == 0x3800 ? 2 : half == 0x3A00 ? 3 : 0;
			int twin_present = (twin_inputs[at + 1] & XGPU_WORLD_AO_INPUT_PRESENT) != 0;

			pixels[is]++;
			present[is] += twin_present;
			if (is == 2 || is == 3)
			{
				int steps = (int)floor(check_half(classes[at + 1]) * 255.0 + 0.5);

				tint_pixels++;
				tint_wrong += steps > 0;
				if (steps > tint_largest)
					tint_largest = steps;
			}
			/* (the structure's S, the evaluation's (the class's gba) against
			classic's: each channel the 8-bit operand the combiners hold) */
			if (is == 1 && illumination)
			{
				int k, most = 0;

				lit_pixels++;
				for (k = 0; k < 3; k++)
				{
					int a = (int)floor(check_half(classes[at + 1 + k]) * 255.0 + 0.5);
					int b = (int)floor(check_half(illumination[at + k]) * 255.0 + 0.5);

					if (abs(a - b) > most)
						most = abs(a - b);
				}
				if (most)
				{
					lit_wrong++;
					/* (by how much: 1 step, 2-3, 4-15, more; and where classic
					drew none there, its draw not the surface's at that pixel) */
					lit_by[most <= 1 ? 0 : most <= 3 ? 1 : most <= 15 ? 2 : 3]++;
					lit_none += illumination[at + 3] == 0;
					if (most > lit_largest)
						lit_largest = most;
					if (lit_shown < 24)
					{
						lit_shown++;
						fprintf(out, "mismatch illumination at %u,%u: material %.4f %.4f %.4f, classic %.4f %.4f "
							"%.4f\n", x, y, check_half(classes[at + 1]), check_half(classes[at + 2]),
							check_half(classes[at + 3]), check_half(illumination[at]),
							check_half(illumination[at + 1]), check_half(illumination[at + 2]));
					}
				}
			}
			mine_present[is] += (mine_inputs[at + 1] & XGPU_WORLD_AO_INPUT_PRESENT) != 0;
			for (w = 0; w < 8; w++)
			{
				uint32_t a = w < 4 ? twin_inputs[at + w] : twin_guides[at + w - 4];
				uint32_t b = w < 4 ? mine_inputs[at + w] : mine_guides[at + w - 4];
				double difference = 1.0;

				if (a == b || (w >= 4 && !twin_present))
					continue;
				wrong[is][w]++;
				if (w == 0 || w == 4 || w == 5 || w == 7)
				{
					int da = abs((int)(int16_t)(a & 0xFFFF) - (int)(int16_t)(b & 0xFFFF));
					int db = abs((int)(int16_t)(a >> 16) - (int)(int16_t)(b >> 16));

					difference = da > db ? da : db;
				}
				else if (w == 2)
				{
					float fa, fb;

					memcpy(&fa, &a, 4);
					memcpy(&fb, &b, 4);
					difference = fabs((double)fa - fb) / (fabs((double)fa) > 1.0e-20 ? fabs((double)fa) : 1.0);
				}
				if (difference > largest[is][w])
					largest[is][w] = difference;
				if (shown[is][w] < 3)
				{
					shown[is][w]++;
					fprintf(out, "mismatch %s at %u,%u (%s): twin %08x, material %08x (twin inputs %08x; guides "
						"twin %08x %08x %08x, material %08x %08x %08x)\n", word_names[w], x, y, class_names[is], a, b,
						twin_inputs[at + 1], twin_guides[at], twin_guides[at + 1], twin_guides[at + 2], mine_guides[at],
						mine_guides[at + 1], mine_guides[at + 2]);
				}
			}
		}
	}
	for (x = 0; material.untagged && x < XGPU_STREAM_PIPELINES; x++)
	{
		const struct xgpu_stream_pipeline_define *untagged = stream.definitions[x];
		struct xgpu_pixel_program program;

		if (!material.untagged[x] || !untagged)
			continue;
		pixel_program_convert(&untagged->pixel_program, &program);
		fprintf(out, "no material: pipeline %u, %u draws, lighting %u, occlusion %02x, stage modes %u %u %u %u, "
			"vertex program %08x%08x\n", x, material.untagged[x], untagged->key.lighting,
			untagged->pixel_program.ambient_occlusion, program.stages[0].mode, program.stages[1].mode,
			program.stages[2].mode, program.stages[3].mode, untagged->key.vertex_program[1], untagged->key.vertex_program[0]);
	}
	for (x = 0; material.counted && x < XGPU_WORLD_RT_MATERIALS; x++)
	{
		if (material.counted[x][3] && material.counted[x][3] != material.counted[x][0])
			fprintf(out, "structure material %u: %u material draws, its lightmap passes' twins: %u inputs, %u "
				"occluders, %u none\n", x, material.counted[x][3], material.counted[x][0], material.counted[x][1],
				material.counted[x][2]);
	}
	for (c = 0; c < 4; c++)
	{
		fprintf(out, "class %s: %lu px, twin inputs %lu px, material inputs %lu px\n", class_names[c], pixels[c],
			present[c], mine_present[c]);
		for (w = 0; w < 8; w++)
			fprintf(out, "    %s: %lu wrong (largest %.6g)\n", word_names[w], wrong[c][w], largest[c][w]);
	}
	fprintf(out, "model reflection tint (a hit's v1, f = N.V, against the draw's): %lu px, %lu apart (largest %d "
		"steps of 255)\n", tint_pixels, tint_wrong, tint_largest);
	if (illumination)
		fprintf(out, "structure illumination: %lu px, %lu wrong (largest %d steps of 255; 1 step %lu, 2-3 %lu, "
			"4-15 %lu, more %lu; classic none drawn %lu)\n", lit_pixels, lit_wrong, lit_largest, lit_by[0], lit_by[1],
			lit_by[2], lit_by[3], lit_none);
done:
	if (out)
		fclose(out);
	free(twin_inputs);
	free(twin_guides);
	free(mine_inputs);
	free(mine_guides);
	free(classes);
	free(illumination);
}

/* Only the classic world AO mode consumes these history images. The material
   pre-pass also feeds LT2 and its fallback, which read the surface inputs directly. */
static void prepass_draw_occlusion(const struct xgpu_world_ao_pass *given)
{
	const int32_t *corners = given->corners;
	int32_t scale = given->camera[3][3] >= 2.0f ? 2 : 1;
	int32_t rectangle[4];
	struct xgpu_world_ao_pass uniforms = *given;
	uint32_t width = (prepass.width + (uint32_t)scale - 1) / (uint32_t)scale;
	uint32_t height = (prepass.height + (uint32_t)scale - 1) / (uint32_t)scale;
	int axis;

	for (axis = 0; axis < 2; axis++)
	{
		int32_t size = (int32_t)(axis ? prepass.height : prepass.width);
		int32_t low = corners[axis] < 0 ? 0 : corners[axis] > size ? size : corners[axis];
		int32_t high = corners[axis + 2] < low ? low : corners[axis + 2] > size ? size : corners[axis + 2];

		rectangle[axis] = low / scale;
		rectangle[axis + 2] = (high + scale - 1) / scale;
	}
	/* (the last pass's occlusion kept as the history, this one's drawn
	into the other: two in turn) */
	{
		struct xgpu_vulkan_image *last = prepass.pixels;

		prepass.pixels = prepass.history;
		prepass.history = last;
	}
	prepass.pixels = prepass_image(prepass.pixels, XGPU_VULKAN_FORMAT_RGBA32F, width, height, 1);
	if (!prepass.history || xgpu_vulkan_image_description(prepass.history)->width != width ||
		xgpu_vulkan_image_description(prepass.history)->height != height)
		uniforms.history[0] = 0.0f;
	/* ("ray_traced": its scene built first, then the pass with ray
	queries; without them, or before the scene or the pipeline is made,
	the distance-field scene's rays) */
	{
		const struct xgpu_vulkan_pipeline_description *pass = &prepass.pass;

		if (uniforms.history[3] == 2.0f)
		{
			/* (with its filter, which reads its texels for the surfaces) */
			if (prepass.rays_shader && xgpu_vulkan_pipeline_ready(&prepass.rays) && prepass.filter_shader &&
				xgpu_vulkan_pipeline_ready(&prepass.filter) && xgpu_vulkan_rt_build())
			{
				pass = &prepass.rays;
				prepass.change_count = xgpu_vulkan_rt_ao_changes(&prepass.changes);
			}
			else
				uniforms.history[3] = 1.0f;
			/* (said as it begins and stops) */
			if ((pass == &prepass.rays) != prepass.rays_drawn)
			{
				prepass.rays_drawn = pass == &prepass.rays;
				host_logf(HOST_LOG_INFO, "vulkan: display.ambient_occlusion \"ray_traced\": the pass's rays %s",
					prepass.rays_drawn ? "traced by ray queries" : "stepped through the distance-field scene");
			}
		}
		if (prepass.pixels && rectangle[2] > rectangle[0] && rectangle[3] > rectangle[1] &&
			xgpu_vulkan_pipeline_ready(pass))
		{
			/* (the history, read where it is this window's and the same
			pass's) */
			if ((pass == &prepass.rays) != prepass.history_rays)
				uniforms.history[0] = 0.0f;
			prepass.history_rays = pass == &prepass.rays;
			prepass_pass_draw(prepass.pixels, rectangle, &uniforms, pass, uniforms.history[0] != 0.0f ?
				prepass.history : NULL);
			/* ("ray_traced": the surfaces read its filter's, where it is
			made; the pass's texels stay the next one's history) */
			if (pass == &prepass.rays && !(prepass.filtered = prepass_image(prepass.filtered,
				XGPU_VULKAN_FORMAT_RGBA32F, width, height, 1)))
				xgpu_vulkan_world_ao_set_pixels(NULL);
			else if (pass == &prepass.rays)
			{
				prepass_pass_draw(prepass.filtered, rectangle, &uniforms, &prepass.filter, prepass.pixels);
				xgpu_vulkan_world_ao_set_pixels(prepass.filtered);
				if (!prepass.filter_said)
				{
					prepass.filter_said = 1;
					host_logf(HOST_LOG_INFO, "vulkan: display.ambient_occlusion \"ray_traced\": its occlusion "
						"filtered (the 3x3 texels of the same surface)");
				}
			}
			else
				xgpu_vulkan_world_ao_set_pixels(prepass.pixels);
		}
	}
}

static void pt_deferred_flush(void)
{
	static unsigned char *no_lights;
	struct stream_target *color;
	struct xgpu_vulkan_image *decal_light;
	const unsigned char *cells;
	int can_fuse;

	if (!material.pt_deferred)
		return;
	coalesced_draw_flush();
	decal_run_end();
	material.pt_deferred = 0;
	decal_light = decal.pending ? decal.light : NULL;
	cells = lights_cells;
	if (!cells)
	{
		if (!no_lights)
			no_lights = calloc(1, DYNAMIC_LIGHTS_CELLS_SIZE);
		cells = no_lights;
	}
	xgpu_vulkan_pass_owner("PT");
	color = target_get(material.pt_snap.color_id);
	can_fuse = material.pt_snap.color_image &&
		xgpu_vulkan_image_storage(material.pt_snap.color_image);
	if (pending_clear.active)
	{
		int can_discard = pending_clear.has_color && !pending_clear.has_depth &&
			material.pt_snap.color_image == pending_clear.color_image && can_fuse &&
			xgpu_vulkan_lt_sky_atmo_active() && !material.pt_snap.clear_sky &&
			!xgpu_vulkan_lt2_bake_holding() && xgpu_vulkan_lt2_bake_lattice() && sky.frame > 0 &&
			material.pt_snap.full[0] <= 0 && material.pt_snap.full[1] <= 0 &&
			material.pt_snap.full[2] >= (int32_t)pending_clear.width &&
			material.pt_snap.full[3] >= (int32_t)pending_clear.height;

		if (can_discard)
		{
			pending_clear.has_color = 0;
			pending_clear.color_id = 0;
			pending_clear.color_image = NULL;
			pending_clear.active = 0;
			pt_pass_trace.discarded_clears++;
		}
		else
		{
			pending_clear_flush(1, 1, 0);
		}
	}
	xgpu_vulkan_lt2_set_decal_light(decal_light);
	xgpu_vulkan_lt_compose_target(can_fuse ? material.pt_snap.color_image : NULL,
		material.pt_snap.clear_sky);
	if (!xgpu_vulkan_lt_draw(prepass.inputs, &material.pt_snap.lt_pass, cells, &lights_block))
		xgpu_vulkan_rt_bounce_draw(prepass.inputs, &material.pt_snap.lt_pass);
	if (xgpu_vulkan_lt2_held())
		lt2_held_frame = 1;
	if (!xgpu_vulkan_lt2_held())
	{
		xgpu_vulkan_lt_compose_clear(material.pt_snap.clear_sky);
		if (xgpu_vulkan_lt_composed_inline())
		{
			material.composed = 1;
			if (color && color->image == material.pt_snap.color_image)
				color->written++;
		}
		else
		{
			material.composed = xgpu_vulkan_lt_compose(material.pt_snap.color_image,
				material.pt_snap.color_format, material.pt_snap.full, &material.pt_snap.lt_pass,
				prepass.inputs, decal_light, 0);
			if (material.composed && color && color->image == material.pt_snap.color_image)
				color->written++;
		}
		if (material.composed && xgpu_vulkan_lt2_pt_linear_hdr() && color &&
			color->image == material.pt_snap.color_image && color->format == XGPU_VULKAN_FORMAT_RGBA16F)
		{
			color->pt_linear = 1;
			stream.pt_linear_3d = 1;
		}
		refraction.copied_from = NULL;
	}
	xgpu_vulkan_lt2_set_decal_light(NULL);
	decal.pending = 0;
	decal.cleared = 0;
	if (!material.composed && !xgpu_vulkan_lt2_held())
		xgpu_vulkan_fail("material pass: the light not composed (%s%s): the structure left out",
			!material.pt_snap.color_image ? "no window colour" : !xgpu_vulkan_rt_bounce_image() ?
			"no light: " : "the compose's targets or pipeline",
			!material.pt_snap.color_image || xgpu_vulkan_rt_bounce_image() ? "" : "lt2 drew none");
	if (material.pt_vis_count)
	{
		uint32_t i;

		for (i = 0; i < material.pt_vis_count; i++)
			(void)xgpu_vulkan_lt2_visibility_rays(&material.pt_vis[i].record, material.pt_vis[i].counter);
		material.pt_vis_count = 0;
	}
	xgpu_vulkan_pass_owner(NULL);
	if (pt_pass_trace.active)
		pt_pass_trace_mark("pt_deferred_flush", material.pt_snap.color_image, NULL, sky.category);
	targets_bind();
}

static void stream_pt_build_fp_camera(float out[4][4], const float world_cam[4][4],
	const float world_clip[4][4], const float fp_clip[4][4])
{
	float t = world_cam[2][3];
	float r2, d2, mr, md;
	int k;

	if (!(t > 0.0f))
	{
		/* Derive FP tangent scale t_fp = tan(fp_fov/2) / tan(world_fov/2) = ||world_row1_perp|| / ||fp_row1_perp||
		 * so Mode 2 early flush (before PREPASS_END delivers viewmodel_projection_tangent_scale) is exact. */
		float w3_2 = world_clip[3][0] * world_clip[3][0] + world_clip[3][1] * world_clip[3][1] +
			world_clip[3][2] * world_clip[3][2];
		float f3_2 = fp_clip[3][0] * fp_clip[3][0] + fp_clip[3][1] * fp_clip[3][1] +
			fp_clip[3][2] * fp_clip[3][2];
		float w13 = w3_2 > 1.0e-12f ? (world_clip[1][0] * world_clip[3][0] + world_clip[1][1] * world_clip[3][1] +
			world_clip[1][2] * world_clip[3][2]) / w3_2 : 0.0f;
		float f13 = f3_2 > 1.0e-12f ? (fp_clip[1][0] * fp_clip[3][0] + fp_clip[1][1] * fp_clip[3][1] +
			fp_clip[1][2] * fp_clip[3][2]) / f3_2 : 0.0f;
		float wp2 = 0.0f, fp2 = 0.0f;

		for (k = 0; k < 3; k++)
		{
			float wp = world_clip[1][k] - w13 * world_clip[3][k];
			float fp = fp_clip[1][k] - f13 * fp_clip[3][k];
			wp2 += wp * wp;
			fp2 += fp * fp;
		}
		t = (wp2 > 1.0e-12f && fp2 > 1.0e-12f) ? sqrtf(wp2 / fp2) : 1.0f;
		if (!(t > 0.05f && t < 10.0f))
			t = 1.0f;
	}
	memcpy(out, world_cam, sizeof(float[4][4]));
	r2 = world_cam[2][0] * world_cam[2][0] + world_cam[2][1] * world_cam[2][1] + world_cam[2][2] * world_cam[2][2];
	d2 = world_cam[3][0] * world_cam[3][0] + world_cam[3][1] * world_cam[3][1] + world_cam[3][2] * world_cam[3][2];
	mr = r2 > 1.0e-12f ? (world_cam[1][0] * world_cam[2][0] + world_cam[1][1] * world_cam[2][1] +
		world_cam[1][2] * world_cam[2][2]) / r2 : 0.0f;
	md = d2 > 1.0e-12f ? (world_cam[1][0] * world_cam[3][0] + world_cam[1][1] * world_cam[3][1] +
		world_cam[1][2] * world_cam[3][2]) / d2 : 0.0f;
	for (k = 0; k < 3; k++)
	{
		float off = world_cam[2][k] * mr + world_cam[3][k] * md;
		out[1][k] = world_cam[1][k] - off + off * t;
		out[2][k] = world_cam[2][k] * t;
		out[3][k] = world_cam[3][k] * t;
	}
	out[2][3] = t;
}

static void stream_pt_primary_flush(const struct xgpu_world_ao_pass *end_pass)
{
	struct xgpu_world_ao_pass pass_use;
	struct xgpu_vulkan_image *depth_img;
	struct xgpu_vulkan_lt2_primary_params p;
	int prev_same_viewport, fp_valid, fp_prev_same;
	int axis;

	if (prepass.primary_drawn || !pt_primary_active() || !prepass.world_camera_captured)
		return;
	if (end_pass)
	{
		pass_use = *end_pass;
	}
	else
	{
		if (!prepass.begin_camera_valid)
			return;
		memset(&pass_use, 0, sizeof(pass_use));
		memcpy(pass_use.camera, prepass.begin_camera, sizeof(pass_use.camera));
		if (prepass.drawn_set && prepass.drawn_viewport[2] > 0 && prepass.drawn_viewport[3] > 0)
		{
			pass_use.corners[0] = prepass.drawn_viewport[0];
			pass_use.corners[1] = prepass.drawn_viewport[1];
			pass_use.corners[2] = prepass.drawn_viewport[0] + prepass.drawn_viewport[2];
			pass_use.corners[3] = prepass.drawn_viewport[1] + prepass.drawn_viewport[3];
		}
		else
		{
			pass_use.corners[0] = 0;
			pass_use.corners[1] = 0;
			pass_use.corners[2] = (int32_t)prepass.width;
			pass_use.corners[3] = (int32_t)prepass.height;
		}
		if (prepass.drawn_set)
		{
			float drawn[4];

			xgpu_vulkan_lt_drawn(pass_use.corners, (const float (*)[4])prepass.drawn_conversion,
				prepass.drawn_scale, prepass.drawn_offset, prepass.drawn_screen_offset,
				prepass.drawn_viewport, drawn);
			/* Use xgpu_vulkan_lt_drawn_camera (NOT xgpu_vulkan_lt_drawn_pass) so PREPASS_END's
			 * lt_drawn_before history state is never double-advanced! */
			xgpu_vulkan_lt_drawn_camera(pass_use.camera, drawn);
		}
		xgpu_vulkan_rt_set_camera(pass_use.camera);
	}

	depth_img = prepass_depth_image();
	if (end_pass)
		targets_bind();
	if (!depth_img || !material.targets[0] || !material.targets[2] ||
		!prepass.inputs || !prepass.guides || !xgpu_vulkan_rt_build())
		return;

	prev_same_viewport = prepass.prev_world_camera_valid &&
		!memcmp(prepass.prev_world_viewport, prepass.drawn_viewport, sizeof(prepass.prev_world_viewport));
	fp_valid = (xgpu_vulkan_lt2_primary_mode() == 2) && prepass.fp_camera_captured && !prepass.fp_d3d8_drawn;
	fp_prev_same = fp_valid && prepass.fp_prev_camera_valid &&
		!memcmp(prepass.prev_fp_viewport, prepass.drawn_viewport, sizeof(prepass.prev_fp_viewport));

	memset(&p, 0, sizeof(p));
	p.pass = &pass_use;
	p.depth = depth_img;
	p.diffuse = material.targets[0];
	p.specular = material.targets[1];
	p.emission = material.targets[2];
	p.inputs = prepass.inputs;
	p.guides = prepass.guides;
	memcpy(p.world_depth_line, prepass.world_depth_line, sizeof(p.world_depth_line));
	memcpy(p.world_depth_range, prepass.world_depth_range, sizeof(p.world_depth_range));
	memcpy(p.world_to_clip, prepass.world_to_clip, sizeof(p.world_to_clip));
	memcpy(p.prev_world_to_clip, prev_same_viewport ? prepass.prev_world_to_clip : prepass.world_to_clip,
		sizeof(p.prev_world_to_clip));
	if (fp_valid)
	{
		stream_pt_build_fp_camera(p.fp_camera, pass_use.camera, prepass.world_to_clip, prepass.fp_world_to_clip);
		memcpy(p.fp_world_to_clip, prepass.fp_world_to_clip, sizeof(p.fp_world_to_clip));
		memcpy(p.fp_prev_world_to_clip, fp_prev_same ? prepass.fp_prev_world_to_clip : prepass.fp_world_to_clip,
			sizeof(p.fp_prev_world_to_clip));
		memcpy(p.fp_depth_range, prepass.fp_depth_range, sizeof(p.fp_depth_range));
		p.fp_valid = 1;
		p.fp_prev_valid = fp_prev_same;
	}
	for (axis = 0; axis < 4; axis++)
		p.viewport[axis] = (float)prepass.drawn_viewport[axis];
	memcpy(p.rectangle, pass_use.corners, sizeof(p.rectangle));
	p.structure_mesh = prepass.structure_mesh;
	p.prev_valid = prev_same_viewport;

	if (xgpu_vulkan_lt2_primary_draw(&p))
	{
		material.drawn = 1;
		material.cleared = 1;
		prepass.primary_drawn = 1;
	}
	memcpy(prepass.prev_world_to_clip, prepass.world_to_clip, sizeof(prepass.prev_world_to_clip));
	memcpy(prepass.prev_world_viewport, prepass.drawn_viewport, sizeof(prepass.prev_world_viewport));
	prepass.prev_world_camera_valid = 1;
	if (fp_valid)
	{
		memcpy(prepass.fp_prev_world_to_clip, prepass.fp_world_to_clip, sizeof(prepass.fp_prev_world_to_clip));
		memcpy(prepass.prev_fp_viewport, prepass.drawn_viewport, sizeof(prepass.prev_fp_viewport));
		prepass.fp_prev_camera_valid = 1;
	}
	else
	{
		prepass.fp_prev_camera_valid = 0;
	}
}

static void stream_world_ao_prepass(void *context, const struct xgpu_stream_world_ao_prepass *record)
{
	struct stream_target *target = target_get(record->target);

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	stream.bound_mode = -1;
	lights_restart();
	/* (a map prepared: whether its draws are the pre-pass's in play, their
	twins made with them, prepass_twin_prepare) */
	if (stream.preparing)
	{
		prepass.twins = record->phase == XGPU_WORLD_AO_PREPASS_TWINS;
		return;
	}
	if (record->phase == XGPU_WORLD_AO_PREPASS_TWINS)
		return;
	if (record->phase == XGPU_WORLD_AO_PREPASS_BEGIN)
	{
		static const float zero[4];
		int32_t whole[1][4];

		/* Cancel any un-kicked air snapshot (e.g. menu/native transition) and wait for prior
		 * frame's async volumetric air pass before clearing prepass.inputs or rebuilding TLAS. */
		xgpu_vulkan_lt2_air_async_cancel();
		xgpu_vulkan_lt2_air_async_wait_prepass();

		material.walk_depth = 0;
		material.walk_depth_image = NULL;
		stream.pt_linear_3d = 0;
		material.models_seen = 0;
		material.prepass_motion_ready = motion.on;
		material.models_motion_skipped = 0;
		prepass.direct_depth = 0;
		prepass.end_depth_writes = 0;
		prepass.motion_depth_snapshotted = 0;
		prepass.replay_needed = 0;
		prepass.pt_wait_lattice = 0;
		material.pt_wait_lattice = 0;
		/* (the decals of the view before composed, before this one's light) */
		pt_deferred_flush();
		decal_compose_again();

		/* (what the surfaces read: 1, until the pass finds it) */
		xgpu_vulkan_world_ao_set_pixels(NULL);
		xgpu_vulkan_light_shadows_end();
		xgpu_vulkan_rt_bounce_end();
		if (!target || (!xgpu_vulkan_lt_mode() && !prepass_shaders()) || !prepass_tables())
			return;
		/* (debug.pass_times: the pre-pass's draws and its pass, to the END) */
		xgpu_vulkan_pass_owner(xgpu_vulkan_lt_mode() ? "G-BUFFER" : PASS_OWNER_AO);
		{
			struct xgpu_vulkan_image *pt_surf = NULL, *pt_mat = NULL;
			int prim_needs_storage = xgpu_vulkan_lt2_primary_mode() > 0 && xgpu_vulkan_pt_on() &&
				pt_fast_path_on();
			int want_pt_native = xgpu_vulkan_lt_mode() && material_replacing() && !(material.check > 0) &&
				xgpu_vulkan_rt_has_structure() && xgpu_vulkan_lt2_pt_native_gbuffer() &&
				xgpu_vulkan_lt2_primary_mode() > 0 && pt_fast_path_on();

			if (want_pt_native && xgpu_vulkan_lt2_pt_native_targets(target->width, target->height, &pt_surf, &pt_mat) &&
				(!prim_needs_storage || (xgpu_vulkan_image_storage(pt_surf) && xgpu_vulkan_image_storage(pt_mat))))
			{
				if (!prepass.inputs_aliased)
				{
					prepass_release_image(&prepass.inputs);
					if (prepass.guides)
					{
						xgpu_vulkan_lt_guides(NULL);
						prepass_release_image(&prepass.guides);
					}
				}
				prepass.inputs = pt_surf;
				prepass.guides = pt_mat;
				prepass.inputs_aliased = 1;
				prepass.pt_native = 1;
			}
			else
			{
				if (prepass.inputs_aliased)
				{
					xgpu_vulkan_lt_guides(NULL);
					prepass.inputs = NULL;
					prepass.guides = NULL;
					prepass.inputs_aliased = 0;
				}
				prepass.pt_native = 0;
				xgpu_vulkan_image_async_hint(1);
				prepass.inputs = prepass_image(prepass.inputs, XGPU_VULKAN_FORMAT_RGBA32_UINT, target->width, target->height, 1);
				xgpu_vulkan_image_async_hint(0);
			}
			if (!prepass.pt_native && stream.pt_lean_prepared && pt_primary_wanted() &&
				!xgpu_vulkan_lt2_bake_lattice() && stream.pt_wait_lattice_frames == 0)
			{
				prepass.pt_wait_lattice = 1;
				stream.pt_wait_lattice_frames++;
			}
		}
		/* (the ray-traced lighting: the twins' guides beside their inputs, the second
		colour attachment: xgpu_spirv.h's C1) */
		if (xgpu_vulkan_lt_mode())
		{
			int k, rain_storage = xgpu_vulkan_lt2_rain_active(), blood_storage = xgpu_vulkan_lt2_blood_active(), prim_storage;

			prepass_release_image(&prepass.pixels);
			prepass_release_image(&prepass.history);
			prepass_release_image(&prepass.filtered);
			prepass.rays_drawn = 0;
			if (!prepass.pt_native)
				prepass.guides = prepass_image(prepass.guides, XGPU_VULKAN_FORMAT_RGBA32_UINT, target->width,
					target->height, 1);
			xgpu_vulkan_lt_guides(prepass.guides);
			material.replaces = material_replacing();
			prim_storage = pt_primary_active();
			/* (the material pass's targets: material_draw; and the check's.
			Wave 67: omit STORAGE_BIT on raster-only MRTs to restore hardware DCC/FBC.) */
			material.targets[0] = prepass_image(material.targets[0], material_diffuse_format(), target->width,
				target->height, rain_storage || blood_storage || prim_storage);
			if (prepass.pt_native)
				prepass_release_image(&material.targets[1]);
			else
				material.targets[1] = prepass_image(material.targets[1], material_specular_format(), target->width,
					target->height, prim_storage);
			material.targets[2] = prepass_image(material.targets[2], material_emission_format(), target->width,
				target->height, blood_storage || prim_storage);
			if (material_fog_needed())
				material.targets[3] = prepass_image(material.targets[3], XGPU_VULKAN_FORMAT_RGBA16F, target->width,
					target->height, 0);
			else
				prepass_release_image(&material.targets[3]);
			/* The material writer uses prepass.inputs and prepass.guides directly
			   in play. Only the twin comparison needs a second pair of surfaces. */
			for (k = 0; k < 2; k++)
				if (material.replaces)
					prepass_release_image(&material.words[k]);
				else
					material.words[k] = prepass_image(material.words[k], XGPU_VULKAN_FORMAT_RGBA32_UINT,
						target->width, target->height, 1);
			if (material.untagged)
				memset(material.untagged, 0, XGPU_STREAM_PIPELINES * sizeof(uint32_t));
			if (material.counted)
				memset(material.counted, 0, XGPU_WORLD_RT_MATERIALS * sizeof(*material.counted));
			for (k = 0; k < 4; k++)
				if (material.check > 0)
					material.check_images[k] = prepass_image(material.check_images[k], XGPU_VULKAN_FORMAT_RGBA16F,
						target->width, target->height, 0);
				else
					prepass_release_image(&material.check_images[k]);
		}
		material.drawn = material.bound = material.cleared = 0;
		if (!prepass.inputs)
			return;
		/* (a walk played twice: the pre-pass begun from the window's depth,
		its own handed to the surfaces' walk at the END; when replacing twins
		under LT/PT, bind the window's depth+stencil directly in Pass 1 to
		avoid depth copies and write FP weapon stencil directly) */
		{
			static int unshared = -1;
			struct stream_target *depth = target_get(stream.depth);
			int cleared = 0;
			float value = 1.0f;
			int fog_needed = material_fog_needed();
			int collapsed = xgpu_vulkan_lt_mode() && material.replaces && !(material.check > 0) &&
				material.targets[0] && (prepass.pt_native || material.targets[1]) && material.targets[2] &&
				(!fog_needed || material.targets[3]) && prepass.guides;
			int want_direct_depth = collapsed && record->replay &&
				!debug_switch("HALO_WORLD_AO_DEPTH_UNSHARED", &unshared) &&
				depth && depth->depth && !depth->multisampled && depth->layers <= 1 && depth->image &&
				stream.views <= 1 && stream.samples <= 1 &&
				depth->width == target->width && depth->height == target->height &&
				xgpu_vulkan_image_description(depth->image)->format == XGPU_VULKAN_FORMAT_D24S8 &&
				xgpu_vulkan_image_description(depth->image)->samples <= 1;

			if (want_direct_depth)
			{
				/* Direct window depth: prepass.depth is unused unless a post-prepass
				 * depth write snapshots it under motion.on (allocated lazily in
				 * prepass_motion_depth_snapshot). Release any stale/unused copy. */
				if (prepass.depth && (!motion.on ||
					xgpu_vulkan_image_description(prepass.depth)->width != target->width ||
					xgpu_vulkan_image_description(prepass.depth)->height != target->height))
					prepass_release_image(&prepass.depth);
			}
			else
			{
				prepass.depth = prepass_image(prepass.depth, XGPU_VULKAN_FORMAT_D24S8, target->width, target->height, 0);
				if (!prepass.depth)
					return;
			}
			if (prepass.width != target->width || prepass.height != target->height || !pt_primary_active())
			{
				prepass.prev_world_camera_valid = 0;
				prepass.fp_prev_camera_valid = 0;
			}
			if (record->pass.camera[1][0] != 0.0f || record->pass.camera[1][1] != 0.0f ||
				record->pass.camera[1][2] != 0.0f)
			{
				memcpy(prepass.begin_camera, record->pass.camera, sizeof(prepass.begin_camera));
				prepass.begin_camera_valid = 1;
			}
			else
			{
				prepass.begin_camera_valid = 0;
			}
			prepass.world_camera_captured = 0;
			prepass.fp_camera_captured = 0;
			prepass.fp_d3d8_drawn = 0;
			prepass.primary_drawn = 0;
			prepass.width = target->width;
			prepass.height = target->height;
			prepass.begin_color = stream.color;
			prepass.begin_depth = stream.depth;
			prepass.begin_samples = stream.samples;
			prepass.begin_views = stream.views;
			prepass.begin_base = stream.base;
			prepass.begin_hud_group = stream.hud_group;
			prepass.active = 1;
			prepass.drawn_set = 0;
			sky.celestial_cleared_frame = 0;
			sky.scenery_cleared_frame = 0;
			sky.layer_has_celestial = 0;
			sky.layer_has_scenery = 0;
			material.composed = material.owned = 0;
			material.away = 0;
			if (want_direct_depth)
			{
				prepass.direct_depth = 1;
				prepass.primed_depth = stream.depth;
				if (depth->depth_cleared == depth->image && depth->depth_cleared_writes == depth->depth_writes)
				{
					cleared = 1;
					value = depth->depth_cleared_value;
				}
			}
			else
			{
				if (pending_clear.active && pending_clear.has_depth)
					pending_clear_flush(0, 1, 0);
				prepass.primed_depth = record->replay ? prepass_prime_begin(&cleared, &value) : 0;
			}
			whole[0][0] = whole[0][1] = 0;
			whole[0][2] = (int32_t)target->width;
			whole[0][3] = (int32_t)target->height;
			/* Collapse 5- or 6-MRT G-buffer + depth clear into one LOAD_OP_CLEAR pass when replacing twins */
			if (collapsed)
			{
				struct xgpu_vulkan_image *depth_img = prepass.direct_depth ? depth->image : prepass.depth;

				/* If window-begin deferred a full depth+stencil clear on this exact direct depth
				   target, this pass's depth+stencil LOAD_OP_CLEAR absorbs it cleanly (saves 1 pass + 1 clear). */
				if (pending_clear.active && pending_clear.has_depth &&
					prepass.direct_depth && cleared && depth &&
					pending_clear.depth_id == prepass.primed_depth &&
					pending_clear.depth_image == depth->image)
				{
					pending_clear.has_depth = 0;
					pending_clear.depth_id = 0;
					pending_clear.depth_image = NULL;
					if (!pending_clear.has_color)
						pending_clear.active = 0;
				}
				else if (pending_clear.active && pending_clear.has_depth)
				{
					pending_clear_flush(0, 1, 0);
				}

				xgpu_vulkan_set_motion_target(NULL, NULL);
				if (prepass.pt_native && pt_primary_active() && xgpu_vulkan_lt2_primary_mode() == 2)
				{
					/* Mode 2 VisBuf PT: VisBuf compute shade overwrites diffuse, emission,
					 * inputs, and guides for every hit pixel (vis.x != 0) and every downstream
					 * shader guards sky pixels with prepass.inputs.z != 0. Clear ONLY
					 * prepass.inputs + depth/stencil here (saves 99 MB/frame 4K VRAM clears on
					 * diffuse + emission); any rare fallback D3D8 material_draw lazily clears
					 * diffuse + emission on demand in material_bind(1). */
					xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
					xgpu_vulkan_set_target_views(prepass.inputs, depth_img, 0, 1);
					xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
						XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS |
						(prepass.primed_depth && !cleared ? 0 : XGPU_VULKAN_CLEAR_DEPTH) |
						(prepass.direct_depth && !cleared ? 0 : XGPU_VULKAN_CLEAR_STENCIL),
						zero, value, 0);
					material.bound = 0;
					material.cleared = 0;
					pt_pass_trace.prepass_mrt_clears_saved += 2u;
				}
				else if (prepass.pt_native)
				{
					/* Wave 64: 4-MRT PT-native clear — LOAD_OP_CLEAR on diffuse, emission, DI_SURF;
					 * LOAD_OP_DONT_CARE on PT_MAT (saves 132 MB/frame at 4K!). */
					struct xgpu_vulkan_image *extras[3] = {
						material.targets[2], prepass.inputs, prepass.guides
					};

					xgpu_vulkan_set_extra_targets(extras, 3, material.targets[0]);
					xgpu_vulkan_set_target_views(material.targets[0], depth_img, 0, 1);
					xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
						XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS |
						XGPU_VULKAN_CLEAR_EXTRAS | XGPU_VULKAN_CLEAR_SKIP_LAST_EXTRA |
						(prepass.primed_depth && !cleared ? 0 : XGPU_VULKAN_CLEAR_DEPTH) |
						(prepass.direct_depth && !cleared ? 0 : XGPU_VULKAN_CLEAR_STENCIL),
						zero, value, 0);
					material.bound = 1;
					material.cleared = 1;
				}
				else
				{
					struct xgpu_vulkan_image *extras[5] = {
						material.targets[1], material.targets[2], prepass.inputs, prepass.guides, material.targets[3]
					};

					xgpu_vulkan_set_extra_targets(extras, fog_needed ? 5 : 4, material.targets[0]);
					xgpu_vulkan_set_target_views(material.targets[0], depth_img, 0, 1);
					xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
						XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS | XGPU_VULKAN_CLEAR_EXTRAS |
						(prepass.primed_depth && !cleared ? 0 : XGPU_VULKAN_CLEAR_DEPTH) |
						(prepass.direct_depth && !cleared ? 0 : XGPU_VULKAN_CLEAR_STENCIL),
						zero, value, 0);
					material.bound = 1;
					material.cleared = 1;
				}
				if (pt_pass_trace.active)
					pt_pass_trace_mark("prepass_begin_clear",
						material.bound ? material.targets[0] : prepass.inputs, depth_img, sky.category);
			}
			else
			{
				if (pending_clear.active && pending_clear.has_depth)
					pending_clear_flush(0, 1, 0);
				if (xgpu_vulkan_lt_mode() && prepass.guides)
					xgpu_vulkan_set_motion_target(prepass.guides, prepass.inputs);
				xgpu_vulkan_set_target_views(prepass.inputs, prepass.depth, 0, 1);
				/* (the depth cleared where it is not the window's copy: to 1, or
				to the window's clear's depth, prepass_prime_begin) */
				xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS |
					(prepass.primed_depth && !cleared ? 0 : XGPU_VULKAN_CLEAR_DEPTH) | XGPU_VULKAN_CLEAR_STENCIL, zero,
					value, 0);
				if (pt_pass_trace.active)
					pt_pass_trace_mark("prepass_begin_clear", prepass.inputs, prepass.depth, sky.category);
			}
		}
		return;
	}
	if (record->phase == XGPU_WORLD_AO_PREPASS_END && prepass.active)
	{
		sky_deferred_end();
		/* (the material pass's targets, where they are bound, let go of) */
		if (material.bound)
		{
			xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
			material.bound = 0;
		}
		/* (the ray-traced lighting: the guides' attachment let go of) */
		if (xgpu_vulkan_lt_mode())
			xgpu_vulkan_set_motion_target(NULL, NULL);
		/* (HALO_LT_MATERIAL_CHECK_REPORT: the material draws' words against
		the twins') */
		material_words_check();
		const int32_t *corners = record->pass.corners;
		/* (the window's corners, forward glass's rays': glass_trace) */
		memcpy(glass.corners, corners, sizeof(glass.corners));
		int axis;

		prepass.active = 0;
		/* (the ray-traced lighting: the light pass's cameras the raster's, this frame's
		by its draws' conversion, the frame before's by that frame's: each
		pixel's ray the one its drawn sample was found along. No draw, no
		pixel with a surface: the cameras as given) */
		struct xgpu_world_ao_pass lt_pass = record->pass;

		if (prepass.drawn_set)
		{
			float drawn[4];

			xgpu_vulkan_lt_drawn(corners, (const float (*)[4])prepass.drawn_conversion, prepass.drawn_scale,
				prepass.drawn_offset, prepass.drawn_screen_offset, prepass.drawn_viewport, drawn);
			xgpu_vulkan_lt_drawn_pass(&lt_pass, drawn);
		}
		xgpu_vulkan_rt_set_camera(xgpu_vulkan_lt_mode() ? lt_pass.camera : record->pass.camera);

		if (pt_primary_active() && prepass.world_camera_captured && !prepass.primary_drawn)
			stream_pt_primary_flush(&lt_pass);

		if (!xgpu_vulkan_lt_mode())
			prepass_draw_occlusion(&record->pass);
		/* (display.shadows "ray_traced": the dynamic lights' shadows, from
		the pre-pass's inputs, for the lights the cells name:
		xgpu_vulkan_light_shadows.c) */
		/* (the ray-traced lighting: none, the experiment's own flashlight alone traced) */
		if (xgpu_vulkan_lt_mode())
			xgpu_vulkan_light_shadows_end();
		else
			xgpu_vulkan_light_shadows_draw(prepass.inputs, &record->pass, lights_cells ? (const uint32_t (*)[4])(lights_cells +
				(XGPU_DYNAMIC_LIGHTS_GRID_X * XGPU_DYNAMIC_LIGHTS_GRID_Y * XGPU_DYNAMIC_LIGHTS_GRID_Z +
				XGPU_DYNAMIC_LIGHTS_SHADOWED) * 16) : NULL);
		/* (display.rt_bounce: the dynamic lights' bounced light, from the
		pre-pass's inputs: xgpu_vulkan_gi.c; the ray-traced lighting, the flashlight's
		traced direct light in its place: xgpu_vulkan_lt.c) */
		{
			/* (M7: no lights' cells yet (a stream's first frames, before the
			game's lights first came): the frame has no dynamic lights, its
			cells as at the stream's start (zero, as lights_restart uploads
			them), so that the pass still draws this frame's light (the suns,
			the sky, the level's emitters, the bounce) and the compose has it,
			never a frame without its structure) */
			static unsigned char *no_lights;
			const unsigned char *cells = lights_cells;
			struct stream_target *color_now = target_get(stream.color);
			int32_t defer_full[4];
			int can_defer_pt = 0;

			if (!cells && xgpu_vulkan_lt_mode())
			{
				if (!no_lights)
					no_lights = calloc(1, DYNAMIC_LIGHTS_CELLS_SIZE);
				cells = no_lights;
			}
			/* (the window's fog, the light pass's medium: its fog
			constants as the game set them for the window, the vertex
			constants -88 to -85, rasterizer_xbox.c's _rasterizer_window_fog) */
			xgpu_vulkan_lt_fog_given((const float (*)[4])stream.constants[XGPU_VERTEX_CONSTANT_BIAS - 88]);
			/* (and the fog screen its last frame drew: fog_screen_give) */
			if (xgpu_vulkan_lt_mode())
				fog_screen_give();
			for (axis = 0; axis < 2; axis++)
			{
				int32_t size = (int32_t)(axis ? prepass.height : prepass.width);

				defer_full[axis] = corners[axis] < 0 ? 0 : corners[axis] > size ? size : corners[axis];
				defer_full[axis + 2] = corners[axis + 2] < defer_full[axis] ? defer_full[axis] :
					corners[axis + 2] > size ? size : corners[axis + 2];
			}
			if (xgpu_vulkan_pt_on() && prepass.direct_depth && material.replaces && !(material.check > 0) &&
				!prepass.replay_needed && material.drawn && !xgpu_vulkan_lt2_bake_holding() &&
				stream.views <= 1 && material.prepass_motion_ready == motion.on &&
				color_now && color_now->image && !(stream.samples > 1 && color_now->multisampled) &&
				defer_full[2] > defer_full[0] && defer_full[3] > defer_full[1])
			{
				struct stream_target *depth_now = target_get(prepass.primed_depth);

				if (record->replay && depth_now && depth_now->image && depth_now == target_get(stream.depth))
					can_defer_pt = 1;
			}
			if (can_defer_pt)
			{
				struct stream_target *depth_now = target_get(prepass.primed_depth);
				struct xgpu_vulkan_image *was_decal = decal.light;

				depth_now->written++;
				depth_now->depth_writes++;
				prepass.end_depth_writes = depth_now->depth_writes;
				prepass.motion_depth_snapshotted = 0;
				material.walk_depth = prepass.primed_depth;
				material.walk_depth_image = depth_now->image;
				material.models_walked = 0;
				prepass.primed_depth = 0;
				material.owned = 1;
				material.composed = 0;
				decal.light = prepass_image(decal.light, XGPU_VULKAN_FORMAT_RGBA16F,
					prepass.width, prepass.height, 0);
				if (decal.light && decal.light != was_decal)
				{
					static const float zero[4];
					int32_t whole[1][4] = { { 0, 0, (int32_t)prepass.width, (int32_t)prepass.height } };

					xgpu_vulkan_set_target_views(decal.light, NULL, 0, 1);
					xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR |
						XGPU_VULKAN_CLEAR_CHANNELS, zero, 1.0f, 0);
				}
				decal.cleared = 0;
				decal.pending = 0;
				decal.color = color_now->image;
				decal.format = color_now->format;
				memcpy(decal.rectangle, defer_full, sizeof(decal.rectangle));
				decal.pass = lt_pass;
				material.pt_snap.lt_pass = lt_pass;
				material.pt_snap.color_id = stream.color;
				material.pt_snap.color_image = color_now->image;
				material.pt_snap.color_format = color_now->format;
				memcpy(material.pt_snap.full, defer_full, sizeof(material.pt_snap.full));
				material.pt_snap.clear_sky = !(sky.window_drawn && sky.window_color == stream.color);
				material.pt_vis_count = 0;
				material.pt_deferred = 1;
				xgpu_vulkan_pass_owner(NULL);
				targets_bind();
				return;
			}
			if (xgpu_vulkan_lt_mode())
			{
				int clear_sky = !(sky.window_drawn && sky.window_color == stream.color);
				int can_fuse = material.replaces && !(material.check > 0) && material.drawn &&
					color_now && color_now->image && !(stream.samples > 1 && color_now->multisampled) &&
					xgpu_vulkan_image_storage(color_now->image);

				if (pending_clear.active)
				{
					int can_discard = pending_clear.has_color && !pending_clear.has_depth &&
						color_now && color_now->image == pending_clear.color_image && can_fuse &&
						xgpu_vulkan_lt_sky_atmo_active() && !clear_sky &&
						!xgpu_vulkan_lt2_bake_holding() && xgpu_vulkan_lt2_bake_lattice() && sky.frame > 0 &&
						defer_full[0] <= 0 && defer_full[1] <= 0 &&
						defer_full[2] >= (int32_t)pending_clear.width &&
						defer_full[3] >= (int32_t)pending_clear.height;

					if (can_discard)
					{
						pending_clear.has_color = 0;
						pending_clear.color_id = 0;
						pending_clear.color_image = NULL;
						pending_clear.active = 0;
						pt_pass_trace.discarded_clears++;
					}
					else
					{
						pending_clear_flush(1, 1, 0);
					}
				}
				xgpu_vulkan_lt2_set_decal_light(NULL);
				xgpu_vulkan_lt_compose_target(can_fuse ? color_now->image : NULL, clear_sky);
			}
			else if (pending_clear.active)
			{
				pending_clear_flush(1, 1, 0);
			}
			if (!xgpu_vulkan_lt_draw(prepass.inputs, xgpu_vulkan_lt_mode() ? &lt_pass : &record->pass, cells,
				&lights_block))
				xgpu_vulkan_rt_bounce_draw(prepass.inputs, &record->pass);
			if (xgpu_vulkan_lt2_held())
				lt2_held_frame = 1;
		}
		/* (the surfaces' walk, played next, from the pre-pass's depth) */
		if (prepass.direct_depth)
		{
			struct stream_target *depth = target_get(prepass.primed_depth);
			int keep_direct = record->replay ||
				(skip_d3d8_models() && pt_primary_active() &&
				 xgpu_vulkan_lt2_primary_mode() == 2 && prepass.primary_drawn);

			if (keep_direct && depth && depth->image && depth == target_get(stream.depth))
			{
				depth->written++;
				depth->depth_writes++;
				prepass.end_depth_writes = depth->depth_writes;
				prepass.motion_depth_snapshotted = 0;
				material.walk_depth = prepass.primed_depth;
				material.walk_depth_image = depth->image;
				material.models_walked = 0;
			}
			else
			{
				prepass.direct_depth = 0;
				prepass.motion_depth_snapshotted = 0;
			}
			prepass.primed_depth = 0;
		}
		else if (prepass.primed_depth)
			prepass_prime_end(record->replay);
		/* (the light applied once, M3: the structure's lit colour composed
		into the window from the material pass's targets and the light,
		whose passes the walk then leaves out: compose_skips) */
		material.composed = 0;
		material.pt_wait_lattice = prepass.pt_wait_lattice;
		prepass.pt_wait_lattice = 0;
		material.owned = xgpu_vulkan_lt_mode() && material.replaces && !(material.check > 0);
		if (material.owned)
		{
			struct stream_target *color = target_get(stream.color);
			int32_t full[4];

			for (axis = 0; axis < 2; axis++)
			{
				int32_t size = (int32_t)(axis ? prepass.height : prepass.width);

				full[axis] = corners[axis] < 0 ? 0 : corners[axis] > size ? size : corners[axis];
				full[axis + 2] = corners[axis + 2] < full[axis] ? full[axis] : corners[axis + 2] > size ? size :
					corners[axis + 2];
			}
			/* (no material draw this pre-pass, or an empty window: nothing
			for it to light, so nothing it leaves out) */
			if (!material.drawn || full[2] <= full[0] || full[3] <= full[1])
				material.composed = 1;
			/* (a multisampled window: never one with the ray-traced lighting,
			whose setting turns multisampling off (d3d8_device.c's
			anti_aliasing_read). A frame of the loading screen's hold for
			lt2's bake, whose lanes and light lt2 left out to give the bake
			the GPU, has no light to compose, nor the decals' (decal_draw):
			it is never shown, the hold letting go only after lt2's frames
			are whole again (xgpu_vulkan_lt2_bake.c's lt2_bake_hold_light),
			and one shown is a failure, stream_frame_end's) */
			else if (color && color->image && !(stream.samples > 1 && color->multisampled) &&
				!xgpu_vulkan_lt2_held())
			{
				/* Lazy decal.light clear: clear once on initial allocation/resize so its
				 * layout is never UNDEFINED, then clear on demand in decal_draw() only on
				 * frames that actually draw deferred decals (compose pass 0 skips sampling it). */
				struct xgpu_vulkan_image *was_decal = decal.light;

				decal.light = prepass_image(decal.light, XGPU_VULKAN_FORMAT_RGBA16F, prepass.width, prepass.height, 0);
				if (decal.light && decal.light != was_decal)
				{
					static const float zero[4];
					int32_t whole[1][4] = { { 0, 0, (int32_t)prepass.width, (int32_t)prepass.height } };

					xgpu_vulkan_set_target_views(decal.light, NULL, 0, 1);
					xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR |
						XGPU_VULKAN_CLEAR_CHANNELS, zero, 1.0f, 0);
				}
				decal.cleared = 0;
				decal.color = color->image;
				decal.format = color->format;
				memcpy(decal.rectangle, full, sizeof(decal.rectangle));
				decal.pass = lt_pass;
				xgpu_vulkan_lt_compose_clear(!(sky.window_drawn && sky.window_color == stream.color));
				if (xgpu_vulkan_lt_composed_inline())
				{
					material.composed = 1;
					color->written++;
				}
				else
					material.composed = xgpu_vulkan_lt_compose(color->image, color->format, full, &lt_pass,
						prepass.inputs, NULL, 0);
				if (material.composed && xgpu_vulkan_lt2_pt_linear_hdr() &&
					color->format == XGPU_VULKAN_FORMAT_RGBA16F)
				{
					color->pt_linear = 1;
					stream.pt_linear_3d = 1;
				}
				refraction.copied_from = NULL;
			}
			/* (M7: the light is this frame's, drawn above with its pipelines
			waited for (xgpu_vulkan_lt_draw), so the compose has it from the
			first frame; one not composed still is a failure, the structure
			left out of the picture: an error that fails the run (goat-rig's
			failed_signs), never the classic passes in its place, whose
			pipelines the map's preparation no longer makes) */
			if (!material.composed && !xgpu_vulkan_lt2_held())
				xgpu_vulkan_fail("material pass: the light not composed (%s%s): the structure left out",
					stream.samples > 1 ? "a multisampled window, which the ray-traced lighting turns off" :
					!color || !color->image ? "no window colour" : !xgpu_vulkan_rt_bounce_image() ?
					"no light: " : "the compose's targets or pipeline",
					stream.samples > 1 || !color || !color->image || xgpu_vulkan_rt_bounce_image() ? "" :
					"lt2 drew none");
		}
		xgpu_vulkan_pass_owner(NULL);
		targets_bind();
		return;
	}
	/* (_NONE: the surfaces read 1) */
	pt_deferred_flush();
	prepass.primed_depth = 0;
	prepass.direct_depth = 0;
	prepass.primary_drawn = 0;
	prepass.motion_depth_snapshotted = 0;
	prepass.replay_needed = 0;
	xgpu_vulkan_light_shadows_end();
	xgpu_vulkan_rt_bounce_end();
	if (prepass.active)
	{
		sky_deferred_end();
		prepass.active = 0;
		xgpu_vulkan_pass_owner(NULL);
		targets_bind();
	}
	xgpu_vulkan_world_ao_set_pixels(NULL);
}

/* called by host_render_stream.c at WORLD_AO_PREPASS_END (with replay): returns
1 when Pass 1 wrote the window's depth+stencil directly, compose owns and drew
all opaque lighting, and no draw/event in Pass 1 requires Pass-2 replay */
static int stream_world_ao_walk_skip(void *context)
{
	(void)context;
	if (!prepass.direct_depth || !material.owned || !(material.composed || material.pt_deferred) ||
		prepass.replay_needed || xgpu_vulkan_lt2_held() || stream.views > 1 ||
		material.prepass_motion_ready != motion.on)
		return 0;
	if (motion.on && material.models_seen > 0)
	{
		if (!skip_model_motion_replay() || !prepass.inputs || !prepass.guides ||
			motion_resolve_lt2_shader() == VK_NULL_HANDLE)
			return 0;
		material.models_motion_skipped = material.models_seen;
	}
	return 1;
}

/* ---------- display.hdr (port/linux/src/xgpu_hdr.h)

The front end's state, for the tone map and the core's encoding and
swapchain; and the tone map of each window's 3D view, a draw in the pass
that drew it (its multisampled attachments where it is drawn into them)
before the anti-aliasing and the HUD. */

static void stream_picture_top(void *context, uint32_t top)
{
	(void)context;
	xgpu_vulkan_picture_top(top ? (int)(top - 1) : -1);
}

/* display.gamma: the core's present curves an SDR frame by it */
static void stream_gamma(void *context, uint32_t gamma)
{
	float value;

	(void)context;
	memcpy(&value, &gamma, sizeof(value));
	xgpu_vulkan_gamma(value);
}

/* display.color_filter: the core's present shifts the frame's colours by it */
static void stream_color_filter(void *context, uint32_t value)
{
	(void)context;
	xgpu_vulkan_color_filter(value);
}

/* display.render_scale: the core's present scales a smaller frame up
sharply */
static void stream_sharp_upscale(void *context, uint32_t sharp)
{
	(void)context;
	xgpu_vulkan_sharp_upscale(sharp != 0);
}

/* debug.timings: the passes timed (xgpu_vulkan_pass_times_follow) */
static void stream_pass_times(void *context, uint32_t frames)
{
	(void)context;
	xgpu_vulkan_pass_times_follow((int)frames);
}

/* debug.pass_times: the game's renderer's category of the draws from now on */
static void stream_category(void *context, uint32_t category)
{
	(void)context;
	if (category != sky.category || category == TRACED_GLASS_CATEGORY)
		glass_batch_flush();
	coalesced_draw_flush();
	/* (the decals' categories ended: compose once after all decal layers, skipping
	XGPU_STREAM_CATEGORY_NONE between decal layers; flush before traced_glass so glass
	composites over decals) */
	if (material.pt_deferred && category != XGPU_STREAM_CATEGORY_NONE && !decal_categories(category) &&
		(decal.pending || (category != LENS_FLARE_OCCLUSION_SUBMIT_CATEGORY && category != 4u && category != 5u)))
		pt_deferred_flush();
	else if (decal.pending && category != XGPU_STREAM_CATEGORY_NONE && !decal_categories(category))
		decal_compose_again();
	/* (the view's queued transparents begun: its traced glass first) */
	if (category == TRACED_GLASS_CATEGORY && sky.category != TRACED_GLASS_CATEGORY)
		traced_glass();
	if ((sky.category == SKY_CATEGORY || sky.category == SKY_LIGHT_CATEGORY) !=
		(category == SKY_CATEGORY || category == SKY_LIGHT_CATEGORY))
	{
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_MATERIAL;
		stream.uniforms_dirty = 1;
	}
	sky.category = category;
	xgpu_vulkan_pass_category(category);
	if (sky.deferred && category != SKY_CATEGORY)
		sky_deferred_end();
	else if (prepass.active && category == SKY_CATEGORY && !sky.deferred)
		sky_deferred_begin();
}

/* display.hdr_gamut: the encoding's gamut */
static void stream_hdr_gamut(void *context, uint32_t value)
{
	(void)context;
	xgpu_vulkan_hdr_gamut((int)value);
}

/* display.hdr_peak_nits: the encoding's peak */
static void stream_hdr_peak_nits(void *context, uint32_t value)
{
	(void)context;
	xgpu_vulkan_hdr_peak_nits((int)value);
}

/* display.hdr_sdr_curve: the encoding's SDR curve */
static void stream_hdr_sdr_curve(void *context, uint32_t curve)
{
	(void)context;
	xgpu_vulkan_hdr_sdr_curve((int)curve);
}

/* HALO_HDR_MODE_SHOWN=faithful (checking: the workbench's answer key): a
recording's Punchy view shown Faithful, the light as it is under white, so
a classic recording made with display.hdr_mode "punchy" compares with the
light pass's without Punchy's lift; else the recording's mode */
static int hdr_mode_shown(int mode)
{
	static int faithful = -1;

	if (faithful < 0)
	{
		const char *given = getenv("HALO_HDR_MODE_SHOWN");

		faithful = given && !strcmp(given, "faithful");
	}
	return faithful && mode == XGPU_HDR_MODE_PUNCHY ? XGPU_HDR_MODE_FAITHFUL : mode;
}

static void stream_hdr(void *context, const struct xgpu_stream_hdr *record)
{
	(void)context;
	stream.hdr_active = record->active != 0 && stream.capabilities.color_read;
	xgpu_vulkan_hdr_state(stream.hdr_active, hdr_mode_shown((int)record->mode), (int)record->paper_white_nits,
		(int)record->paper_white, (int)record->ui_nits);
	/* (the tone map's pipeline for the back buffer's pass, made as HDR is
	chosen, not in the middle of a frame; prepare both depth and no-depth variants) */
	if (stream.hdr_active)
	{
		(void)xgpu_vulkan_post_prepare_hdr(XGPU_VULKAN_FORMAT_D24S8, 0, stream.preparing);
		(void)xgpu_vulkan_post_prepare_hdr(XGPU_VULKAN_FORMAT_NONE, 0, stream.preparing);
	}
}

static void stream_tone_map(void *context, const struct xgpu_stream_tone_map *record)
{
	struct stream_target *target = target_get(record->target);
	struct stream_target *depth = stream.color == record->target ? target_get(stream.depth) : NULL;
	struct xgpu_vulkan_image *color_image, *depth_image;
	struct xgpu_hdr_frame frame;
	float hdr[4];

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	pt_deferred_flush();
	if (pending_clear.active)
		pending_clear_flush(1, 1, 0);
	if (pt_pass_trace.active)
		pt_pass_trace_mark("pre_tone_map", stream.bound_color, stream.bound_depth, sky.category);
	if (!target || target->depth || target->format != XGPU_VULKAN_FORMAT_RGBA16F || target->layers > 1)
		return;
	/* (the attachments the view was drawn into: multisampled where they
	are, and both of a number of samples) */
	color_image = stream.samples && target->multisampled ? target->multisampled : target->image;
	depth_image = depth ? (stream.samples && depth->multisampled ? depth->multisampled : depth->image) : NULL;
	if (depth_image && xgpu_vulkan_image_description(depth_image)->samples !=
		xgpu_vulkan_image_description(color_image)->samples)
		depth_image = NULL;
	if (stream.preparing)
	{
		uint32_t samples = xgpu_vulkan_image_description(color_image)->samples;

		(void)xgpu_vulkan_post_prepare_hdr(XGPU_VULKAN_FORMAT_D24S8, samples, 1);
		(void)xgpu_vulkan_post_prepare_hdr(XGPU_VULKAN_FORMAT_NONE, samples, 1);
		return;
	}
	/* (debug, HALO_TONE_MAP_SKIP=1: the view left as drawn, as the game
	leaves it with debug.screenshot_halves, so that a replay of a recording
	made without that setting reads the view's light at exposure 1, before
	the tone map: tools/lt2_classic_drift.py's replay; read each time, as
	the replay's rt_set changes it) */
	{
		const char *skip = getenv("HALO_TONE_MAP_SKIP");

		if (skip && atoi(skip))
			return;
	}
	motion.jitter[0] = motion.jitter[1] = 0.0f;
	xgpu_vulkan_hdr_frame(&frame);
	hdr[0] = (float)frame.mode;
	hdr[1] = frame.peak;
	/* (the view's light over the UI's white; the display's full-frame
	peak, 0 none) */
	hdr[2] = frame.ui;
	hdr[3] = frame.full_frame;
	target->written++;
	if (color_image == target->multisampled)
		target->unresolved = 1;
	/* Pure-PT procedural HDR optical sun corona/bloom, unified RT weather precipitation, & volumetric blasts:
	 * composited at native output resolution in linear HDR right before tone mapping so
	 * highlights roll off cleanly on both HDR and SDR displays without temporal DLSS smearing.
	 * When auto_exposure is off and target is storage-capable RGBA16F, fuse HDR tone mapping
	 * directly into lt2_pt_sun_flare.comp to eliminate the separate 4K post_tone_map render pass. */
	{
		float paper_nits = frame.output == XGPU_HDR_OUTPUT_SDR ? XGPU_HDR_CAMERA_WHITE_NITS :
			frame.paper_white * (frame.output == XGPU_HDR_OUTPUT_SCRGB ? 80.0f : 10000.0f);
		int sun_tone_mapped = 0;

		/* Wave 70: On native/non-upscaled frames, kick async sharc_resolve + next-frame regir_build
		 * here (after transparents/water/glass finished reading frame N-1 SHaRC) to overlap post-FX + prepass. */
		xgpu_vulkan_lt2_air_async_kick();
		if ((xgpu_vulkan_pt_on() || (xgpu_vulkan_lt2_on() &&
			(xgpu_vulkan_lt2_weather_kind() != 0 || xgpu_vulkan_lt2_blasts_get(NULL) > 0u))) &&
			color_image == target->image && stream.samples <= 1 && stream.views <= 1)
		{
			const float *tm_hdr = (!frame.auto_exposure &&
				xgpu_vulkan_image_description(color_image)->format == XGPU_VULKAN_FORMAT_RGBA16F) ? hdr : NULL;
			if (xgpu_vulkan_image_storage(color_image))
				xgpu_vulkan_lt2_sun_flare_hdr(color_image, record->corners, tm_hdr, paper_nits, &sun_tone_mapped);
			else
			{
				const struct xgpu_vulkan_image_description *desc = xgpu_vulkan_image_description(color_image);
				struct xgpu_vulkan_image *scratch = traced_screen(desc);
				if (scratch)
				{
					xgpu_vulkan_image_copy_rectangle(color_image, 0, scratch, record->corners);
					if (xgpu_vulkan_lt2_sun_flare_hdr(scratch, record->corners, tm_hdr, paper_nits, &sun_tone_mapped))
						xgpu_vulkan_image_copy_rectangle(scratch, 0, color_image, record->corners);
				}
			}
		}
		xgpu_vulkan_dlss_rr_flush_linear(color_image);
		if (!sun_tone_mapped)
			xgpu_vulkan_post_tone_map(color_image, depth_image, record->corners, hdr, paper_nits);
		if (pt_pass_trace.active)
			pt_pass_trace_mark(sun_tone_mapped ? "tone_map_compute" : "post_tone_map",
				color_image, depth_image, sky.category);
	}
	/* Quarantine post-tonemap draws (sniper scope, night vision, HUD, reticle, menus, Bink) in sRGB. */
	stream.pt_linear_3d = 0;
	target->pt_linear = 0;
	/* (display.frame_generation's frame before its HUD: the tone mapped
	view once its lens flares are added over it, XGPU_MOTION_NONE_VIEW_DRAWN) */
	/* (the stream's targets again: the same, so that the pass goes on) */
	targets_bind();
}

/* ---------- visibility tests, frames */

static void stream_visibility_begin(void *context)
{
	(void)context;
	if (prepass.active)
		prepass.replay_needed++;
	glass_batch_flush();
	coalesced_draw_flush();
	xgpu_vulkan_visibility_begin();
	stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_VISIBILITY;
	stream.uniforms_dirty = 1;
}

static void stream_visibility_end(void *context, const struct xgpu_stream_visibility_end *record)
{
	(void)context;
	if (prepass.active)
		prepass.replay_needed++;
	glass_batch_flush();
	coalesced_draw_flush();
	/* (the count written for the game is of its pixels: divided by the
	samples one of them is) */
#ifdef HALO_VR
	if (host_vulkan_vr_active() && stream.capabilities.fragment_stores)
		xgpu_vulkan_visibility_end(record->slot, record->area * (float)(record->views > 1 ? record->views : 1),
			record->test);
	else
#endif
		xgpu_vulkan_visibility_end(record->slot, record->area * (float)(record->samples > 1 ? record->samples : 1),
			record->test);
	stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_VISIBILITY;
	stream.uniforms_dirty = 1;
}

/* a visibility test counted by rays (xgpu_stream.h's VISIBILITY_RAYS):
traced by lt2 (its count the GPU's own counter's, published with the
frame's others); a test that cannot be traced counts 0, as a test whose
draw counted nothing */
static void stream_visibility_rays(void *context, const struct xgpu_stream_visibility_rays *record)
{
	int64_t counter;

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	if (stream.preparing)
		return;
	counter = xgpu_vulkan_visibility_counter_take(record->slot, record->test);
	if (counter < 0)
		return;
	if (material.pt_deferred)
	{
		if (material.pt_vis_count < (uint32_t)(sizeof(material.pt_vis) / sizeof(material.pt_vis[0])))
		{
			material.pt_vis[material.pt_vis_count].record = *record;
			material.pt_vis[material.pt_vis_count].counter = (uint32_t)counter;
			material.pt_vis_count++;
			stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_VISIBILITY;
			stream.uniforms_dirty = 1;
			return;
		}
		pt_deferred_flush();
	}
	/* (traced by lt2's own kernel, xgpu_vulkan_lt2_visibility.c, whenever
	the ray-traced lighting is on, as the game sends the record only then) */
	if (xgpu_vulkan_lt2_on() && xgpu_vulkan_lt2_visibility_rays(record, (uint32_t)counter))
		targets_bind();
	stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_VISIBILITY;
	stream.uniforms_dirty = 1;
}

/* debug.agent_link's commands (xgpu_vulkan_dev.c) */
static void stream_dev_command(void *context, const char *text, uint32_t bytes)
{
	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	xgpu_vulkan_dev_command(text, bytes);
}

/* lt2's materials' names (xgpu_vulkan_lt2_materials.c) */
static void stream_lt_material_names(void *context, const struct xgpu_stream_lt_material_names *record)
{
	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	xgpu_vulkan_lt2_materials_names(record, record->size ? host_pointer(record->data) : NULL);
}

/* lt2's effects (xgpu_vulkan_lt2_effects.c) */
static void stream_lt_effects(void *context, const struct xgpu_stream_lt_effects *record)
{
	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	xgpu_vulkan_lt2_effects_capture(record, host_pointer(record->data));
}

/* the loading screen's hold for lt2's bake (xgpu_vulkan_lt2_bake.c) */
static uint32_t stream_bake_hold(void *context, int screen)
{
	(void)context;
	return xgpu_vulkan_lt2_bake_hold(screen);
}

static void stream_present(void *context, uint32_t back_buffer)
{
	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	stream.back_buffer = host_render_stream_loading_holds() ? 0 : back_buffer;
}

static void stream_frame_end(void *context)
{
	struct stream_target *back_buffer = target_get(stream.back_buffer);
	int present_window = !host_render_stream_loading_holds();

	(void)context;
	xgpu_vulkan_lt2_air_async_cancel();
	glass_batch_flush();
	coalesced_draw_flush();
	pt_deferred_flush();
	if (pending_clear.active)
		pending_clear_flush(1, 1, 0);
	if (pt_pass_trace.active)
		pt_pass_trace_mark("pre_frame_end_hud", stream.bound_color, stream.bound_depth, sky.category);
	/* (lt2's visibility tests of the frame traced, before its counts are
	read) */
	if (xgpu_vulkan_lt2_visibility_flush())
		targets_bind();
	/* (lt2's effects: this frame's are the next one's) */
	xgpu_vulkan_lt2_effects_frame_end();
	material.walk_depth = 0;
	material.walk_depth_image = NULL;
	material.models_motion_skipped = 0;
	prepass.direct_depth = 0;
	prepass.primary_drawn = 0;
	prepass.motion_depth_snapshotted = 0;
	prepass.replay_needed = 0;
	motion.drawn_dirty = 0;
	motion.drawn_written = 0;
	motion.drawn_target_image = NULL;
	stream.pt_linear_3d = 0;
	if (back_buffer)
		back_buffer->pt_linear = 0;
	decal_compose_again();
	decal_run_end();
	world_make_some();
	prepass.twins_made = 0;
	sky.frame++;
	xgpu_vulkan_surface_synth_frame(sky.frame);
	xgpu_vulkan_pass_owner(PASS_OWNER_MSAA_RESOLVE);
	target_resolve(back_buffer);
	/* (debug.pass_times: the frame's composition, encoding and present) */
	xgpu_vulkan_pass_owner(PASS_OWNER_FINAL);
#ifdef HALO_VR
	/* (the headset shows the frames: the window, hidden, is not presented
	to, which could wait for a display that never takes a frame) */
	if (host_vulkan_vr_active())
	{
		back_buffer = NULL;
		present_window = 0;
	}
#endif
	/* (the frame's GPU time read under its number, whenever it is read:
	the guest's rows take each frame's own) */
	xgpu_vulkan_gpu_time_tag(host_render_stream_frame_playing(), host_render_stream_gpu_frame);
	xgpu_vulkan_frame_end(back_buffer ? back_buffer->image : NULL, present_window);
	xgpu_vulkan_pass_owner(NULL);
	pt_pass_trace_end_frame();
	/* (debug.load_trace: each frame's end on the render thread, whose
	spacing tools/load_benchmark.py reads as the frames' times after a load) */
	if (stream.trace_frames)
		host_load_trace("vulkan.frame.end", "");
	if (stream.after_frames && !--stream.after_frames)
	{
		struct xgpu_vulkan_texture_statistics textures;

		xgpu_vulkan_textures_statistics_peek(&textures);
		host_load_trace("prepare.vulkan.after", "frames=600 made=%u remade=%u bytes=%llu misses=%u",
			textures.made - stream.after_textures.made, textures.remade - stream.after_textures.remade,
			(unsigned long long)(textures.bytes - stream.after_textures.bytes), stream.pipeline_misses);
	}
	/* (a frame of lt2's bake hold, its light left out, the structure with
	it, is never shown: the hold lets go after lt2's frames are whole again;
	one shown, the sky over an empty world, fails the run) */
	if (lt2_held_frame && back_buffer && present_window)
		xgpu_vulkan_fail("a frame of the loading screen's hold for lt2's bake shown: its light left out, the "
			"structure with it");
	lt2_held_frame = 0;
	/* (a view's ownership given back within its frame alone; a window's
	sky, its frame's) */
	material.away = 0;
	sky.window_drawn = 0;
	sky.layer_has_celestial = 0;
	sky.layer_has_scenery = 0;
	sky.layer_target = NULL;
	xgpu_vulkan_lt_sky_atmo_set_layers(NULL, NULL, 0, 0);
	stream.back_buffer = 0;
	xgpu_vulkan_textures_frame_end();
	/* (the GPU's time so far, for the guest: a report's) */
	{
		int measured;
		uint64_t gpu_nanoseconds = xgpu_vulkan_gpu_nanoseconds(&measured);

		if (measured)
			host_render_stream_gpu_time(gpu_nanoseconds);
	}
	if (stream.statistics)
	{
		static uint32_t frames;

		if (++frames % 600 == 0)
		{
			struct xgpu_vulkan_statistics statistics;
			struct xgpu_vulkan_texture_statistics textures;

			xgpu_vulkan_statistics(&statistics);
			xgpu_vulkan_textures_statistics(&textures);
			host_logf(HOST_LOG_INFO, "vulkan: %u frames: %u submissions, %u passes, %u draws, %u clears (%u drawn), "
				"%u attachment loads, %u attachment clears, %u texture sets written, %u reused, %u pipelines made "
				"(%.1f ms), %u uploads ordered, %u early, %llu ring bytes; %u stores discarded (%u at frames' ends), "
				"%u resolves in passes, %u skipped, %u in light; %u passes continued, %u put aside, %u buffers renamed; "
				"textures %u made, %u remade, %u images, %u effects' thicknesses baked (%.1f ms apart, %.1f ms making them); "
				"GPU %.3f ms a frame, %.3f ms between frames",
				statistics.frames, statistics.submissions, statistics.passes, statistics.draws, statistics.clears,
				statistics.clears_as_draws, statistics.attachment_loads, statistics.attachment_clears,
				statistics.texture_sets_written,
				statistics.texture_sets_reused,
				statistics.pipelines_made, statistics.pipeline_seconds * 1000.0, statistics.uploads_ordered,
				statistics.uploads_early, (unsigned long long)statistics.ring_bytes, statistics.stores_discarded,
				statistics.frame_end_discards, statistics.resolves_in_pass, statistics.resolves_skipped,
				statistics.resolves_in_light, statistics.passes_continued, statistics.passes_aside, statistics.buffers_renamed, textures.made, textures.remade,
				textures.images, textures.thickness, textures.thickness_seconds * 1000.0,
				textures.thickness_landing_seconds * 1000.0,
				statistics.gpu_frames ? statistics.gpu_milliseconds / statistics.gpu_frames : 0.0,
				statistics.frames_timed ? statistics.frame_seconds * 1000.0 / statistics.frames_timed : 0.0);
			host_logf(HOST_LOG_INFO, "vulkan: %u frames: %u depth copies for the draws that sample it", 600u,
				stream.depth_copies);
			stream.depth_copies = 0;
		}
	}
	/* (each stage's texture looked for at least once a frame, so that the
	cache sees it used and keeps it: textures_bind; and its sampler) */
	stream.textures_dirty = TEXTURES_ALL;
	memset(stream.sampler_valid, 0, sizeof(stream.sampler_valid));
	/* (debug.agent_link's commands, for the next frame whole) */
	xgpu_vulkan_dev_frame_end();
	pt_pass_trace_begin_frame();
}

static void stream_open(void *context, void *ring, uint32_t ring_size, volatile uint32_t *visibility)
{
	(void)context;
	xgpu_vulkan_lt2_air_async_wait();
	xgpu_vulkan_lt2_air_async_cancel();
	glass_batch_flush();
	coalesced_draw_flush();
	memset(&pending_clear, 0, sizeof(pending_clear));
	pt_pass_trace_reset_map();
	stream.bound_mode = -1;
	refraction.copied_from = NULL;
	prepass.prev_world_camera_valid = 0;
	stream.ring = ring;
	stream.ring_size = ring_size;
	xgpu_vulkan_set_stream_ring(ring, ring_size);
	xgpu_vulkan_set_visibility_output(visibility);
}

static uint64_t stream_fence(void *context)
{
	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	return xgpu_vulkan_fence();
}

static void stream_wait(void *context, uint64_t fence)
{
	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	xgpu_vulkan_wait(fence);
}

static int stream_fence_ready(void *context, uint64_t fence)
{
	(void)context;
	return xgpu_vulkan_fence_ready(fence);
}

static void stream_initialize(void *context, struct xgpu_stream_capabilities *capabilities)
{
	(void)context;
	xgpu_vulkan_capabilities(&stream.capabilities);
	memset(capabilities, 0, sizeof(*capabilities));
	capabilities->largest_target = (int32_t)stream.capabilities.largest_target;
	capabilities->most_samples = (int32_t)stream.capabilities.samples;
	capabilities->most_anisotropy = (int32_t)stream.capabilities.anisotropy;
	/* (visibility counts from occlusion queries, not the pixel shaders, but
	where the device's queries are the costlier) */
	capabilities->sample_counting = stream.capabilities.shader_visibility != 0;
	if (capabilities->sample_counting)
		xgpu_vulkan_visibility_count_samples(1);
	capabilities->cutout_prepass = (uint8_t)((stream.capabilities.alpha_test_drop ? 1 : 0) |
		(stream.capabilities.cutout_prepass ? 2 : 0));
	capabilities->clear_alone = stream.capabilities.clear_alone != 0;
	capabilities->draw_bounds = stream.capabilities.draw_bounds != 0;
	capabilities->bgra_vertex_colors = 1;
	capabilities->base_vertex = 1;
	capabilities->sample_mask = 1;
	capabilities->mixed_constant_blend = 1;
	/* (the lights' block and cells are made with the device) */
	capabilities->dynamic_lights = 1;
	capabilities->dynamic_lights_preparable = 1;
	/* (display.hdr: the half floats, the draws' tags blended in their
	shaders, reading the pixels they draw over, the tone map in place:
	where the device reads its colour attachments, the desktop's) */
	capabilities->hdr = stream.capabilities.color_read != 0;
	/* (display.ambient_occlusion "ray_traced": xgpu_vulkan_rt.c) */
	capabilities->ray_queries = (uint8_t)((stream.capabilities.ray_queries != 0) |
		(stream.capabilities.pt_recommended ? 2 : 0));
	/* (display.output_depth: RGBA16's 16-bit channels) */
	capabilities->deep_sdr = stream.capabilities.deep_sdr != 0;
	/* (display.soft_particles: the VR effects' soft fade in a draw of no
	views, the depth target sampled where it is, in a pass that writes none
	of it: effect_textures. Not Android's: a phone's tile GPU would store
	and load its tiles at each such pass) */
#ifndef __ANDROID__
	capabilities->soft_effects = 1;
#endif
	/* (display.temporal_aa "fsr": xgpu_vulkan_fsr.c) */
	capabilities->temporal_upscale = (uint8_t)stream.capabilities.temporal_fsr;
	/* (display.temporal_aa "dlss": xgpu_vulkan_dlss.c; its bit 2
	display.frame_generation "dlss", xgpu_vulkan_framegen.h: a game that
	knows only the first takes either as DLSS) */
	capabilities->temporal_dlss = (uint8_t)((stream.capabilities.temporal_dlss != 0) |
		(xgpu_vulkan_framegen_available(XGPU_VULKAN_FRAMEGEN_DLSS) ? 2 : 0));
	/* (the DLSS add-on's download offered: an NVIDIA GPU, dlss_addon.c) */
	capabilities->dlss_gpu = stream.capabilities.dlss_gpu != 0;
	/* (the ray-traced lighting's Ray Reconstruction: the game's jitter
	its guide's) */
	capabilities->ray_reconstruction = stream.capabilities.ray_reconstruction != 0;
	capabilities->rt_budget = (uint8_t)(stream.capabilities.rt_budget / 8 > 255 ? 255 : stream.capabilities.rt_budget / 8);
	snprintf(capabilities->device, sizeof(capabilities->device), "%s", stream.capabilities.device);
}

/* GPUS: the devices display.gpu could choose (xgpu_vulkan.c's physical_choose) */
static void stream_gpus(void *context, struct xgpu_stream_gpus *gpus)
{
	(void)context;
	xgpu_vulkan_gpus(gpus);
}

/* after a map's preparation, a pipeline of the light pass's own kernels (its
draws, its guides', its denoiser's, the compose's, the scale's) asked for in
play: one preparation missed (the game's draws' are said where they are
drawn) */
static void stream_pipeline_watched(const struct xgpu_vulkan_pipeline_description *description)
{
	const char *vertex = xgpu_vulkan_lt_kernel_name(description->vertex_shader);
	const char *pixel = xgpu_vulkan_lt_kernel_name(description->pixel_shader);

	if (!vertex || !pixel || stream.preparing || !stream.prepared ||
		(stream.pt_lean_prepared && !pt_primary_wanted()))
		return;
	stream.pipeline_misses++;
	host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: the light pass's %s, colour %u, motion %u, "
		"extras %u %u %u, total %u", pixel, (unsigned)description->color_format, (unsigned)description->motion_format,
		(unsigned)description->extra_formats[0], (unsigned)description->extra_formats[1],
		(unsigned)description->extra_formats[2], stream.pipeline_misses);
}

static void stream_prepare(void *context)
{
	const char *detail = getenv("HALO_LOAD_TRACE_DETAIL");

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	stream.trace_pipeline_descriptions = host_load_trace_enabled() && detail && *detail && strcmp(detail, "0");
	/* (called only from the preparation's waits for its compilers and lt2's
	kernels: the render thread idle, its picture at its own pace) */
	xgpu_vulkan_preparation_service(host_render_stream_loading_service_waiting);
	stream.preparing = 1;
	stream.pt_lean_prepared = 0;
	stream.pt_wait_lattice_frames = 0;
	stream.prepare_skipped = 0;
	prepass.pt_wait_lattice = 0;
	material.pt_wait_lattice = 0;
	pt_linear.prepare_variant = 0;
	stream.lt_prepared = 0;
	prepass.prev_world_camera_valid = 0;
	material.replaces = material_replacing();
	rt_shadows.preparing = 0;
	contact_shadows.preparing = 0;
	stream.prepare_pipelines = xgpu_vulkan_pipeline_count();
	stream.trace_preparing = host_load_trace_enabled();
	memset(stream.trace_seconds, 0, sizeof(stream.trace_seconds));
	memset(stream.trace_counts, 0, sizeof(stream.trace_counts));
	xgpu_vulkan_statistics_peek(&stream.trace_statistics);
	xgpu_vulkan_textures_statistics_peek(&stream.trace_textures);
}

static uint32_t stream_prepared(void *context)
{
	double started = host_load_trace_clock(CLOCK_MONOTONIC), finished;

	(void)context;
	glass_batch_flush();
	coalesced_draw_flush();
	xgpu_vulkan_preparation_service(NULL);
	/* the effects' thicknesses its draws asked for (baked meanwhile, beside
	the pipelines), made before play: none of its first frames draws an
	effect without one. Not past THICKNESS_SETTLE_SECONDS: those still on
	their way come back in play, between frames */
	{
		double waited = host_load_trace_clock(CLOCK_MONOTONIC);
		uint32_t made = xgpu_vulkan_textures_thickness_settle(THICKNESS_SETTLE_SECONDS);

		if (made)
			host_logf(HOST_LOG_INFO, "vulkan: map preparation's effects' thicknesses: %u made, %.0f ms waited for",
				made, (host_load_trace_clock(CLOCK_MONOTONIC) - waited) * 1000.0);
	}
	finished = host_load_trace_clock(CLOCK_MONOTONIC);
	if (stream.trace_preparing)
	{
		struct xgpu_vulkan_statistics now;
		struct xgpu_vulkan_texture_statistics textures;
		int stage;
		static const char *names[4] = { "textures", "uniforms", "vertices_indices", "draw" };

		xgpu_vulkan_statistics_peek(&now);
		xgpu_vulkan_textures_statistics_peek(&textures);
		host_load_trace("prepare.vulkan.work", "draws=%u passes=%u submissions=%u ring_bytes=%llu waits=%llu wait_seconds=%.6f",
			now.draws - stream.trace_statistics.draws, now.passes - stream.trace_statistics.passes,
			now.submissions - stream.trace_statistics.submissions,
			(unsigned long long)(now.ring_bytes - stream.trace_statistics.ring_bytes),
			(unsigned long long)(now.waits - stream.trace_statistics.waits), now.wait_seconds - stream.trace_statistics.wait_seconds);
		host_load_trace("prepare.vulkan.textures", "made=%u remade=%u images=%u bytes=%llu thickness=%u "
			"thickness_seconds=%.6f coverage=%u coverage_seconds=%.6f",
			textures.made - stream.trace_textures.made, textures.remade - stream.trace_textures.remade,
			textures.images - stream.trace_textures.images, (unsigned long long)(textures.bytes - stream.trace_textures.bytes),
			textures.thickness - stream.trace_textures.thickness,
			textures.thickness_seconds - stream.trace_textures.thickness_seconds,
			textures.coverage - stream.trace_textures.coverage,
			textures.coverage_seconds - stream.trace_textures.coverage_seconds);
		for (stage = 0; stage < 4; stage++)
			host_load_trace("prepare.vulkan.stage", "stage=%s count=%llu seconds=%.6f", names[stage],
				(unsigned long long)stream.trace_counts[stage], stream.trace_seconds[stage]);
		stream.trace_preparing = 0;
		stream.after_textures = textures;
		stream.after_frames = 600;
	}
	/* Clearing the preparation service drains queued native descriptions.
	The reply follows compilation of every requested layout and target. */
	{
		uint64_t made_pipelines = xgpu_vulkan_pipeline_count() - stream.prepare_pipelines;

		if (stream.prepare_skipped > 0)
			host_logf(HOST_LOG_INFO, "vulkan: map preparation made %llu pipelines (%llu total) (skipped %llu non-PT pipelines)",
				(unsigned long long)made_pipelines,
				(unsigned long long)xgpu_vulkan_pipeline_count(),
				(unsigned long long)stream.prepare_skipped);
		else
			host_logf(HOST_LOG_INFO, "vulkan: map preparation made %llu pipelines (%llu total)",
				(unsigned long long)made_pipelines,
				(unsigned long long)xgpu_vulkan_pipeline_count());
		stream.preparing = 0;
		stream.prepared = 1;
		memset(&pending_clear, 0, sizeof(pending_clear));
		pt_pass_trace_reset_map();
		xgpu_vulkan_pipelines_in_play(1);
		xgpu_vulkan_pipeline_watch(stream_pipeline_watched);
		prepass.twins = 0;
		motion.preparing = 0;
		pt_linear.prepare_variant = 0;
		/* Offload the ~126 MB pipeline cache disk write to a background thread
		 * when preparation actually created new pipelines (0 ms render-thread
		 * I/O stall; exit/suspend still flushes synchronously). */
		if (made_pipelines > 0)
			xgpu_vulkan_pipeline_cache_save_async();
	}
	return started >= 0.0 && finished >= started ? (uint32_t)((finished - started) * 1000.0) : 0;
}

void xgpu_vulkan_stream_wait_world(int wait)
{
	stream.wait_world = wait;
}

void xgpu_vulkan_stream_debug(int statistics, const char *shader_folder)
{
	stream.statistics = statistics != 0;
	stream.shader_folder = shader_folder && *shader_folder ? shader_folder : NULL;
}

const struct host_render_backend *xgpu_vulkan_stream_backend(void)
{
	static struct host_render_backend backend;

	if (!backend.open)
	{
		xgpu_vulkan_capabilities(&stream.capabilities);
		stream.trace_frames = host_load_trace_enabled();
		backend.open = stream_open;
		backend.fence = stream_fence;
		backend.wait = stream_wait;
		/* (else the render thread waits for each frame's fence:
		HALO_VULKAN_FENCE_WAIT) */
		if (stream.capabilities.completion_told && xgpu_vulkan_completion_notify(host_render_stream_gpu_passed))
			backend.fence_ready = stream_fence_ready;
		backend.initialize = stream_initialize;
		backend.gpus = stream_gpus;
		backend.target_create = stream_target_create;
		backend.target_delete = stream_target_delete;
		backend.target_multisample = stream_target_multisample;
		backend.target_resolve = stream_target_resolve;
		backend.set_targets = stream_set_targets;
		backend.clear = stream_clear;
		backend.clear_target = stream_clear_target;
		backend.read_target = stream_read_target;
		backend.read_target_halves = stream_read_target_halves;
		backend.read_target_later = stream_read_target_later;
		backend.set_textures = stream_set_textures;
		backend.set_constants = stream_set_constants;
		backend.vertex_program = stream_vertex_program;
		backend.vertex_lighting = stream_vertex_lighting;
		backend.pipeline_define = stream_pipeline_define;
		backend.pipeline = stream_pipeline;
		backend.pipeline_stand_in = stream_pipeline_stand_in;
		backend.draw_state = stream_draw_state;
		backend.mirror_write = stream_mirror_write;
		backend.set_vertices = stream_set_vertices;
		backend.draw = stream_draw;
		backend.draw_indices = stream_draw_indices;
		backend.draw_indexed = stream_draw_indexed;
		backend.draw_immediate = stream_draw_immediate;
		backend.visibility_begin = stream_visibility_begin;
		backend.visibility_end = stream_visibility_end;
		backend.visibility_rays = stream_visibility_rays;
		backend.lt_effects = stream_lt_effects;
		backend.lt_material_names = stream_lt_material_names;
		backend.present = stream_present;
		backend.loading = xgpu_vulkan_loading;
		backend.loading_owned = xgpu_vulkan_loading_owned;
		backend.bake_hold = stream_bake_hold;
		backend.loading_art = xgpu_vulkan_loading_art;
		backend.loading_art_source = xgpu_vulkan_loading_art_source;
		backend.loading_scene = xgpu_vulkan_loading_scene;
		backend.dev_command = stream_dev_command;
		backend.loading_progress = xgpu_vulkan_loading_progress;
		backend.loading_mode = xgpu_vulkan_loading_mode;
		backend.loading_caption = xgpu_vulkan_loading_caption;
		backend.preparation_progress = xgpu_vulkan_preparation_progress;
		backend.frame_end = stream_frame_end;
		backend.prepare = stream_prepare;
		backend.prepared = stream_prepared;
		backend.dynamic_lights_prepare = stream_dynamic_lights_prepare;
		backend.dynamic_lights_upload = stream_dynamic_lights_upload;
		backend.dynamic_lights_change = stream_dynamic_lights_change;
		backend.dynamic_lights_halos = stream_dynamic_lights_halos;
		backend.dynamic_lights_world = stream_dynamic_lights_world;
		backend.anti_aliasing_prepare = stream_anti_aliasing_prepare;
		backend.anti_alias = stream_anti_alias;
		backend.hdr = stream_hdr;
		backend.tone_map = stream_tone_map;
		backend.picture_top = stream_picture_top;
		backend.gamma = stream_gamma;
		backend.color_filter = stream_color_filter;
		backend.sharp_upscale = stream_sharp_upscale;
		backend.hdr_sdr_curve = stream_hdr_sdr_curve;
		backend.hdr_peak_nits = stream_hdr_peak_nits;
		backend.hdr_gamut = stream_hdr_gamut;
		backend.pass_times = stream_pass_times;
		backend.category = stream_category;
		backend.panini = stream_panini;
		/* display.ambient_occlusion "world" (#578, docs/world-ao.md): the
		field's 3D image (XGPU_SPIRV_BINDING_WORLD_SDF) and the window's block
		(XGPU_SPIRV_BINDING_WORLD_AO), both in XGPU_SPIRV_SET_OCCLUSION */
		backend.world_ao_field = stream_world_ao_field;
		backend.world_ao_cascades = stream_world_ao_cascades;
		backend.world_ao_window = stream_world_ao_window;
		backend.world_ao_prepass = stream_world_ao_prepass;
		backend.world_ao_walk_skip = stream_world_ao_walk_skip;
		/* display.temporal_aa's motion */
		backend.motion = stream_motion;
		backend.rt_shadows = stream_rt_shadows;
		backend.rt_bounce = stream_rt_bounce;
		backend.lt_lights = xgpu_vulkan_lt_lights_receive;
		backend.lt_level_started = xgpu_vulkan_lt_level_started_receive;
		backend.fog = stream_fog;
		backend.contact_shadows = stream_contact_shadows;
		/* ... "ray_traced"'s scene (xgpu_vulkan_rt.c), where the device has
		ray queries */
		backend.world_ao_mesh = stream_world_ao_mesh;
		backend.world_ao_instances = stream_world_ao_instances;
		backend.world_rt_keyframes = stream_world_rt_keyframes;
		backend.photo_mode = stream_photo_mode;
#ifdef HALO_VR
		host_vulkan_vr_backend(&backend);
#endif
	}
	return &backend;
}
