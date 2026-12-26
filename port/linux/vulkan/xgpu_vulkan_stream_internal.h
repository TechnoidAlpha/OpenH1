/*
XGPU_VULKAN_STREAM_INTERNAL.H

Internal shared state, types, and cross-module prototypes for the split Vulkan
command-stream implementation:
  - xgpu_vulkan_stream.c        : core state, targets, textures, contact shadows, AA, HDR, lifecycle, backend vtable
  - xgpu_vulkan_stream_state.c  : constants, shaders/SPIR-V, pipelines, uniforms, vertex inputs, draw_pipeline, world prep
  - xgpu_vulkan_stream_draw.c   : draw dispatch, fog, sky capture/layers, glass/refraction batching, deferred decals
  - xgpu_vulkan_stream_passes.c : enhanced dynamic lights & halos, ray-traced shadows, temporal AA motion
  - xgpu_vulkan_stream_pt.c     : LT2/PT pre-pass, material G-buffer pass, PT primary/deferred flush, sky planets
*/

#ifndef XGPU_VULKAN_STREAM_INTERNAL_H
#define XGPU_VULKAN_STREAM_INTERNAL_H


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


/* the mirror's segments: 4 MB of the contiguous window each */
#define MIRROR_SEGMENT_SIZE 0x400000u
#define MIRROR_SEGMENT_MAXIMUM 64
#define PROGRAM_BUCKETS 256
/* the uniforms' and constants' sizes in the ring: the draw set's ranges
(xgpu_vulkan.c draw_set_make) */
#define UNIFORMS_RANGE 2048
#define CONSTANTS_RANGE (192 * 16)


#define DYNAMIC_LIGHTS_CELLS_SIZE XGPU_DYNAMIC_LIGHTS_CELLS_BYTES
#define SCREEN_CONVERSION (96 - 38)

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
	/* Lazy format/extent/usage/sample-matched sibling image for zero-copy
	full-rect ping-pong swaps (vkstream_target_ping_pong_acquire /
	vkstream_target_ping_pong_commit), destroyed cleanly on target deletion,
	recreation, or borrow. */
	struct xgpu_vulkan_image *ping_pong;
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


struct vkstream_state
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
	/* Wave 23A: zero-copy stream_target ping-pong swaps (HALO_VULKAN_ZERO_COPY_SWAP, default 1) */
	uint32_t target_swaps;
	uint64_t target_swaps_total;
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
};

/* Layer 3 Phase 1: separate pipeline cache for pure-linear 3D transparent draws so
 * pipelines shared with classic/prepass or post-tonemap sRGB HUD never evict each other. */
struct vkstream_pt_linear_state
{
	struct stream_pipeline *entries;
	struct xgpu_stream_pipeline_define *definitions;
	int prepare_variant;
};

/* display.ambient_occlusion "world" found once a pixel (xgpu_stream.h's
WORLD_AO_PREPASS): the pre-pass is drawing (into inputs and depth, its own
targets of the window's target's size); each pipeline's twin, made of its
definition (xgpu_stream_world_ao_twin) and its shaders when first drawn, a
few a frame, or as a map is prepared (twins: its draws are the pre-pass's
in play, XGPU_WORLD_AO_PREPASS_TWINS); the occlusion, and the pass's
shaders, sampler and pipeline's description */
#define WORLD_AO_TWINS_A_FRAME 4
struct vkstream_prepass_state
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
	uint64_t motion_direct_frame;
	struct xgpu_vulkan_image *motion_direct_depth_image;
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
};

/* a draw's kind in the material pass (its uniforms' material[2], the
game's halo_world_rt_material_draw): a structure's material draw (the
texture pass's), a model's, the first-person weapon's, and a structure's
lightmap pass whose surface the material pass draws (its twin the
material draw's) */
enum { MATERIAL_KIND_STRUCTURE, MATERIAL_KIND_MODEL, MATERIAL_KIND_FIRST_PERSON, MATERIAL_KIND_LIGHTMAP };
#define MATERIAL_KIND() ((int)(vkstream_s->uniforms.material[2] + 0.5f))
#define MATERIAL_TAGGED() (vkstream_sky.category != SKY_CATEGORY && vkstream_sky.category != SKY_LIGHT_CATEGORY && \
	vkstream_s->uniforms.material[0] >= 0.5f)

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
struct vkstream_material_state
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
	int pt_deferred, pt_window_ended;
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
};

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
struct vkstream_glass_state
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
};

/* The ray-traced glass (the structure's breakable panes and their fragments:
xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_GLASS, which the game draws no
raster glass for), once a view as its queued transparents begin
(traced_glass): the window's colour copied into screen (its format, a
storage image), lt2's kernel over it in place (xgpu_vulkan_lt2_reflect_
traced_glass), and copied back. said: its first draw told, or why none */
#define TRACED_GLASS_CATEGORY 22u
struct vkstream_traced_state
{
	struct xgpu_vulkan_image *screen;
	int said;
};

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
struct vkstream_refraction_state
{
	struct xgpu_vulkan_image *screen, *copied_from;
	uint64_t copied_serial;
	uint32_t copied_written;
	int said;
};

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
struct vkstream_sky_state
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
	draw_input, xgpu_vulkan_lt_compose_clear; deferred_drawn is set ONLY when
	Wave 15A deferred sky already drew during the pre-pass so walk_replay()
	does not draw it a second time — never set for classic/non-deferred sky) */
	int window_drawn;
	int deferred_drawn;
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
};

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

struct vkstream_decal_state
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
};

/* display.temporal_aa's motion (xgpu_stream.h's MOTION): on once a record
has come (the previous registers kept from then on); a window's objects
drawing their motion (objects) into the objects' image (RGBA32F: the
motion, the depth, 1 where drawn) beside its target's; each pipeline's
variant that writes it (its shaders xgpu_spirv_options' motion), made as
first drawn; the window's motion resolved (RGBA16F, the target's size:
for the technique), and the passes' shaders and sampler */
/* (a map prepared with it on: its objects' draws, whose variants are made
with the rest, preparing; the variant made now, prepare_variant) */
struct vkstream_motion_state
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
};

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


/* Deferred window-begin full-target clear for Mode 2 VisBuf PT:
   In Mode 2 VisBuf PT, _rasterizer_window_begin() clears (render_primary, depth, stencil)
   immediately before XGPU_WORLD_AO_PREPASS_BEGIN clears depth+stencil again and before
   VisBuf + lt2_sky_compose.comp + wf_compose overwrite 100% of render_primary. Deferring
   the clear lets PREPASS_BEGIN absorb the depth+stencil clear, lets a non-atmo sky draw
   fuse color LOAD_OP_CLEAR into its own pass, and lets physical-sky PT compose discard
   the color clear altogether. Every reader/writer flushes any still-pending part first. */
struct vkstream_pending_clear_state
{
	int active;
	int has_color, has_depth;
	uint32_t color_id, depth_id;
	struct xgpu_vulkan_image *color_image, *depth_image;
	uint32_t width, height;
	float color[4];
	float depth;
	uint32_t stencil;
};

/* Opt-in 1-frame render-pass/clear profiler (HALO_PT_PASS_TRACE=1, default OFF).
   Records exact xgpu_vulkan_statistics deltas at each stream boundary during steady
   frame 120 (or HALO_PT_PASS_TRACE=<N>) and logs one concise table at frame end. */
#define PT_PASS_TRACE_MAX 128u
struct vkstream_pt_pass_trace_state
{
	int initialized, enabled, active, done;
	uint32_t target_frame, frame_count;
	struct xgpu_vulkan_statistics frame_start, last;
	uint32_t deferred_clears, discarded_clears, sky_clears_saved;
	uint32_t glass_passes_skipped, depth_snap_swaps, prepass_mrt_clears_saved, target_swaps;
	uint32_t camo_blits_skipped, camo_pt_draws, shield_pt_draws;
	uint32_t count;
	struct
	{
		const char *reason;
		uint32_t color_w, color_h, depth_w, depth_h, category;
		uint8_t color_fmt, depth_fmt;
		uint32_t passes, draws, clears, loads, att_clears;
	} entries[PT_PASS_TRACE_MAX];
};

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



/* ---------- shared stream state (defined in xgpu_vulkan_stream.c & xgpu_vulkan_stream_passes.c) */

extern struct vkstream_state *const vkstream_s;
extern struct vkstream_material_state *const vkstream_material;
extern struct vkstream_decal_state *const vkstream_decal;
extern struct vkstream_pt_linear_state vkstream_pt_linear;
extern struct vkstream_prepass_state vkstream_prepass;
extern struct vkstream_glass_state vkstream_glass;
extern struct vkstream_traced_state vkstream_traced;
extern struct vkstream_refraction_state vkstream_refraction;
extern struct vkstream_sky_state vkstream_sky;
extern struct vkstream_motion_state vkstream_motion;
extern struct coalesced_draw vkstream_coalesced;
extern struct vkstream_pending_clear_state vkstream_pending_clear;
extern struct vkstream_pt_pass_trace_state vkstream_pass_trace;
extern int vkstream_lt2_held_frame;
extern int vkstream_fog_screen_depth_cleared;
extern uint32_t vkstream_ids_target;
extern struct xgpu_dynamic_lights_world vkstream_lights_world;
extern unsigned char *vkstream_lights_cells;
extern struct xgpu_dynamic_lights_block vkstream_lights_block;


/* ---------- xgpu_vulkan_stream.c (core targets, textures, depth copies) */

int vkstream_draw_coalesce_enabled(void);
int vkstream_zero_copy_swap_enabled(void);
int vkstream_target_rect_full(const struct stream_target *target, const int32_t rect[4]);
int vkstream_target_can_ping_pong(const struct stream_target *target, const int32_t rect[4], int allow_pt_linear);
struct xgpu_vulkan_image *vkstream_target_ping_pong_acquire(struct stream_target *target);
int vkstream_target_swap(struct stream_target *target, struct xgpu_vulkan_image *new_image);
int vkstream_target_ping_pong_commit(struct stream_target *target);
void *vkstream_stream_upload(uint32_t size, uint32_t alignment, struct xgpu_vulkan_range *range);
struct xgpu_vulkan_image *vkstream_target_image(uint32_t number);
void vkstream_pending_clear_flush(int do_color, int do_depth, int on_current_targets);
void vkstream_pt_pass_trace_mark(const char *reason, const struct xgpu_vulkan_image *color,
	const struct xgpu_vulkan_image *depth, uint32_t category);
struct xgpu_vulkan_image *vkstream_prepass_depth_image(void);
void vkstream_prepass_motion_depth_snapshot(void);
int vkstream_depth_upsample_make(struct xgpu_vulkan_image *from, struct xgpu_vulkan_image *into,
	const int32_t src_rect[4], const int32_t dst_rect[4], const float jitter[2], int copy_stencil);
struct xgpu_vulkan_image *vkstream_target_depth_sampled(struct stream_target *target);
uint32_t vkstream_prepass_prime_begin(int *cleared, float *value);
void vkstream_prepass_prime_end(uint32_t replay);
void vkstream_textures_bind(void);
extern int xgpu_vulkan_readonly_depth_active(void);
extern void xgpu_vulkan_pass_next_hint(uint32_t hints);
#define XGPU_VK_HINT_DEPTH_SAMPLE_RO (1u << 8)

int vkstream_effect_textures(struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES], int writes_depth);
void vkstream_targets_bind(void);
void vkstream_coalesced_draw_flush(void);
struct stream_target *vkstream_target_get(uint32_t number);
void vkstream_target_resolve(struct stream_target *target);
uint8_t vkstream_border_axes(const struct xgpu_stream_sampler *sampler);
VkSampler vkstream_sampler_get(const struct xgpu_stream_sampler *from, uint8_t axes);

/* ---------- xgpu_vulkan_stream_state.c (pipelines, SPIR-V, uniforms, vertices, draw_pipeline) */

void vkstream_set_constants(void *context, const struct xgpu_stream_constants *record);
void vkstream_vertex_program(void *context, const struct xgpu_stream_vertex_program *record);
void vkstream_vertex_lighting(void *context, const struct xgpu_stream_vertex_lighting *record);
void vkstream_pipeline_define(void *context, const struct xgpu_stream_pipeline_define *record);
void vkstream_pixel_program_convert(const struct xgpu_stream_pixel_program *wire, struct xgpu_pixel_program *program);
void vkstream_shader_dump(const char *name, const struct xgpu_spirv_module *module);
int vkstream_debug_switch(const char *variable, int *cached);
int vkstream_pipeline_shaders(struct stream_pipeline *entry, const struct xgpu_stream_pipeline_define *definition,
	const struct variant *variant);
int vkstream_world_definition(const struct xgpu_stream_pipeline_define *definition);
void vkstream_variant_current(const struct xgpu_stream_pipeline_key *key, struct variant *variant);
int vkstream_cmd_pipeline(void *context, uint32_t id, const struct xgpu_stream_pipeline_define *definition);
void vkstream_pipeline_stand_in(void *context, uint32_t id, uint32_t stand_in,
	const struct xgpu_stream_pipeline_define *definition);
void vkstream_draw_state(void *context, const struct xgpu_stream_dynamic_state *dynamic,
	const struct xgpu_stream_draw_uniforms *uniforms, uint32_t uniforms_serial);
int vkstream_effect_views(const struct xgpu_spirv_uniforms *to, const float projection[6][4], const float scale[4],
	const float offset[4], float screen_offset, int flat, float (*unproject)[4][4], float (*eye)[4], float (*clip)[4][4]);
struct xgpu_vulkan_buffer *vkstream_segment_buffer(int32_t segment);
void vkstream_mirror_write(void *context, const struct xgpu_stream_mirror_write *record);
void vkstream_set_vertices(void *context, const struct host_render_vertex_input *input);
void vkstream_shaders_missed(const char *whose, const struct xgpu_stream_pipeline_define *definition);
int vkstream_draw_depth_line(float line[2]);
int vkstream_draw_motion_drawn(void);
int vkstream_draw_writes_motion(void);
int vkstream_world_waited(void);
int vkstream_draw_pipeline(const struct draw_input *input, int apart);
void vkstream_world_wait(uint32_t id, const struct variant *variant, int motion_variant);
void vkstream_world_make_some(void);
void vkstream_prepass_twin_prepare(const struct draw_input *input);

/* ---------- xgpu_vulkan_stream_draw.c (draw dispatch, fog, sky, glass/refraction, decals) */

void vkstream_fog(void *context, const struct xgpu_stream_fog *record);
void vkstream_fog_screen_give(void);
void vkstream_sky_deferred_begin(void);
void vkstream_sky_deferred_end(void);
struct xgpu_vulkan_image *vkstream_traced_screen(const struct xgpu_vulkan_image_description *size);
void vkstream_glass_batch_flush(void);
void vkstream_traced_glass(void);
int vkstream_refraction_textures(struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES], int writes_depth,
	int *reads_depth_out);
void vkstream_water_bump_forget(uint32_t target_id);
int vkstream_decal_categories(uint32_t category);
void vkstream_decal_pipeline(struct xgpu_vulkan_pipeline_description *pipeline);
int vkstream_decal_draw(const struct draw_input *input);
void vkstream_decal_run_end(void);
void vkstream_decal_compose_again(void);
void vkstream_sky_capture(const struct draw_input *input);
void vkstream_draw(void *context, const struct xgpu_stream_draw *record);
void vkstream_draw_indices(void *context, const struct xgpu_stream_draw_indices *record);
void vkstream_draw_indexed(void *context, const struct xgpu_stream_draw_indexed *record);
void vkstream_draw_immediate(void *context, const struct xgpu_stream_draw_immediate *record,
	const float (*attributes)[4]);

/* ---------- xgpu_vulkan_stream_passes.c (dynamic lights, RT shadows, temporal AA motion) */

int vkstream_dynamic_lights_prepare(void *context);
void vkstream_lights_restart(void);
void vkstream_dynamic_lights_upload(void *context, const struct xgpu_stream_dynamic_lights_upload *record);
void vkstream_dynamic_lights_change(void *context, const struct xgpu_stream_dynamic_lights_change *record);
void vkstream_dynamic_lights_world(void *context, const struct xgpu_stream_dynamic_lights_world *record);
void vkstream_dynamic_lights_halos(void *context, const struct xgpu_stream_dynamic_lights_halos *record);
void vkstream_rt_shadows_prepare(void);
void vkstream_rt_bounce(void *context, const struct xgpu_stream_rt_bounce *record);
void vkstream_rt_shadows(void *context, const struct xgpu_stream_rt_shadows *record);
VkShaderModule vkstream_motion_resolve_lt2_shader(void);
int vkstream_motion_tables(void);
int vkstream_motion_writer(const struct xgpu_stream_pipeline_define *definition);
int vkstream_motion_drawn_flush(void);
void vkstream_cmd_motion(void *context, const struct xgpu_stream_motion *record);
void vkstream_rt_shadows_reset_preparing(void);

/* ---------- xgpu_vulkan_stream_pt.c (LT2/PT pre-pass, material G-buffer, PT primary, sky planets) */

int vkstream_pt_linear_tables(void);
int vkstream_pt_native_transparents_setting(void);
int vkstream_pt_native_transparents_on(void);
int xgpu_vulkan_lt2_pt_camo_rects(struct xgpu_vulkan_image *layer, const int32_t (*rectangles)[4],
	uint32_t rectangle_count, const int32_t viewport[4], struct xgpu_vulkan_image *screen,
	struct xgpu_vulkan_image *bg_snapshot);
void vkstream_sky_planet_cache_clear(void);
int vkstream_sky_planet_ready(void);
int vkstream_pt_fast_path_on(void);
int vkstream_skip_model_motion_replay(void);
int vkstream_skip_fp_motion_replay(void);
int vkstream_skip_d3d8_models(void);
int vkstream_material_replacing(void);
int vkstream_material_fog_needed(void);
uint8_t vkstream_material_diffuse_format(void);
uint8_t vkstream_material_specular_format(void);
uint8_t vkstream_material_emission_format(void);
int vkstream_pt_primary_wanted(void);
int vkstream_pt_primary_preparing(void);
int vkstream_pt_primary_active(void);
int vkstream_material_preparing(void);
int vkstream_material_blended(const struct xgpu_stream_pipeline_define *definition);
int vkstream_material_model_drawn(const struct xgpu_stream_pipeline_define *definition);
void vkstream_prepass_prepare(void);
struct xgpu_vulkan_image *vkstream_prepass_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height, int storage);
void vkstream_material_bind(int into);
int vkstream_material_draw(const struct draw_input *input);
void vkstream_material_illumination_check(const struct draw_input *input);
void vkstream_prepass_draw(const struct draw_input *input);
void vkstream_pt_deferred_flush(void);
void vkstream_pt_primary_flush(const struct xgpu_world_ao_pass *end_pass);
void vkstream_world_ao_prepass(void *context, const struct xgpu_stream_world_ao_prepass *record);
int vkstream_world_ao_walk_skip(void *context);

#endif /* XGPU_VULKAN_STREAM_INTERNAL_H */
