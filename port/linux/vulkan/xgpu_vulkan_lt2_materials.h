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
struct xgpu_vulkan_buffer;
struct xgpu_vulkan_lt2_frame;

/* the stream's names (count 0: every name forgotten, the map let go of) */
void xgpu_vulkan_lt2_materials_names(const struct xgpu_stream_lt_material_names *record, const void *data);
/* a material's shader's tag path, for a lane's logs ("" none known) */
const char *xgpu_vulkan_lt2_material_name(uint32_t material);
/* Returns the up-to-date 64-byte/material LT2_MATERIALS_BUFFER (4096 * 16 * 4 = 262,144 bytes),
 * refreshing its pre-baked PBR block (words 8..15) if material names, RT evals, or cube stats changed. */
struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_materials_buffer(void);
/* the overrides' buffer in its slot (lt2_material.glsl's
LT2_MATERIALS_BUFFER) for the frame's dispatches: called by lane I's begin
entry, before any of them */
void xgpu_vulkan_lt2_materials_frame(struct xgpu_vulkan_lt2_frame *frame);
/* a material's emission_scale (the table's, else 1) */
float xgpu_vulkan_lt2_material_emission_scale(uint32_t material);
/* whether its entry sets an emission_scale */
int xgpu_vulkan_lt2_material_emission_set(uint32_t material);
/* A matched structure fixture lights the source-traced scene at its tag's radiosity power. */
int xgpu_vulkan_lt2_material_pt_uses_tag_power(uint32_t material);
/* an object's glow's emitted radiance over what it draws, before its
material's emission_scale (lane D's moving glows', the bake's still
objects'): its entry's glow_light, else XGPU_VULKAN_LT2_OBJECT_GLOW_LIGHT
(xgpu_vulkan_lt2_materials.c; HALO_LT2_OBJECT_GLOW_LIGHT, checking, in its
place) */
float xgpu_vulkan_lt2_material_glow_light(uint32_t material);
/* a model material's host-side relief parameters (parallax depth, Sobel bump
strength, cavity AO strength); returns 1 if any is > 0, else 0 (writing zeros).
When the material sets rubber_metal = true, XGPU_VULKAN_LT2_RELIEF_RUBBER_METAL_BIAS
is added to *ao so lt/material_draw.frag can trigger the matte-rubber / satin-metal
split even when parallax = 0.0 (real 3D wheel geometry). */
#define XGPU_VULKAN_LT2_RELIEF_RUBBER_METAL_BIAS 2.0f
int xgpu_vulkan_lt2_material_relief(uint32_t material, float *parallax, float *bump, float *ao);
/* PT-native G-buffer per-draw curated material overrides (roughness, reflectance, specular_tint word):
 * returns the raw mat_set bitmask word (0 when no curated entry exists for this material). */
uint32_t xgpu_vulkan_lt2_material_pt_info(uint32_t material, float *out_roughness, float *out_reflectance);

#endif
