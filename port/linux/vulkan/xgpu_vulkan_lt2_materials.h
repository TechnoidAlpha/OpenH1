/*
XGPU_VULKAN_LT2_MATERIALS.H

lt2's material table (xgpu_vulkan_lt2_materials.c, port/assets/rt/
materials.toml): the materials' names, as the game sends them
(xgpu_stream.h's LT_MATERIAL_NAMES), and each one's overrides, which the
lanes read through lt/lt2_material.glsl. On the render thread.
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_LT2_MATERIALS_H
#define __HALO_LINUX_XGPU_VULKAN_LT2_MATERIALS_H

#include <stdint.h>

struct xgpu_stream_lt_material_names;
struct xgpu_vulkan_lt2_frame;

/* the stream's names (count 0: every name forgotten, the map let go of) */
void xgpu_vulkan_lt2_materials_names(const struct xgpu_stream_lt_material_names *record, const void *data);
/* a material's shader's tag path, for a lane's logs ("" none known) */
const char *xgpu_vulkan_lt2_material_name(uint32_t material);
/* the overrides' buffer in its slot (lt2_material.glsl's
LT2_MATERIALS_BUFFER) for the frame's dispatches: called by lane I's begin
entry, before any of them */
void xgpu_vulkan_lt2_materials_frame(struct xgpu_vulkan_lt2_frame *frame);

#endif
