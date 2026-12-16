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
/* lane I's buffer slots put in the frame (the quads, the spheres, the
material table's) as its begin entry put them: after a dispatch that used
one of them for its own */
void xgpu_vulkan_lt2_effects_slots(struct xgpu_vulkan_lt2_frame *frame);
/* the frame's end: its effects are the next frame's */
void xgpu_vulkan_lt2_effects_frame_end(void);

#endif
