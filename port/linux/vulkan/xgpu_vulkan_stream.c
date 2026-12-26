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


#include "xgpu_vulkan_stream_internal.h"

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


/* ---------- shared stream state definitions */

static struct vkstream_state stream;
static struct vkstream_material_state material = { .check = -1, .masking_drawn = -1 };
static struct vkstream_decal_state decal;

struct vkstream_state *const vkstream_s = &stream;
struct vkstream_material_state *const vkstream_material = &material;
struct vkstream_decal_state *const vkstream_decal = &decal;

struct vkstream_pt_linear_state vkstream_pt_linear;
struct vkstream_prepass_state vkstream_prepass;
struct vkstream_glass_state vkstream_glass;
struct vkstream_traced_state vkstream_traced;
struct vkstream_refraction_state vkstream_refraction;
struct vkstream_sky_state vkstream_sky = { .category = XGPU_STREAM_CATEGORY_NONE };
struct vkstream_motion_state vkstream_motion;
struct vkstream_pending_clear_state vkstream_pending_clear;
struct vkstream_pt_pass_trace_state vkstream_pass_trace;
int vkstream_lt2_held_frame;
int vkstream_fog_screen_depth_cleared;
int vkstream_post_3d_view;

#define XGPU_VK_HINT_DEPTH_DONT_CARE   (1u << 1)
#define XGPU_VK_HINT_STENCIL_DONT_CARE (1u << 2)
#define XGPU_VK_HINT_STENCIL_NONE      (1u << 7)
#define HUD_CATEGORY                   27u

extern void xgpu_vulkan_pass_next_hint(uint32_t hints);
extern int vkstream_pt_collapse_d3d8(void);
extern void vkstream_pt_prepass_depth_clear_flush(int needed);
extern void vkstream_hud_batch_flush(void);
extern void vkstream_hud_batch_frame_reset(void);
extern int vkstream_hud_batch_on_targets_bind(void);
extern void vkstream_hud_batch_on_clear(uint32_t color_id, uint32_t depth_id);

/* Local shims preserving verbatim test-inspected call sites in stream_set_targets */
static void prepass_prepare(void) { vkstream_prepass_prepare(); }
static void rt_shadows_prepare(void) { vkstream_rt_shadows_prepare(); }
static void glass_batch_flush(void) { vkstream_glass_batch_flush(); }
static void pt_deferred_flush(void)
{
	int was_deferred = material.pt_deferred;
	uint32_t color_id = material.pt_snap.color_id;

	vkstream_pt_deferred_flush();
	if (was_deferred)
	{
		struct stream_target *color = vkstream_target_get(color_id ? color_id : stream.color);

		if (color && color->image)
			xgpu_vulkan_lt2_bloom_sync_target(color->image, color->written);
	}
}

struct coalesced_draw vkstream_coalesced;

int vkstream_draw_coalesce_enabled(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *env = getenv("HALO_DRAW_COALESCE");

		enabled = !env || !*env || strcmp(env, "0") != 0;
	}
	return enabled;
}

int vkstream_zero_copy_swap_enabled(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *env = getenv("HALO_VULKAN_ZERO_COPY_SWAP");

		enabled = !env || !*env || strcmp(env, "0") != 0;
	}
	return enabled;
}

static void coalesced_draw_flush(void)
{
	if (!vkstream_coalesced.active)
		return;
	vkstream_coalesced.active = 0;
	vkstream_coalesced.draw.dynamic = &vkstream_coalesced.dynamic;
	xgpu_vulkan_draw(&vkstream_coalesced.draw);
}


/* flush any pending coalesced draw before uploading to the ring so a ring-wrap
submission can never split a pending draw from its submission's ring ranges */
void *vkstream_stream_upload(uint32_t size, uint32_t alignment, struct xgpu_vulkan_range *range)
{
	coalesced_draw_flush();
	return xgpu_vulkan_upload(size, alignment, range);
}


/* ---------- targets */

static struct stream_target *target_get(uint32_t number)
{
	return number && number < stream.target_count ? stream.targets[number] : NULL;
}

struct xgpu_vulkan_image *vkstream_target_image(uint32_t number)
{
	struct stream_target *target = target_get(number);

	return target ? target->image : NULL;
}

/* ---------- first-class zero-copy stream_target ping-pong primitive */

int vkstream_target_rect_full(const struct stream_target *target, const int32_t rect[4])
{
	if (!target || !target->image || !rect)
		return 0;
	return rect[0] <= 0 && rect[1] <= 0 &&
		rect[2] >= (int32_t)target->width && rect[3] >= (int32_t)target->height;
}

int vkstream_target_can_ping_pong(const struct stream_target *target, const int32_t rect[4], int allow_pt_linear)
{
	const struct xgpu_vulkan_image_description *desc;

	if (!vkstream_zero_copy_swap_enabled() || !target || !target->image)
		return 0;
	if (target->borrowed || target->depth || target->multisampled || target->samples > 1 || target->layers > 1)
		return 0;
	if (!target->width || !target->height)
		return 0;
	if (target->pt_linear && !allow_pt_linear)
		return 0;
	if (rect && !vkstream_target_rect_full(target, rect))
		return 0;
	desc = xgpu_vulkan_image_description(target->image);
	if (!desc || desc->type != XGPU_VULKAN_IMAGE_2D || desc->samples > 1 || desc->depth_or_layers > 1)
		return 0;
	return 1;
}

struct xgpu_vulkan_image *vkstream_target_ping_pong_acquire(struct stream_target *target)
{
	const struct xgpu_vulkan_image_description *src;
	struct xgpu_vulkan_image_description desc;

	if (!vkstream_target_can_ping_pong(target, NULL, 1))
		return NULL;
	src = xgpu_vulkan_image_description(target->image);
	if (!src || !src->width || !src->height)
		return NULL;
	desc = *src;
	/* Match all target capabilities and add STORAGE_BIT (when supported by format)
	   so swapped-in targets can run subsequent compute passes directly in place. */
	desc.usage |= XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET | XGPU_VULKAN_USAGE_COMPUTE;
	if (target->ping_pong)
	{
		const struct xgpu_vulkan_image_description *pp = xgpu_vulkan_image_description(target->ping_pong);

		if (!pp || pp->type != desc.type || pp->format != desc.format ||
			pp->width != desc.width || pp->height != desc.height ||
			pp->depth_or_layers != desc.depth_or_layers || pp->levels != desc.levels ||
			pp->samples != desc.samples || pp->usage != desc.usage)
		{
			xgpu_vulkan_image_destroy(target->ping_pong);
			target->ping_pong = NULL;
		}
	}
	if (!target->ping_pong)
		target->ping_pong = xgpu_vulkan_image_create(&desc);
	return target->ping_pong;
}

static void target_image_replaced(struct stream_target *target, struct xgpu_vulkan_image *old_image,
	struct xgpu_vulkan_image *new_image)
{
	uint32_t s;

	if (!old_image || old_image == new_image)
		return;
	if (stream.bound_color == old_image)
	{
		stream.bound_color = new_image;
		stream.bound_mode = -1;
	}
	for (s = 0; s < XGPU_VULKAN_TEXTURES; s++)
	{
		if (stream.textures[s].image == old_image)
			stream.textures[s].image = new_image;
	}
	stream.textures_dirty = TEXTURES_ALL;
	if (stream.feedback_target && target_get(stream.feedback_target) == target)
		stream.feedback_target = 0;
	if (vkstream_pending_clear.active && vkstream_pending_clear.color_image == old_image)
		vkstream_pending_clear.color_image = new_image;
	if (vkstream_refraction.copied_from == old_image)
		vkstream_refraction.copied_from = NULL;
	if (vkstream_motion.drawn_target_image == old_image)
	{
		vkstream_motion.drawn_target_image = new_image;
		if (vkstream_motion.drawn_written && vkstream_motion.drawn)
			xgpu_vulkan_set_motion_target(vkstream_motion.drawn, new_image);
	}
	if (decal.color == old_image)
		decal.color = new_image;
	if (material.pt_snap.color_image == old_image)
		material.pt_snap.color_image = new_image;
}

int vkstream_target_swap(struct stream_target *target, struct xgpu_vulkan_image *new_image)
{
	struct xgpu_vulkan_image *old_image;
	const struct xgpu_vulkan_image_description *old_desc, *new_desc;

	if (!vkstream_target_can_ping_pong(target, NULL, 1) || !new_image)
		return 0;
	if (new_image == target->image)
		return 1;
	old_image = target->image;
	old_desc = xgpu_vulkan_image_description(old_image);
	new_desc = xgpu_vulkan_image_description(new_image);
	if (!old_desc || !new_desc || new_desc->type != XGPU_VULKAN_IMAGE_2D ||
		new_desc->format != old_desc->format || new_desc->width != target->width ||
		new_desc->height != target->height || new_desc->samples > 1 ||
		new_desc->depth_or_layers > 1)
		return 0;
	coalesced_draw_flush();
	if (target->ping_pong == new_image)
		target->ping_pong = old_image;
	else
	{
		xgpu_vulkan_image_destroy(target->ping_pong);
		target->ping_pong = old_image;
	}
	target->image = new_image;
	target->written++;
	target_image_replaced(target, old_image, new_image);
	stream.target_swaps++;
	stream.target_swaps_total++;
	if (vkstream_pass_trace.active)
		vkstream_pass_trace.target_swaps++;
	return 1;
}

int vkstream_target_ping_pong_commit(struct stream_target *target)
{
	if (!target || !target->ping_pong)
		return 0;
	return vkstream_target_swap(target, target->ping_pong);
}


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
	if (vkstream_pending_clear.active && !stream.preparing && target &&
		((vkstream_pending_clear.has_color && target->image == vkstream_pending_clear.color_image) ||
		(vkstream_pending_clear.has_depth && target->image == vkstream_pending_clear.depth_image)))
		vkstream_pending_clear_flush(target->image == vkstream_pending_clear.color_image,
			target->image == vkstream_pending_clear.depth_image, 0);
	if (!target || !target->unresolved || !target->multisampled)
		return;
	coalesced_draw_flush();
	target->unresolved = 0;
	target->resolved_kept = 1;
	xgpu_vulkan_image_resolve_kept(target->multisampled, target->image);
}

static struct xgpu_vulkan_image *target_image_make(const struct stream_target *target, int samples);
static void targets_bind(void);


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
	case XGPU_VULKAN_FORMAT_RG16F: return "RG16F";
	case XGPU_VULKAN_FORMAT_R16F: return "R16F";
	case XGPU_VULKAN_FORMAT_R32F: return "R32F";
	default: return "OTHER";
	}
}

static void pt_pass_trace_reset_map(void)
{
	vkstream_pass_trace.frame_count = 0;
	vkstream_pass_trace.active = 0;
	vkstream_pass_trace.done = 0;
}

static void pt_pass_trace_begin_frame(void)
{
	if (!vkstream_pass_trace.initialized)
	{
		const char *env = getenv("HALO_PT_PASS_TRACE");
		int v = env && *env ? atoi(env) : 0;

		vkstream_pass_trace.initialized = 1;
		vkstream_pass_trace.enabled = v > 0;
		vkstream_pass_trace.target_frame = v == 1 ? 120u : (v > 1 ? (uint32_t)v : 0u);
	}
	if (!vkstream_pass_trace.enabled || vkstream_pass_trace.done || stream.preparing)
		return;
	vkstream_pass_trace.frame_count++;
	if (vkstream_pass_trace.frame_count == vkstream_pass_trace.target_frame)
	{
		xgpu_vulkan_statistics_peek(&vkstream_pass_trace.frame_start);
		vkstream_pass_trace.last = vkstream_pass_trace.frame_start;
		vkstream_pass_trace.count = 0;
		vkstream_pass_trace.deferred_clears = 0;
		vkstream_pass_trace.discarded_clears = 0;
		vkstream_pass_trace.sky_clears_saved = 0;
		vkstream_pass_trace.glass_passes_skipped = 0;
		vkstream_pass_trace.depth_snap_swaps = 0;
		vkstream_pass_trace.prepass_mrt_clears_saved = 0;
		vkstream_pass_trace.target_swaps = 0;
		vkstream_pass_trace.active = 1;
	}
}

void vkstream_pt_pass_trace_mark(const char *reason, const struct xgpu_vulkan_image *color,
	const struct xgpu_vulkan_image *depth, uint32_t category)
{
	struct xgpu_vulkan_statistics now;
	uint32_t dp, dd, dc, dl, dac;

	if (!vkstream_pass_trace.active)
		return;
	xgpu_vulkan_statistics_peek(&now);
	dp = now.passes - vkstream_pass_trace.last.passes;
	dd = now.draws - vkstream_pass_trace.last.draws;
	dc = now.clears - vkstream_pass_trace.last.clears;
	dl = now.attachment_loads - vkstream_pass_trace.last.attachment_loads;
	dac = now.attachment_clears - vkstream_pass_trace.last.attachment_clears;
	if (!dp && !dd && !dc && !dl && !dac)
		return;
	if (vkstream_pass_trace.count < PT_PASS_TRACE_MAX)
	{
		const struct xgpu_vulkan_image_description *cd = color ? xgpu_vulkan_image_description(color) : NULL;
		const struct xgpu_vulkan_image_description *ddesc = depth ? xgpu_vulkan_image_description(depth) : NULL;
		uint32_t idx = vkstream_pass_trace.count++;

		vkstream_pass_trace.entries[idx].reason = reason;
		vkstream_pass_trace.entries[idx].color_fmt = cd ? cd->format : XGPU_VULKAN_FORMAT_NONE;
		vkstream_pass_trace.entries[idx].color_w = cd ? cd->width : 0u;
		vkstream_pass_trace.entries[idx].color_h = cd ? cd->height : 0u;
		vkstream_pass_trace.entries[idx].depth_fmt = ddesc ? ddesc->format : XGPU_VULKAN_FORMAT_NONE;
		vkstream_pass_trace.entries[idx].depth_w = ddesc ? ddesc->width : 0u;
		vkstream_pass_trace.entries[idx].depth_h = ddesc ? ddesc->height : 0u;
		vkstream_pass_trace.entries[idx].category = category;
		vkstream_pass_trace.entries[idx].passes = dp;
		vkstream_pass_trace.entries[idx].draws = dd;
		vkstream_pass_trace.entries[idx].clears = dc;
		vkstream_pass_trace.entries[idx].loads = dl;
		vkstream_pass_trace.entries[idx].att_clears = dac;
	}
	vkstream_pass_trace.last = now;
}

static void pt_pass_trace_end_frame(void)
{
	struct xgpu_vulkan_statistics end;
	uint32_t i;

	if (!vkstream_pass_trace.active)
		return;
	vkstream_pt_pass_trace_mark("frame_end/present", vkstream_target_image(stream.back_buffer), NULL, vkstream_sky.category);
	xgpu_vulkan_statistics_peek(&end);
	host_logf(HOST_LOG_INFO,
		"vulkan: pt_pass_trace frame=%u (primary_mode=%d pt_native=%d): "
		"passes=%u draws=%u clears=%u loads=%u att_clears=%u "
		"[opt: deferred_clr=%u discarded_clr=%u sky_clr_fused=%u glass_p3_skip=%u depth_swap=%u prepass_mrt_skip=%u target_swap=%u]",
		vkstream_pass_trace.frame_count, xgpu_vulkan_lt2_primary_mode(), vkstream_prepass.pt_native,
		end.passes - vkstream_pass_trace.frame_start.passes,
		end.draws - vkstream_pass_trace.frame_start.draws,
		end.clears - vkstream_pass_trace.frame_start.clears,
		end.attachment_loads - vkstream_pass_trace.frame_start.attachment_loads,
		end.attachment_clears - vkstream_pass_trace.frame_start.attachment_clears,
		vkstream_pass_trace.deferred_clears, vkstream_pass_trace.discarded_clears,
		vkstream_pass_trace.sky_clears_saved, vkstream_pass_trace.glass_passes_skipped,
		vkstream_pass_trace.depth_snap_swaps, vkstream_pass_trace.prepass_mrt_clears_saved,
		vkstream_pass_trace.target_swaps);
	for (i = 0; i < vkstream_pass_trace.count; i++)
	{
		host_logf(HOST_LOG_INFO,
			"vulkan: pt_pass_trace [%02u] %-24s color=%-7s(%ux%u) depth=%-5s(%ux%u) cat=%3u "
			"passes=%u draws=%u clears=%u loads=%u att_clears=%u",
			i, vkstream_pass_trace.entries[i].reason,
			pt_pass_trace_fmt_name(vkstream_pass_trace.entries[i].color_fmt),
			vkstream_pass_trace.entries[i].color_w, vkstream_pass_trace.entries[i].color_h,
			pt_pass_trace_fmt_name(vkstream_pass_trace.entries[i].depth_fmt),
			vkstream_pass_trace.entries[i].depth_w, vkstream_pass_trace.entries[i].depth_h,
			vkstream_pass_trace.entries[i].category,
			vkstream_pass_trace.entries[i].passes, vkstream_pass_trace.entries[i].draws,
			vkstream_pass_trace.entries[i].clears, vkstream_pass_trace.entries[i].loads,
			vkstream_pass_trace.entries[i].att_clears);
	}
	vkstream_pass_trace.active = 0;
	vkstream_pass_trace.done = 1;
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

	if (vkstream_pending_clear.active && vkstream_pending_clear.has_depth && vkstream_pending_clear.depth_image == from)
		vkstream_pending_clear_flush(0, 1, 0);
	memset(&draw, 0, sizeof(draw));
	if (source->format == destination->format && source->format == XGPU_VULKAN_FORMAT_D24S8 &&
		source->type == XGPU_VULKAN_IMAGE_2D && destination->type == XGPU_VULKAN_IMAGE_2D &&
		source->width == destination->width && source->height == destination->height && source->samples <= 1 &&
		destination->samples <= 1 && source->depth_or_layers <= 1 && destination->depth_or_layers <= 1 &&
		depth_copy_pipeline(&pipeline))
		draw.pipeline = stream.prepared ? xgpu_vulkan_pipeline_ready(&pipeline) : xgpu_vulkan_pipeline(&pipeline);
	if (draw.pipeline)
		uniforms = vkstream_stream_upload(UNIFORMS_RANGE, 256, &draw.uniforms);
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
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("pre_depth_copy", stream.bound_color, stream.bound_depth, vkstream_sky.category);
	stream.bound_mode = -1;
	xgpu_vulkan_set_target_views(NULL, into, 0, 1);
	/* Always clear depth (and stencil when requested) via hardware LOAD_OP_CLEAR before a
	   fullscreen gl_FragDepth (DepthReplacing) write: LOAD_OP_DONT_CARE leaves NVIDIA Ada's
	   8x8 coarse-Z / Z-cull RAM uninitialized/stale across frames (DepthReplacing forces
	   Late-Z and does not initialize Z-cull tiles), causing 8x8 block & Moire rejections. */
	xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
		XGPU_VULKAN_CLEAR_DEPTH | (clear_stencil ? XGPU_VULKAN_CLEAR_STENCIL : 0u), zero, 1.0f, 0);
	xgpu_vulkan_draw(&draw);
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("depth_copy_make", NULL, into, vkstream_sky.category);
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
struct xgpu_vulkan_image *vkstream_prepass_depth_image(void)
{
	if (vkstream_prepass.direct_depth)
	{
		struct stream_target *depth = target_get(vkstream_prepass.primed_depth ? vkstream_prepass.primed_depth : stream.depth);

		if (depth && depth->image)
			return depth->image;
	}
	return vkstream_prepass.depth;
}


/* lazy depth snapshot for lt2_motion_resolve.frag when prepass.direct_depth is
active: before any post-prepass draw or depth clear mutates material.walk_depth,
copy depth->image into prepass.depth once so prepass_depth stays intact.
When target_depth_sampled() already holds an exact copy of prepass depth in
depth->depth_copy, swap pointers with zero render passes, copies, or loads. */
void vkstream_prepass_motion_depth_snapshot(void)
{
	struct stream_target *depth;
	const struct xgpu_vulkan_image_description *desc;

	if (!vkstream_prepass.direct_depth || vkstream_prepass.motion_depth_snapshotted || !vkstream_motion.on ||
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
		depth->depth_copied == depth->depth_writes && depth->depth_writes == vkstream_prepass.end_depth_writes)
	{
		const struct xgpu_vulkan_image_description *copy_desc = xgpu_vulkan_image_description(depth->depth_copy);
		const struct xgpu_vulkan_image_description *prev_desc = vkstream_prepass.depth ?
			xgpu_vulkan_image_description(vkstream_prepass.depth) : NULL;

		if (copy_desc && copy_desc->format == XGPU_VULKAN_FORMAT_D24S8 &&
			copy_desc->width == desc->width && copy_desc->height == desc->height &&
			copy_desc->samples <= 1 && copy_desc->depth_or_layers <= 1 &&
			(!prev_desc || !memcmp(prev_desc, copy_desc, sizeof(*copy_desc))))
		{
			struct xgpu_vulkan_image *reused = depth->depth_copy;

			depth->depth_copy = vkstream_prepass.depth;
			vkstream_prepass.depth = reused;
			depth->depth_copied_from = NULL;
			depth->stencil_copy = NULL;
			vkstream_prepass.motion_depth_snapshotted = 1;
			vkstream_pass_trace.depth_snap_swaps++;
			return;
		}
	}
	/* Allocate prepass.depth with target_image_make() (same USAGE_COPIED description
	   as depth->depth_copy) so subsequent frames can zero-copy swap without recreating. */
	if (vkstream_prepass.depth)
	{
		const struct xgpu_vulkan_image_description *pd = xgpu_vulkan_image_description(vkstream_prepass.depth);

		if (!pd || pd->format != XGPU_VULKAN_FORMAT_D24S8 || pd->width != desc->width ||
			pd->height != desc->height || pd->samples > 1 || pd->depth_or_layers > 1 ||
			!(pd->usage & XGPU_VULKAN_USAGE_COPIED))
		{
			xgpu_vulkan_image_destroy(vkstream_prepass.depth);
			vkstream_prepass.depth = NULL;
		}
	}
	if (!vkstream_prepass.depth)
		vkstream_prepass.depth = target_image_make(depth, 0);
	if (!vkstream_prepass.depth)
		return;
	if (depth_copy_make_ex(depth->image, vkstream_prepass.depth, 1))
		vkstream_prepass.motion_depth_snapshotted = 1;
}

/* unjittered nearest depth + pixel-locked 1-bit first-person stencil upsample
from render-res depth into display-res dest_depth after DLSS Ray Reconstruction */
int vkstream_depth_upsample_make(struct xgpu_vulkan_image *from, struct xgpu_vulkan_image *into,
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

		depth_u = vkstream_stream_upload(UNIFORMS_RANGE, 256, &depth_range);
		stencil_u = (depth_u && copy_stencil) ? vkstream_stream_upload(UNIFORMS_RANGE, 256, &stencil_range) : NULL;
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
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("pre_depth_upsample", stream.bound_color, stream.bound_depth, vkstream_sky.category);
	stream.bound_mode = -1;
	xgpu_vulkan_set_target_views(NULL, into, 0, 1);
	{
		int whole_dst = dst_rect[0] <= 0 && dst_rect[1] <= 0 &&
			dst_rect[2] >= (int32_t)destination->width && dst_rect[3] >= (int32_t)destination->height;

		/* Always clear depth + stencil via hardware LOAD_OP_CLEAR on full-target upsamples before
		   the fullscreen gl_FragDepth (DepthReplacing) pass. Skipping LOAD_OP_CLEAR when scoped
		   (copy_stencil == 0) left NVIDIA 8x8 Z-cull RAM stale after HUD DEPTH_DISCARD (producing
		   8x8 native-res block & Moire depth-cull artifacts on scoped ocean and shields) and left
		   stencil bit 0 dirty while dest_depth->stencil_clears still incremented. */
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
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("depth_upsample_make", NULL, into, vkstream_sky.category);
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
	if (vkstream_pending_clear.active)
	{
		if (vkstream_pending_clear.color_id == number || vkstream_pending_clear.color_image == target->image)
		{
			vkstream_pending_clear.has_color = 0;
			vkstream_pending_clear.color_id = 0;
			vkstream_pending_clear.color_image = NULL;
		}
		if (vkstream_pending_clear.depth_id == number || vkstream_pending_clear.depth_image == target->image)
		{
			vkstream_pending_clear.has_depth = 0;
			vkstream_pending_clear.depth_id = 0;
			vkstream_pending_clear.depth_image = NULL;
		}
		if (!vkstream_pending_clear.has_color && !vkstream_pending_clear.has_depth)
			vkstream_pending_clear.active = 0;
	}
	if (vkstream_motion.drawn_target_image == target->image)
	{
		vkstream_motion.drawn_target_image = NULL;
		vkstream_motion.drawn_dirty = 0;
		vkstream_motion.drawn_written = 0;
	}
	if (vkstream_prepass.motion_direct_depth_image == target->image)
	{
		vkstream_prepass.motion_direct_frame = 0;
		vkstream_prepass.motion_direct_depth_image = NULL;
	}
	if (vkstream_prepass.primed_depth == number)
	{
		vkstream_prepass.primed_depth = 0;
		vkstream_prepass.direct_depth = 0;
		vkstream_prepass.motion_depth_snapshotted = 0;
	}
	if (material.walk_depth == number)
	{
		material.walk_depth = 0;
		material.walk_depth_image = NULL;
		vkstream_prepass.direct_depth = 0;
		vkstream_prepass.motion_depth_snapshotted = 0;
	}
	xgpu_vulkan_lt2_bloom_invalidate_mip0();
	if (!target->borrowed)
		xgpu_vulkan_image_destroy(target->image);
	xgpu_vulkan_image_destroy(target->ping_pong);
	xgpu_vulkan_image_destroy(target->multisampled);
	xgpu_vulkan_image_destroy(target->depth_copy);
	free(target);
	stream.targets[number] = NULL;
	composites_forget(number);
	vkstream_water_bump_forget(number);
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
	/* (an input of the draws that read it: display.hdr's RGBA16F backbuffer
	   still runs HDR shader-blended HUD/flare/particle draws via color_read /
	   color_store even in PT mode, while NVIDIA keeps DCC on via
	   vk.compression_control == 0; and single-layer multisampled colour's
	   resolve in light, #1227 — multiview layers > 1 skip resolve_light) */
	if (description.format == XGPU_VULKAN_FORMAT_RGBA16F ||
		(samples > 1 && !target->depth && target->layers <= 1))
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
	vkstream_hud_batch_flush();
	coalesced_draw_flush();
	target_resolve(target);
	return target ? target->image : NULL;
}

unsigned char *xgpu_vulkan_stream_read(uint32_t number, uint32_t *width, uint32_t *height)
{
	struct stream_target *target = target_get(number);
	unsigned char *pixels;

	glass_batch_flush();
	vkstream_hud_batch_flush();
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

	vkstream_hud_batch_flush();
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
uint32_t vkstream_ids_target;

int xgpu_vulkan_stream_ids_begin(uint32_t number, uint32_t depth)
{
	vkstream_hud_batch_flush();
	coalesced_draw_flush();
	vkstream_ids_target = number;
	return xgpu_vulkan_inspect_begin(depth);
}

void xgpu_vulkan_stream_ids_draw(uint32_t index)
{
	struct stream_target *target = target_get(vkstream_ids_target);

	vkstream_hud_batch_flush();
	coalesced_draw_flush();
	xgpu_vulkan_inspect_next(index, target ? target->image : NULL, target ? target->multisampled : NULL);
}

uint32_t *xgpu_vulkan_stream_ids_read(uint32_t number, uint32_t *width, uint32_t *height)
{
	struct stream_target *target = target_get(number);

	vkstream_hud_batch_flush();
	coalesced_draw_flush();
	return target ? xgpu_vulkan_inspect_read(target->image, width, height) : NULL;
}

void xgpu_vulkan_stream_ids_end(void)
{
	vkstream_hud_batch_flush();
	coalesced_draw_flush();
	vkstream_ids_target = 0;
	xgpu_vulkan_inspect_end();
}

void xgpu_vulkan_stream_set_vr_target(uint32_t number, struct xgpu_vulkan_image *image)
{
	const struct xgpu_vulkan_image_description *description;
	struct stream_target *target;

	vkstream_hud_batch_flush();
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
		xgpu_vulkan_lt2_bloom_invalidate_mip0();
		if (!target->borrowed)
			xgpu_vulkan_image_destroy(target->image);
		target->image = image;
	}
	if (target->ping_pong)
	{
		xgpu_vulkan_image_destroy(target->ping_pong);
		target->ping_pong = NULL;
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
	vkstream_hud_batch_flush();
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
	vkstream_hud_batch_flush();
	coalesced_draw_flush();
	if (vkstream_pending_clear.active && (vkstream_pending_clear.color_id == record->target || vkstream_pending_clear.depth_id == record->target))
		vkstream_pending_clear_flush(1, 1, 0);
	stream.bound_mode = -1;
	/* (its pixels resolved first; the new attachment's are cleared: the
	front end changes it between frames, which clear the screen's targets
	before they draw) */
	target_resolve(target);
	if (samples > 0 && target->ping_pong)
	{
		xgpu_vulkan_image_destroy(target->ping_pong);
		target->ping_pong = NULL;
	}
	xgpu_vulkan_image_destroy(target->multisampled);
	target->multisampled = samples ? target_image_make(target, samples) : NULL;
	target->samples = target->multisampled ? samples : 0;
	target->unresolved = 0;
}

static void stream_target_resolve(void *context, uint32_t number)
{
	(void)context;
	glass_batch_flush();
	vkstream_hud_batch_flush();
	coalesced_draw_flush();
	if (vkstream_pending_clear.active && (vkstream_pending_clear.color_id == number || vkstream_pending_clear.depth_id == number))
		vkstream_pending_clear_flush(1, 1, 0);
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
	struct stream_target *color, *depth;
	struct xgpu_vulkan_image *color_image, *depth_image;

	if (vkstream_hud_batch_on_targets_bind())
		return;
	color = target_get(stream.color);
	depth = target_get(stream.depth);
	color_image = color ? color->image : NULL;
	depth_image = depth ? depth->image : NULL;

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
	if (vkstream_prepass.active && !vkstream_sky.deferred && !vkstream_sky.capturing)
	{
		struct xgpu_vulkan_image *prepass_color = material.bound ? material.targets[0] : vkstream_prepass.inputs;
		struct xgpu_vulkan_image *prepass_depth = vkstream_prepass_depth_image();
		int mode = material.bound ? 5 : 1;

		if (stream.color != vkstream_prepass.begin_color || stream.depth != vkstream_prepass.begin_depth ||
			stream.samples != vkstream_prepass.begin_samples || stream.views != vkstream_prepass.begin_views ||
			stream.base != vkstream_prepass.begin_base || stream.hud_group != vkstream_prepass.begin_hud_group)
			vkstream_prepass.replay_needed++;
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
		struct xgpu_vulkan_image *spec_attach = (!vkstream_prepass.pt_native && material.targets[1]) ?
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
	if (vkstream_glass.drawing && vkstream_glass.layer && !stream.preparing)
	{
		if (stream.bound_mode != 3 || stream.bound_color != vkstream_glass.layer ||
			stream.bound_depth != depth_image || stream.bound_base != 0 || stream.bound_views != 1)
		{
			coalesced_draw_flush();
			stream.bound_mode = 3;
			stream.bound_color = vkstream_glass.layer;
			stream.bound_depth = depth_image;
			stream.bound_base = 0;
			stream.bound_views = 1;
		}
		xgpu_vulkan_set_target_views(vkstream_glass.layer, depth_image, 0, 1);
		return;
	}
	/* (the sky's faces: sky_capture) */
	if (vkstream_sky.capturing)
	{
		if (stream.bound_mode != 4 || stream.bound_color != vkstream_sky.atlas ||
			stream.bound_depth != vkstream_sky.depth || stream.bound_base != 0 || stream.bound_views != 1)
		{
			coalesced_draw_flush();
			stream.bound_mode = 4;
			stream.bound_color = vkstream_sky.atlas;
			stream.bound_depth = vkstream_sky.depth;
			stream.bound_base = 0;
			stream.bound_views = 1;
		}
		xgpu_vulkan_set_target_views(vkstream_sky.atlas, vkstream_sky.depth, 0, 1);
		return;
	}
	/* (Track 2 preserved celestial & foreground scenery layers during deferred Early-Z sky) */
	if (vkstream_sky.deferred && vkstream_sky.layer_target && !stream.preparing)
	{
		if (stream.bound_mode != 6 || stream.bound_color != vkstream_sky.layer_target ||
			stream.bound_depth != depth_image || stream.bound_base != 0 || stream.bound_views != 1)
		{
			coalesced_draw_flush();
			stream.bound_mode = 6;
			stream.bound_color = vkstream_sky.layer_target;
			stream.bound_depth = depth_image;
			stream.bound_base = 0;
			stream.bound_views = 1;
		}
		xgpu_vulkan_set_target_views(vkstream_sky.layer_target, depth_image, 0, 1);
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
		if (vkstream_pass_trace.active)
			vkstream_pt_pass_trace_mark("targets_switch", stream.bound_color, stream.bound_depth, vkstream_sky.category);
		stream.bound_mode = 0;
		stream.bound_color = color_image;
		stream.bound_depth = depth_image;
		stream.bound_base = stream.base;
		stream.bound_views = stream.views;
	}
	xgpu_vulkan_set_target_views(color_image, depth_image, stream.base, stream.views);
}


void vkstream_pending_clear_flush(int do_color, int do_depth, int on_current_targets)
{
	int flush_color, flush_depth;
	struct xgpu_vulkan_image *color_img, *depth_img;
	uint32_t parts;
	int32_t whole[1][4];
	float color_val[4];
	float depth_val;
	uint32_t stencil_val;

	if (!vkstream_pending_clear.active)
		return;
	flush_color = do_color && vkstream_pending_clear.has_color;
	flush_depth = do_depth && vkstream_pending_clear.has_depth;
	if (!flush_color && !flush_depth)
		return;
	color_img = flush_color && vkstream_target_image(vkstream_pending_clear.color_id) == vkstream_pending_clear.color_image ?
		vkstream_pending_clear.color_image : NULL;
	depth_img = flush_depth && vkstream_target_image(vkstream_pending_clear.depth_id) == vkstream_pending_clear.depth_image ?
		vkstream_pending_clear.depth_image : NULL;
	parts = (color_img ? (XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS) : 0u) |
		(depth_img ? (XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL) : 0u);
	whole[0][0] = whole[0][1] = 0;
	whole[0][2] = (int32_t)vkstream_pending_clear.width;
	whole[0][3] = (int32_t)vkstream_pending_clear.height;
	memcpy(color_val, vkstream_pending_clear.color, sizeof(color_val));
	depth_val = vkstream_pending_clear.depth;
	stencil_val = vkstream_pending_clear.stencil;
	if (flush_color)
	{
		vkstream_pending_clear.has_color = 0;
		vkstream_pending_clear.color_id = 0;
		vkstream_pending_clear.color_image = NULL;
	}
	if (flush_depth)
	{
		vkstream_pending_clear.has_depth = 0;
		vkstream_pending_clear.depth_id = 0;
		vkstream_pending_clear.depth_image = NULL;
	}
	if (!vkstream_pending_clear.has_color && !vkstream_pending_clear.has_depth)
		vkstream_pending_clear.active = 0;
	if (!parts)
		return;
	if (on_current_targets)
	{
		xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, parts, color_val, depth_val, stencil_val);
		if (vkstream_pass_trace.active)
			vkstream_pt_pass_trace_mark("pending_clear_fused", color_img, depth_img, vkstream_sky.category);
		return;
	}
	coalesced_draw_flush();
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("pre_pending_clear", stream.bound_color, stream.bound_depth, vkstream_sky.category);
	stream.bound_mode = -1;
	xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
	xgpu_vulkan_set_target_views(color_img, depth_img, 0, 1);
	xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, parts, color_val, depth_val, stencil_val);
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("pending_clear_flush", color_img, depth_img, vkstream_sky.category);
	targets_bind();
}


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
	/* (whether a stage samples the target drawn into: only _source_target stages
	can alias a render target; skipping _source_none / _source_texture / _source_image
	avoids dirtying unused texture stages on every per-draw set_targets call) */
	{
		int index;

		for (index = 0; index < XGPU_STREAM_TEXTURE_STAGES; index++)
		{
			if (stream.stages[index].stage.source == _source_target)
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
	if (vkstream_prepass.active)
	{
		vkstream_prepass.replay_needed++;
		return;
	}
	glass_batch_flush();
	vkstream_hud_batch_on_clear(stream.color,
		(parts & (XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL)) ? stream.depth : 0u);
	if (parts & (XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL))
		vkstream_post_3d_view = 0;
	coalesced_draw_flush();
	if (vkstream_pending_clear.active)
		vkstream_pending_clear_flush(1, 1, 0);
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
			vkstream_fog_screen_depth_cleared = 1;

		vkstream_prepass_motion_depth_snapshot();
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
	if (!stream.preparing && vkstream_pt_primary_active() && xgpu_vulkan_lt2_primary_mode() == 2 &&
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
			vkstream_pending_clear.active = 1;
			vkstream_pending_clear.has_color = 1;
			vkstream_pending_clear.has_depth = 1;
			vkstream_pending_clear.color_id = stream.color;
			vkstream_pending_clear.depth_id = stream.depth;
			vkstream_pending_clear.color_image = color->image;
			vkstream_pending_clear.depth_image = depth->image;
			vkstream_pending_clear.width = color->width;
			vkstream_pending_clear.height = color->height;
			memcpy(vkstream_pending_clear.color, record->color, sizeof(vkstream_pending_clear.color));
			vkstream_pending_clear.depth = record->depth;
			vkstream_pending_clear.stencil = record->stencil;
			vkstream_pass_trace.deferred_clears++;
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
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("stream_clear", stream.bound_color, stream.bound_depth, vkstream_sky.category);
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
	if (vkstream_prepass.active)
	{
		if (target)
			vkstream_prepass.replay_needed++;
		return;
	}
	if (!target)
		return;
	glass_batch_flush();
	vkstream_hud_batch_on_clear(record->target, 0u);
	coalesced_draw_flush();
	if (vkstream_pending_clear.active && (vkstream_pending_clear.color_id == record->target || vkstream_pending_clear.depth_id == record->target))
	{
		if (vkstream_pending_clear.color_id == record->target)
		{
			vkstream_pending_clear.has_color = 0;
			vkstream_pending_clear.color_id = 0;
			vkstream_pending_clear.color_image = NULL;
		}
		if (vkstream_pending_clear.depth_id == record->target)
		{
			vkstream_pending_clear.has_depth = 0;
			vkstream_pending_clear.depth_id = 0;
			vkstream_pending_clear.depth_image = NULL;
		}
		if (!vkstream_pending_clear.has_color && !vkstream_pending_clear.has_depth)
			vkstream_pending_clear.active = 0;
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
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("stream_clear_target", target->image, NULL, vkstream_sky.category);
	targets_bind();
}

static int stream_read_target(void *context, const struct xgpu_stream_read_target *record)
{
	struct stream_target *target = target_get(record->target);

	(void)context;
	glass_batch_flush();
	vkstream_hud_batch_flush();
	coalesced_draw_flush();
	if (vkstream_pending_clear.active && vkstream_pending_clear.color_id == record->target)
		vkstream_pending_clear_flush(1, 0, 0);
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
	vkstream_hud_batch_flush();
	coalesced_draw_flush();
	if (vkstream_pending_clear.active && vkstream_pending_clear.color_id == number)
		vkstream_pending_clear_flush(1, 0, 0);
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
	vkstream_hud_batch_flush();
	coalesced_draw_flush();
	if (vkstream_pending_clear.active && vkstream_pending_clear.color_id == number)
		vkstream_pending_clear_flush(1, 0, 0);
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
		struct xgpu_stream_texture_stage *cur = &stream.stages[index].stage;

		/* (only the stages that changed are looked at again, and copied: the
		guest sends all four when any changes, and a draw's textures were a
		noticeable part of the render thread's time on a headset) */
		if (stage->source == _source_none && cur->source == _source_none)
		{
			if (memcmp(&cur->sampler, &stage->sampler, sizeof(stage->sampler)))
			{
				cur->sampler = stage->sampler;
				stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_SAMPLERS;
				stream.uniforms_dirty = 1;
			}
			continue;
		}
		if (stage->source != _source_target && cur->source != _source_target)
		{
			if (!memcmp(cur, stage, sizeof(*stage)))
			{
				if (stage_palettized(stage))
					stream.textures_dirty |= 1u << index;
				continue;
			}
			if (memcmp(&cur->sampler, &stage->sampler, sizeof(stage->sampler)))
			{
				stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_SAMPLERS;
				stream.uniforms_dirty = 1;
			}
			stream.textures_dirty |= 1u << index;
			*cur = *stage;
		}
		else
		{
			if (!memcmp(&stream.stages[index], &stages[index], sizeof(stages[index])))
				continue;
			if (memcmp(&cur->sampler, &stage->sampler, sizeof(stage->sampler)))
			{
				stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_SAMPLERS;
				stream.uniforms_dirty = 1;
			}
			stream.textures_dirty |= 1u << index;
			stream.stages[index] = stages[index];
		}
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

/* a VR effect's textures (xgpu_spirv.h): the stages' and past them the
scene's depth, the views' layers of the depth target drawn into (a copy of
them, target_depth_sampled; a multisampled target's, resolved; or, where
no copy can be made, the target's own in a pass that writes none of it:
returns 1 then, the draw's reads_depth), and its bitmap's thickness (the
texture cache's, baked on the effects' workers: xgpu_vulkan_effects.h, none
until it is back). Before the draw's uploads: the copy and the resolve are
ordered among the stream's work. */
static int effect_textures(struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES], int writes_depth)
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
		else if (!writes_depth && xgpu_vulkan_readonly_depth_active())
			reads_depth = 1;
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
		if (vkstream_pt_primary_preparing())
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
		!(stream.pt_lean_prepared && !vkstream_pt_primary_wanted()))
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
	/* (the depth their attachment too: native DEPTH_STENCIL_READ_ONLY_OPTIMAL
	reads both depth and stencil directly without copying; fallback copies both) */
	reads_depth = !multisampled;
	if (reads_depth && !xgpu_vulkan_readonly_depth_active() && (copy = target_stencil_sampled(depth)) != NULL)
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
		block = vkstream_stream_upload(UNIFORMS_RANGE, 256, &draw.uniforms);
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
	if (vkstream_pending_clear.active)
		vkstream_pending_clear_flush(1, 1, 0);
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

/* after a post pass: where the target's image is another than it was, refresh
all cached stream image pointers and texture bindings coherently */
static void target_moved(struct stream_target *target, struct xgpu_vulkan_image *was)
{
	if (target && target->image != was)
		target_image_replaced(target, was, target->image);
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
	vkstream_hud_batch_flush();
	coalesced_draw_flush();
	if (vkstream_pending_clear.active && vkstream_pending_clear.color_id == record->target)
		vkstream_pending_clear_flush(1, 0, 0);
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
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark(record->smaa ? "post_smaa" : "post_fxaa", target->image, NULL, vkstream_sky.category);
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
	vkstream_hud_batch_flush();
	coalesced_draw_flush();
	if (vkstream_pending_clear.active && vkstream_pending_clear.color_id == record->target)
		vkstream_pending_clear_flush(1, 0, 0);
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
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("post_panini", target->image, NULL, vkstream_sky.category);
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
	vkstream_lights_restart();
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
			vkstream_prepass.prev_world_camera_valid = 0;
			vkstream_prepass.fp_prev_camera_valid = 0;
			vkstream_prepass.structure_mesh = 0u;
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
	vkstream_lights_restart();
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
	vkstream_prepass.structure_mesh = found;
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
	vkstream_lights_restart();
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
	if (vkstream_debug_switch("HALO_WORLD_AO_DEPTH_UNSHARED", &unshared) || !depth || !depth->depth || depth->multisampled || depth->layers > 1 || !depth->image ||
		!vkstream_prepass.depth)
		return 0;
	window = xgpu_vulkan_image_description(depth->image);
	mine = xgpu_vulkan_image_description(vkstream_prepass.depth);
	/* (depth_copy_make's conditions, which the copy back at the END needs
	too) */
	if (depth->depth_cleared == depth->image && depth->depth_cleared_writes == depth->depth_writes &&
		window->format == mine->format && window->width == mine->width && window->height == mine->height &&
		window->samples <= 1 && mine->samples <= 1 && window->depth_or_layers == mine->depth_or_layers)
	{
		*cleared = 1;
		*value = depth->depth_cleared_value;
	}
	else if (!depth_copy_make_ex(depth->image, vkstream_prepass.depth, 0))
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
	struct stream_target *depth = target_get(vkstream_prepass.primed_depth);

	if (replay && vkstream_prepass.depth && depth && depth->image && depth == target_get(stream.depth) &&
		depth_copy_make_ex(vkstream_prepass.depth, depth->image, 0))
	{
		depth->written++;
		depth->depth_writes++;
		material.walk_depth = vkstream_prepass.primed_depth;
		material.walk_depth_image = depth->image;
		material.models_walked = 0;
		if (!vkstream_prepass.primed_logged)
		{
			vkstream_prepass.primed_logged = 1;
			host_logf(HOST_LOG_INFO, "vulkan: display.ambient_occlusion \"world\": the surfaces drawn from the "
				"pre-pass's depth");
		}
	}
	vkstream_prepass.primed_depth = 0;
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
	if (category != vkstream_sky.category || category == TRACED_GLASS_CATEGORY)
		glass_batch_flush();
	if (category != HUD_CATEGORY && category != XGPU_STREAM_CATEGORY_NONE)
		vkstream_hud_batch_flush();
	coalesced_draw_flush();
	/* (the decals' categories ended: compose once after all decal layers, skipping
	XGPU_STREAM_CATEGORY_NONE between decal layers and pre-decal walk categories
	2=models, 3=lightmaps, 4=shadows, 5=diffuse_lights so bullet holes in
	environment_decals_primary are drawn into the G-buffer BEFORE PT + volumetric fog;
	flush before traced_glass so glass composites over decals) */
	if (material.pt_deferred && category != XGPU_STREAM_CATEGORY_NONE && !vkstream_decal_categories(category) &&
		(decal.pending || (category != LENS_FLARE_OCCLUSION_SUBMIT_CATEGORY &&
			category != 2u && category != 3u && category != 4u && category != 5u)))
		pt_deferred_flush();
	else if (decal.pending && category != XGPU_STREAM_CATEGORY_NONE && !vkstream_decal_categories(category))
		vkstream_decal_compose_again();
	/* (the view's queued transparents begun: its traced glass first) */
	if (category == TRACED_GLASS_CATEGORY && vkstream_sky.category != TRACED_GLASS_CATEGORY)
		vkstream_traced_glass();
	if ((vkstream_sky.category == SKY_CATEGORY || vkstream_sky.category == SKY_LIGHT_CATEGORY) !=
		(category == SKY_CATEGORY || category == SKY_LIGHT_CATEGORY))
	{
		stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_MATERIAL;
		stream.uniforms_dirty = 1;
	}
	vkstream_sky.category = category;
	xgpu_vulkan_pass_category(category);
	if (vkstream_sky.deferred && category != SKY_CATEGORY)
		vkstream_sky_deferred_end();
	else if (vkstream_prepass.active && category == SKY_CATEGORY && !vkstream_sky.deferred)
		vkstream_sky_deferred_begin();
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
	vkstream_hud_batch_flush();
	coalesced_draw_flush();
	pt_deferred_flush();
	if (vkstream_pending_clear.active)
		vkstream_pending_clear_flush(1, 1, 0);
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("pre_tone_map", stream.bound_color, stream.bound_depth, vkstream_sky.category);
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
	vkstream_motion.jitter[0] = vkstream_motion.jitter[1] = 0.0f;
	xgpu_vulkan_hdr_frame(&frame);
	hdr[0] = (float)frame.mode;
	hdr[1] = frame.peak;
	/* (the view's light over the UI's white; the display's full-frame
	peak, 0 none) */
	hdr[2] = frame.ui;
	hdr[3] = frame.full_frame;
	xgpu_vulkan_lt2_bloom_validate_target(color_image, target->written);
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
				struct xgpu_vulkan_image *dst = vkstream_target_can_ping_pong(target, record->corners, 1) ?
					vkstream_target_ping_pong_acquire(target) : NULL;

				if (dst && xgpu_vulkan_image_storage(dst))
				{
					xgpu_vulkan_image_copy_rectangle(color_image, 0, dst, record->corners);
					if (xgpu_vulkan_lt2_sun_flare_hdr(dst, record->corners, tm_hdr, paper_nits, &sun_tone_mapped))
					{
						if (vkstream_target_ping_pong_commit(target))
							color_image = target->image;
						else
							xgpu_vulkan_image_copy_rectangle(dst, 0, color_image, record->corners);
					}
				}
				else
				{
					const struct xgpu_vulkan_image_description *desc = xgpu_vulkan_image_description(color_image);
					struct xgpu_vulkan_image *scratch = vkstream_traced_screen(desc);

					if (scratch)
					{
						xgpu_vulkan_image_copy_rectangle(color_image, 0, scratch, record->corners);
						if (xgpu_vulkan_lt2_sun_flare_hdr(scratch, record->corners, tm_hdr, paper_nits, &sun_tone_mapped))
							xgpu_vulkan_image_copy_rectangle(scratch, 0, color_image, record->corners);
					}
				}
			}
		}
		xgpu_vulkan_dlss_rr_flush_linear(color_image);
		if (!sun_tone_mapped)
			xgpu_vulkan_post_tone_map(color_image, depth_image, record->corners, hdr, paper_nits);
		if (vkstream_pass_trace.active)
			vkstream_pt_pass_trace_mark(sun_tone_mapped ? "tone_map_compute" : "post_tone_map",
				color_image, depth_image, vkstream_sky.category);
	}
	/* Quarantine post-tonemap draws (sniper scope, night vision, HUD, reticle, menus, Bink) in sRGB. */
	stream.pt_linear_3d = 0;
	target->pt_linear = 0;
	vkstream_post_3d_view = 1;
	/* (display.frame_generation's frame before its HUD: the tone mapped
	view once its lens flares are added over it, XGPU_MOTION_NONE_VIEW_DRAWN) */
	/* (the stream's targets again: the same, so that the pass goes on) */
	targets_bind();
}

/* ---------- visibility tests, frames */

static void stream_visibility_begin(void *context)
{
	(void)context;
	if (vkstream_prepass.active)
		vkstream_prepass.replay_needed++;
	glass_batch_flush();
	coalesced_draw_flush();
	xgpu_vulkan_visibility_begin();
	stream.uniforms_dirty_mask |= UNIFORMS_DIRTY_VISIBILITY;
	stream.uniforms_dirty = 1;
}

static void stream_visibility_end(void *context, const struct xgpu_stream_visibility_end *record)
{
	(void)context;
	if (vkstream_prepass.active)
		vkstream_prepass.replay_needed++;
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
	vkstream_hud_batch_flush();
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
	vkstream_hud_batch_flush();
	vkstream_hud_batch_frame_reset();
	vkstream_pt_prepass_depth_clear_flush(0);
	vkstream_post_3d_view = 0;
	coalesced_draw_flush();
	pt_deferred_flush();
	if (vkstream_pending_clear.active)
		vkstream_pending_clear_flush(1, 1, 0);
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("pre_frame_end_hud", stream.bound_color, stream.bound_depth, vkstream_sky.category);
	/* (lt2's visibility tests of the frame traced, before its counts are
	read) */
	if (xgpu_vulkan_lt2_visibility_flush())
		targets_bind();
	/* (lt2's effects: this frame's are the next one's) */
	xgpu_vulkan_lt2_effects_frame_end();
	xgpu_vulkan_lt2_bloom_invalidate_mip0();
	material.walk_depth = 0;
	material.walk_depth_image = NULL;
	material.models_motion_skipped = 0;
	vkstream_prepass.direct_depth = 0;
	vkstream_prepass.primary_drawn = 0;
	vkstream_prepass.motion_direct_frame = 0;
	vkstream_prepass.motion_direct_depth_image = NULL;
	vkstream_prepass.motion_depth_snapshotted = 0;
	vkstream_prepass.replay_needed = 0;
	vkstream_motion.drawn_dirty = 0;
	vkstream_motion.drawn_written = 0;
	vkstream_motion.drawn_target_image = NULL;
	stream.pt_linear_3d = 0;
	if (back_buffer)
		back_buffer->pt_linear = 0;
	vkstream_decal_compose_again();
	vkstream_decal_run_end();
	vkstream_world_make_some();
	vkstream_prepass.twins_made = 0;
	vkstream_sky.frame++;
	xgpu_vulkan_surface_synth_frame(vkstream_sky.frame);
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
	if (vkstream_lt2_held_frame && back_buffer && present_window)
		xgpu_vulkan_fail("a frame of the loading screen's hold for lt2's bake shown: its light left out, the "
			"structure with it");
	vkstream_lt2_held_frame = 0;
	/* (a view's ownership given back within its frame alone; a window's
	sky, its frame's) */
	material.away = 0;
	vkstream_sky.window_drawn = 0;
	vkstream_sky.deferred_drawn = 0;
	vkstream_sky.layer_has_celestial = 0;
	vkstream_sky.layer_has_scenery = 0;
	vkstream_sky.layer_target = NULL;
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
			host_logf(HOST_LOG_INFO, "vulkan: %u frames: %u depth copies for the draws that sample it; zero-copy target swaps: %u (%llu total)",
				600u, stream.depth_copies, stream.target_swaps, (unsigned long long)stream.target_swaps_total);
			stream.depth_copies = 0;
			stream.target_swaps = 0;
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
	memset(&vkstream_pending_clear, 0, sizeof(vkstream_pending_clear));
	pt_pass_trace_reset_map();
	stream.bound_mode = -1;
	stream.target_swaps = 0;
	vkstream_refraction.copied_from = NULL;
	vkstream_prepass.prev_world_camera_valid = 0;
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
	/* (display.temporal_aa "fsr": AMD FSR 4, xgpu_vulkan_fsr4.c) */
	capabilities->temporal_upscale = (uint8_t)(stream.capabilities.temporal_fsr != 0);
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
		(stream.pt_lean_prepared && !vkstream_pt_primary_wanted()))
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
	vkstream_hud_batch_flush();
	coalesced_draw_flush();
	stream.trace_pipeline_descriptions = host_load_trace_enabled() && detail && *detail && strcmp(detail, "0");
	/* (called only from the preparation's waits for its compilers and lt2's
	kernels: the render thread idle, its picture at its own pace) */
	xgpu_vulkan_preparation_service(host_render_stream_loading_service_waiting);
	stream.preparing = 1;
	stream.pt_lean_prepared = 0;
	stream.pt_wait_lattice_frames = 0;
	stream.prepare_skipped = 0;
	vkstream_prepass.pt_wait_lattice = 0;
	material.pt_wait_lattice = 0;
	vkstream_pt_linear.prepare_variant = 0;
	stream.lt_prepared = 0;
	vkstream_prepass.prev_world_camera_valid = 0;
	material.replaces = vkstream_material_replacing();
	vkstream_rt_shadows_reset_preparing();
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
	vkstream_hud_batch_flush();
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
		memset(&vkstream_pending_clear, 0, sizeof(vkstream_pending_clear));
		pt_pass_trace_reset_map();
		xgpu_vulkan_pipelines_in_play(1);
		xgpu_vulkan_pipeline_watch(stream_pipeline_watched);
		vkstream_prepass.twins = 0;
		vkstream_motion.preparing = 0;
		vkstream_pt_linear.prepare_variant = 0;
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
		backend.set_constants = vkstream_set_constants;
		backend.vertex_program = vkstream_vertex_program;
		backend.vertex_lighting = vkstream_vertex_lighting;
		backend.pipeline_define = vkstream_pipeline_define;
		backend.pipeline = vkstream_cmd_pipeline;
		backend.pipeline_stand_in = vkstream_pipeline_stand_in;
		backend.draw_state = vkstream_draw_state;
		backend.mirror_write = vkstream_mirror_write;
		backend.set_vertices = vkstream_set_vertices;
		backend.draw = vkstream_draw;
		backend.draw_indices = vkstream_draw_indices;
		backend.draw_indexed = vkstream_draw_indexed;
		backend.draw_immediate = vkstream_draw_immediate;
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
		backend.dynamic_lights_prepare = vkstream_dynamic_lights_prepare;
		backend.dynamic_lights_upload = vkstream_dynamic_lights_upload;
		backend.dynamic_lights_change = vkstream_dynamic_lights_change;
		backend.dynamic_lights_halos = vkstream_dynamic_lights_halos;
		backend.dynamic_lights_world = vkstream_dynamic_lights_world;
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
		backend.world_ao_prepass = vkstream_world_ao_prepass;
		backend.world_ao_walk_skip = vkstream_world_ao_walk_skip;
		/* display.temporal_aa's motion */
		backend.motion = vkstream_cmd_motion;
		backend.rt_shadows = vkstream_rt_shadows;
		backend.rt_bounce = vkstream_rt_bounce;
		backend.lt_lights = xgpu_vulkan_lt_lights_receive;
		backend.lt_level_started = xgpu_vulkan_lt_level_started_receive;
		backend.fog = vkstream_fog;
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

/* ---------- cross-module wrappers for file-local static helpers */

void vkstream_coalesced_draw_flush(void) { coalesced_draw_flush(); }
struct stream_target *vkstream_target_get(uint32_t number) { return target_get(number); }
void vkstream_target_resolve(struct stream_target *target) { target_resolve(target); }
void vkstream_targets_bind(void) { targets_bind(); }
struct xgpu_vulkan_image *vkstream_target_depth_sampled(struct stream_target *target) { return target_depth_sampled(target); }
uint8_t vkstream_border_axes(const struct xgpu_stream_sampler *sampler) { return border_axes(sampler); }
VkSampler vkstream_sampler_get(const struct xgpu_stream_sampler *from, uint8_t axes) { return sampler_get(from, axes); }
void vkstream_textures_bind(void) { textures_bind(); }
int vkstream_effect_textures(struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES], int writes_depth)
{
	return effect_textures(textures, writes_depth);
}
uint32_t vkstream_prepass_prime_begin(int *cleared, float *value) { return prepass_prime_begin(cleared, value); }
void vkstream_prepass_prime_end(uint32_t replay) { prepass_prime_end(replay); }
