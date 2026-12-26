/*
XGPU_PBR_MATERIAL_ABI.H

Single-source canonical 128-byte (2x 64B cache line) GPU PbrMaterial layout
shared between host C (xgpu_vulkan_lt2_materials.c, xgpu_vulkan_scenery.c,
xgpu_vulkan_terrain.c) and GLSL (lt/pt_eval_pbr.glsl).

Decoded ONCE at map load / eval arrival / synth bake so primary VisBuf shading,
Mode 0 PT-native raster, secondary RT wavefront/SER bounces, and trace early-out
all consume one clean PBR struct with zero Xbox stand-in or combiner guesswork.
*/

#ifndef XGPU_PBR_MATERIAL_ABI_H
#define XGPU_PBR_MATERIAL_ABI_H

#define PBR_MATERIAL_WORDS          32u
#define PBR_MATERIAL_BYTES          128u
#define PBR_MATERIALS_MAX           4096u

/* header (w[0]) domains (bits 0..2) */
#define PBR_DOMAIN_NONE             0u
#define PBR_DOMAIN_SENV             1u
#define PBR_DOMAIN_SOSO             2u
#define PBR_DOMAIN_SENV_ON_MODEL    3u
#define PBR_DOMAIN_SGLA             4u
#define PBR_DOMAIN_SWAT             5u
#define PBR_DOMAIN_CUTOUT           6u
#define PBR_DOMAIN_CLUTTER          7u

/* header (w[0]) surface types (bits 3..5) */
#define PBR_SURF_OPAQUE             0u
#define PBR_SURF_ALPHA_TEST         1u
#define PBR_SURF_FOLIAGE_THIN       2u
#define PBR_SURF_MIRROR             3u
#define PBR_SURF_GLASS_DIELECTRIC   4u
#define PBR_SURF_WATER              5u
#define PBR_SURF_EMISSIVE_LAMP      6u

/* header (w[0]) bit shifts & masks */
#define PBR_HDR_DOMAIN_SHIFT        0u
#define PBR_HDR_DOMAIN_MASK         0x7u
#define PBR_HDR_SURF_SHIFT          3u
#define PBR_HDR_SURF_MASK           0x7u
#define PBR_HDR_SUBTYPE_SHIFT       6u
#define PBR_HDR_SUBTYPE_MASK        0x3u
#define PBR_HDR_ASTRA_FAM_SHIFT     8u
#define PBR_HDR_ASTRA_FAM_MASK      0xFFu
#define PBR_HDR_ASTRA_PROF_SHIFT    16u
#define PBR_HDR_ASTRA_PROF_MASK     0xFFu
#define PBR_HDR_COMBINER_SHIFT      24u
#define PBR_HDR_COMBINER_MASK       0x3Fu
#define PBR_HDR_TRANS_MODE_SHIFT    30u
#define PBR_HDR_TRANS_MODE_MASK     0x3u

/* flags (w[1]) explicit semantic & presence bits */
#define PBR_MAT_VALID               (1u << 0u)
#define PBR_MAT_TWO_SIDED           (1u << 1u)
#define PBR_MAT_ALPHA_TESTED        (1u << 2u)
#define PBR_MAT_FOLIAGE             (1u << 3u)
#define PBR_MAT_INSTANCE_TINT       (1u << 4u)
#define PBR_MAT_HAS_ALBEDO_MAP      (1u << 5u)
#define PBR_MAT_HAS_DETAIL_MAP      (1u << 6u)
#define PBR_MAT_HAS_DETAIL2_MAP     (1u << 7u)
#define PBR_MAT_HAS_MICRO_MAP       (1u << 8u)
#define PBR_MAT_HAS_NORMAL_MAP      (1u << 9u)
#define PBR_MAT_NORMAL_IS_DX_TANGENT (1u << 10u)
#define PBR_MAT_BUMP_IS_SPEC_MASK   (1u << 11u)
#define PBR_MAT_HAS_ORM_MAP         (1u << 12u)
#define PBR_MAT_ORM_IS_SYNTH        (1u << 13u)
#define PBR_MAT_HAS_MULTI_MAP       (1u << 14u)
#define PBR_MAT_HAS_ILLUM_MAP       (1u << 15u)
#define PBR_MAT_ILLUM_UNFILTERED    (1u << 16u)
#define PBR_MAT_ILLUM_ANIMATED      (1u << 17u)
#define PBR_MAT_HAS_SPECULAR        (1u << 18u)
#define PBR_MAT_IS_CONDUCTOR        (1u << 19u)
#define PBR_MAT_IS_DYNAMIC_MIRROR   (1u << 20u)
#define PBR_MAT_HAS_CURATED_ROUGH   (1u << 21u)
#define PBR_MAT_HAS_CURATED_REFL    (1u << 22u)
#define PBR_MAT_HAS_SPEC_TINT       (1u << 23u)
#define PBR_MAT_HAS_CUBE_TINT       (1u << 24u)
#define PBR_MAT_HAS_RELIEF          (1u << 25u)
#define PBR_MAT_RUBBER_METAL        (1u << 26u)
#define PBR_MAT_HAS_RADIOSITY_EMIT  (1u << 27u)
#define PBR_MAT_CAN_SHARC_CACHE     (1u << 28u)
#define PBR_MAT_ALLOW_MICRO_ROCK    (1u << 29u)
#define PBR_MAT_PT_TAG_POWER        (1u << 30u)
#define PBR_MAT_HAS_TEX_ANIM        (1u << 31u)

/* channel_flags packed in w[27] bits 24..31 (unused alpha byte of plasma_on_rgba8) */
#define PBR_CHAN_IGNORE_BASE_A_SPEC  (1u << 0u)
#define PBR_CHAN_IGNORE_BUMP_A_SPEC  (1u << 1u)
#define PBR_CHAN_IGNORE_MULTI_R_SPEC (1u << 2u)
#define PBR_CHAN_HAS_COAT            (1u << 3u)
#define PBR_CHAN_SYNTH_ALBEDO        (1u << 4u)
#define PBR_CHAN_RECONSTRUCT_SPEC    (1u << 5u)

#ifndef __GLSL__
#include <stdint.h>

struct xgpu_pbr_material
{
	/* Cache Line 0 (bytes 0..63): HOT */
	uint32_t header;           /* w[0]:  domain:3 | surf:3 | subtype:2 | astra_fam:8 | astra_prof:8 | combiner:6 | trans:2 */
	uint32_t flags;            /* w[1]:  PBR_MAT_* semantic presence & behavior flags */
	uint32_t slots_01;         /* w[2]:  albedo_slot:16  | detail_slot:16 */
	uint32_t slots_23;         /* w[3]:  detail2_slot:16 | micro_slot:16 */
	uint32_t slots_45;         /* w[4]:  normal_slot:16  | orm_slot:16 */
	uint32_t slots_67;         /* w[5]:  multi_slot:16   | illum_slot:16 */
	uint32_t slots_89;         /* w[6]:  cube_slot:16    | alpha_slot:16 */
	uint32_t f0_perp_rg;       /* w[7]:  fp16x2(f0_perp_lin.r, f0_perp_lin.g) */
	uint32_t f0_perp_b_rough;  /* w[8]:  fp16x2(f0_perp_lin.b, base_roughness) */
	uint32_t f0_para_rg;       /* w[9]:  fp16x2(f0_para_lin.r, f0_para_lin.g) */
	uint32_t f0_para_b_cube_r; /* w[10]: fp16x2(f0_para_lin.b, cube_roughness) */
	uint32_t curated_rr;       /* w[11]: fp16x2(curated_roughness, curated_reflectance) (-1.0 unset) */
	uint32_t base_tint_rg;     /* w[12]: fp16x2(base_tint_lin.r, base_tint_lin.g) */
	uint32_t base_tint_b_ior;  /* w[13]: fp16x2(base_tint_lin.b, ior) */
	uint32_t spec_tint_rgba8;  /* w[14]: RGBA8 curated specular_tint (a=255 set, 0 unset) */
	uint32_t cube_tint_rgba8;  /* w[15]: RGBA8 CPU-measured cubemap hue RGB + sat weight A */

	/* Cache Line 1 (bytes 64..127): COLD */
	float    uv_scale_0[2];    /* w[16..17]: soso base / senv primary detail / sgla alpha scale */
	float    uv_scale_1[2];    /* w[18..19]: soso detail / senv secondary detail */
	float    uv_scale_2[2];    /* w[20..21]: senv micro detail */
	float    uv_scale_3[2];    /* w[22..23]: senv bump scale */
	float    uv_scale_4;       /* w[24]:     senv illumination scale */
	uint32_t emit_rad_rg;      /* w[25]:     fp16x2(intensity.r * emission_scale, intensity.g * emission_scale) */
	uint32_t emit_rad_b_scale; /* w[26]:     fp16x2(intensity.b * emission_scale, emission_scale) */
	uint32_t plasma_on_rgba8;  /* w[27]:     senv plasma_on RGB8 (R low) */
	uint32_t plasma_off_rgba8; /* w[28]:     senv plasma_off RGB8 (R low) */
	uint32_t relief_pom_bump;  /* w[29]:     fp16x2(pom_depth, relief_bump) */
	uint32_t relief_ao_cutoff; /* w[30]:     fp16x2(relief_ao, alpha_cutoff) */
	uint32_t coat_bump_scale;  /* w[31]:     fp16x2(clearcoat_or_transmission, curated_bump_scale) */
};

_Static_assert(sizeof(struct xgpu_pbr_material) == PBR_MATERIAL_BYTES,
	"xgpu_pbr_material must be exactly 128 bytes (2 cache lines)");
#endif

#endif /* XGPU_PBR_MATERIAL_ABI_H */
