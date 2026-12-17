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
#include "xgpu_pbr_material_abi.h"

struct xgpu_stream_lt_material_names;
struct xgpu_vulkan_buffer;
struct xgpu_vulkan_lt2_frame;

/* Partial-update presence mask for xgpu_vulkan_lt2_materials_set_eval_fields().
 * Passing present_mask == 0 updates all three groups (material + eval + defaults). */
#define XGPU_PBR_EVAL_HAS_MATERIAL  (1u << 0u)
#define XGPU_PBR_EVAL_HAS_EVAL      (1u << 1u)
#define XGPU_PBR_EVAL_HAS_DEFAULTS  (1u << 2u)

/* Decoupled host snapshot of a material's HIT_MATERIALS (16w), HIT_EVALS (32w), and
 * Xbox default stand-in texture slots pushed by xgpu_vulkan_rt.c into the canonical
 * 128-byte PbrMaterial baker. */
struct xgpu_pbr_eval_input
{
	uint32_t present_mask;

	/* HIT_MATERIALS fields (struct xgpu_world_rt_material) */
	uint32_t mat_kind;
	uint32_t mat_flags;
	float    alpha_cutoff;
	uint32_t alpha_map;
	float    alpha_scale[2];
	uint32_t base_map;
	uint32_t detail_map;
	float    detail_scale;
	uint32_t multipurpose_map; /* 0 when shader has no multipurpose map */
	uint32_t bump_map;
	uint32_t normal_map;       /* MCC/mod authored tangent normal map */
	uint32_t orm_map;          /* MCC/mod authored ORM map */
	uint32_t lightmap;
	uint32_t self_illumination;

	/* HIT_EVALS fields (struct xgpu_world_rt_material_eval) */
	uint32_t eval_class_bits;
	uint32_t eval_slots[8];
	float    eval_detail_scale[6];
	float    eval_bump_scale[2];
	float    eval_illumination_scale;
	uint32_t eval_material_color;
	uint32_t eval_plasma_on;
	uint32_t eval_plasma_off;
	uint32_t eval_reflection_perpendicular;
	uint32_t eval_reflection_parallel;
	float    eval_specular_brightness;
	float    eval_lightmap_brightness_scale;
	uint32_t eval_specular_perpendicular;
	uint32_t eval_specular_parallel;
	float    eval_intensity[3];
	float    eval_radiosity_power;

	/* RT texture slots of Xbox default stand-in bitmaps (0 if unknown / none) */
	uint32_t default_2d_slot;     /* multiplicative/white default 2D stand-in */
	uint32_t default_add_slot;    /* additive/black default 2D stand-in */
	uint32_t default_detail_slot; /* neutral-grey default detail stand-in */
	uint32_t default_bump_slot;   /* flat-normal default bump stand-in */
};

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

/* ---------- Canonical 128-byte PbrMaterial table (xgpu_pbr_material_abi.h) ---------- */

/* Returns the lazily allocated 512 KB (4096 x 128B) GPU storage buffer holding canonical
 * struct xgpu_pbr_material entries, refreshing dirty CPU bakes before upload. */
struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_materials_pbr_buffer(void);

/* Attach Track 4 synthesized tangent normal & ORM bindless texture slots to mat_id.
 * Preserved across subsequent material re-bakes until xgpu_vulkan_lt2_materials_reset(). */
void xgpu_vulkan_lt2_materials_attach_synth(uint32_t mat_id, uint16_t norm_slot, uint16_t orm_slot);

/* Install a pre-built synthetic canonical material (e.g. terrain clutter 4080..4083) and
 * protect it from being overwritten by materials_sync_pbr() until map unload/reset. */
void xgpu_vulkan_lt2_materials_set_synthetic(uint32_t mat_id, const struct xgpu_pbr_material *mat);

/* Push raw HIT_MATERIALS / HIT_EVALS / default-stand-in fields for mat_id and re-bake
 * its canonical 128-byte PbrMaterial entry. */
void xgpu_vulkan_lt2_materials_set_eval_fields(uint32_t mat_id, const struct xgpu_pbr_eval_input *in);

/* Clear canonical PbrMaterial table, synthetic flags, Track 4 synth attachments, and eval
 * snapshots on map unload. */
void xgpu_vulkan_lt2_materials_reset(void);

#endif
