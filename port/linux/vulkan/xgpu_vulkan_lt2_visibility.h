/*
XGPU_VULKAN_LT2_VISIBILITY.H

lt2's visibility tests counted by rays (xgpu_vulkan_lt2_visibility.c): the
glows' and lens flares' occlusion tests with the ray-traced lighting
(xgpu_stream.h's VISIBILITY_RAYS), traced by lt2's own kernel in the place
of the old pass's (xgpu_vulkan_lt_indirect_rays). On the render thread.
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_LT2_VISIBILITY_H
#define __HALO_LINUX_XGPU_VULKAN_LT2_VISIBILITY_H

#include <stdint.h>

struct xgpu_stream_visibility_rays;
struct xgpu_vulkan_image;
struct xgpu_vulkan_lt2_frame;

/* the lt2 frame just drawn kept (its slots, uniforms and scene), for the
tests that come after it in its submission */
void xgpu_vulkan_lt2_visibility_keep(const struct xgpu_vulkan_lt2_frame *frame);
/* a test taken, to be traced through that frame's scene with the frame's
others (xgpu_vulkan_lt2_visibility_flush), each ray nothing stops adding 1
to the visibility counts at word counter (xgpu_vulkan_visibility_counter_take);
not where no lt2 frame was drawn in this submission: the test counts 0, its
glow hidden. Nonzero where work outside the passes was recorded now (the
tests waiting traced: the caller binds its targets again) */
int xgpu_vulkan_lt2_visibility_rays(const struct xgpu_stream_visibility_rays *rays, uint32_t counter);
/* the tests waiting traced (the frame's end: the stream's); nonzero where
that work was recorded */
int xgpu_vulkan_lt2_visibility_flush(void);
/* Pure-PT procedural HDR optical sun corona & lens flare composited at native
resolution onto target (must be storage-capable) inside corners [x0,y0,x1,y1]. */
int xgpu_vulkan_lt2_sun_flare(struct xgpu_vulkan_image *target, const int32_t corners[4]);
int xgpu_vulkan_lt2_sun_flare_hdr(struct xgpu_vulkan_image *target, const int32_t corners[4],
	const float hdr[4], float paper_nits, int *tone_mapped);

/* Wave 61B: Producer-folded bloom mip 0 push-constant flags (own.seed.w bits 27..28,
 * matching lt2_pt_reblur_atrous.comp). */
#define LT2_BLOOM_COMPOSE_FLAG_MIP0 (1u << 27u)
#define LT2_BLOOM_COMPOSE_FLAG_4X4  (1u << 28u)

/* Prepare a Karis-prefiltered bloom mip-0 target for a linear-HDR compose producer
 * (e.g. lt2_pt_reblur_atrous.comp final pass). Returns the storage image to bind at
 * *out_slot (LT2_IMAGE_OWN_EFFECTS + 2) and writes *out_flags, or returns NULL when
 * producer-folded bloom is disabled or inapplicable. */
struct xgpu_vulkan_image *xgpu_vulkan_lt2_bloom_prepare_for_compose(
	const struct xgpu_vulkan_lt2_frame *frame,
	struct xgpu_vulkan_image *compose_into,
	uint32_t *out_flags,
	int *out_slot);
/* Mark the producer-folded bloom mip-0 image returned by prepare_for_compose() as
 * populated for this frame's compose_into target. */
void xgpu_vulkan_lt2_bloom_mark_mip0_ready(
	struct xgpu_vulkan_image *compose_into,
	const int32_t rect[4],
	struct xgpu_vulkan_image *bloom_image);
/* Latch the post-compose write serial of target right after deferred PT flush or
 * XGPU_MOTION_OPAQUE so any subsequent forward transparent draw is detected. */
void xgpu_vulkan_lt2_bloom_sync_target(struct xgpu_vulkan_image *target, uint32_t written);
/* Notify bloom state of a non-RR upscale (e.g. AMD FSR) from render-res src to display-res
 * dst: preserves Tier 1 folded mip 0 if src was untouched after compose, or records Tier 2
 * linear-HDR render-res src as a low-bandwidth bloom source when transparents ran pre-upscale. */
void xgpu_vulkan_lt2_bloom_on_upscale(
	struct xgpu_vulkan_image *src,
	uint32_t src_written,
	const int32_t src_rect[4],
	int src_linear,
	struct xgpu_vulkan_image *dst,
	uint32_t dst_written,
	int dst_linear);
/* Verify that no untracked draws modified target since compose/upscale; invalidates
 * Tier 1 and Tier 2 state if target or written do not match. */
void xgpu_vulkan_lt2_bloom_validate_target(struct xgpu_vulkan_image *target, uint32_t written);
/* Invalidate all producer-folded and pre-upscale bloom state (call on fog_screen,
 * additive halos, target destruction, or frame end). */
void xgpu_vulkan_lt2_bloom_invalidate_mip0(void);

#endif
