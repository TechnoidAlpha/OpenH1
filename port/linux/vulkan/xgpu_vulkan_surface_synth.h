/*
XGPU_VULKAN_SURFACE_SYNTH.H

Track 4 — Unified GPU PBR Surface Derivation Layer (Pillar #1B):
Data-driven registry, generic mesh dihedral convex/cavity edge-mask extractor,
Toksvig normal-variance mipmap chain generator (lt2_surface_mip_toksvig.comp),
load-time procedural Human UV-chart PBR baker (lt2_surface_bake_human.comp),
load-time FP weapon & Cyborg hands PBR pre-baker (surface_bake.frag + Toksvig),
and GPU bake cache that synthesizes mipmapped tangent-space normal (+ micro-height)
and physical PBR ORM (+ tint-safe albedo modulation) maps from verified retail
Xbox bitmaps, bound directly into material_draw.frag's NORMAL_MAP/ORM_MAP slots
and canonical PbrMaterial bindless slots (synth_norm_slot / synth_orm_slot).
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_SURFACE_SYNTH_H
#define __HALO_LINUX_XGPU_VULKAN_SURFACE_SYNTH_H

#include <stdint.h>
#include "xgpu_vulkan.h"

struct xgpu_vulkan_buffer;
struct xgpu_vulkan_image;
struct xgpu_vulkan_texture;

enum xgpu_surface_synth_recipe
{
	XGPU_SURFACE_SYNTH_NONE = 0,
	XGPU_SURFACE_SYNTH_CYBORG_ARMOR_HANDS = 1,
	XGPU_SURFACE_SYNTH_CYBORG_RUBBER_HANDS = 2,
	XGPU_SURFACE_SYNTH_AR_GUN = 3,
	XGPU_SURFACE_SYNTH_AR_GRIP = 4,
	XGPU_SURFACE_SYNTH_AR_DISPLAY = 5,
	XGPU_SURFACE_SYNTH_PISTOL_SILVER = 6,
	XGPU_SURFACE_SYNTH_PISTOL_BLACK = 7,
	XGPU_SURFACE_SYNTH_SHOTGUN_GUN = 8,
	XGPU_SURFACE_SYNTH_SHOTGUN_SHELL = 9,
	XGPU_SURFACE_SYNTH_SNIPER_METAL = 10,
	XGPU_SURFACE_SYNTH_SNIPER_GRIP = 11,
	XGPU_SURFACE_SYNTH_ROCKET_TUBES = 12,
	XGPU_SURFACE_SYNTH_ROCKET_BODY = 13,
	XGPU_SURFACE_SYNTH_ROCKET_GRIP = 14,
	XGPU_SURFACE_SYNTH_COVENANT_CARAPACE = 15,
	XGPU_SURFACE_SYNTH_COVENANT_ALLOY = 16,
	XGPU_SURFACE_SYNTH_COVENANT_LUMINOUS = 17,
};

enum xgpu_surface_synth_primitive
{
	XGPU_SURFACE_SYNTH_PRIM_TRI_LIST = 0,
	XGPU_SURFACE_SYNTH_PRIM_TRI_STRIP = 1,
};

/* Lightweight view of a draw's vertex & index buffers for lazy one-time
 * dihedral convex/cavity edge-mask extraction (read ONLY on cache miss). */
struct xgpu_surface_synth_mesh
{
	const struct xgpu_vulkan_buffer *vertex_buffer; /* non-NULL for mirror segment */
	const void *vertex_data;                        /* non-NULL for host pointer */
	uint32_t vertex_offset_bytes;
	uint32_t vertex_limit_bytes;
	uint32_t vertex_stride;
	VkFormat pos_format;
	uint32_t pos_offset;
	VkFormat uv_format;
	uint32_t uv_offset;
	const struct xgpu_vulkan_buffer *index_buffer;  /* non-NULL for mirror segment */
	const uint16_t *indices;                        /* non-NULL for host pointer */
	uint32_t index_offset_bytes;
	uint32_t index_count;
	uint32_t primitive;                             /* enum xgpu_surface_synth_primitive */
	int32_t vertex_offset;                          /* added to each 16-bit index */
	float uv_u[4];                                  /* Halo c[-83] UV row U */
	float uv_v[4];                                  /* Halo c[-82] UV row V */
	int valid;
};

struct xgpu_surface_synth_result
{
	struct xgpu_vulkan_image *normal_map;
	struct xgpu_vulkan_image *orm_map;
	VkSampler sampler;
	uint16_t norm_slot; /* registered RT host bindless slot (0 if RT not ready) */
	uint16_t orm_slot;  /* registered RT host bindless slot (0 if RT not ready) */
	int baked_now; /* nonzero if GPU targets were switched to bake this entry */
};

/* Look up and lazily GPU-bake (once per unique recipe + source textures) the derived
 * PBR normal & ORM maps for a normalized Halo shader tag path (e.g.
 * "characters/cyborg/fp/shaders/armor hands"). Returns nonzero if synthesized maps
 * were produced and written to *out; returns 0 if disabled, unmatched, or source
 * bitmap dimensions do not match the verified retail layout. */
int xgpu_vulkan_surface_synth_resolve(const char *material_name,
	const struct xgpu_vulkan_texture *stage0,
	const struct xgpu_vulkan_texture *stage1,
	const struct xgpu_vulkan_texture *stage2,
	const struct xgpu_surface_synth_mesh *mesh,
	void (*before_bake)(void),
	struct xgpu_surface_synth_result *out);

/* Resolve a Wave 4 tiled weapon pair (Covenant Weapons R1 family 31 -> draw_code 1..12,
 * MA5B Assault Rifle R1 family 32 -> draw_code 13..16) for a PT MODEL draw.
 * Returns:
 *   1 : claimed & ready (populates *out with linear non-anisotropic sampler & *out_draw_code)
 *  -1 : enabled & still awaiting initial load-time bake scan (caller should skip legacy bake)
 *   0 : disabled, unmatched, or source unverified (caller may fall back to legacy synth) */
int xgpu_vulkan_surface_synth_resolve_wave4_weapon(uint32_t mat_id,
	struct xgpu_surface_synth_result *out,
	uint32_t *out_draw_code);

#define XGPU_SURFACE_SYNTH_HUMAN_BAKE_SIZE 1024u
#define XGPU_SURFACE_SYNTH_CHIEF_BAKE_SIZE 2048u
#define XGPU_SURFACE_SYNTH_TERRAIN_BAKE_SIZE 512u
#define XGPU_SURFACE_SYNTH_TERRAIN_LUT_MAT_ID 4095u
#define XGPU_SURFACE_SYNTH_TERRAIN_LUT_MAGIC 0x54455200u
#define XGPU_SURFACE_SYNTH_ARCH_BAKE_SIZE 512u
#define XGPU_SURFACE_SYNTH_ARCH_LUT_MAT_ID 4094u
#define XGPU_SURFACE_SYNTH_ARCH_LUT_MAGIC 0x41524300u
#define XGPU_SURFACE_SYNTH_ROCK_PBR_MAT_ID 4093u
#define XGPU_SURFACE_SYNTH_ROCK_PBR_MAGIC 0x54524B32u
#define XGPU_SURFACE_SYNTH_BEACH_SCAN_MAT_ID 4092u
#define XGPU_SURFACE_SYNTH_BEACH_SCAN_MAGIC 0x42534331u
#define XGPU_SURFACE_SYNTH_MAGNUM_R42_SILVER_MAT_ID 4084u
#define XGPU_SURFACE_SYNTH_MAGNUM_R42_BLACK_MAT_ID  4085u
#define XGPU_SURFACE_SYNTH_SNIPER_R9_METAL_MAT_ID   4086u
#define XGPU_SURFACE_SYNTH_SNIPER_R9_GRIP_MAT_ID    4087u

/* Query / request on-demand procedural Track 4 atlas for verified refined FP geometry:
 *   is_pistol != 0 : M6D Magnum R42 pair1 (4096x2048, profiles 4/5 -> mats 4084/4085)
 *   is_pistol == 0 : SRS99C Sniper R9 pair5 (4096x2048, profiles 14/15 -> mats 4086/4087)
 * Returns:
 *   1 : baked & dedicated synthetic materials cloned (populates out_dst_mat[0..1])
 *  -1 : requested and waiting for next xgpu_vulkan_surface_synth_frame() bake
 *   0 : disabled or failed (caller must keep retail mesh + pair0/pair2 together) */
int xgpu_vulkan_surface_synth_fp_refined_atlas(int is_pistol,
	uint16_t src_mat0, uint16_t src_mat1, uint16_t out_dst_mat[2]);

/* Advance the LRU frame counter and run bounded load-time Human, Chief, FP weapon/hand,
 * and tileable terrain/rock PBR LUT baking with Toksvig mips once per scenery_gen (called
 * once per frame on the render thread). */
void xgpu_vulkan_surface_synth_frame(uint64_t frame);

/* Register a per-rock 1024px OSNM .timg into the bindless host texture table (cached per map, freed on reset). */
uint16_t xgpu_vulkan_surface_synth_register_trellis_osnm(const char *timg_path);

/* Free all cached synthesized textures (called on map unload / device reset / shader reload). */
void xgpu_vulkan_surface_synth_reset(void);

#endif
