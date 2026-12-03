/*
XGPU_VULKAN_LT2_EFFECTS.H

lt2, lane I's capture of the game's effects (xgpu_vulkan_lt2_effects.c), for
the stream (xgpu_vulkan_stream.c): its LT_EFFECTS records, the stage 0 of the
draw that follows each, and the frame's end. The lane's frame entries are
xgpu_vulkan_lt2.h's. On the render thread.
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_LT2_EFFECTS_H
#define __HALO_LINUX_XGPU_VULKAN_LT2_EFFECTS_H

struct xgpu_stream_lt_effects;
struct xgpu_stream_texture_stage;
struct xgpu_vulkan_lt2_frame;

/* an effect group's quads (xgpu_stream.h's LT_EFFECTS: record's count of
them at data), kept for the frame after this one (nothing without lt2) */
void xgpu_vulkan_lt2_effects_capture(const struct xgpu_stream_lt_effects *record, const void *data);
/* a draw: its stage 0 (the bitmap of the group captured just before it,
where one waits for it); nonzero where the draw is to be left out (an
effect's, with HALO_LT2_EFFECTS_DEBUG=2: the debug view's effects alone) */
int xgpu_vulkan_lt2_effects_drawn(const struct xgpu_stream_texture_stage *stage);
/* the frame's end: its effects are the next frame's */
void xgpu_vulkan_lt2_effects_frame_end(void);
/* (HALO_LT2_EFFECTS_DEBUG=1) the effects along each pixel's eye ray drawn
into the reflect slot's image, after lane H's draw (nothing where off): the
frame lane's call */
void xgpu_vulkan_lt2_effects_debug(struct xgpu_vulkan_lt2_frame *frame);

#endif
