/*
XGPU_VULKAN_SURFACE_SYNTH.C

Track 4 — Unified GPU PBR Surface Derivation Layer:
- Data-driven recipe table keyed on Halo shader tag paths.
- Generic mesh dihedral convex/cavity edge-mask extractor operating directly on
  live guest vertex & index buffers (mirror or host memory) on cache miss.
- GPU two-MRT mipmapped texture baker & LRU cache using native engine APIs
  (xgpu_vulkan_draw, xgpu_vulkan_set_extra_targets, xgpu_vulkan_image_make_levels).
*/

#include "xgpu_vulkan_surface_synth.h"
#include "xgpu_vulkan_asset_manifest.h"
#include "xgpu_vulkan_rt.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "xgpu_vulkan_scenery.h"
#include "xgpu_pbr_material_abi.h"
#include "rt_bsp_cad_meta.h"
#include "xgpu_spirv.h"
#include "host.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(__linux__)
#include <dlfcn.h>
#include <unistd.h>
#endif

#define SURFACE_SYNTH_CACHE_SIZE 128
#define SURFACE_SYNTH_UNIFORMS_SIZE ((uint32_t)sizeof(struct xgpu_spirv_uniforms))
#define SURFACE_EDGE_MASK_SIZE 512u
#define SURFACE_EDGE_MAX_TRIS 32768u
#define SURFACE_HUMAN_PROFILES_MAX 12u
#define SURFACE_HUMAN_BAKES_PER_FRAME 4u
#define SURFACE_HUMAN_RETRY_LIMIT 120u
#define SURFACE_WEAPON_BAKES_PER_FRAME 4u
#define SURFACE_WEAPON_RETRY_LIMIT 120u
#define SURFACE_RETIRE_INITIAL_CAP 256u
#define SURFACE_MAX_MIP_VIEWS 32u
#define SURFACE_REPACK_MAX 16u
#define SURFACE_FP_MATS_MAX 64u
#define SURFACE_TERRAIN_LUT_COUNT 15u
#define SURFACE_BEACH_SCAN_COUNT 11u
#define SURFACE_TERRAIN_PASS_COUNT 9u
#define SURFACE_ARCH_LUT_COUNT 8u
#define SURFACE_ARCH_PASS_COUNT 4u
#define SURFACE_ARCH_RETRY_LIMIT 120u
/* Opaque retail SENV tiles only. A shape/UV contract per tag keeps the three
 * generated images together. Each map uses at most 16 entries. Reuse the existing
 * hero BSP budget, descriptors and map lifetime. The historical hand-drawn CAD
 * tiles remain an explicit HALO_HERO_BSP_ALIEN opt-in. */
struct surface_arch_tile
{
	const char *name;
	uint16_t width, height;
	uint8_t bump_repeat;
	float rough, metal, param0, param1; /* mineral/weather or slope/depth */
	uint8_t variant, micro_repeat, micro_mean, copper; /* trim style or polished floor */
};

static const struct surface_arch_tile surface_fr_tiles[] = {
	/* tag, width, height, bump repeats (0 absent), rough, metal, mineral, weather, trim, micro repeats, micro mean (UNORM8), copper */
	{ "levels/b30/shaders/decorative wide circle", 512, 512, 1, 0.385f, 0.47f, 0.12f, 0.10f, 0, 16, 173, 0 },
	{ "levels/b30/shaders/metal flat generic", 256, 256, 1, 0.450f, 0.37f, 0.11f, 0.15f, 0, 16, 231, 0 },
	{ "levels/b30/shaders/metal panels ext unearthed", 512, 512, 1, 0.560f, 0.24f, 0.65f, 0.85f, 0, 30, 231, 0 },
	{ "levels/b30/shaders/metal panels generator", 512, 512, 1, 0.395f, 0.53f, 0.10f, 0.10f, 0, 16, 173, 0 },
	{ "levels/b30/shaders/metal panels generic", 512, 512, 1, 0.510f, 0.30f, 0.36f, 0.19f, 0, 8, 231, 0 },
	{ "levels/b30/shaders/metal panels generic ext", 512, 512, 0, 0.540f, 0.32f, 0.46f, 0.70f, 0, 16, 231, 0 },
	{ "levels/b30/shaders/metal panels generic ext clean", 256, 256, 1, 0.430f, 0.45f, 0.10f, 0.16f, 0, 16, 231, 0 },
	{ "levels/b30/shaders/metal plate floor", 256, 256, 1, 0.418f, 0.25f, 0.16f, 0.08f, 0, 8, 231, 0 },
	{ "levels/b30/shaders/metal plate floor ext", 256, 256, 1, 0.380f, 0.43f, 0.38f, 0.59f, 0, 8, 231, 0 },
	{ "levels/b30/shaders/metal strips decorative narrow", 256, 256, 1, 0.340f, 0.55f, 0.14f, 0.12f, 0, 16, 173, 0 },
	{ "levels/b30/shaders/metal strips decorative wide", 512, 512, 1, 0.340f, 0.55f, 0.14f, 0.12f, 0, 16, 153, 0 },
	{ "levels/b30/shaders/metal strips narrow", 512, 256, 1, 0.400f, 0.41f, 0.08f, 0.10f, 1, 16, 173, 0 },
	{ "levels/b30/shaders/metal strips narrow ext", 512, 256, 0, 0.420f, 0.47f, 0.22f, 0.66f, 2, 16, 173, 0 },
	{ "levels/b30/shaders/metal strips wide", 1024, 256, 1, 0.385f, 0.47f, 0.09f, 0.10f, 0, 16, 173, 0 },
	{ "levels/b30/shaders/metal strips wide a", 1024, 256, 1, 0.395f, 0.45f, 0.15f, 0.20f, 0, 16, 173, 0 },
	{ "levels/b40/shaders/b40_bridgeramp", 256, 256, 1, 0.360f, 0.51f, 0.14f, 0.14f, 0, 8, 231, 0 },
	{ "levels/b40/shaders/b40_bridgeramp_mid", 256, 256, 1, 0.360f, 0.51f, 0.14f, 0.14f, 0, 8, 231, 0 },
	{ "levels/b40/shaders/b40_cliffmetal", 256, 256, 8, 0.580f, 0.18f, 0.77f, 0.97f, 0, 0, 0, 0 },
	{ "levels/b40/shaders/b40_generator broken", 512, 512, 1, 0.430f, 0.48f, 0.24f, 0.49f, 0, 16, 173, 0 },
	{ "levels/b40/shaders/b40_metal panels generator", 512, 512, 1, 0.400f, 0.51f, 0.15f, 0.20f, 0, 16, 173, 0 },
	{ "levels/b40/shaders/b40_metal plate floor ext", 256, 256, 1, 0.400f, 0.42f, 0.34f, 0.62f, 0, 16, 231, 0 },
	{ "levels/b40/shaders/b40_metal strips narrow ext", 512, 256, 0, 0.420f, 0.47f, 0.22f, 0.66f, 2, 16, 231, 0 },
	{ "levels/b40/shaders/b40_panels generic ext", 512, 512, 0, 0.540f, 0.32f, 0.46f, 0.70f, 0, 16, 231, 0 },
	{ "levels/c20/shaders/c20column_strip", 128, 32, 1, 0.370f, 0.60f, 0.08f, 0.12f, 0, 0, 0, 0 },
	{ "levels/c20/shaders/c20metal flat generic-x", 256, 256, 1, 0.290f, 0.68f, 0.07f, 0.08f, 0, 0, 0, 0 },
	{ "levels/c20/shaders/metal flat generic-copper", 256, 256, 10, 0.300f, 0.71f, 0.03f, 0.17f, 0, 0, 0, 1 },
	{ "levels/c20/shaders/metal flat generic-copper a", 256, 256, 1, 0.300f, 0.71f, 0.03f, 0.17f, 0, 0, 0, 1 },
	{ "levels/c20/shaders/metal panels generator-copper", 512, 512, 1, 0.310f, 0.69f, 0.08f, 0.11f, 0, 16, 173, 1 },
	{ "levels/c20/shaders/metal strips wide b", 1024, 256, 1, 0.300f, 0.67f, 0.10f, 0.13f, 0, 0, 0, 0 },
};
#define SURFACE_FR_COUNT (sizeof(surface_fr_tiles) / sizeof(surface_fr_tiles[0]))

/* Covenant ship SENV. Both campaigns use the same a50 shader names.
 * bump_div is the base-to-bump size ratio, independent of UV repeats.
 * Finish parameters here are slope gain and relative joint depth. */
struct surface_cov_tile
{
	struct surface_arch_tile tile;
	uint8_t bump_div;
};

static const struct surface_cov_tile surface_cov_tiles[] = {
	/* tag, size, repeats, rough, metal, slope, depth, floor, micro repeats/mean, unused, bump divisor */
	{ { "levels/a50/shaders/c_mothershipa", 512, 512, 1, 0.340f, 0.61f, 1.50f, 0.64f, 0, 0, 0, 0 }, 2 },
	{ { "levels/a50/shaders/c_mothershipb", 512, 512, 1, 0.370f, 0.56f, 1.55f, 0.60f, 0, 0, 0, 0 }, 2 },
	{ { "levels/a50/shaders/c_mothershipc", 512, 512, 1, 0.350f, 0.59f, 1.50f, 0.64f, 0, 0, 0, 0 }, 2 },
	{ { "levels/a50/shaders/c_mothershipd", 512, 512, 1, 0.350f, 0.59f, 1.50f, 0.64f, 0, 0, 0, 0 }, 2 },
	{ { "levels/a50/shaders/covenant circuits 0percent", 256, 256, 1, 0.255f, 0.72f, 0.69f, 0.62f, 0, 0, 0, 0 }, 1 },
	{ { "levels/a50/shaders/covenant cor floor", 256, 256, 6, 0.283f, 0.54f, 0.54f, 0.43f, 1, 16, 173, 0 }, 2 },
	{ { "levels/a50/shaders/covenant metal generic", 256, 256, 1, 0.310f, 0.43f, 1.00f, 0.48f, 0, 4, 231, 0 }, 1 },
	{ { "levels/a50/shaders/covenant metal panel", 256, 256, 1, 0.325f, 0.43f, 0.87f, 0.90f, 0, 0, 0, 0 }, 1 },
	{ { "levels/a50/shaders/covenant metal strips narrow", 512, 256, 1, 0.247f, 0.57f, 0.87f, 0.87f, 0, 16, 173, 0 }, 1 },
	{ { "levels/a50/shaders/covenant metal strips wide", 1024, 256, 1, 0.258f, 0.55f, 0.84f, 0.95f, 0, 16, 173, 0 }, 1 },
	{ { "levels/a50/shaders/covenant plate floor", 256, 256, 6, 0.216f, 0.71f, 0.63f, 0.43f, 1, 0, 0, 0 }, 2 },
	{ { "levels/a50/shaders/covenant rounded caripace", 256, 256, 1, 0.280f, 0.54f, 0.89f, 0.93f, 0, 0, 0, 0 }, 1 },
};
#define SURFACE_COV_COUNT (sizeof(surface_cov_tiles) / sizeof(surface_cov_tiles[0]))
#define SURFACE_COV_FIRST (XGPU_HERO_BSP_TOTAL_COUNT + SURFACE_FR_COUNT)
#define SURFACE_MP_FIRST (SURFACE_COV_FIRST + SURFACE_COV_COUNT)

/* Append after all existing IDs. Variants 1 = circuit, 2 = violet, 3 = smooth plate. */
static const struct surface_arch_tile surface_mp_tiles[] = {
	{ "levels/b30/shaders/tech dense circuits", 256, 256, 1, 0.680f, 0.08f, 0.88f, 0.74f, 1, 0, 0, 0 },
	{ "levels/test/chillout/shaders/chillout metal flat", 256, 256, 1, 0.368f, 0.38f, 1.25f, 0.00f, 2, 16, 231, 0 },
	{ "levels/test/chillout/shaders/chillout plate floor", 256, 256, 0, 0.258f, 0.65f, 0.00f, 0.00f, 3, 0, 0, 0 },
};
#define SURFACE_MP_COUNT (sizeof(surface_mp_tiles) / sizeof(surface_mp_tiles[0]))
#define SURFACE_BSP_PROFILE_COUNT (SURFACE_MP_FIRST + SURFACE_MP_COUNT)

#define SURFACE_HERO_BSP_ACTIVE_MAX 16u
#define SURFACE_HERO_BSP_UNSC_SLOTS (SURFACE_HERO_BSP_ACTIVE_MAX * 3u)
#define SURFACE_RECONSTRUCT_MAX 96u
#define SURFACE_RECONSTRUCT_VRAM_BUDGET_DEFAULT_BYTES (256ULL * 1024ULL * 1024ULL)
#define SURFACE_UNSC_ARSENAL_RETAIL_PAIRS 5u
#define SURFACE_QUAD_MAX_CELLS 8u

#define SYNTH_VK_FUNCTIONS(F) \
	F(vkCreateDescriptorSetLayout) \
	F(vkDestroyDescriptorSetLayout) \
	F(vkCreatePipelineLayout) \
	F(vkDestroyPipelineLayout) \
	F(vkCreateComputePipelines) \
	F(vkDestroyPipeline) \
	F(vkCreateDescriptorPool) \
	F(vkDestroyDescriptorPool) \
	F(vkAllocateDescriptorSets) \
	F(vkUpdateDescriptorSets) \
	F(vkCreateImageView) \
	F(vkDestroyImageView) \
	F(vkCmdBindPipeline) \
	F(vkCmdBindDescriptorSets) \
	F(vkCmdPushConstants) \
	F(vkCmdDispatch) \
	F(vkCmdPipelineBarrier) \
	F(vkCmdBlitImage) \
	F(vkCmdCopyImage)

/* Compile-time contract checks against the unified asset study manifest. */
_Static_assert(XGPU_ASSET_BAKE_MANIFEST_COUNT == 24u,
	"expected 24 FP weapon/hand bake recipes in xgpu_vulkan_asset_manifest.h");
_Static_assert(XGPU_ASSET_HUMAN_PROFILE_MANIFEST_COUNT == 8u,
	"expected 8 Human UV-chart bake profiles in xgpu_vulkan_asset_manifest.h");
_Static_assert(XGPU_ASSET_HUMAN_PROFILE_MAX_ID < SURFACE_HUMAN_PROFILES_MAX,
	"SURFACE_HUMAN_PROFILES_MAX must accommodate all human profiles");
_Static_assert(
	(XGPU_ASSET_BAKE_MANIFEST_COUNT + XGPU_ASSET_HUMAN_PROFILE_MANIFEST_COUNT +
		XGPU_ASSET_CHIEF_BAKE_COUNT + XGPU_ASSET_ELITE_BAKE_COUNT +
		XGPU_ASSET_GRUNT_BAKE_COUNT + XGPU_ASSET_SPIRIT_BAKE_COUNT +
		XGPU_ASSET_FLOOD_BAKE_COUNT + XGPU_ASSET_HUNTER_BAKE_COUNT +
		XGPU_ASSET_COV_WEAPONS_BAKE_COUNT + XGPU_ASSET_FP_AR_BAKE_COUNT +
		XGPU_ASSET_FORERUNNER_BAKE_COUNT + XGPU_ASSET_FLOOD_FORMS_BAKE_COUNT +
		XGPU_ASSET_CAPTAIN_BAKE_COUNT + XGPU_ASSET_BUMBLEBEE_BAKE_COUNT +
		XGPU_ASSET_COV_GEAR_BAKE_COUNT + XGPU_ASSET_FP_HANDS_BAKE_COUNT +
		XGPU_ASSET_MAGNUM_BAKE_COUNT + XGPU_ASSET_UNSC_ARSENAL_BAKE_COUNT +
		XGPU_ASSET_SPECIALS_BAKE_COUNT + XGPU_ASSET_OBJECTIVES_BAKE_COUNT +
		XGPU_ASSET_LANDMARKS_BAKE_COUNT + XGPU_ASSET_SHIP_INTERIORS_BAKE_COUNT +
		XGPU_ASSET_FINALE_BAKE_COUNT) *
		XGPU_ASSET_TRACK4_SLOTS_PER_BAKE + SURFACE_TERRAIN_LUT_COUNT + SURFACE_ARCH_LUT_COUNT +
		SURFACE_HERO_BSP_UNSC_SLOTS <=
		XGPU_ASSET_TRACK4_BINDLESS_BUDGET,
	"Track 4 + terrain/rock + arch LUT + UNSC hero BSP bindless slots must fit within the 384-slot host bindless budget");

/* Single source of truth for FP weapon/hand bake recipes (xgpu_vulkan_asset_manifest.h). */
#define surface_recipes xgpu_asset_bake_manifest

struct surface_cache_entry
{
	uint32_t recipe_id;
	const struct xgpu_vulkan_image *src0;
	const struct xgpu_vulkan_image *src2;
	uint32_t src_w, src_h;
	struct xgpu_vulkan_image *normal_map;
	struct xgpu_vulkan_image *orm_map;
	uint16_t norm_slot;
	uint16_t orm_slot;
	uint64_t used_frame;
};

struct surface_human_entry
{
	struct xgpu_vulkan_image *normal_map;
	struct xgpu_vulkan_image *orm_map;
	uint16_t norm_slot;
	uint16_t orm_slot;
};

struct surface_bsp_entry
{
	struct xgpu_vulkan_image *albedo_map;
	struct xgpu_vulkan_image *normal_map;
	struct xgpu_vulkan_image *orm_map;
	uint16_t albedo_slot;
	uint16_t norm_slot;
	uint16_t orm_slot;
};

struct synth_retire_entry
{
	int used;
	uint64_t serial;
	VkDescriptorPool pool;
	VkPipeline pipeline;
	uint32_t view_count;
	VkImageView views[SURFACE_MAX_MIP_VIEWS];
};

static struct
{
	int enabled_checked;
	int enabled;
	int toksvig_checked;
	int toksvig_enabled;
	int human_checked;
	int human_enabled;
	int chief_checked;
	int chief_enabled;
	int elite_checked;
	int elite_enabled;
	int grunt_checked;
	int grunt_enabled;
	int spirit_checked;
	int spirit_enabled;
	int flood_checked;
	int flood_enabled;
	int hunter_checked;
	int hunter_enabled;
	int cov_weapons_checked;
	int cov_weapons_enabled;
	int fp_ar_checked;
	int fp_ar_enabled;
	int forerunner_checked;
	int forerunner_enabled;
	int flood_forms_checked;
	int flood_forms_enabled;
	int captain_checked;
	int captain_enabled;
	int bumblebee_checked;
	int bumblebee_enabled;
	int cov_gear_checked;
	int cov_gear_enabled;
	int fp_hands_checked;
	int fp_hands_enabled;
	int magnum_checked;
	int magnum_enabled;
	int unsc_arsenal_checked;
	int unsc_arsenal_enabled;
	int fp_refined_checked;
	int fp_refined_enabled;
	int specials_checked;
	int specials_enabled;
	int objectives_checked;
	int objectives_enabled;
	int landmarks_checked;
	int landmarks_enabled;
	int ship_interiors_checked;
	int ship_interiors_enabled;
	int finale_checked;
	int finale_enabled;
	int weapons_checked;
	int weapons_enabled;
	int weapons_eager_checked;
	int weapons_eager;
	int terrain_checked;
	int terrain_enabled;
	int arch_checked;
	int arch_enabled;
	int failed;
	unsigned generation;
	unsigned reloads;
	uint64_t frame;
	VkShaderModule vertex_shader;
	VkShaderModule fragment_shader;
	VkSampler sampler;
	VkSampler mask_sampler;
	VkSampler linear_sampler;
	struct surface_cache_entry cache[SURFACE_SYNTH_CACHE_SIZE];

	/* Compute baker & Toksvig mip-chain Vulkan state */
	VkDevice vk_device;
	VkPipelineCache vk_cache;
	int compute_ready;
	int compute_failed;
	unsigned compute_generation;
	unsigned compute_reloads;
	VkDescriptorSetLayout toksvig_set_layout;
	VkPipelineLayout toksvig_pipe_layout;
	VkPipeline toksvig_pipeline;
	VkDescriptorSetLayout human_set_layout;
	VkPipelineLayout human_pipe_layout;
	VkPipeline human_pipeline;
	VkPipeline chief_pipeline;
	VkPipeline elite_pipeline;
	VkPipeline grunt_pipeline;
	VkPipeline spirit_pipeline;
	VkPipeline flood_pipeline;
	VkPipeline hunter_pipeline;
	VkPipeline cov_weapons_pipeline;
	VkPipeline fp_ar_pipeline;
	VkPipeline forerunner_pipeline;
	VkPipeline flood_forms_pipeline;
	VkPipeline captain_pipeline;
	VkPipeline bumblebee_pipeline;
	VkPipeline cov_gear_pipeline;
	VkPipeline fp_hands_pipeline;
	VkPipeline magnum_pipeline;
	VkPipeline unsc_arsenal_pipeline;
	VkPipeline specials_pipeline;
	VkPipeline objectives_pipeline;
	VkPipeline landmarks_pipeline;
	VkPipeline ship_interiors_pipeline;
	VkPipeline finale_pipeline;
	VkPipeline unsc_bsp_pipeline;
	VkDescriptorSetLayout bsp_cad_set_layout;
	VkPipelineLayout bsp_cad_pipe_layout;
	VkPipeline bsp_cad_pipeline;
	VkDescriptorSetLayout reconstruct_set_layout;
	VkPipelineLayout reconstruct_pipe_layout;
	VkPipeline reconstruct_pipeline;
	VkDescriptorSetLayout terrain_set_layout;
	VkPipelineLayout terrain_pipe_layout;
	VkPipeline terrain_pipeline;
	VkPipeline arch_pipeline;
	struct synth_retire_entry *retire;
	uint32_t retire_cap;
#define F(name) PFN_##name name;
	SYNTH_VK_FUNCTIONS(F)
#undef F

	/* Load-time Human UV-chart baker cache (deduplicated per profile) */
	uint32_t human_scenery_gen;
	uint32_t human_baked_count;
	uint32_t human_retry_frames;
	int human_scan_done;
	int human_logged;
	struct surface_human_entry human_cache[SURFACE_HUMAN_PROFILES_MAX];
	uint8_t human_attached[PBR_MATERIALS_MAX];

	/* Load-time Master Chief R15 2048x2048 shared Campaign/MP armor baker cache */
	uint32_t chief_scenery_gen;
	uint32_t chief_retry_frames;
	uint32_t chief_variant_prof;
	int chief_scan_done;
	int chief_logged;
	struct surface_human_entry chief_cache;
	uint8_t chief_attached[PBR_MATERIALS_MAX];

	/* Load-time Covenant Elite R1 Track 4 paired baker cache (5 pairs = 10 slots) */
	uint32_t elite_scenery_gen;
	uint32_t elite_baked_count;
	uint32_t elite_retry_frames;
	int elite_scan_done;
	int elite_logged;
	struct surface_human_entry elite_cache[XGPU_ASSET_ELITE_BAKE_COUNT];
	uint8_t elite_attached[PBR_MATERIALS_MAX];

	/* Load-time Covenant Grunt R1 Track 4 paired baker cache (3 pairs = 6 slots) */
	uint32_t grunt_scenery_gen;
	uint32_t grunt_baked_count;
	uint32_t grunt_retry_frames;
	int grunt_scan_done;
	int grunt_logged;
	struct surface_human_entry grunt_cache[XGPU_ASSET_GRUNT_BAKE_COUNT];
	uint8_t grunt_attached[PBR_MATERIALS_MAX];

	/* Load-time Covenant Spirit R1 Track 4 shared 1024x1024 baker cache (1 pair = 2 slots) */
	uint32_t spirit_scenery_gen;
	uint32_t spirit_retry_frames;
	int spirit_scan_done;
	int spirit_logged;
	struct surface_human_entry spirit_cache;
	uint8_t spirit_attached[PBR_MATERIALS_MAX];

	/* Load-time Flood Combat R1 Track 4 paired baker cache (2 pairs = 4 slots) */
	uint32_t flood_scenery_gen;
	uint32_t flood_baked_count;
	uint32_t flood_retry_frames;
	int flood_scan_done;
	int flood_logged;
	struct surface_human_entry flood_cache[XGPU_ASSET_FLOOD_BAKE_COUNT];
	uint8_t flood_attached[PBR_MATERIALS_MAX];

	/* Load-time Covenant Hunter R1 Track 4 baker cache (5 pairs = 10 slots) */
	uint32_t hunter_scenery_gen;
	uint32_t hunter_baked_count;
	uint32_t hunter_retry_frames;
	int hunter_scan_done;
	int hunter_logged;
	struct surface_human_entry hunter_cache[XGPU_ASSET_HUNTER_BAKE_COUNT];
	uint8_t hunter_attached[PBR_MATERIALS_MAX];

	/* Load-time Covenant Weapons R1 Track 4 tiled baker cache (4 atlases = 8 slots) */
	uint32_t cov_weapons_scenery_gen;
	uint32_t cov_weapons_baked_count;
	uint32_t cov_weapons_retry_frames;
	int cov_weapons_scan_done;
	int cov_weapons_logged;
	struct surface_human_entry cov_weapons_cache[XGPU_ASSET_COV_WEAPONS_BAKE_COUNT];
	uint8_t cov_weapons_cell_valid[XGPU_ASSET_COV_WEAPONS_BAKE_COUNT][4];
	uint8_t cov_weapons_attached[PBR_MATERIALS_MAX];
	uint8_t cov_weapons_claimed[PBR_MATERIALS_MAX];

	/* Load-time MA5B Assault Rifle R1 Track 4 paired baker cache (2 pairs = 4 slots) */
	uint32_t fp_ar_scenery_gen;
	uint32_t fp_ar_baked_count;
	uint32_t fp_ar_retry_frames;
	int fp_ar_scan_done;
	int fp_ar_logged;
	struct surface_human_entry fp_ar_cache[XGPU_ASSET_FP_AR_BAKE_COUNT];
	uint8_t fp_ar_cell_valid[XGPU_ASSET_FP_AR_BAKE_COUNT][2];
	uint8_t fp_ar_attached[PBR_MATERIALS_MAX];
	uint8_t fp_ar_claimed[PBR_MATERIALS_MAX];

	/* Load-time Forerunner Constructs R1 Track 4 paired baker cache (1 pair = 2 slots) */
	uint32_t forerunner_scenery_gen;
	uint32_t forerunner_retry_frames;
	int forerunner_scan_done;
	int forerunner_logged;
	struct surface_human_entry forerunner_cache;
	uint8_t forerunner_cell_valid[2];
	uint8_t forerunner_attached[PBR_MATERIALS_MAX];

	/* Load-time Remaining Flood Forms R1 Track 4 paired baker cache (2 pairs = 4 slots) */
	uint32_t flood_forms_scenery_gen;
	uint32_t flood_forms_baked_count;
	uint32_t flood_forms_retry_frames;
	int flood_forms_scan_done;
	int flood_forms_logged;
	struct surface_human_entry flood_forms_cache[XGPU_ASSET_FLOOD_FORMS_BAKE_COUNT];
	uint8_t flood_forms_cell_valid[XGPU_ASSET_FLOOD_FORMS_BAKE_COUNT][2];
	uint8_t flood_forms_attached[PBR_MATERIALS_MAX];

	/* Load-time Captain Keyes R1 Track 4 2x2 baker cache (1 pair = 2 slots) */
	uint32_t captain_scenery_gen;
	uint32_t captain_retry_frames;
	int captain_scan_done;
	int captain_logged;
	struct surface_human_entry captain_cache;
	uint8_t captain_cell_valid[4];
	uint8_t captain_attached[PBR_MATERIALS_MAX];

	/* Load-time Bumblebee Lifepod R1 Track 4 2x2 baker cache (2 pairs = 4 slots) */
	uint32_t bumblebee_scenery_gen;
	uint32_t bumblebee_baked_count;
	uint32_t bumblebee_retry_frames;
	int bumblebee_scan_done;
	int bumblebee_logged;
	struct surface_human_entry bumblebee_cache[XGPU_ASSET_BUMBLEBEE_BAKE_COUNT];
	uint8_t bumblebee_cell_valid[XGPU_ASSET_BUMBLEBEE_BAKE_COUNT][4];
	uint8_t bumblebee_attached[PBR_MATERIALS_MAX];

	/* Load-time Covenant Gear R1 Track 4 2x2 baker cache (1 pair = 2 slots) */
	uint32_t cov_gear_scenery_gen;
	uint32_t cov_gear_retry_frames;
	int cov_gear_scan_done;
	int cov_gear_logged;
	struct surface_human_entry cov_gear_cache;
	uint8_t cov_gear_cell_valid[4];
	uint8_t cov_gear_attached[PBR_MATERIALS_MAX];

	/* Load-time Master Chief FP Hands R1 Track 4 paired baker cache (1 pair = 2 slots) */
	uint32_t fp_hands_scenery_gen;
	uint32_t fp_hands_retry_frames;
	int fp_hands_scan_done;
	int fp_hands_logged;
	struct surface_human_entry fp_hands_cache;
	uint8_t fp_hands_cell_valid[2];
	uint8_t fp_hands_attached[PBR_MATERIALS_MAX];
	uint8_t fp_hands_claimed[PBR_MATERIALS_MAX];

	/* Load-time M6D Magnum R1 Track 4 2x2 baker cache (pair0 retail FP+LOD = 2 slots) */
	uint32_t magnum_scenery_gen;
	uint32_t magnum_retry_frames;
	int magnum_scan_done;
	int magnum_logged;
	struct surface_human_entry magnum_cache;
	uint8_t magnum_cell_valid[4];
	uint8_t magnum_attached[PBR_MATERIALS_MAX];
	uint8_t magnum_claimed[PBR_MATERIALS_MAX];

	/* Load-time UNSC Heavy Arsenal R1 Track 4 baker cache (5 retail pairs = 10 slots) */
	uint32_t unsc_arsenal_scenery_gen;
	uint32_t unsc_arsenal_baked_count;
	uint32_t unsc_arsenal_retry_frames;
	int unsc_arsenal_scan_done;
	int unsc_arsenal_logged;
	struct surface_human_entry unsc_arsenal_cache[SURFACE_UNSC_ARSENAL_RETAIL_PAIRS];
	uint8_t unsc_arsenal_cell_valid[SURFACE_UNSC_ARSENAL_RETAIL_PAIRS][4];
	uint8_t unsc_arsenal_attached[PBR_MATERIALS_MAX];
	uint8_t unsc_arsenal_claimed[PBR_MATERIALS_MAX];

	/* On-demand procedural refined FP chart atlases (M6D R42 pair1 + SRS99C R9 pair5) */
	int magnum_r42_requested;
	int magnum_r42_failed;
	int magnum_r42_logged;
	uint32_t magnum_r42_bake_ticks;
	uint16_t magnum_r42_src_mat[2];
	struct surface_human_entry magnum_r42_cache;
	int sniper_r9_requested;
	int sniper_r9_failed;
	int sniper_r9_logged;
	uint32_t sniper_r9_bake_ticks;
	uint16_t sniper_r9_src_mat[2];
	struct surface_human_entry sniper_r9_cache;

	/* Wave 8A: Specials Pack R1 Track 4 baker cache (3 pairs = 6 slots) */
	uint32_t specials_scenery_gen;
	uint32_t specials_baked_count;
	uint32_t specials_retry_frames;
	int specials_scan_done;
	int specials_logged;
	struct surface_human_entry specials_cache[XGPU_ASSET_SPECIALS_BAKE_COUNT];
	uint8_t specials_cell_valid[XGPU_ASSET_SPECIALS_BAKE_COUNT][4];
	uint8_t specials_attached[PBR_MATERIALS_MAX];

	/* Wave 8B: Objectives & Supplies R1 Track 4 baker cache (4 pairs = 8 slots, pair3 2x4) */
	uint32_t objectives_scenery_gen;
	uint32_t objectives_baked_count;
	uint32_t objectives_retry_frames;
	int objectives_scan_done;
	int objectives_logged;
	struct surface_human_entry objectives_cache[XGPU_ASSET_OBJECTIVES_BAKE_COUNT];
	uint8_t objectives_cell_valid[XGPU_ASSET_OBJECTIVES_BAKE_COUNT][SURFACE_QUAD_MAX_CELLS];
	uint8_t objectives_attached[PBR_MATERIALS_MAX];

	/* Wave 8C: Campaign Landmarks R1 Track 4 baker cache (4 2x2 pairs = 8 slots) */
	uint32_t landmarks_scenery_gen;
	uint32_t landmarks_baked_count;
	uint32_t landmarks_retry_frames;
	int landmarks_scan_done;
	int landmarks_logged;
	struct surface_human_entry landmarks_cache[XGPU_ASSET_LANDMARKS_BAKE_COUNT];
	uint8_t landmarks_cell_valid[XGPU_ASSET_LANDMARKS_BAKE_COUNT][4];
	uint8_t landmarks_attached[PBR_MATERIALS_MAX];

	/* Wave 9A: Covenant Ship Interiors R1 Track 4 baker cache (3 2x1 pairs = 6 slots) */
	uint32_t ship_interiors_scenery_gen;
	uint32_t ship_interiors_baked_count;
	uint32_t ship_interiors_retry_frames;
	int ship_interiors_scan_done;
	int ship_interiors_logged;
	struct surface_human_entry ship_interiors_cache[XGPU_ASSET_SHIP_INTERIORS_BAKE_COUNT];
	uint8_t ship_interiors_cell_valid[XGPU_ASSET_SHIP_INTERIORS_BAKE_COUNT][2];
	uint8_t ship_interiors_attached[PBR_MATERIALS_MAX];

	/* Wave 9C: Campaign Finale R1 Track 4 baker cache (4 pairs = 8 slots, pair3 2x4) */
	uint32_t finale_scenery_gen;
	uint32_t finale_baked_count;
	uint32_t finale_retry_frames;
	int finale_scan_done;
	int finale_logged;
	struct surface_human_entry finale_cache[XGPU_ASSET_FINALE_BAKE_COUNT];
	uint8_t finale_cell_valid[XGPU_ASSET_FINALE_BAKE_COUNT][SURFACE_QUAD_MAX_CELLS];
	uint8_t finale_attached[PBR_MATERIALS_MAX];

	/* Load-time FP weapon & Cyborg hands pre-baker state (shares synth.cache[]) */
	uint32_t weapon_scenery_gen;
	uint32_t weapon_baked_count;
	uint32_t weapon_retry_frames;
	int weapon_scan_done;
	int weapon_logged;
	uint8_t weapon_attached[PBR_MATERIALS_MAX];

	/* Load-time seamless tileable terrain/rock LUT & Toksvig micro-PBR cache */
	uint32_t terrain_scenery_gen;
	int terrain_scan_done;
	int terrain_baked;
	int terrain_logged;
	int terrain_has_sun;
	float terrain_sun_dir[3];
	int terrain_has_water_z;
	float terrain_water_z;
	struct xgpu_vulkan_image *terrain_imgs[SURFACE_TERRAIN_LUT_COUNT];
	uint16_t terrain_slots[SURFACE_TERRAIN_LUT_COUNT];

	/* Load-time seamless 4-faction architectural micro-PBR LUT cache (device lifetime) */
	uint32_t arch_scenery_gen;
	uint32_t arch_retry_frames;
	unsigned arch_generation;
	unsigned arch_reloads;
	int arch_scan_done;
	int arch_baked;
	int arch_logged;
	struct xgpu_vulkan_image *arch_imgs[SURFACE_ARCH_LUT_COUNT];
	uint16_t arch_slots[SURFACE_ARCH_LUT_COUNT];

	/* Load-time Hero Architectural 2K BSP CAD-tile cache (UNSC + Forerunner + Covenant, on-demand) */
	uint32_t unsc_bsp_scenery_gen;
	uint32_t unsc_bsp_retry_frames;
	uint32_t unsc_bsp_baked_count;
	uint32_t unsc_bsp_cad_count;
	int unsc_bsp_scan_done;
	int unsc_bsp_logged;
	struct surface_bsp_entry unsc_bsp_cache[SURFACE_BSP_PROFILE_COUNT];
	uint8_t unsc_bsp_attached[PBR_MATERIALS_MAX];

	/* Load-time Strike 1 analytical surface reconstruction cache (lt2_surface_reconstruct.comp) */
	int reconstruct_checked;
	int reconstruct_enabled;
	uint32_t reconstruct_scenery_gen;
	uint32_t reconstruct_retry_frames;
	uint32_t reconstruct_count;
	int reconstruct_scan_done;
	int reconstruct_logged;
	struct {
		const struct xgpu_vulkan_image *src_base;
		const struct xgpu_vulkan_image *src_bump;
		uint32_t flags;
		struct xgpu_vulkan_image *albedo_map;
		struct xgpu_vulkan_image *normal_map;
		uint16_t albedo_slot;
		uint16_t norm_slot;
	} reconstruct_cache[SURFACE_RECONSTRUCT_MAX];
	uint8_t reconstruct_attached[PBR_MATERIALS_MAX];

	/* Opt-in TRELLIS.2 2K biome rock PBR + per-rock 1024px OSNM cache (PbrMaterials[4093]) */
	uint32_t trellis_scenery_gen;
	int trellis_attempted;
	int trellis_loaded;
	int trellis_published;
	int trellis_logged;
	struct xgpu_vulkan_image *trellis_rock_imgs[3];
	struct xgpu_vulkan_image *trellis_sandstone_imgs[3];
	struct xgpu_vulkan_image *trellis_snow_imgs[3];
	struct xgpu_vulkan_image *trellis_moss_imgs[3];
	struct xgpu_vulkan_image *trellis_osnm_fallback_img;
	struct {
		char path[256];
		struct xgpu_vulkan_image *img;
		uint16_t slot;
	} trellis_osnm_cache[64];
	uint32_t trellis_osnm_cache_count;

	/* Opt-in scanned (CC0) beach ground: ripple height, sand grain normal, grain ORM
	 * (PbrMaterials[4092], HALO_PT_BEACH_SCAN=<dir>) */
	uint32_t beach_scenery_gen;
	int beach_attempted;
	int beach_published;
	int beach_mask_has_water_z;
	float beach_mask_water_z;
	struct xgpu_vulkan_image *beach_imgs[SURFACE_BEACH_SCAN_COUNT];
	struct xgpu_vulkan_image *beach_mask_img;
	uint32_t beach_mask_rocks;
	float beach_mask_box[4];

	/* Chunked map-load flush accounting (prevents single-submit TDR & transient VRAM spikes) */
	int flush_limit_checked;
	uint64_t flush_limit_bytes;
	uint64_t batch_bytes;
	uint32_t batch_jobs;
	uint32_t batch_flushes;
	int in_frame;
} synth;

static int surface_synth_enabled(void)
{
	if (!synth.enabled_checked)
	{
		const char *env = getenv("HALO_SURFACE_SYNTH");

		synth.enabled_checked = 1;
		synth.enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.enabled;
}

static int surface_synth_toksvig_enabled(void)
{
	if (!synth.toksvig_checked)
	{
		const char *env = getenv("HALO_TOKSVIG_MIPS");

		synth.toksvig_checked = 1;
		synth.toksvig_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.toksvig_enabled;
}

static int surface_synth_human_enabled(void)
{
	if (!synth.human_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_HUMAN");

		synth.human_checked = 1;
		synth.human_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.human_enabled;
}

static int surface_synth_chief_enabled(void)
{
	if (!synth.chief_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_CHIEF");

		synth.chief_checked = 1;
		synth.chief_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.chief_enabled;
}

static int surface_synth_elite_enabled(void)
{
	if (!synth.elite_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_ELITE");

		synth.elite_checked = 1;
		synth.elite_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.elite_enabled;
}

static int surface_synth_grunt_enabled(void)
{
	if (!synth.grunt_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_GRUNT");

		synth.grunt_checked = 1;
		synth.grunt_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.grunt_enabled;
}

static int surface_synth_spirit_enabled(void)
{
	if (!synth.spirit_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_SPIRIT");

		synth.spirit_checked = 1;
		synth.spirit_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.spirit_enabled;
}

static int surface_synth_flood_enabled(void)
{
	if (!synth.flood_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_FLOOD");

		synth.flood_checked = 1;
		synth.flood_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.flood_enabled;
}

static int surface_synth_hunter_enabled(void)
{
	if (!synth.hunter_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_HUNTER");

		synth.hunter_checked = 1;
		synth.hunter_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.hunter_enabled;
}

static int surface_synth_cov_weapons_enabled(void)
{
	if (!synth.cov_weapons_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_COV_WEAPONS");

		synth.cov_weapons_checked = 1;
		synth.cov_weapons_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.cov_weapons_enabled;
}

static int surface_synth_fp_ar_enabled(void)
{
	if (!synth.fp_ar_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_FP_AR");

		synth.fp_ar_checked = 1;
		synth.fp_ar_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.fp_ar_enabled;
}

static int surface_synth_forerunner_enabled(void)
{
	if (!synth.forerunner_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_FORERUNNER");

		synth.forerunner_checked = 1;
		synth.forerunner_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.forerunner_enabled;
}

static int surface_synth_flood_forms_enabled(void)
{
	if (!synth.flood_forms_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_FLOOD_FORMS");

		synth.flood_forms_checked = 1;
		synth.flood_forms_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.flood_forms_enabled;
}

static int surface_synth_captain_enabled(void)
{
	if (!synth.captain_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_CAPTAIN");

		synth.captain_checked = 1;
		synth.captain_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.captain_enabled;
}

static int surface_synth_bumblebee_enabled(void)
{
	if (!synth.bumblebee_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_BUMBLEBEE");

		synth.bumblebee_checked = 1;
		synth.bumblebee_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.bumblebee_enabled;
}

static int surface_synth_cov_gear_enabled(void)
{
	if (!synth.cov_gear_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_COV_GEAR");

		synth.cov_gear_checked = 1;
		synth.cov_gear_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.cov_gear_enabled;
}

static int surface_synth_fp_hands_enabled(void)
{
	if (!synth.fp_hands_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_FP_HANDS");

		synth.fp_hands_checked = 1;
		synth.fp_hands_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.fp_hands_enabled;
}

static int surface_synth_magnum_enabled(void)
{
	if (!synth.magnum_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_MAGNUM");

		synth.magnum_checked = 1;
		synth.magnum_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.magnum_enabled;
}

static int surface_synth_unsc_arsenal_enabled(void)
{
	if (!synth.unsc_arsenal_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_UNSC_ARSENAL");

		synth.unsc_arsenal_checked = 1;
		synth.unsc_arsenal_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.unsc_arsenal_enabled;
}

static int surface_synth_fp_refined_charts_enabled(void)
{
	if (!synth.fp_refined_checked)
	{
		const char *env = getenv("HALO_FP_REFINED_CHARTS");

		synth.fp_refined_checked = 1;
		synth.fp_refined_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.fp_refined_enabled;
}

static int surface_synth_specials_enabled(void)
{
	if (!synth.specials_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_SPECIALS");

		synth.specials_checked = 1;
		synth.specials_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.specials_enabled;
}

static int surface_synth_objectives_enabled(void)
{
	if (!synth.objectives_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_OBJECTIVES");

		synth.objectives_checked = 1;
		synth.objectives_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.objectives_enabled;
}

static int surface_synth_landmarks_enabled(void)
{
	if (!synth.landmarks_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_LANDMARKS");

		synth.landmarks_checked = 1;
		synth.landmarks_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.landmarks_enabled;
}

static int surface_synth_ship_interiors_enabled(void)
{
	if (!synth.ship_interiors_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_SHIP_INTERIORS");

		synth.ship_interiors_checked = 1;
		synth.ship_interiors_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.ship_interiors_enabled;
}

static int surface_synth_finale_enabled(void)
{
	if (!synth.finale_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_FINALE");

		synth.finale_checked = 1;
		synth.finale_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.finale_enabled;
}

static int surface_synth_weapons_enabled(void)
{
	if (!synth.weapons_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_WEAPONS");

		synth.weapons_checked = 1;
		synth.weapons_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.weapons_enabled;
}

static int surface_synth_weapons_eager(void)
{
	if (!synth.weapons_eager_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_WEAPONS_EAGER");

		synth.weapons_eager_checked = 1;
		synth.weapons_eager = (env && env[0] != '\0' && strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.weapons_eager;
}

static int surface_synth_terrain_enabled(void)
{
	if (!synth.terrain_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_TERRAIN");

		synth.terrain_checked = 1;
		synth.terrain_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.terrain_enabled;
}

static int surface_synth_arch_enabled(void)
{
	if (!synth.arch_checked)
	{
		const char *env = getenv("HALO_SURFACE_BAKE_ARCH");

		synth.arch_checked = 1;
		synth.arch_enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.arch_enabled;
}

static void synth_retire_destroy_slot(struct synth_retire_entry *e)
{
	uint32_t k;

	if (!e->used || !synth.vk_device)
		return;
	for (k = 0; k < e->view_count; k++)
	{
		if (e->views[k] != VK_NULL_HANDLE)
			synth.vkDestroyImageView(synth.vk_device, e->views[k], NULL);
		e->views[k] = VK_NULL_HANDLE;
	}
	if (e->pool != VK_NULL_HANDLE)
	{
		synth.vkDestroyDescriptorPool(synth.vk_device, e->pool, NULL);
		e->pool = VK_NULL_HANDLE;
	}
	if (e->pipeline != VK_NULL_HANDLE)
	{
		synth.vkDestroyPipeline(synth.vk_device, e->pipeline, NULL);
		e->pipeline = VK_NULL_HANDLE;
	}
	e->view_count = 0u;
	e->serial = 0u;
	e->used = 0;
}

static void synth_retire_drain(void)
{
	uint64_t done;
	uint32_t i;

	if (!synth.vk_device || !synth.retire)
		return;
	done = xgpu_vulkan_completed();
	for (i = 0; i < synth.retire_cap; i++)
	{
		if (synth.retire[i].used && synth.retire[i].serial <= done)
			synth_retire_destroy_slot(&synth.retire[i]);
	}
}

/* Flush & drain surface_synth GPU work in bounded chunks during map load so dozens of
 * procedural PBR bakes + Toksvig mips + RGBA16F->RGBA8 repacks never pile into one giant
 * vkQueueSubmit() or pin ~1+ GiB of dead RGBA16F staging VRAM simultaneously (preventing
 * Windows 2 s WDDM TDR / PCIe spilling on 8 GB GPUs). Zero overhead on steady-state frames. */
#define SURFACE_SYNTH_FLUSH_DEFAULT_BYTES (48ULL * 1024ULL * 1024ULL)
#define SURFACE_SYNTH_FLUSH_DEFAULT_JOBS  6u
#define SURFACE_RECONSTRUCT_BATCH_MAX     4u

static uint64_t surface_synth_flush_limit_bytes(void)
{
	if (!synth.flush_limit_checked)
	{
		const char *env = getenv("HALO_SURFACE_SYNTH_FLUSH_MB");

		synth.flush_limit_checked = 1;
		synth.flush_limit_bytes = SURFACE_SYNTH_FLUSH_DEFAULT_BYTES;
		if (env && env[0] != '\0')
		{
			if (strcmp(env, "0") == 0 || strcmp(env, "off") == 0 || strcmp(env, "false") == 0)
				synth.flush_limit_bytes = 0ULL;
			else
			{
				char *end = NULL;
				unsigned long mb = strtoul(env, &end, 10);

				if (end && end != env && *end == '\0' && mb > 0ul)
				{
					if (mb < 8ul)
						mb = 8ul;
					else if (mb > 2048ul)
						mb = 2048ul;
					synth.flush_limit_bytes = (uint64_t)mb * 1024ULL * 1024ULL;
				}
			}
		}
	}
	return synth.flush_limit_bytes;
}

static void surface_synth_flush_batch(void)
{
	if (!synth.in_frame || (synth.batch_jobs == 0u && synth.batch_bytes == 0ULL))
		return;
	xgpu_vulkan_wait(xgpu_vulkan_fence());
	synth_retire_drain();
	synth.batch_bytes = 0ULL;
	synth.batch_jobs = 0u;
	synth.batch_flushes++;
}

static void surface_synth_account_work(uint64_t bytes)
{
	uint64_t limit;

	if (!synth.in_frame)
		return;
	limit = surface_synth_flush_limit_bytes();
	synth.batch_bytes += bytes;
	synth.batch_jobs++;
	if (limit > 0ULL &&
		(synth.batch_bytes >= limit || synth.batch_jobs >= SURFACE_SYNTH_FLUSH_DEFAULT_JOBS))
		surface_synth_flush_batch();
}

static void synth_retire_push(VkDescriptorPool pool, VkPipeline pipeline,
	const VkImageView *views, uint32_t view_count, uint64_t serial)
{
	uint64_t current_serial = xgpu_vulkan_serial();
	uint32_t i, slot = UINT32_MAX;
	uint64_t oldest_submitted = UINT64_MAX;
	uint32_t oldest_submitted_idx = 0u;

	synth_retire_drain();
	for (i = 0; i < synth.retire_cap; i++)
	{
		if (!synth.retire[i].used)
		{
			slot = i;
			break;
		}
		if (synth.retire[i].serial < current_serial &&
			synth.retire[i].serial < oldest_submitted)
		{
			oldest_submitted = synth.retire[i].serial;
			oldest_submitted_idx = i;
		}
	}
	if (slot == UINT32_MAX)
	{
		if (oldest_submitted < current_serial)
		{
			xgpu_vulkan_wait(oldest_submitted);
			synth_retire_destroy_slot(&synth.retire[oldest_submitted_idx]);
			slot = oldest_submitted_idx;
		}
		else
		{
			uint32_t new_cap = synth.retire_cap ? synth.retire_cap * 2u : SURFACE_RETIRE_INITIAL_CAP;
			struct synth_retire_entry *grown = (struct synth_retire_entry *)realloc(
				synth.retire, (size_t)new_cap * sizeof(*grown));
			if (!grown)
			{
				host_logf(HOST_LOG_ERROR, "surface_synth: OOM growing retire queue to %u", new_cap);
				return;
			}
			memset(grown + synth.retire_cap, 0,
				(size_t)(new_cap - synth.retire_cap) * sizeof(*grown));
			slot = synth.retire_cap;
			synth.retire = grown;
			synth.retire_cap = new_cap;
		}
	}
	synth.retire[slot].used = 1;
	synth.retire[slot].serial = serial;
	synth.retire[slot].pool = pool;
	synth.retire[slot].pipeline = pipeline;
	synth.retire[slot].view_count = view_count <= SURFACE_MAX_MIP_VIEWS ? view_count : SURFACE_MAX_MIP_VIEWS;
	for (i = 0; i < synth.retire[slot].view_count; i++)
		synth.retire[slot].views[i] = views[i];
}

static VkPipeline synth_make_compute_pipeline(const char *kernel_name, VkPipelineLayout layout)
{
	VkShaderModule mod = xgpu_vulkan_lt2_kernel(kernel_name);
	VkComputePipelineCreateInfo info;
	VkPipeline pipeline = VK_NULL_HANDLE;

	if (mod == VK_NULL_HANDLE || !synth.vk_device || layout == VK_NULL_HANDLE)
		return VK_NULL_HANDLE;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	info.stage.module = mod;
	info.stage.pName = "main";
	info.layout = layout;
	{
		VkResult res;

		if (synth.vk_cache)
			xgpu_vulkan_pipeline_cache_rdlock();
		res = synth.vkCreateComputePipelines(synth.vk_device, synth.vk_cache, 1, &info, NULL, &pipeline);
		if (synth.vk_cache)
			xgpu_vulkan_pipeline_cache_rdunlock();
		if (res != VK_SUCCESS)
			return VK_NULL_HANDLE;
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	return pipeline;
}

static int surface_synth_compute_ready(void)
{
	struct xgpu_vulkan_fsr_device dev;
	unsigned gen = xgpu_vulkan_lt_kernels_generation();
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();

	xgpu_vulkan_lt2_device(&dev);
	if (!dev.device || !dev.get_device_proc_addr)
		return 0;

	/* Device changed (e.g. renderer re-init): reset handles without destroying on dead device. */
	if (synth.vk_device && synth.vk_device != dev.device)
	{
		synth.vk_device = VK_NULL_HANDLE;
		synth.vk_cache = VK_NULL_HANDLE;
		synth.toksvig_set_layout = VK_NULL_HANDLE;
		synth.toksvig_pipe_layout = VK_NULL_HANDLE;
		synth.toksvig_pipeline = VK_NULL_HANDLE;
		synth.human_set_layout = VK_NULL_HANDLE;
		synth.human_pipe_layout = VK_NULL_HANDLE;
		synth.human_pipeline = VK_NULL_HANDLE;
		synth.chief_pipeline = VK_NULL_HANDLE;
		synth.elite_pipeline = VK_NULL_HANDLE;
		synth.grunt_pipeline = VK_NULL_HANDLE;
		synth.spirit_pipeline = VK_NULL_HANDLE;
		synth.flood_pipeline = VK_NULL_HANDLE;
		synth.hunter_pipeline = VK_NULL_HANDLE;
		synth.cov_weapons_pipeline = VK_NULL_HANDLE;
		synth.fp_ar_pipeline = VK_NULL_HANDLE;
		synth.forerunner_pipeline = VK_NULL_HANDLE;
		synth.flood_forms_pipeline = VK_NULL_HANDLE;
		synth.captain_pipeline = VK_NULL_HANDLE;
		synth.bumblebee_pipeline = VK_NULL_HANDLE;
		synth.cov_gear_pipeline = VK_NULL_HANDLE;
		synth.fp_hands_pipeline = VK_NULL_HANDLE;
		synth.magnum_pipeline = VK_NULL_HANDLE;
		synth.unsc_arsenal_pipeline = VK_NULL_HANDLE;
		synth.specials_pipeline = VK_NULL_HANDLE;
		synth.objectives_pipeline = VK_NULL_HANDLE;
		synth.landmarks_pipeline = VK_NULL_HANDLE;
		synth.ship_interiors_pipeline = VK_NULL_HANDLE;
		synth.finale_pipeline = VK_NULL_HANDLE;
		synth.unsc_bsp_pipeline = VK_NULL_HANDLE;
		synth.bsp_cad_set_layout = VK_NULL_HANDLE;
		synth.bsp_cad_pipe_layout = VK_NULL_HANDLE;
		synth.bsp_cad_pipeline = VK_NULL_HANDLE;
		synth.reconstruct_set_layout = VK_NULL_HANDLE;
		synth.reconstruct_pipe_layout = VK_NULL_HANDLE;
		synth.reconstruct_pipeline = VK_NULL_HANDLE;
		synth.terrain_set_layout = VK_NULL_HANDLE;
		synth.terrain_pipe_layout = VK_NULL_HANDLE;
		synth.terrain_pipeline = VK_NULL_HANDLE;
		synth.arch_pipeline = VK_NULL_HANDLE;
		memset(synth.arch_imgs, 0, sizeof(synth.arch_imgs));
		memset(synth.arch_slots, 0, sizeof(synth.arch_slots));
		synth.arch_scenery_gen = 0u;
		synth.arch_retry_frames = 0u;
		synth.arch_scan_done = 0;
		synth.arch_baked = 0;
		synth.arch_logged = 0;
		free(synth.retire);
		synth.retire = NULL;
		synth.retire_cap = 0u;
		synth.compute_ready = 0;
		synth.compute_failed = 0;
	}

	/* Shader reload: retire old compute pipelines cleanly and recreate from fresh SPIR-V. */
	if (synth.compute_ready && (synth.compute_generation != gen || synth.compute_reloads != reloads))
	{
		uint64_t serial = xgpu_vulkan_serial();
		if (synth.toksvig_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.toksvig_pipeline, NULL, 0u, serial);
			synth.toksvig_pipeline = VK_NULL_HANDLE;
		}
		if (synth.human_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.human_pipeline, NULL, 0u, serial);
			synth.human_pipeline = VK_NULL_HANDLE;
		}
		if (synth.chief_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.chief_pipeline, NULL, 0u, serial);
			synth.chief_pipeline = VK_NULL_HANDLE;
		}
		if (synth.elite_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.elite_pipeline, NULL, 0u, serial);
			synth.elite_pipeline = VK_NULL_HANDLE;
		}
		if (synth.grunt_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.grunt_pipeline, NULL, 0u, serial);
			synth.grunt_pipeline = VK_NULL_HANDLE;
		}
		if (synth.spirit_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.spirit_pipeline, NULL, 0u, serial);
			synth.spirit_pipeline = VK_NULL_HANDLE;
		}
		if (synth.flood_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.flood_pipeline, NULL, 0u, serial);
			synth.flood_pipeline = VK_NULL_HANDLE;
		}
		if (synth.hunter_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.hunter_pipeline, NULL, 0u, serial);
			synth.hunter_pipeline = VK_NULL_HANDLE;
		}
		if (synth.cov_weapons_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.cov_weapons_pipeline, NULL, 0u, serial);
			synth.cov_weapons_pipeline = VK_NULL_HANDLE;
		}
		if (synth.fp_ar_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.fp_ar_pipeline, NULL, 0u, serial);
			synth.fp_ar_pipeline = VK_NULL_HANDLE;
		}
		if (synth.forerunner_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.forerunner_pipeline, NULL, 0u, serial);
			synth.forerunner_pipeline = VK_NULL_HANDLE;
		}
		if (synth.flood_forms_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.flood_forms_pipeline, NULL, 0u, serial);
			synth.flood_forms_pipeline = VK_NULL_HANDLE;
		}
		if (synth.captain_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.captain_pipeline, NULL, 0u, serial);
			synth.captain_pipeline = VK_NULL_HANDLE;
		}
		if (synth.bumblebee_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.bumblebee_pipeline, NULL, 0u, serial);
			synth.bumblebee_pipeline = VK_NULL_HANDLE;
		}
		if (synth.cov_gear_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.cov_gear_pipeline, NULL, 0u, serial);
			synth.cov_gear_pipeline = VK_NULL_HANDLE;
		}
		if (synth.fp_hands_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.fp_hands_pipeline, NULL, 0u, serial);
			synth.fp_hands_pipeline = VK_NULL_HANDLE;
		}
		if (synth.magnum_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.magnum_pipeline, NULL, 0u, serial);
			synth.magnum_pipeline = VK_NULL_HANDLE;
		}
		if (synth.unsc_arsenal_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.unsc_arsenal_pipeline, NULL, 0u, serial);
			synth.unsc_arsenal_pipeline = VK_NULL_HANDLE;
		}
		if (synth.specials_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.specials_pipeline, NULL, 0u, serial);
			synth.specials_pipeline = VK_NULL_HANDLE;
		}
		if (synth.objectives_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.objectives_pipeline, NULL, 0u, serial);
			synth.objectives_pipeline = VK_NULL_HANDLE;
		}
		if (synth.landmarks_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.landmarks_pipeline, NULL, 0u, serial);
			synth.landmarks_pipeline = VK_NULL_HANDLE;
		}
		if (synth.ship_interiors_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.ship_interiors_pipeline, NULL, 0u, serial);
			synth.ship_interiors_pipeline = VK_NULL_HANDLE;
		}
		if (synth.finale_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.finale_pipeline, NULL, 0u, serial);
			synth.finale_pipeline = VK_NULL_HANDLE;
		}
		if (synth.unsc_bsp_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.unsc_bsp_pipeline, NULL, 0u, serial);
			synth.unsc_bsp_pipeline = VK_NULL_HANDLE;
		}
		if (synth.bsp_cad_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.bsp_cad_pipeline, NULL, 0u, serial);
			synth.bsp_cad_pipeline = VK_NULL_HANDLE;
		}
		if (synth.reconstruct_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.reconstruct_pipeline, NULL, 0u, serial);
			synth.reconstruct_pipeline = VK_NULL_HANDLE;
		}
		if (synth.terrain_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.terrain_pipeline, NULL, 0u, serial);
			synth.terrain_pipeline = VK_NULL_HANDLE;
		}
		if (synth.arch_pipeline != VK_NULL_HANDLE)
		{
			synth_retire_push(VK_NULL_HANDLE, synth.arch_pipeline, NULL, 0u, serial);
			synth.arch_pipeline = VK_NULL_HANDLE;
		}
		synth.compute_ready = 0;
		synth.compute_failed = 0;
	}

	if (synth.compute_ready)
		return 1;
	if (synth.compute_failed)
		return 0;

	synth.vk_device = dev.device;
	synth.vk_cache = dev.cache;
#define F(name) synth.name = (PFN_##name)dev.get_device_proc_addr(dev.device, #name); \
	if (!synth.name) { synth.compute_failed = 1; return 0; }
	SYNTH_VK_FUNCTIONS(F)
#undef F

	if (synth.toksvig_set_layout == VK_NULL_HANDLE)
	{
		VkDescriptorSetLayoutBinding bindings[4];
		VkDescriptorSetLayoutCreateInfo linfo;
		VkPushConstantRange push;
		VkPipelineLayoutCreateInfo pinfo;
		uint32_t k;

		memset(bindings, 0, sizeof(bindings));
		for (k = 0; k < 4u; k++)
		{
			bindings[k].binding = k;
			bindings[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			bindings[k].descriptorCount = 1u;
			bindings[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		}
		memset(&linfo, 0, sizeof(linfo));
		linfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
		linfo.bindingCount = 4u;
		linfo.pBindings = bindings;
		if (synth.vkCreateDescriptorSetLayout(synth.vk_device, &linfo, NULL, &synth.toksvig_set_layout) != VK_SUCCESS)
		{
			synth.compute_failed = 1;
			return 0;
		}
		memset(&push, 0, sizeof(push));
		push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		push.size = 16u;
		memset(&pinfo, 0, sizeof(pinfo));
		pinfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
		pinfo.setLayoutCount = 1u;
		pinfo.pSetLayouts = &synth.toksvig_set_layout;
		pinfo.pushConstantRangeCount = 1u;
		pinfo.pPushConstantRanges = &push;
		if (synth.vkCreatePipelineLayout(synth.vk_device, &pinfo, NULL, &synth.toksvig_pipe_layout) != VK_SUCCESS)
		{
			synth.compute_failed = 1;
			return 0;
		}
	}

	if (synth.human_set_layout == VK_NULL_HANDLE)
	{
		VkDescriptorSetLayoutBinding bindings[4];
		VkDescriptorSetLayoutCreateInfo linfo;
		VkPushConstantRange push;
		VkPipelineLayoutCreateInfo pinfo;
		uint32_t k;

		memset(bindings, 0, sizeof(bindings));
		for (k = 0; k < 4u; k++)
		{
			bindings[k].binding = k;
			bindings[k].descriptorType = (k < 2u) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
				VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			bindings[k].descriptorCount = 1u;
			bindings[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		}
		memset(&linfo, 0, sizeof(linfo));
		linfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
		linfo.bindingCount = 4u;
		linfo.pBindings = bindings;
		if (synth.vkCreateDescriptorSetLayout(synth.vk_device, &linfo, NULL, &synth.human_set_layout) != VK_SUCCESS)
		{
			synth.compute_failed = 1;
			return 0;
		}
		memset(&push, 0, sizeof(push));
		push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		push.size = 16u;
		memset(&pinfo, 0, sizeof(pinfo));
		pinfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
		pinfo.setLayoutCount = 1u;
		pinfo.pSetLayouts = &synth.human_set_layout;
		pinfo.pushConstantRangeCount = 1u;
		pinfo.pPushConstantRanges = &push;
		if (synth.vkCreatePipelineLayout(synth.vk_device, &pinfo, NULL, &synth.human_pipe_layout) != VK_SUCCESS)
		{
			synth.compute_failed = 1;
			return 0;
		}
	}

	if (synth.bsp_cad_set_layout == VK_NULL_HANDLE)
	{
		VkDescriptorSetLayoutBinding bindings[7];
		VkDescriptorSetLayoutCreateInfo linfo;
		VkPushConstantRange push;
		VkPipelineLayoutCreateInfo pinfo;
		uint32_t k;

		memset(bindings, 0, sizeof(bindings));
		for (k = 0u; k < 7u; k++)
		{
			bindings[k].binding = k;
			bindings[k].descriptorType = (k < 3u) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
				(k != 4u) ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
				VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			bindings[k].descriptorCount = 1u;
			bindings[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		}
		memset(&linfo, 0, sizeof(linfo));
		linfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
		linfo.bindingCount = 7u;
		linfo.pBindings = bindings;
		if (synth.vkCreateDescriptorSetLayout(synth.vk_device, &linfo, NULL, &synth.bsp_cad_set_layout) != VK_SUCCESS)
		{
			synth.compute_failed = 1;
			return 0;
		}
		memset(&push, 0, sizeof(push));
		push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		push.size = 48u; /* uvec4 dims + vec4 meta + vec4 meta2 */
		memset(&pinfo, 0, sizeof(pinfo));
		pinfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
		pinfo.setLayoutCount = 1u;
		pinfo.pSetLayouts = &synth.bsp_cad_set_layout;
		pinfo.pushConstantRangeCount = 1u;
		pinfo.pPushConstantRanges = &push;
		if (synth.vkCreatePipelineLayout(synth.vk_device, &pinfo, NULL, &synth.bsp_cad_pipe_layout) != VK_SUCCESS)
		{
			synth.compute_failed = 1;
			return 0;
		}
	}

	if (synth.reconstruct_set_layout == VK_NULL_HANDLE)
	{
		VkDescriptorSetLayoutBinding bindings[5];
		VkDescriptorSetLayoutCreateInfo linfo;
		VkPushConstantRange push;
		VkPipelineLayoutCreateInfo pinfo;
		uint32_t k;

		memset(bindings, 0, sizeof(bindings));
		for (k = 0u; k < 5u; k++)
		{
			bindings[k].binding = k;
			bindings[k].descriptorType = (k < 2u) ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
				VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			bindings[k].descriptorCount = 1u;
			bindings[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		}
		memset(&linfo, 0, sizeof(linfo));
		linfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
		linfo.bindingCount = 5u;
		linfo.pBindings = bindings;
		if (synth.vkCreateDescriptorSetLayout(synth.vk_device, &linfo, NULL, &synth.reconstruct_set_layout) != VK_SUCCESS)
		{
			synth.compute_failed = 1;
			return 0;
		}
		memset(&push, 0, sizeof(push));
		push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		push.size = 24u; /* ivec2 dst + uint flags + float flatLimit + ivec2 offset */
		memset(&pinfo, 0, sizeof(pinfo));
		pinfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
		pinfo.setLayoutCount = 1u;
		pinfo.pSetLayouts = &synth.reconstruct_set_layout;
		pinfo.pushConstantRangeCount = 1u;
		pinfo.pPushConstantRanges = &push;
		if (synth.vkCreatePipelineLayout(synth.vk_device, &pinfo, NULL, &synth.reconstruct_pipe_layout) != VK_SUCCESS)
		{
			synth.compute_failed = 1;
			return 0;
		}
	}

	if (synth.terrain_set_layout == VK_NULL_HANDLE)
	{
		VkDescriptorSetLayoutBinding bindings[2];
		VkDescriptorSetLayoutCreateInfo linfo;
		VkPushConstantRange push;
		VkPipelineLayoutCreateInfo pinfo;
		uint32_t k;

		memset(bindings, 0, sizeof(bindings));
		for (k = 0u; k < 2u; k++)
		{
			bindings[k].binding = k;
			bindings[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			bindings[k].descriptorCount = 1u;
			bindings[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		}
		memset(&linfo, 0, sizeof(linfo));
		linfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
		linfo.bindingCount = 2u;
		linfo.pBindings = bindings;
		if (synth.vkCreateDescriptorSetLayout(synth.vk_device, &linfo, NULL, &synth.terrain_set_layout) != VK_SUCCESS)
		{
			synth.compute_failed = 1;
			return 0;
		}
		memset(&push, 0, sizeof(push));
		push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		push.size = 16u;
		memset(&pinfo, 0, sizeof(pinfo));
		pinfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
		pinfo.setLayoutCount = 1u;
		pinfo.pSetLayouts = &synth.terrain_set_layout;
		pinfo.pushConstantRangeCount = 1u;
		pinfo.pPushConstantRanges = &push;
		if (synth.vkCreatePipelineLayout(synth.vk_device, &pinfo, NULL, &synth.terrain_pipe_layout) != VK_SUCCESS)
		{
			synth.compute_failed = 1;
			return 0;
		}
	}

	if (synth.toksvig_pipeline == VK_NULL_HANDLE)
		synth.toksvig_pipeline = synth_make_compute_pipeline("lt2_surface_mip_toksvig.comp", synth.toksvig_pipe_layout);
	if (synth.human_pipeline == VK_NULL_HANDLE)
		synth.human_pipeline = synth_make_compute_pipeline("lt2_surface_bake_human.comp", synth.human_pipe_layout);
	if (synth.chief_pipeline == VK_NULL_HANDLE)
		synth.chief_pipeline = synth_make_compute_pipeline("lt2_surface_bake_chief.comp", synth.human_pipe_layout);
	if (synth.elite_pipeline == VK_NULL_HANDLE)
		synth.elite_pipeline = synth_make_compute_pipeline("lt2_surface_bake_elite.comp", synth.human_pipe_layout);
	if (synth.grunt_pipeline == VK_NULL_HANDLE)
		synth.grunt_pipeline = synth_make_compute_pipeline("lt2_surface_bake_grunt.comp", synth.human_pipe_layout);
	if (synth.spirit_pipeline == VK_NULL_HANDLE)
		synth.spirit_pipeline = synth_make_compute_pipeline("lt2_surface_bake_spirit.comp", synth.human_pipe_layout);
	if (synth.flood_pipeline == VK_NULL_HANDLE)
		synth.flood_pipeline = synth_make_compute_pipeline("lt2_surface_bake_flood.comp", synth.human_pipe_layout);
	if (synth.hunter_pipeline == VK_NULL_HANDLE)
		synth.hunter_pipeline = synth_make_compute_pipeline("lt2_surface_bake_hunter.comp", synth.human_pipe_layout);
	if (synth.cov_weapons_pipeline == VK_NULL_HANDLE)
		synth.cov_weapons_pipeline = synth_make_compute_pipeline("lt2_surface_bake_cov_weapons.comp", synth.human_pipe_layout);
	if (synth.fp_ar_pipeline == VK_NULL_HANDLE)
		synth.fp_ar_pipeline = synth_make_compute_pipeline("lt2_surface_bake_fp_ar.comp", synth.human_pipe_layout);
	if (synth.forerunner_pipeline == VK_NULL_HANDLE)
		synth.forerunner_pipeline = synth_make_compute_pipeline("lt2_surface_bake_forerunner.comp", synth.human_pipe_layout);
	if (synth.flood_forms_pipeline == VK_NULL_HANDLE)
		synth.flood_forms_pipeline = synth_make_compute_pipeline("lt2_surface_bake_flood_forms.comp", synth.human_pipe_layout);
	if (synth.captain_pipeline == VK_NULL_HANDLE)
		synth.captain_pipeline = synth_make_compute_pipeline("lt2_surface_bake_captain.comp", synth.human_pipe_layout);
	if (synth.bumblebee_pipeline == VK_NULL_HANDLE)
		synth.bumblebee_pipeline = synth_make_compute_pipeline("lt2_surface_bake_lifepod.comp", synth.human_pipe_layout);
	if (synth.cov_gear_pipeline == VK_NULL_HANDLE)
		synth.cov_gear_pipeline = synth_make_compute_pipeline("lt2_surface_bake_cov_gear.comp", synth.human_pipe_layout);
	if (synth.fp_hands_pipeline == VK_NULL_HANDLE)
		synth.fp_hands_pipeline = synth_make_compute_pipeline("lt2_surface_bake_fp_hands.comp", synth.human_pipe_layout);
	if (synth.magnum_pipeline == VK_NULL_HANDLE)
		synth.magnum_pipeline = synth_make_compute_pipeline("lt2_surface_bake_magnum.comp", synth.human_pipe_layout);
	if (synth.unsc_arsenal_pipeline == VK_NULL_HANDLE)
		synth.unsc_arsenal_pipeline = synth_make_compute_pipeline("lt2_surface_bake_unsc_arsenal.comp", synth.human_pipe_layout);
	if (synth.specials_pipeline == VK_NULL_HANDLE)
		synth.specials_pipeline = synth_make_compute_pipeline("lt2_surface_bake_specials.comp", synth.human_pipe_layout);
	if (synth.objectives_pipeline == VK_NULL_HANDLE)
		synth.objectives_pipeline = synth_make_compute_pipeline("lt2_surface_bake_objectives.comp", synth.human_pipe_layout);
	if (synth.landmarks_pipeline == VK_NULL_HANDLE)
		synth.landmarks_pipeline = synth_make_compute_pipeline("lt2_surface_bake_landmarks.comp", synth.human_pipe_layout);
	if (synth.ship_interiors_pipeline == VK_NULL_HANDLE)
		synth.ship_interiors_pipeline = synth_make_compute_pipeline("lt2_surface_bake_ship_interiors.comp", synth.human_pipe_layout);
	if (synth.finale_pipeline == VK_NULL_HANDLE)
		synth.finale_pipeline = synth_make_compute_pipeline("lt2_surface_bake_finale.comp", synth.human_pipe_layout);
	if (synth.unsc_bsp_pipeline == VK_NULL_HANDLE)
		synth.unsc_bsp_pipeline = synth_make_compute_pipeline("lt2_surface_bake_unsc_bsp.comp", synth.human_pipe_layout);
	if (synth.bsp_cad_pipeline == VK_NULL_HANDLE)
		synth.bsp_cad_pipeline = synth_make_compute_pipeline("lt2_surface_bake_bsp_cad.comp", synth.bsp_cad_pipe_layout);
	if (synth.reconstruct_pipeline == VK_NULL_HANDLE)
		synth.reconstruct_pipeline = synth_make_compute_pipeline("lt2_surface_reconstruct.comp", synth.reconstruct_pipe_layout);
	if (synth.terrain_pipeline == VK_NULL_HANDLE)
		synth.terrain_pipeline = synth_make_compute_pipeline("lt2_surface_bake_terrain.comp", synth.terrain_pipe_layout);
	if (synth.arch_pipeline == VK_NULL_HANDLE)
		synth.arch_pipeline = synth_make_compute_pipeline("lt2_surface_bake_arch.comp", synth.terrain_pipe_layout);

	synth.compute_generation = gen;
	synth.compute_reloads = reloads;
	synth.compute_ready = (synth.toksvig_pipeline != VK_NULL_HANDLE ||
		synth.human_pipeline != VK_NULL_HANDLE ||
		synth.chief_pipeline != VK_NULL_HANDLE ||
		synth.elite_pipeline != VK_NULL_HANDLE ||
		synth.grunt_pipeline != VK_NULL_HANDLE ||
		synth.spirit_pipeline != VK_NULL_HANDLE ||
		synth.flood_pipeline != VK_NULL_HANDLE ||
		synth.hunter_pipeline != VK_NULL_HANDLE ||
		synth.cov_weapons_pipeline != VK_NULL_HANDLE ||
		synth.fp_ar_pipeline != VK_NULL_HANDLE ||
		synth.forerunner_pipeline != VK_NULL_HANDLE ||
		synth.flood_forms_pipeline != VK_NULL_HANDLE ||
		synth.captain_pipeline != VK_NULL_HANDLE ||
		synth.bumblebee_pipeline != VK_NULL_HANDLE ||
		synth.cov_gear_pipeline != VK_NULL_HANDLE ||
		synth.fp_hands_pipeline != VK_NULL_HANDLE ||
		synth.magnum_pipeline != VK_NULL_HANDLE ||
		synth.unsc_arsenal_pipeline != VK_NULL_HANDLE ||
		synth.specials_pipeline != VK_NULL_HANDLE ||
		synth.objectives_pipeline != VK_NULL_HANDLE ||
		synth.landmarks_pipeline != VK_NULL_HANDLE ||
		synth.ship_interiors_pipeline != VK_NULL_HANDLE ||
		synth.finale_pipeline != VK_NULL_HANDLE ||
		synth.unsc_bsp_pipeline != VK_NULL_HANDLE ||
		synth.bsp_cad_pipeline != VK_NULL_HANDLE ||
		synth.reconstruct_pipeline != VK_NULL_HANDLE ||
		synth.terrain_pipeline != VK_NULL_HANDLE ||
		synth.arch_pipeline != VK_NULL_HANDLE);
	if (!synth.compute_ready)
		synth.compute_failed = 1;
	return synth.compute_ready;
}

static VkImageView synth_make_mip_view(struct xgpu_vulkan_image *img, uint32_t mip)
{
	VkImageViewCreateInfo vinfo;
	VkImageView view = VK_NULL_HANDLE;

	memset(&vinfo, 0, sizeof(vinfo));
	vinfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	vinfo.image = xgpu_vulkan_image_handle(img);
	vinfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vinfo.format = xgpu_vulkan_image_format(img);
	vinfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	vinfo.subresourceRange.baseMipLevel = mip;
	vinfo.subresourceRange.levelCount = 1u;
	vinfo.subresourceRange.baseArrayLayer = 0u;
	vinfo.subresourceRange.layerCount = 1u;
	if (synth.vkCreateImageView(synth.vk_device, &vinfo, NULL, &view) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return view;
}

/* Generate the full mip chain for a (normal_img RGBA16F, orm_img RGBA8) pair using
 * Toksvig normal-variance roughness broadening (lt2_surface_mip_toksvig.comp).
 * Both images stay in VK_IMAGE_LAYOUT_GENERAL throughout (xgpu_vulkan invariant).
 * Falls back cleanly to xgpu_vulkan_image_make_levels() when HALO_TOKSVIG_MIPS=0 or
 * storage compute is unavailable. */
static void surface_synth_generate_mips(struct xgpu_vulkan_image *normal_img, struct xgpu_vulkan_image *orm_img)
{
	const struct xgpu_vulkan_image_description *ndesc, *odesc;
	uint32_t levels, L, sw, sh, view_count = 0u;
	VkImageView nviews[16], oviews[16], all_views[SURFACE_MAX_MIP_VIEWS];
	VkDescriptorPoolSize psize;
	VkDescriptorPoolCreateInfo pinfo;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkDescriptorSetLayout layouts[16];
	VkDescriptorSet sets[16];
	VkDescriptorSetAllocateInfo ainfo;
	struct xgpu_vulkan_image *imgs[2];
	VkCommandBuffer cmd;

	if (!normal_img || !orm_img)
		return;
	ndesc = xgpu_vulkan_image_description(normal_img);
	odesc = xgpu_vulkan_image_description(orm_img);
	if (!ndesc || !odesc || ndesc->levels <= 1u || odesc->levels <= 1u)
		return;

	if (!surface_synth_toksvig_enabled() ||
		!xgpu_vulkan_image_storage(normal_img) || !xgpu_vulkan_image_storage(orm_img) ||
		!surface_synth_compute_ready() || synth.toksvig_pipeline == VK_NULL_HANDLE ||
		ndesc->levels != odesc->levels || ndesc->levels > 16u ||
		ndesc->width != odesc->width || ndesc->height != odesc->height)
	{
		xgpu_vulkan_image_make_levels(normal_img, 1);
		xgpu_vulkan_image_make_levels(orm_img, 1);
		return;
	}

	levels = ndesc->levels;
	memset(nviews, 0, sizeof(nviews));
	memset(oviews, 0, sizeof(oviews));
	for (L = 0u; L < levels; L++)
	{
		nviews[L] = synth_make_mip_view(normal_img, L);
		oviews[L] = synth_make_mip_view(orm_img, L);
		if (nviews[L] == VK_NULL_HANDLE || oviews[L] == VK_NULL_HANDLE)
			goto fallback_cleanup;
		all_views[view_count++] = nviews[L];
		all_views[view_count++] = oviews[L];
	}

	memset(&psize, 0, sizeof(psize));
	psize.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	psize.descriptorCount = (levels - 1u) * 4u;
	memset(&pinfo, 0, sizeof(pinfo));
	pinfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pinfo.maxSets = levels - 1u;
	pinfo.poolSizeCount = 1u;
	pinfo.pPoolSizes = &psize;
	if (synth.vkCreateDescriptorPool(synth.vk_device, &pinfo, NULL, &pool) != VK_SUCCESS)
		goto fallback_cleanup;

	for (L = 0u; L + 1u < levels; L++)
		layouts[L] = synth.toksvig_set_layout;
	memset(&ainfo, 0, sizeof(ainfo));
	ainfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	ainfo.descriptorPool = pool;
	ainfo.descriptorSetCount = levels - 1u;
	ainfo.pSetLayouts = layouts;
	if (synth.vkAllocateDescriptorSets(synth.vk_device, &ainfo, sets) != VK_SUCCESS)
		goto fallback_cleanup;

	for (L = 0u; L + 1u < levels; L++)
	{
		VkDescriptorImageInfo di[4];
		VkWriteDescriptorSet writes[4];
		uint32_t k;

		memset(di, 0, sizeof(di));
		di[0].imageView = nviews[L];
		di[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		di[1].imageView = oviews[L];
		di[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		di[2].imageView = nviews[L + 1u];
		di[2].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		di[3].imageView = oviews[L + 1u];
		di[3].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		memset(writes, 0, sizeof(writes));
		for (k = 0u; k < 4u; k++)
		{
			writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			writes[k].dstSet = sets[L];
			writes[k].dstBinding = k;
			writes[k].descriptorCount = 1u;
			writes[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			writes[k].pImageInfo = &di[k];
		}
		synth.vkUpdateDescriptorSets(synth.vk_device, 4u, writes, 0u, NULL);
	}

	imgs[0] = normal_img;
	imgs[1] = orm_img;
	xgpu_vulkan_outside_kernel("lt2_surface_mip_toksvig.comp");
	cmd = xgpu_vulkan_outside_begin(imgs, 2u, imgs, 2u);
	xgpu_vulkan_outside_kernel(NULL);
	synth.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, synth.toksvig_pipeline);

	sw = ndesc->width;
	sh = ndesc->height;
	for (L = 0u; L + 1u < levels; L++)
	{
		uint32_t dw = sw > 1u ? (sw >> 1u) : 1u;
		uint32_t dh = sh > 1u ? (sh >> 1u) : 1u;
		int32_t dims[4];

		dims[0] = (int32_t)sw;
		dims[1] = (int32_t)sh;
		dims[2] = (int32_t)dw;
		dims[3] = (int32_t)dh;
		synth.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
			synth.toksvig_pipe_layout, 0u, 1u, &sets[L], 0u, NULL);
		synth.vkCmdPushConstants(cmd, synth.toksvig_pipe_layout,
			VK_SHADER_STAGE_COMPUTE_BIT, 0u, (uint32_t)sizeof(dims), dims);
		synth.vkCmdDispatch(cmd, (dw + 7u) / 8u, (dh + 7u) / 8u, 1u);
		if (L + 2u < levels)
		{
			VkMemoryBarrier mb;

			memset(&mb, 0, sizeof(mb));
			mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
			mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
			mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			synth.vkCmdPipelineBarrier(cmd,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
				0u, 1u, &mb, 0u, NULL, 0u, NULL);
		}
		sw = dw;
		sh = dh;
	}
	xgpu_vulkan_outside_end(cmd);

	synth_retire_push(pool, VK_NULL_HANDLE, all_views, view_count, xgpu_vulkan_serial());
	return;

fallback_cleanup:
	if (pool != VK_NULL_HANDLE)
		synth.vkDestroyDescriptorPool(synth.vk_device, pool, NULL);
	for (L = 0u; L < view_count; L++)
	{
		if (all_views[L] != VK_NULL_HANDLE)
			synth.vkDestroyImageView(synth.vk_device, all_views[L], NULL);
	}
	xgpu_vulkan_image_make_levels(normal_img, 1);
	xgpu_vulkan_image_make_levels(orm_img, 1);
}

/* Wave 74A: Repack baked normal (RGBA16F + STORAGE/TARGET) and ORM (RGBA8 + STORAGE/TARGET)
 * images across all mip levels into permanent sampled-only RGBA8 images (XGPU_VULKAN_USAGE_SAMPLED,
 * zero STORAGE_BIT / COLOR_ATTACHMENT_BIT). Preserves full FP16 precision during baking and
 * Toksvig mip generation, halves normal VRAM & L1/L2 cache footprint, and enables hardware DCC
 * compression on both normal and ORM maps. Falls back cleanly to original images on OOM. */
static void surface_synth_repack_sampled_rgba8(struct xgpu_vulkan_image **imgs, uint32_t count,
	const char *kernel_name)
{
	struct xgpu_vulkan_image *src_list[SURFACE_REPACK_MAX];
	struct xgpu_vulkan_image *dst_list[SURFACE_REPACK_MAX];
	uint32_t idx_map[SURFACE_REPACK_MAX];
	uint32_t n = 0u, i, k, L;
	VkCommandBuffer cmd;

	if (!imgs || count == 0u || count > SURFACE_REPACK_MAX)
		return;
	(void)surface_synth_compute_ready();
	if (!synth.vkCmdBlitImage || !synth.vkCmdCopyImage)
		return;

	memset(dst_list, 0, sizeof(dst_list));
	for (i = 0u; i < count; i++)
	{
		const struct xgpu_vulkan_image_description *sdesc;
		struct xgpu_vulkan_image_description pdesc;

		if (!imgs[i])
			continue;
		sdesc = xgpu_vulkan_image_description(imgs[i]);
		if (!sdesc || sdesc->type != XGPU_VULKAN_IMAGE_2D ||
			sdesc->levels == 0u || sdesc->levels > 16u)
			continue;
		if (sdesc->format == XGPU_VULKAN_FORMAT_RGBA8 &&
			sdesc->usage == XGPU_VULKAN_USAGE_SAMPLED &&
			!xgpu_vulkan_image_storage(imgs[i]))
			continue;
		if (sdesc->format != XGPU_VULKAN_FORMAT_RGBA16F &&
			sdesc->format != XGPU_VULKAN_FORMAT_RGBA8)
			continue;

		memset(&pdesc, 0, sizeof(pdesc));
		pdesc.type = XGPU_VULKAN_IMAGE_2D;
		pdesc.format = XGPU_VULKAN_FORMAT_RGBA8;
		pdesc.usage = XGPU_VULKAN_USAGE_SAMPLED;
		pdesc.width = sdesc->width;
		pdesc.height = sdesc->height;
		pdesc.depth_or_layers = 1u;
		pdesc.levels = sdesc->levels;

		dst_list[n] = xgpu_vulkan_image_create(&pdesc);
		if (!dst_list[n])
		{
			for (k = 0u; k < n; k++)
				xgpu_vulkan_image_destroy(dst_list[k]);
			return;
		}
		src_list[n] = imgs[i];
		idx_map[n] = i;
		n++;
	}
	if (n == 0u)
		return;

	xgpu_vulkan_outside_kernel(kernel_name ? kernel_name : "surface_synth_pack_rgba8");
	cmd = xgpu_vulkan_outside_begin(src_list, n, dst_list, n);
	xgpu_vulkan_outside_kernel(NULL);

	for (k = 0u; k < n; k++)
	{
		const struct xgpu_vulkan_image_description *sdesc = xgpu_vulkan_image_description(src_list[k]);
		uint32_t levels = sdesc->levels;

		if (sdesc->format == XGPU_VULKAN_FORMAT_RGBA8)
		{
			VkImageCopy regions[16];

			memset(regions, 0, sizeof(regions));
			for (L = 0u; L < levels; L++)
			{
				uint32_t mw = sdesc->width >> L;
				uint32_t mh = sdesc->height >> L;

				if (mw < 1u) mw = 1u;
				if (mh < 1u) mh = 1u;
				regions[L].srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
				regions[L].srcSubresource.mipLevel = L;
				regions[L].srcSubresource.baseArrayLayer = 0u;
				regions[L].srcSubresource.layerCount = 1u;
				regions[L].dstSubresource = regions[L].srcSubresource;
				regions[L].extent.width = mw;
				regions[L].extent.height = mh;
				regions[L].extent.depth = 1u;
			}
			synth.vkCmdCopyImage(cmd,
				xgpu_vulkan_image_handle(src_list[k]), VK_IMAGE_LAYOUT_GENERAL,
				xgpu_vulkan_image_handle(dst_list[k]), VK_IMAGE_LAYOUT_GENERAL,
				levels, regions);
		}
		else
		{
			VkImageBlit regions[16];

			memset(regions, 0, sizeof(regions));
			for (L = 0u; L < levels; L++)
			{
				uint32_t mw = sdesc->width >> L;
				uint32_t mh = sdesc->height >> L;

				if (mw < 1u) mw = 1u;
				if (mh < 1u) mh = 1u;
				regions[L].srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
				regions[L].srcSubresource.mipLevel = L;
				regions[L].srcSubresource.baseArrayLayer = 0u;
				regions[L].srcSubresource.layerCount = 1u;
				regions[L].srcOffsets[1].x = (int32_t)mw;
				regions[L].srcOffsets[1].y = (int32_t)mh;
				regions[L].srcOffsets[1].z = 1;
				regions[L].dstSubresource = regions[L].srcSubresource;
				regions[L].dstOffsets[1] = regions[L].srcOffsets[1];
			}
			synth.vkCmdBlitImage(cmd,
				xgpu_vulkan_image_handle(src_list[k]), VK_IMAGE_LAYOUT_GENERAL,
				xgpu_vulkan_image_handle(dst_list[k]), VK_IMAGE_LAYOUT_GENERAL,
				levels, regions, VK_FILTER_NEAREST);
		}
	}

	xgpu_vulkan_outside_end(cmd);

	{
		uint64_t transient_bytes = 0ULL;

		for (k = 0u; k < n; k++)
		{
			const struct xgpu_vulkan_image_description *sdesc = xgpu_vulkan_image_description(src_list[k]);

			if (sdesc)
			{
				uint64_t bpp = (sdesc->format == XGPU_VULKAN_FORMAT_RGBA16F) ? 8ULL : 4ULL;
				uint64_t m0 = (uint64_t)sdesc->width * (uint64_t)sdesc->height * bpp;

				transient_bytes += (sdesc->levels > 1u) ? (m0 + (m0 / 3ULL)) : m0;
			}
			xgpu_vulkan_image_destroy(src_list[k]);
			imgs[idx_map[k]] = dst_list[k];
		}
		surface_synth_account_work(transient_bytes);
	}
}

static void surface_synth_repack_pair(struct xgpu_vulkan_image **normal_img,
	struct xgpu_vulkan_image **orm_img, const char *kernel_name)
{
	struct xgpu_vulkan_image *pair[2];

	if (!normal_img || !orm_img)
		return;
	pair[0] = *normal_img;
	pair[1] = *orm_img;
	surface_synth_repack_sampled_rgba8(pair, 2u, kernel_name);
	*normal_img = pair[0];
	*orm_img = pair[1];
}

static uint32_t mip_count(uint32_t width, uint32_t height)
{
	uint32_t dim = width > height ? width : height;
	uint32_t levels = 1u;

	while (dim > 1u)
	{
		dim >>= 1u;
		levels++;
	}
	return levels;
}

static int path_equal_folded(const char *a, const char *b)
{
	while (*a && *b)
	{
		unsigned char ca = (unsigned char)*a++;
		unsigned char cb = (unsigned char)*b++;

		if (ca == '\\')
			ca = '/';
		else if (ca >= 'A' && ca <= 'Z')
			ca = (unsigned char)(ca - 'A' + 'a');
		if (cb == '\\')
			cb = '/';
		else if (cb >= 'A' && cb <= 'Z')
			cb = (unsigned char)(cb - 'A' + 'a');
		if (ca != cb)
			return 0;
	}
	return *a == '\0' && *b == '\0';
}

static const struct xgpu_asset_bake_entry *recipe_find(const char *material_name)
{
	uint32_t i;

	if (!material_name || !material_name[0])
		return NULL;
	for (i = 0u; i < XGPU_ASSET_BAKE_MANIFEST_COUNT; i++)
	{
		if (path_equal_folded(material_name, surface_recipes[i].material_name))
			return &surface_recipes[i];
	}
	return NULL;
}

static int surface_synth_ready(void);
static void surface_synth_bake_weapons_frame(void);

static int surface_image_is_real_map(const struct xgpu_vulkan_image *img)
{
	const struct xgpu_vulkan_image_description *desc;

	if (!img)
		return 0;
	desc = xgpu_vulkan_image_description(img);
	if (!desc || desc->type != XGPU_VULKAN_IMAGE_2D)
		return 0;
	/* Xbox default 2D stand-in bitmaps (multiplicative/detail/additive) are <= 16x16. */
	if (desc->width < 32u || desc->height < 32u)
		return 0;
	return 1;
}

static int recipe_matches_src_desc(const struct xgpu_asset_bake_entry *recipe,
	const struct xgpu_vulkan_image_description *src_desc)
{
	if (!recipe || !src_desc || src_desc->type != XGPU_VULKAN_IMAGE_2D)
		return 0;
	/* Verify source bitmap dimensions match retail UV layout (leave custom high-res mods untouched). */
	if (recipe->expected_src_w && recipe->expected_src_h)
	{
		if (src_desc->width != recipe->expected_src_w || src_desc->height != recipe->expected_src_h)
			return 0;
	}
	else if (recipe->max_src_dim &&
		(src_desc->width > recipe->max_src_dim || src_desc->height > recipe->max_src_dim))
	{
		return 0;
	}
	return 1;
}

static void surface_synth_register_cache_slots(struct surface_cache_entry *e, int refresh)
{
	if (!e || !e->normal_map || !e->orm_map || !xgpu_vulkan_rt_ready())
		return;
	if (refresh || !e->norm_slot)
		e->norm_slot = xgpu_vulkan_rt_register_host_image(e->normal_map, XGPU_VULKAN_RT_HOST_TEX_NORMAL);
	if (refresh || !e->orm_slot)
		e->orm_slot = e->norm_slot ?
			xgpu_vulkan_rt_register_host_image(e->orm_map, XGPU_VULKAN_RT_HOST_TEX_MASK) : 0u;
}

static struct surface_cache_entry *surface_synth_cache_find(uint32_t recipe_id,
	const struct xgpu_vulkan_image *src0, const struct xgpu_vulkan_image *src2,
	uint32_t src_w, uint32_t src_h, int *out_slot)
{
	int i, slot = -1;
	uint64_t oldest = UINT64_MAX;

	for (i = 0; i < SURFACE_SYNTH_CACHE_SIZE; i++)
	{
		struct surface_cache_entry *e = &synth.cache[i];

		if (e->normal_map && e->orm_map && e->recipe_id == recipe_id &&
			e->src0 == src0 && e->src2 == src2 &&
			e->src_w == src_w && e->src_h == src_h)
		{
			if (out_slot)
				*out_slot = i;
			return e;
		}
		if (!e->normal_map)
		{
			if (slot < 0 || synth.cache[slot].normal_map)
				slot = i;
		}
		else if ((slot < 0 || synth.cache[slot].normal_map) && e->used_frame < oldest)
		{
			oldest = e->used_frame;
			slot = i;
		}
	}
	if (out_slot)
		*out_slot = slot;
	return NULL;
}

static int human_profile_bakeable(uint32_t prof)
{
	return xgpu_asset_manifest_find_human_profile(prof) != NULL;
}

static int surface_synth_bake_human_profile(uint32_t prof,
	struct xgpu_vulkan_image *src_base, struct xgpu_vulkan_image *src_multi,
	struct surface_human_entry *out_entry)
{
	const struct xgpu_asset_human_profile_entry *profile_desc = xgpu_asset_manifest_find_human_profile(prof);
	uint32_t bake_size;
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *normal_img = NULL, *orm_img = NULL;
	VkImageView nview = VK_NULL_HANDLE, oview = VK_NULL_HANDLE;
	VkImageView views[2];
	VkDescriptorPoolSize psizes[2];
	VkDescriptorPoolCreateInfo pinfo;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkDescriptorSetAllocateInfo ainfo;
	VkDescriptorSet set = VK_NULL_HANDLE;
	VkDescriptorImageInfo di[4];
	VkWriteDescriptorSet writes[4];
	struct xgpu_vulkan_image *reads[2];
	struct xgpu_vulkan_image *writtens[2];
	VkCommandBuffer cmd;
	uint32_t params[4];
	uint16_t norm_slot, orm_slot;
	uint32_t k;

	if (!profile_desc || !xgpu_asset_is_power_of_two(profile_desc->bake_size) ||
		!src_base || !out_entry || !surface_synth_ready() ||
		!surface_synth_compute_ready() || synth.human_pipeline == VK_NULL_HANDLE)
		return 0;

	bake_size = profile_desc->bake_size;
	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.format = XGPU_VULKAN_FORMAT_RGBA16F;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	idesc.width = bake_size;
	idesc.height = bake_size;
	idesc.depth_or_layers = 1u;
	idesc.levels = mip_count(idesc.width, idesc.height);
	normal_img = xgpu_vulkan_image_create(&idesc);
	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	orm_img = normal_img ? xgpu_vulkan_image_create(&idesc) : NULL;
	if (!normal_img || !orm_img ||
		!xgpu_vulkan_image_storage(normal_img) || !xgpu_vulkan_image_storage(orm_img))
		goto fail;

	nview = synth_make_mip_view(normal_img, 0u);
	oview = synth_make_mip_view(orm_img, 0u);
	if (nview == VK_NULL_HANDLE || oview == VK_NULL_HANDLE)
		goto fail;

	memset(psizes, 0, sizeof(psizes));
	psizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	psizes[0].descriptorCount = 2u;
	psizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	psizes[1].descriptorCount = 2u;
	memset(&pinfo, 0, sizeof(pinfo));
	pinfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pinfo.maxSets = 1u;
	pinfo.poolSizeCount = 2u;
	pinfo.pPoolSizes = psizes;
	if (synth.vkCreateDescriptorPool(synth.vk_device, &pinfo, NULL, &pool) != VK_SUCCESS)
		goto fail;

	memset(&ainfo, 0, sizeof(ainfo));
	ainfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	ainfo.descriptorPool = pool;
	ainfo.descriptorSetCount = 1u;
	ainfo.pSetLayouts = &synth.human_set_layout;
	if (synth.vkAllocateDescriptorSets(synth.vk_device, &ainfo, &set) != VK_SUCCESS)
		goto fail;

	memset(di, 0, sizeof(di));
	di[0].imageView = nview;
	di[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	di[1].imageView = oview;
	di[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	di[2].sampler = synth.mask_sampler;
	di[2].imageView = xgpu_vulkan_image_view(src_base);
	di[2].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	di[3].sampler = synth.mask_sampler;
	di[3].imageView = xgpu_vulkan_image_view(src_multi ? src_multi : src_base);
	di[3].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	if (di[2].imageView == VK_NULL_HANDLE || di[3].imageView == VK_NULL_HANDLE)
		goto fail;

	memset(writes, 0, sizeof(writes));
	for (k = 0u; k < 4u; k++)
	{
		writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[k].dstSet = set;
		writes[k].dstBinding = k;
		writes[k].descriptorCount = 1u;
		writes[k].descriptorType = (k < 2u) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
			VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[k].pImageInfo = &di[k];
	}
	synth.vkUpdateDescriptorSets(synth.vk_device, 4u, writes, 0u, NULL);

	reads[0] = src_base;
	reads[1] = src_multi ? src_multi : src_base;
	writtens[0] = normal_img;
	writtens[1] = orm_img;
	xgpu_vulkan_outside_kernel("lt2_surface_bake_human.comp");
	cmd = xgpu_vulkan_outside_begin(reads, 2u, writtens, 2u);
	xgpu_vulkan_outside_kernel(NULL);

	params[0] = bake_size;
	params[1] = bake_size;
	params[2] = prof;
	params[3] = src_multi ? 1u : 0u;
	synth.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, synth.human_pipeline);
	synth.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
		synth.human_pipe_layout, 0u, 1u, &set, 0u, NULL);
	synth.vkCmdPushConstants(cmd, synth.human_pipe_layout,
		VK_SHADER_STAGE_COMPUTE_BIT, 0u, (uint32_t)sizeof(params), params);
	synth.vkCmdDispatch(cmd, (params[0] + 7u) / 8u, (params[1] + 7u) / 8u, 1u);
	xgpu_vulkan_outside_end(cmd);

	views[0] = nview;
	views[1] = oview;
	synth_retire_push(pool, VK_NULL_HANDLE, views, 2u, xgpu_vulkan_serial());
	pool = VK_NULL_HANDLE;
	nview = VK_NULL_HANDLE;
	oview = VK_NULL_HANDLE;

	/* Filter all mip levels 1..10 with Toksvig normal-variance roughness broadening. */
	if (profile_desc->toksvig_mips)
		surface_synth_generate_mips(normal_img, orm_img);
	else
	{
		xgpu_vulkan_image_make_levels(normal_img, 1);
		xgpu_vulkan_image_make_levels(orm_img, 1);
	}
	surface_synth_repack_pair(&normal_img, &orm_img, "human_pbr_pack_rgba8");

	norm_slot = xgpu_vulkan_rt_register_host_image(normal_img, XGPU_VULKAN_RT_HOST_TEX_NORMAL);
	orm_slot = norm_slot ? xgpu_vulkan_rt_register_host_image(orm_img, XGPU_VULKAN_RT_HOST_TEX_MASK) : 0u;
	if (!norm_slot || !orm_slot)
	{
		if (norm_slot)
			xgpu_vulkan_rt_unregister_host_image(normal_img);
		if (orm_slot)
			xgpu_vulkan_rt_unregister_host_image(orm_img);
		xgpu_vulkan_image_destroy(normal_img);
		xgpu_vulkan_image_destroy(orm_img);
		return 0;
	}

	out_entry->normal_map = normal_img;
	out_entry->orm_map = orm_img;
	out_entry->norm_slot = norm_slot;
	out_entry->orm_slot = orm_slot;
	return 1;

fail:
	if (pool != VK_NULL_HANDLE)
		synth.vkDestroyDescriptorPool(synth.vk_device, pool, NULL);
	if (nview != VK_NULL_HANDLE)
		synth.vkDestroyImageView(synth.vk_device, nview, NULL);
	if (oview != VK_NULL_HANDLE)
		synth.vkDestroyImageView(synth.vk_device, oview, NULL);
	if (normal_img)
		xgpu_vulkan_image_destroy(normal_img);
	if (orm_img)
		xgpu_vulkan_image_destroy(orm_img);
	return 0;
}

static void surface_synth_bake_humans_frame(void)
{
	uint32_t gen, mat_id, bakes_this_frame = 0u;
	int pending = 0;

	if (!surface_synth_enabled() || !surface_synth_human_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.human_scenery_gen)
	{
		synth.human_scenery_gen = gen;
		synth.human_scan_done = 0;
		synth.human_retry_frames = 0u;
		memset(synth.human_attached, 0, sizeof(synth.human_attached));
	}
	if (synth.human_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.human_pipeline == VK_NULL_HANDLE)
		return;

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		struct surface_human_entry *he;
		struct xgpu_vulkan_image *src_base, *src_multi;
		const struct xgpu_vulkan_image_description *sdesc;

		if (synth.human_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_HUMAN)
			continue;
		if (!human_profile_bakeable(prof) || prof >= SURFACE_HUMAN_PROFILES_MAX)
		{
			synth.human_attached[mat_id] = 1u;
			continue;
		}
		he = &synth.human_cache[prof];
		if (he->normal_map && he->orm_map && he->norm_slot && he->orm_slot)
		{
			xgpu_vulkan_lt2_materials_attach_synth(mat_id, he->norm_slot, he->orm_slot);
			synth.human_attached[mat_id] = 1u;
			continue;
		}
		if (bakes_this_frame >= SURFACE_HUMAN_BAKES_PER_FRAME)
		{
			pending = 1;
			continue;
		}
		xgpu_vulkan_rt_textures_find_material(mat_id);
		src_base = xgpu_vulkan_rt_material_map(mat_id, 0u);
		if (!src_base)
		{
			pending = 1;
			continue;
		}
		sdesc = xgpu_vulkan_image_description(src_base);
		if (!sdesc || sdesc->type != XGPU_VULKAN_IMAGE_2D)
		{
			synth.human_attached[mat_id] = 1u;
			continue;
		}
		/* Leave custom high-res mod packs (> 1024) untouched. */
		if (sdesc->width > 1024u || sdesc->height > 1024u)
		{
			synth.human_attached[mat_id] = 1u;
			continue;
		}
		src_multi = xgpu_vulkan_rt_material_map(mat_id, 2u);
		if (surface_synth_bake_human_profile(prof, src_base, src_multi, he))
		{
			xgpu_vulkan_lt2_materials_attach_synth(mat_id, he->norm_slot, he->orm_slot);
			synth.human_attached[mat_id] = 1u;
			synth.human_baked_count++;
			bakes_this_frame++;
		}
		else
		{
			synth.human_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.human_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.human_scan_done = 1;
		if (synth.human_baked_count > 0u && !synth.human_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u human PBR maps with Toksvig mips",
				synth.human_baked_count);
			synth.human_logged = 1;
		}
	}
}

static int surface_synth_bake_chief_armor(
	struct xgpu_vulkan_image *src_base, struct xgpu_vulkan_image *src_multi,
	struct surface_human_entry *out_entry)
{
	uint32_t bake_size = XGPU_SURFACE_SYNTH_CHIEF_BAKE_SIZE;
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *normal_img = NULL, *orm_img = NULL;
	VkImageView nview = VK_NULL_HANDLE, oview = VK_NULL_HANDLE;
	VkImageView views[2];
	VkDescriptorPoolSize psizes[2];
	VkDescriptorPoolCreateInfo pinfo;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkDescriptorSetAllocateInfo ainfo;
	VkDescriptorSet set = VK_NULL_HANDLE;
	VkDescriptorImageInfo di[4];
	VkWriteDescriptorSet writes[4];
	struct xgpu_vulkan_image *reads[2];
	struct xgpu_vulkan_image *writtens[2];
	VkCommandBuffer cmd;
	uint32_t params[4];
	uint16_t norm_slot, orm_slot;
	uint32_t k;

	if (!src_base || !out_entry || !surface_synth_ready() ||
		!surface_synth_compute_ready() || synth.chief_pipeline == VK_NULL_HANDLE)
		return 0;

	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.format = XGPU_VULKAN_FORMAT_RGBA16F;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	idesc.width = bake_size;
	idesc.height = bake_size;
	idesc.depth_or_layers = 1u;
	idesc.levels = mip_count(idesc.width, idesc.height);
	normal_img = xgpu_vulkan_image_create(&idesc);
	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	orm_img = normal_img ? xgpu_vulkan_image_create(&idesc) : NULL;
	if (!normal_img || !orm_img ||
		!xgpu_vulkan_image_storage(normal_img) || !xgpu_vulkan_image_storage(orm_img))
		goto fail;

	nview = synth_make_mip_view(normal_img, 0u);
	oview = synth_make_mip_view(orm_img, 0u);
	if (nview == VK_NULL_HANDLE || oview == VK_NULL_HANDLE)
		goto fail;

	memset(psizes, 0, sizeof(psizes));
	psizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	psizes[0].descriptorCount = 2u;
	psizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	psizes[1].descriptorCount = 2u;
	memset(&pinfo, 0, sizeof(pinfo));
	pinfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pinfo.maxSets = 1u;
	pinfo.poolSizeCount = 2u;
	pinfo.pPoolSizes = psizes;
	if (synth.vkCreateDescriptorPool(synth.vk_device, &pinfo, NULL, &pool) != VK_SUCCESS)
		goto fail;

	memset(&ainfo, 0, sizeof(ainfo));
	ainfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	ainfo.descriptorPool = pool;
	ainfo.descriptorSetCount = 1u;
	ainfo.pSetLayouts = &synth.human_set_layout;
	if (synth.vkAllocateDescriptorSets(synth.vk_device, &ainfo, &set) != VK_SUCCESS)
		goto fail;

	memset(di, 0, sizeof(di));
	di[0].imageView = nview;
	di[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	di[1].imageView = oview;
	di[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	di[2].sampler = synth.mask_sampler;
	di[2].imageView = xgpu_vulkan_image_view(src_base);
	di[2].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	di[3].sampler = synth.mask_sampler;
	di[3].imageView = xgpu_vulkan_image_view(src_multi ? src_multi : src_base);
	di[3].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	if (di[2].imageView == VK_NULL_HANDLE || di[3].imageView == VK_NULL_HANDLE)
		goto fail;

	memset(writes, 0, sizeof(writes));
	for (k = 0u; k < 4u; k++)
	{
		writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[k].dstSet = set;
		writes[k].dstBinding = k;
		writes[k].descriptorCount = 1u;
		writes[k].descriptorType = (k < 2u) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
			VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[k].pImageInfo = &di[k];
	}
	synth.vkUpdateDescriptorSets(synth.vk_device, 4u, writes, 0u, NULL);

	reads[0] = src_base;
	reads[1] = src_multi ? src_multi : src_base;
	writtens[0] = normal_img;
	writtens[1] = orm_img;
	xgpu_vulkan_outside_kernel("lt2_surface_bake_chief.comp");
	cmd = xgpu_vulkan_outside_begin(reads, 2u, writtens, 2u);
	xgpu_vulkan_outside_kernel(NULL);

	params[0] = bake_size;
	params[1] = bake_size;
	params[2] = XGPU_SCENERY_CHIEF_ARMOR;
	params[3] = src_multi ? 1u : 0u;
	synth.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, synth.chief_pipeline);
	synth.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
		synth.human_pipe_layout, 0u, 1u, &set, 0u, NULL);
	synth.vkCmdPushConstants(cmd, synth.human_pipe_layout,
		VK_SHADER_STAGE_COMPUTE_BIT, 0u, (uint32_t)sizeof(params), params);
	synth.vkCmdDispatch(cmd, (params[0] + 7u) / 8u, (params[1] + 7u) / 8u, 1u);
	xgpu_vulkan_outside_end(cmd);

	views[0] = nview;
	views[1] = oview;
	synth_retire_push(pool, VK_NULL_HANDLE, views, 2u, xgpu_vulkan_serial());
	pool = VK_NULL_HANDLE;
	nview = VK_NULL_HANDLE;
	oview = VK_NULL_HANDLE;

	/* Filter all 12 mip levels (0..11) with Toksvig normal-variance roughness broadening. */
	surface_synth_generate_mips(normal_img, orm_img);
	surface_synth_repack_pair(&normal_img, &orm_img, "chief_pbr_pack_rgba8");

	norm_slot = xgpu_vulkan_rt_register_host_image(normal_img, XGPU_VULKAN_RT_HOST_TEX_NORMAL);
	orm_slot = norm_slot ? xgpu_vulkan_rt_register_host_image(orm_img, XGPU_VULKAN_RT_HOST_TEX_MASK) : 0u;
	if (!norm_slot || !orm_slot)
	{
		if (norm_slot)
			xgpu_vulkan_rt_unregister_host_image(normal_img);
		if (orm_slot)
			xgpu_vulkan_rt_unregister_host_image(orm_img);
		xgpu_vulkan_image_destroy(normal_img);
		xgpu_vulkan_image_destroy(orm_img);
		return 0;
	}

	out_entry->normal_map = normal_img;
	out_entry->orm_map = orm_img;
	out_entry->norm_slot = norm_slot;
	out_entry->orm_slot = orm_slot;
	return 1;

fail:
	if (pool != VK_NULL_HANDLE)
		synth.vkDestroyDescriptorPool(synth.vk_device, pool, NULL);
	if (nview != VK_NULL_HANDLE)
		synth.vkDestroyImageView(synth.vk_device, nview, NULL);
	if (oview != VK_NULL_HANDLE)
		synth.vkDestroyImageView(synth.vk_device, oview, NULL);
	if (normal_img)
		xgpu_vulkan_image_destroy(normal_img);
	if (orm_img)
		xgpu_vulkan_image_destroy(orm_img);
	return 0;
}

static void surface_synth_bake_chief_frame(void)
{
	uint32_t gen, mat_id;
	int pending = 0;

	if (!surface_synth_enabled() || !surface_synth_chief_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.chief_scenery_gen)
	{
		synth.chief_scenery_gen = gen;
		synth.chief_scan_done = 0;
		synth.chief_retry_frames = 0u;
		memset(synth.chief_attached, 0, sizeof(synth.chief_attached));
	}
	if (synth.chief_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.chief_pipeline == VK_NULL_HANDLE)
		return;

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		struct surface_human_entry *ce = &synth.chief_cache;
		struct xgpu_vulkan_image *src_base, *src_multi;
		const struct xgpu_vulkan_image_description *sdesc;

		if (synth.chief_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_CHIEF)
			continue;
		/* Both Campaign Chief (prof == 0) and Multiplayer Spartans (prof == 2) share
		 * the exact same single neutral 2048x2048 Chief armor bake (with gutter paint mask). */
		if (prof != XGPU_SCENERY_CHIEF_ARMOR && prof != 2u)
		{
			synth.chief_attached[mat_id] = 1u;
			continue;
		}
		synth.chief_variant_prof = prof;
		if (ce->normal_map && ce->orm_map && ce->norm_slot && ce->orm_slot)
		{
			xgpu_vulkan_lt2_materials_attach_synth(mat_id, ce->norm_slot, ce->orm_slot);
			synth.chief_attached[mat_id] = 1u;
			continue;
		}
		xgpu_vulkan_rt_textures_find_material(mat_id);
		src_base = xgpu_vulkan_rt_material_map(mat_id, 0u);
		if (!src_base)
		{
			pending = 1;
			continue;
		}
		sdesc = xgpu_vulkan_image_description(src_base);
		if (!sdesc || sdesc->type != XGPU_VULKAN_IMAGE_2D ||
			sdesc->width > 1024u || sdesc->height > 1024u)
		{
			synth.chief_attached[mat_id] = 1u;
			continue;
		}
		src_multi = xgpu_vulkan_rt_material_map(mat_id, 2u);
		if (surface_synth_bake_chief_armor(src_base, src_multi, ce))
		{
			xgpu_vulkan_lt2_materials_attach_synth(mat_id, ce->norm_slot, ce->orm_slot);
			synth.chief_attached[mat_id] = 1u;
		}
		else
		{
			synth.chief_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.chief_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.chief_scan_done = 1;
		if (synth.chief_cache.normal_map && !synth.chief_logged)
		{
			host_logf(HOST_LOG_INFO,
				"surface_synth: baked Master Chief R15 %ux%u shared PBR maps (%s) with 12 Toksvig mips",
				XGPU_SURFACE_SYNTH_CHIEF_BAKE_SIZE, XGPU_SURFACE_SYNTH_CHIEF_BAKE_SIZE,
				synth.chief_variant_prof == 2u ? "multiplayer" : "campaign");
			synth.chief_logged = 1;
		}
	}
}

/* Covenant Elite R1 Track 4 pair plan (5 pairs = 10 bindless slots; paired 1024x512
 * images stop Toksvig mips at level 9 = 2x1 so left/right variants never blend). */
struct surface_elite_pair_desc
{
	uint32_t width;
	uint32_t height;
	uint32_t mips;
	uint32_t sub_w;
	uint32_t sub_h;
	uint32_t prof_left;
	uint32_t prof_right; /* UINT32_MAX if single-chart pair */
};

static const struct surface_elite_pair_desc surface_elite_pairs[XGPU_ASSET_ELITE_BAKE_COUNT] = {
	{ 1024u, 1024u, 11u, 1024u, 1024u, XGPU_SCENERY_ELITE_SPECIAL, UINT32_MAX },
	{  512u,  512u, 10u,  512u,  512u, XGPU_SCENERY_ELITE_ARMS,    UINT32_MAX },
	{ 1024u,  512u, 10u,  512u,  512u, XGPU_SCENERY_ELITE_HEAD,    XGPU_SCENERY_ELITE_HEADA },
	{ 1024u,  512u, 10u,  512u,  512u, XGPU_SCENERY_ELITE_LEGS,    XGPU_SCENERY_ELITE_LEGSA },
	{ 1024u,  512u, 10u, 1024u,  512u, XGPU_SCENERY_ELITE_TORSO,   UINT32_MAX },
};

static int surface_elite_profile_to_pair(uint32_t prof, int *out_is_right)
{
	if (out_is_right)
		*out_is_right = 0;
	switch (prof)
	{
	case XGPU_SCENERY_ELITE_SPECIAL: return 0;
	case XGPU_SCENERY_ELITE_ARMS:    return 1;
	case XGPU_SCENERY_ELITE_HEAD:    return 2;
	case XGPU_SCENERY_ELITE_HEADA:   if (out_is_right) *out_is_right = 1; return 2;
	case XGPU_SCENERY_ELITE_LEGS:    return 3;
	case XGPU_SCENERY_ELITE_LEGSA:   if (out_is_right) *out_is_right = 1; return 3;
	case XGPU_SCENERY_ELITE_TORSO:   return 4;
	default:                         return -1;
	}
}

static int surface_synth_bake_paired_compute_ex(
	VkPipeline pipeline, const char *kernel_name, const char *pack_tag,
	const struct surface_elite_pair_desc *pd,
	struct xgpu_vulkan_image *base_l, struct xgpu_vulkan_image *multi_l,
	struct xgpu_vulkan_image *base_r, struct xgpu_vulkan_image *multi_r,
	int require_multi, struct surface_human_entry *out_entry)
{
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *normal_img = NULL, *orm_img = NULL;
	VkImageView nview = VK_NULL_HANDLE, oview = VK_NULL_HANDLE;
	VkImageView views[2];
	VkDescriptorPoolSize psizes[2];
	VkDescriptorPoolCreateInfo pinfo;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkDescriptorSetLayout layouts[2];
	VkDescriptorSet sets[2];
	VkDescriptorSetAllocateInfo ainfo;
	struct xgpu_vulkan_image *reads[4];
	struct xgpu_vulkan_image *writtens[2];
	uint32_t read_count = 0u, set_count;
	int paired;
	VkCommandBuffer cmd;
	uint16_t norm_slot, orm_slot;
	uint32_t pass;

	if (!pd || !out_entry || !surface_synth_ready() || !surface_synth_compute_ready() ||
		pipeline == VK_NULL_HANDLE)
		return 0;
	paired = (pd->prof_right != UINT32_MAX);
	if (!base_l && !base_r)
		return 0;

	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.format = XGPU_VULKAN_FORMAT_RGBA16F;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	idesc.width = pd->width;
	idesc.height = pd->height;
	idesc.depth_or_layers = 1u;
	idesc.levels = pd->mips;
	normal_img = xgpu_vulkan_image_create(&idesc);
	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	orm_img = normal_img ? xgpu_vulkan_image_create(&idesc) : NULL;
	if (!normal_img || !orm_img ||
		!xgpu_vulkan_image_storage(normal_img) || !xgpu_vulkan_image_storage(orm_img))
		goto fail;

	nview = synth_make_mip_view(normal_img, 0u);
	oview = synth_make_mip_view(orm_img, 0u);
	if (nview == VK_NULL_HANDLE || oview == VK_NULL_HANDLE)
		goto fail;

	set_count = paired ? 2u : 1u;
	memset(psizes, 0, sizeof(psizes));
	psizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	psizes[0].descriptorCount = 2u * set_count;
	psizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	psizes[1].descriptorCount = 2u * set_count;
	memset(&pinfo, 0, sizeof(pinfo));
	pinfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pinfo.maxSets = set_count;
	pinfo.poolSizeCount = 2u;
	pinfo.pPoolSizes = psizes;
	if (synth.vkCreateDescriptorPool(synth.vk_device, &pinfo, NULL, &pool) != VK_SUCCESS)
		goto fail;

	layouts[0] = synth.human_set_layout;
	layouts[1] = synth.human_set_layout;
	memset(&ainfo, 0, sizeof(ainfo));
	ainfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	ainfo.descriptorPool = pool;
	ainfo.descriptorSetCount = set_count;
	ainfo.pSetLayouts = layouts;
	if (synth.vkAllocateDescriptorSets(synth.vk_device, &ainfo, sets) != VK_SUCCESS)
		goto fail;

	for (pass = 0u; pass < set_count; pass++)
	{
		struct xgpu_vulkan_image *sb = (pass == 0u) ? (base_l ? base_l : base_r) : (base_r ? base_r : base_l);
		struct xgpu_vulkan_image *sm = (pass == 0u) ? (multi_l ? multi_l : sb) : (multi_r ? multi_r : sb);
		VkDescriptorImageInfo di[4];
		VkWriteDescriptorSet writes[4];
		uint32_t k;

		memset(di, 0, sizeof(di));
		di[0].imageView = nview;
		di[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		di[1].imageView = oview;
		di[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		di[2].sampler = synth.mask_sampler;
		di[2].imageView = xgpu_vulkan_image_view(sb);
		di[2].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		di[3].sampler = synth.mask_sampler;
		di[3].imageView = xgpu_vulkan_image_view(sm);
		di[3].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		if (di[2].imageView == VK_NULL_HANDLE || di[3].imageView == VK_NULL_HANDLE)
			goto fail;
		memset(writes, 0, sizeof(writes));
		for (k = 0u; k < 4u; k++)
		{
			writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			writes[k].dstSet = sets[pass];
			writes[k].dstBinding = k;
			writes[k].descriptorCount = 1u;
			writes[k].descriptorType = (k < 2u) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
				VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			writes[k].pImageInfo = &di[k];
		}
		synth.vkUpdateDescriptorSets(synth.vk_device, 4u, writes, 0u, NULL);
	}

	if (base_l)
		reads[read_count++] = base_l;
	if (multi_l && multi_l != base_l)
		reads[read_count++] = multi_l;
	if (base_r && base_r != base_l)
		reads[read_count++] = base_r;
	if (multi_r && multi_r != base_r && multi_r != multi_l && multi_r != base_l)
		reads[read_count++] = multi_r;
	writtens[0] = normal_img;
	writtens[1] = orm_img;

	xgpu_vulkan_outside_kernel(kernel_name);
	cmd = xgpu_vulkan_outside_begin(reads, read_count, writtens, 2u);
	xgpu_vulkan_outside_kernel(NULL);
	synth.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);

	for (pass = 0u; pass < set_count; pass++)
	{
		int have_src = (pass == 0u)
			? (base_l != NULL && (!require_multi || multi_l != NULL))
			: (base_r != NULL && (!require_multi || multi_r != NULL));
		uint32_t params[4];

		params[0] = pd->sub_w;
		params[1] = pd->sub_h;
		params[2] = (pass == 0u) ? pd->prof_left : pd->prof_right;
		params[3] = have_src ? 1u : 0u;
		synth.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
			synth.human_pipe_layout, 0u, 1u, &sets[pass], 0u, NULL);
		synth.vkCmdPushConstants(cmd, synth.human_pipe_layout,
			VK_SHADER_STAGE_COMPUTE_BIT, 0u, (uint32_t)sizeof(params), params);
		synth.vkCmdDispatch(cmd, (params[0] + 7u) / 8u, (params[1] + 7u) / 8u, 1u);
	}
	xgpu_vulkan_outside_end(cmd);

	views[0] = nview;
	views[1] = oview;
	synth_retire_push(pool, VK_NULL_HANDLE, views, 2u, xgpu_vulkan_serial());
	pool = VK_NULL_HANDLE;
	nview = VK_NULL_HANDLE;
	oview = VK_NULL_HANDLE;

	surface_synth_generate_mips(normal_img, orm_img);
	surface_synth_repack_pair(&normal_img, &orm_img, pack_tag);

	norm_slot = xgpu_vulkan_rt_register_host_image(normal_img, XGPU_VULKAN_RT_HOST_TEX_NORMAL);
	orm_slot = norm_slot ? xgpu_vulkan_rt_register_host_image(orm_img, XGPU_VULKAN_RT_HOST_TEX_MASK) : 0u;
	if (!norm_slot || !orm_slot)
	{
		if (norm_slot)
			xgpu_vulkan_rt_unregister_host_image(normal_img);
		if (orm_slot)
			xgpu_vulkan_rt_unregister_host_image(orm_img);
		xgpu_vulkan_image_destroy(normal_img);
		xgpu_vulkan_image_destroy(orm_img);
		return 0;
	}

	out_entry->normal_map = normal_img;
	out_entry->orm_map = orm_img;
	out_entry->norm_slot = norm_slot;
	out_entry->orm_slot = orm_slot;
	return 1;

fail:
	if (pool != VK_NULL_HANDLE)
		synth.vkDestroyDescriptorPool(synth.vk_device, pool, NULL);
	if (nview != VK_NULL_HANDLE)
		synth.vkDestroyImageView(synth.vk_device, nview, NULL);
	if (oview != VK_NULL_HANDLE)
		synth.vkDestroyImageView(synth.vk_device, oview, NULL);
	if (normal_img)
		xgpu_vulkan_image_destroy(normal_img);
	if (orm_img)
		xgpu_vulkan_image_destroy(orm_img);
	return 0;
}

static int surface_synth_bake_paired_compute(
	VkPipeline pipeline, const char *kernel_name, const char *pack_tag,
	const struct surface_elite_pair_desc *pd,
	struct xgpu_vulkan_image *base_l, struct xgpu_vulkan_image *multi_l,
	struct xgpu_vulkan_image *base_r, struct xgpu_vulkan_image *multi_r,
	struct surface_human_entry *out_entry)
{
	return surface_synth_bake_paired_compute_ex(pipeline, kernel_name, pack_tag,
		pd, base_l, multi_l, base_r, multi_r, 1, out_entry);
}

static int surface_synth_bake_elite_pair(uint32_t pair_idx,
	struct xgpu_vulkan_image *base_l, struct xgpu_vulkan_image *multi_l,
	struct xgpu_vulkan_image *base_r, struct xgpu_vulkan_image *multi_r,
	struct surface_human_entry *out_entry)
{
	if (pair_idx >= XGPU_ASSET_ELITE_BAKE_COUNT)
		return 0;
	return surface_synth_bake_paired_compute(synth.elite_pipeline,
		"lt2_surface_bake_elite.comp", "elite_pbr_pack_rgba8",
		&surface_elite_pairs[pair_idx], base_l, multi_l, base_r, multi_r, out_entry);
}

static void surface_synth_bake_elites_frame(void)
{
	uint32_t gen, mat_id, pair_idx;
	int pending = 0;
	int pair_present[XGPU_ASSET_ELITE_BAKE_COUNT][2];
	uint32_t pair_mat[XGPU_ASSET_ELITE_BAKE_COUNT][2];

	if (!surface_synth_enabled() || !surface_synth_elite_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.elite_scenery_gen)
	{
		synth.elite_scenery_gen = gen;
		synth.elite_scan_done = 0;
		synth.elite_retry_frames = 0u;
		memset(synth.elite_attached, 0, sizeof(synth.elite_attached));
	}
	if (synth.elite_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.elite_pipeline == VK_NULL_HANDLE)
		return;

	memset(pair_present, 0, sizeof(pair_present));
	memset(pair_mat, 0, sizeof(pair_mat));
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		int is_right = 0, p;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_ELITE)
			continue;
		p = surface_elite_profile_to_pair(prof, &is_right);
		if (p < 0 || p >= (int)XGPU_ASSET_ELITE_BAKE_COUNT)
			continue;
		if (!pair_present[p][is_right])
		{
			pair_present[p][is_right] = 1;
			pair_mat[p][is_right] = mat_id;
		}
	}

	for (pair_idx = 0u; pair_idx < XGPU_ASSET_ELITE_BAKE_COUNT; pair_idx++)
	{
		struct surface_human_entry *ee = &synth.elite_cache[pair_idx];
		struct xgpu_vulkan_image *base[2] = { NULL, NULL };
		struct xgpu_vulkan_image *multi[2] = { NULL, NULL };
		int side, waiting = 0, any_ready = 0;

		if (!pair_present[pair_idx][0] && !pair_present[pair_idx][1])
			continue;
		if (ee->normal_map && ee->orm_map && ee->norm_slot && ee->orm_slot)
			continue;
		for (side = 0; side < 2; side++)
		{
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;

			if (!pair_present[pair_idx][side])
				continue;
			xgpu_vulkan_rt_textures_find_material(pair_mat[pair_idx][side]);
			base[side] = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][side], 0u);
			multi[side] = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][side], 2u);
			if (!base[side] || !multi[side])
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(base[side]);
			mdesc = xgpu_vulkan_image_description(multi[side]);
			if (!bdesc || !mdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width > 1024u || bdesc->height > 1024u || mdesc->width > 1024u || mdesc->height > 1024u)
			{
				base[side] = NULL;
				multi[side] = NULL;
				continue;
			}
			any_ready = 1;
		}
		if (waiting && synth.elite_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
		{
			pending = 1;
			continue;
		}
		if (any_ready && surface_synth_bake_elite_pair(pair_idx, base[0], multi[0], base[1], multi[1], ee))
			synth.elite_baked_count++;
	}

	/* Atomically publish ready pair slots to every matching Elite material on the map. */
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		int is_right = 0, p;
		struct surface_human_entry *ee;

		if (synth.elite_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_ELITE)
			continue;
		p = surface_elite_profile_to_pair(prof, &is_right);
		if (p < 0 || p >= (int)XGPU_ASSET_ELITE_BAKE_COUNT)
		{
			synth.elite_attached[mat_id] = 1u;
			continue;
		}
		ee = &synth.elite_cache[p];
		if (ee->normal_map && ee->orm_map && ee->norm_slot && ee->orm_slot)
		{
			xgpu_vulkan_lt2_materials_attach_synth(mat_id, ee->norm_slot, ee->orm_slot);
			synth.elite_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.elite_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.elite_scan_done = 1;
		if (synth.elite_baked_count > 0u && !synth.elite_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u Covenant Elite R1 PBR pairs with Toksvig mips",
				synth.elite_baked_count);
			synth.elite_logged = 1;
		}
	}
}

/* Covenant Grunt R1 Track 4 pair plan (3 pairs = 6 bindless slots; paired 1024x512
 * diffuse+head_back stops Toksvig mips at level 9 = 2x1). */
static const struct surface_elite_pair_desc surface_grunt_pairs[XGPU_ASSET_GRUNT_BAKE_COUNT] = {
	{  512u,  512u, 10u,  512u,  512u, XGPU_SCENERY_GRUNT_ARMS_LEGS, UINT32_MAX },
	{ 1024u,  512u, 10u,  512u,  512u, XGPU_SCENERY_GRUNT_DIFFUSE,   XGPU_SCENERY_GRUNT_HEAD_BACK },
	{  512u,  512u, 10u,  512u,  512u, XGPU_SCENERY_GRUNT_TORSO,     UINT32_MAX },
};

static int surface_grunt_profile_to_pair(uint32_t prof, int *out_is_right)
{
	if (out_is_right)
		*out_is_right = 0;
	switch (prof)
	{
	case XGPU_SCENERY_GRUNT_ARMS_LEGS: return 0;
	case XGPU_SCENERY_GRUNT_DIFFUSE:   return 1;
	case XGPU_SCENERY_GRUNT_HEAD_BACK: if (out_is_right) *out_is_right = 1; return 1;
	case XGPU_SCENERY_GRUNT_TORSO:     return 2;
	default:                           return -1;
	}
}

static void surface_synth_bake_grunts_frame(void)
{
	uint32_t gen, mat_id, pair_idx;
	int pending = 0;
	int pair_present[XGPU_ASSET_GRUNT_BAKE_COUNT][2];
	uint32_t pair_mat[XGPU_ASSET_GRUNT_BAKE_COUNT][2];

	if (!surface_synth_enabled() || !surface_synth_grunt_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.grunt_scenery_gen)
	{
		synth.grunt_scenery_gen = gen;
		synth.grunt_scan_done = 0;
		synth.grunt_retry_frames = 0u;
		memset(synth.grunt_attached, 0, sizeof(synth.grunt_attached));
	}
	if (synth.grunt_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.grunt_pipeline == VK_NULL_HANDLE)
		return;

	memset(pair_present, 0, sizeof(pair_present));
	memset(pair_mat, 0, sizeof(pair_mat));
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		int is_right = 0, p;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_GRUNT)
			continue;
		p = surface_grunt_profile_to_pair(prof, &is_right);
		if (p < 0 || p >= (int)XGPU_ASSET_GRUNT_BAKE_COUNT)
			continue;
		if (!pair_present[p][is_right])
		{
			pair_present[p][is_right] = 1;
			pair_mat[p][is_right] = mat_id;
		}
	}

	for (pair_idx = 0u; pair_idx < XGPU_ASSET_GRUNT_BAKE_COUNT; pair_idx++)
	{
		struct surface_human_entry *ge = &synth.grunt_cache[pair_idx];
		struct xgpu_vulkan_image *base[2] = { NULL, NULL };
		struct xgpu_vulkan_image *multi[2] = { NULL, NULL };
		int side, waiting = 0, any_ready = 0;

		if (!pair_present[pair_idx][0] && !pair_present[pair_idx][1])
			continue;
		if (ge->normal_map && ge->orm_map && ge->norm_slot && ge->orm_slot)
			continue;
		for (side = 0; side < 2; side++)
		{
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;

			if (!pair_present[pair_idx][side])
				continue;
			xgpu_vulkan_rt_textures_find_material(pair_mat[pair_idx][side]);
			base[side] = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][side], 0u);
			multi[side] = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][side], 2u);
			if (!base[side] || !multi[side])
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(base[side]);
			mdesc = xgpu_vulkan_image_description(multi[side]);
			if (!bdesc || !mdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width > 1024u || bdesc->height > 1024u || mdesc->width > 1024u || mdesc->height > 1024u)
			{
				base[side] = NULL;
				multi[side] = NULL;
				continue;
			}
			any_ready = 1;
		}
		if (waiting && synth.grunt_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
		{
			pending = 1;
			continue;
		}
		if (any_ready && surface_synth_bake_paired_compute(synth.grunt_pipeline,
			"lt2_surface_bake_grunt.comp", "grunt_pbr_pack_rgba8",
			&surface_grunt_pairs[pair_idx], base[0], multi[0], base[1], multi[1], ge))
			synth.grunt_baked_count++;
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		int is_right = 0, p;
		struct surface_human_entry *ge;

		if (synth.grunt_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_GRUNT)
			continue;
		p = surface_grunt_profile_to_pair(prof, &is_right);
		if (p < 0 || p >= (int)XGPU_ASSET_GRUNT_BAKE_COUNT)
		{
			synth.grunt_attached[mat_id] = 1u;
			continue;
		}
		ge = &synth.grunt_cache[p];
		if (ge->normal_map && ge->orm_map && ge->norm_slot && ge->orm_slot)
		{
			xgpu_vulkan_lt2_materials_attach_synth(mat_id, ge->norm_slot, ge->orm_slot);
			synth.grunt_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.grunt_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.grunt_scan_done = 1;
		if (synth.grunt_baked_count > 0u && !synth.grunt_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u Covenant Grunt R1 PBR pairs with Toksvig mips",
				synth.grunt_baked_count);
			synth.grunt_logged = 1;
		}
	}
}

/* Covenant Spirit Dropship R1 Track 4 single shared 1024x1024 pair (2 bindless slots). */
static const struct surface_elite_pair_desc surface_spirit_pair = {
	1024u, 1024u, 11u, 1024u, 1024u, XGPU_SCENERY_SPIRIT_HULL, UINT32_MAX
};

static void surface_synth_bake_spirit_frame(void)
{
	uint32_t gen, mat_id;
	int pending = 0;

	if (!surface_synth_enabled() || !surface_synth_spirit_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.spirit_scenery_gen)
	{
		synth.spirit_scenery_gen = gen;
		synth.spirit_scan_done = 0;
		synth.spirit_retry_frames = 0u;
		memset(synth.spirit_attached, 0, sizeof(synth.spirit_attached));
	}
	if (synth.spirit_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.spirit_pipeline == VK_NULL_HANDLE)
		return;

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		struct surface_human_entry *se = &synth.spirit_cache;
		struct xgpu_vulkan_image *src_base, *src_multi;
		const struct xgpu_vulkan_image_description *bdesc, *mdesc;

		if (synth.spirit_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_SPIRIT)
			continue;
		if (prof > XGPU_SCENERY_SPIRIT_FRESNEL)
		{
			synth.spirit_attached[mat_id] = 1u;
			continue;
		}
		if (se->normal_map && se->orm_map && se->norm_slot && se->orm_slot)
		{
			xgpu_vulkan_lt2_materials_attach_synth(mat_id, se->norm_slot, se->orm_slot);
			synth.spirit_attached[mat_id] = 1u;
			continue;
		}
		xgpu_vulkan_rt_textures_find_material(mat_id);
		src_base = xgpu_vulkan_rt_material_map(mat_id, 0u);
		src_multi = xgpu_vulkan_rt_material_map(mat_id, 2u);
		if (!src_base || !src_multi)
		{
			pending = 1;
			continue;
		}
		bdesc = xgpu_vulkan_image_description(src_base);
		mdesc = xgpu_vulkan_image_description(src_multi);
		if (!bdesc || !mdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
			bdesc->width > 1024u || bdesc->height > 1024u || mdesc->width > 1024u || mdesc->height > 1024u)
		{
			synth.spirit_attached[mat_id] = 1u;
			continue;
		}
		if (surface_synth_bake_paired_compute(synth.spirit_pipeline,
			"lt2_surface_bake_spirit.comp", "spirit_pbr_pack_rgba8",
			&surface_spirit_pair, src_base, src_multi, NULL, NULL, se))
		{
			xgpu_vulkan_lt2_materials_attach_synth(mat_id, se->norm_slot, se->orm_slot);
			synth.spirit_attached[mat_id] = 1u;
		}
		else
		{
			synth.spirit_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.spirit_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.spirit_scan_done = 1;
		if (synth.spirit_cache.normal_map && !synth.spirit_logged)
		{
			host_logf(HOST_LOG_INFO,
				"surface_synth: baked Covenant Spirit R1 1024x1024 shared PBR pair with 11 Toksvig mips");
			synth.spirit_logged = 1;
		}
	}
}

/* Flood Combat Forms R1 Track 4 pair plan (2 pairs = 4 bindless slots; 1024x512 intact left,
 * damaged right per species, stopping at 2x1 = 10 mips. Missing multi is valid: bake ignores multi). */
static const struct surface_elite_pair_desc surface_flood_pairs[XGPU_ASSET_FLOOD_BAKE_COUNT] = {
	{ 1024u, 512u, 10u, 512u, 512u, XGPU_SCENERY_FLOOD_ELITE, XGPU_SCENERY_FLOOD_ELITE_DAMAGED },
	{ 1024u, 512u, 10u, 512u, 512u, XGPU_SCENERY_FLOOD_HUMAN, XGPU_SCENERY_FLOOD_HUMAN_DAMAGED },
};

static int surface_flood_profile_to_pair(uint32_t prof, int *out_is_right)
{
	if (out_is_right)
		*out_is_right = 0;
	switch (prof)
	{
	case XGPU_SCENERY_FLOOD_ELITE:         return 0;
	case XGPU_SCENERY_FLOOD_ELITE_DAMAGED: if (out_is_right) *out_is_right = 1; return 0;
	case XGPU_SCENERY_FLOOD_HUMAN:         return 1;
	case XGPU_SCENERY_FLOOD_HUMAN_DAMAGED: if (out_is_right) *out_is_right = 1; return 1;
	default:                               return -1;
	}
}

static void surface_synth_bake_flood_frame(void)
{
	uint32_t gen, mat_id, pair_idx;
	int pending = 0;
	int pair_present[XGPU_ASSET_FLOOD_BAKE_COUNT][2];
	uint32_t pair_mat[XGPU_ASSET_FLOOD_BAKE_COUNT][2];

	if (!surface_synth_enabled() || !surface_synth_flood_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.flood_scenery_gen)
	{
		synth.flood_scenery_gen = gen;
		synth.flood_scan_done = 0;
		synth.flood_retry_frames = 0u;
		memset(synth.flood_attached, 0, sizeof(synth.flood_attached));
	}
	if (synth.flood_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.flood_pipeline == VK_NULL_HANDLE)
		return;

	memset(pair_present, 0, sizeof(pair_present));
	memset(pair_mat, 0, sizeof(pair_mat));
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		int is_right = 0, p;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_FLOOD)
			continue;
		p = surface_flood_profile_to_pair(prof, &is_right);
		if (p < 0 || p >= (int)XGPU_ASSET_FLOOD_BAKE_COUNT)
			continue;
		if (!pair_present[p][is_right])
		{
			pair_present[p][is_right] = 1;
			pair_mat[p][is_right] = mat_id;
		}
	}

	for (pair_idx = 0u; pair_idx < XGPU_ASSET_FLOOD_BAKE_COUNT; pair_idx++)
	{
		struct surface_human_entry *fe = &synth.flood_cache[pair_idx];
		struct xgpu_vulkan_image *base[2] = { NULL, NULL };
		struct xgpu_vulkan_image *multi[2] = { NULL, NULL };
		int side, waiting = 0, any_ready = 0;

		if (!pair_present[pair_idx][0] && !pair_present[pair_idx][1])
			continue;
		if (fe->normal_map && fe->orm_map && fe->norm_slot && fe->orm_slot)
			continue;
		for (side = 0; side < 2; side++)
		{
			const struct xgpu_vulkan_image_description *bdesc;

			if (!pair_present[pair_idx][side])
				continue;
			xgpu_vulkan_rt_textures_find_material(pair_mat[pair_idx][side]);
			base[side] = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][side], 0u);
			if (!base[side])
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(base[side]);
			if (!bdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width > 1024u || bdesc->height > 1024u)
			{
				base[side] = NULL;
				continue;
			}
			/* Flood bake ignores multi; pass NULL so descriptor 3 binds a safe dummy view. */
			multi[side] = NULL;
			any_ready = 1;
		}
		if (waiting && synth.flood_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
		{
			pending = 1;
			continue;
		}
		if (any_ready && surface_synth_bake_paired_compute_ex(synth.flood_pipeline,
			"lt2_surface_bake_flood.comp", "flood_pbr_pack_rgba8",
			&surface_flood_pairs[pair_idx], base[0], multi[0], base[1], multi[1], 0, fe))
			synth.flood_baked_count++;
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		int is_right = 0, p;
		struct surface_human_entry *fe;

		if (synth.flood_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_FLOOD)
			continue;
		p = surface_flood_profile_to_pair(prof, &is_right);
		if (p < 0 || p >= (int)XGPU_ASSET_FLOOD_BAKE_COUNT)
		{
			synth.flood_attached[mat_id] = 1u;
			continue;
		}
		fe = &synth.flood_cache[p];
		if (fe->normal_map && fe->orm_map && fe->norm_slot && fe->orm_slot)
		{
			xgpu_vulkan_lt2_materials_attach_synth(mat_id, fe->norm_slot, fe->orm_slot);
			synth.flood_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.flood_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.flood_scan_done = 1;
		if (synth.flood_baked_count > 0u && !synth.flood_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u Flood Combat R1 PBR pairs with Toksvig mips",
				synth.flood_baked_count);
			synth.flood_logged = 1;
		}
	}
}

/* Covenant Hunter R1 Track 4 pair plan (5 standalone pairs = 10 bindless slots; full mip chains to 1x1). */
static const struct surface_elite_pair_desc surface_hunter_pairs[XGPU_ASSET_HUNTER_BAKE_COUNT] = {
	{ 256u, 512u, 10u, 256u, 512u, XGPU_SCENERY_HUNTER_GUN,    UINT32_MAX },
	{ 512u, 512u, 10u, 512u, 512u, XGPU_SCENERY_HUNTER_LIMBS,  UINT32_MAX },
	{ 512u, 512u, 10u, 512u, 512u, XGPU_SCENERY_HUNTER_SHIELD, UINT32_MAX },
	{ 256u, 256u,  9u, 256u, 256u, XGPU_SCENERY_HUNTER_HEAD,   UINT32_MAX },
	{ 512u, 512u, 10u, 512u, 512u, XGPU_SCENERY_HUNTER_TORSO,  UINT32_MAX },
};

static void surface_synth_bake_hunters_frame(void)
{
	uint32_t gen, mat_id, pair_idx;
	int pending = 0;
	int pair_present[XGPU_ASSET_HUNTER_BAKE_COUNT];
	uint32_t pair_mat[XGPU_ASSET_HUNTER_BAKE_COUNT];

	if (!surface_synth_enabled() || !surface_synth_hunter_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.hunter_scenery_gen)
	{
		synth.hunter_scenery_gen = gen;
		synth.hunter_scan_done = 0;
		synth.hunter_retry_frames = 0u;
		memset(synth.hunter_attached, 0, sizeof(synth.hunter_attached));
	}
	if (synth.hunter_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.hunter_pipeline == VK_NULL_HANDLE)
		return;

	memset(pair_present, 0, sizeof(pair_present));
	memset(pair_mat, 0, sizeof(pair_mat));
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_HUNTER)
			continue;
		if (prof >= XGPU_ASSET_HUNTER_BAKE_COUNT)
			continue;
		if (!pair_present[prof])
		{
			pair_present[prof] = 1;
			pair_mat[prof] = mat_id;
		}
	}

	for (pair_idx = 0u; pair_idx < XGPU_ASSET_HUNTER_BAKE_COUNT; pair_idx++)
	{
		const struct surface_elite_pair_desc *pd = &surface_hunter_pairs[pair_idx];
		struct surface_human_entry *he = &synth.hunter_cache[pair_idx];
		struct xgpu_vulkan_image *src_base, *src_multi;
		const struct xgpu_vulkan_image_description *bdesc, *mdesc;

		if (!pair_present[pair_idx])
			continue;
		if (he->normal_map && he->orm_map && he->norm_slot && he->orm_slot)
			continue;
		xgpu_vulkan_rt_textures_find_material(pair_mat[pair_idx]);
		src_base = xgpu_vulkan_rt_material_map(pair_mat[pair_idx], 0u);
		src_multi = xgpu_vulkan_rt_material_map(pair_mat[pair_idx], 2u);
		if (!src_base || !src_multi)
		{
			if (synth.hunter_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
				pending = 1;
			continue;
		}
		bdesc = xgpu_vulkan_image_description(src_base);
		mdesc = xgpu_vulkan_image_description(src_multi);
		if (!bdesc || !mdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
			bdesc->width != pd->width / 2u || bdesc->height != pd->height / 2u ||
			mdesc->width != bdesc->width || mdesc->height != bdesc->height)
			continue;
		if (surface_synth_bake_paired_compute(synth.hunter_pipeline,
			"lt2_surface_bake_hunter.comp", "hunter_pbr_pack_rgba8",
			pd, src_base, src_multi, NULL, NULL, he))
			synth.hunter_baked_count++;
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		struct surface_human_entry *he;

		if (synth.hunter_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_HUNTER)
			continue;
		if (prof >= XGPU_ASSET_HUNTER_BAKE_COUNT)
		{
			synth.hunter_attached[mat_id] = 1u;
			continue;
		}
		he = &synth.hunter_cache[prof];
		if (he->normal_map && he->orm_map && he->norm_slot && he->orm_slot)
		{
			xgpu_vulkan_lt2_materials_attach_synth(mat_id, he->norm_slot, he->orm_slot);
			synth.hunter_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.hunter_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.hunter_scan_done = 1;
		if (synth.hunter_baked_count > 0u && !synth.hunter_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u Covenant Hunter R1 PBR pairs with Toksvig mips",
				synth.hunter_baked_count);
			synth.hunter_logged = 1;
		}
	}
}

/* Covenant Weapons R1 (FAST family 31) Track 4 tiled atlas plan (4 pairs = 8 bindless slots):
 *   pair 0 "rifle"   : 2048x2048, 11 mips (stops at 2x2), 4x 1024^2 quadrants, profiles {0,1,2,3}
 *   pair 1 "pistol"  : 2048x2048, 11 mips (stops at 2x2), 4x 1024^2 quadrants, profiles {5,6,7,12(clear)}
 *   pair 2 "needler" : 4096x2048, 12 mips (stops at 2x1), 2x 2048^2 halves,    profiles {9,10}
 *   pair 3 "world"   :  512x512,   9 mips (stops at 2x2), 4x  256^2 quadrants, profiles {4,8,11(no-multi),13(clear)} */
struct surface_cov_weapons_pair_desc
{
	uint32_t width;
	uint32_t height;
	uint32_t mips;
	uint32_t sub_w;
	uint32_t sub_h;
	uint32_t expected_src;
	uint32_t cell_count;
	uint32_t cell_profiles[SURFACE_QUAD_MAX_CELLS];
	uint8_t cell_clear_only[SURFACE_QUAD_MAX_CELLS];
	uint8_t cell_require_multi[SURFACE_QUAD_MAX_CELLS];
};

static const struct surface_cov_weapons_pair_desc surface_cov_weapons_pairs[XGPU_ASSET_COV_WEAPONS_BAKE_COUNT] = {
	{ 2048u, 2048u, 11u, 1024u, 1024u, 512u, 4u,
		{ XGPU_SCENERY_COV_WEAPONS_PR_GUN, XGPU_SCENERY_COV_WEAPONS_PR_DULL,
		  XGPU_SCENERY_COV_WEAPONS_PR_LUMINOUS, XGPU_SCENERY_COV_WEAPONS_PR_AMBER },
		{ 0u, 0u, 0u, 0u }, { 1u, 1u, 1u, 1u } },
	{ 2048u, 2048u, 11u, 1024u, 1024u, 512u, 4u,
		{ XGPU_SCENERY_COV_WEAPONS_PP_SHINEY, XGPU_SCENERY_COV_WEAPONS_PP_DULL,
		  XGPU_SCENERY_COV_WEAPONS_PP_LUMINOUS, XGPU_SCENERY_COV_WEAPONS_CLEAR_PISTOL },
		{ 0u, 0u, 0u, 1u }, { 1u, 1u, 1u, 0u } },
	{ 4096u, 2048u, 12u, 2048u, 2048u, 512u, 2u,
		{ XGPU_SCENERY_COV_WEAPONS_ND_GUN, XGPU_SCENERY_COV_WEAPONS_ND_DULL,
		  UINT32_MAX, UINT32_MAX },
		{ 0u, 0u, 1u, 1u }, { 1u, 1u, 0u, 0u } },
	{  512u,  512u,  9u,  256u,  256u, 128u, 4u,
		{ XGPU_SCENERY_COV_WEAPONS_PR_LOD, XGPU_SCENERY_COV_WEAPONS_PP_LOD,
		  XGPU_SCENERY_COV_WEAPONS_ND_LOD, XGPU_SCENERY_COV_WEAPONS_CLEAR_WORLD },
		{ 0u, 0u, 0u, 1u }, { 1u, 1u, 0u, 0u } },
};

static int surface_cov_weapons_profile_to_cell(uint32_t prof, uint32_t *out_cell)
{
	uint32_t p, c;

	if (prof > XGPU_SCENERY_COV_WEAPONS_ND_LOD)
		return -1;
	for (p = 0u; p < XGPU_ASSET_COV_WEAPONS_BAKE_COUNT; p++)
	{
		for (c = 0u; c < surface_cov_weapons_pairs[p].cell_count; c++)
		{
			if (!surface_cov_weapons_pairs[p].cell_clear_only[c] &&
				surface_cov_weapons_pairs[p].cell_profiles[c] == prof)
			{
				if (out_cell)
					*out_cell = c;
				return (int)p;
			}
		}
	}
	return -1;
}

static int surface_synth_bake_quad_compute(
	VkPipeline pipeline, const char *kernel_name, const char *pack_tag,
	const struct surface_cov_weapons_pair_desc *pd,
	struct xgpu_vulkan_image *const *cell_base, struct xgpu_vulkan_image *const *cell_multi,
	const uint8_t *cell_valid, struct surface_human_entry *out_entry)
{
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *normal_img = NULL, *orm_img = NULL;
	struct xgpu_vulkan_image *dummy_img = NULL;
	VkImageView nview = VK_NULL_HANDLE, oview = VK_NULL_HANDLE;
	VkImageView views[2];
	VkDescriptorPoolSize psizes[2];
	VkDescriptorPoolCreateInfo pinfo;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkDescriptorSetLayout layouts[SURFACE_QUAD_MAX_CELLS];
	VkDescriptorSet sets[SURFACE_QUAD_MAX_CELLS];
	VkDescriptorSetAllocateInfo ainfo;
	struct xgpu_vulkan_image *reads[SURFACE_QUAD_MAX_CELLS * 2u];
	uint32_t read_count = 0u, c, i;
	struct xgpu_vulkan_image *writtens[2];
	VkCommandBuffer cmd;
	uint16_t norm_slot, orm_slot;

	if (!pd || !out_entry || !surface_synth_ready() ||
		!surface_synth_compute_ready() || pipeline == VK_NULL_HANDLE ||
		pd->cell_count == 0u || pd->cell_count > SURFACE_QUAD_MAX_CELLS)
		return 0;
	for (c = 0u; c < pd->cell_count; c++)
	{
		if (cell_valid[c] && cell_base[c])
		{
			dummy_img = cell_base[c];
			break;
		}
	}
	if (!dummy_img)
		return 0;

	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.format = XGPU_VULKAN_FORMAT_RGBA16F;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	idesc.width = pd->width;
	idesc.height = pd->height;
	idesc.depth_or_layers = 1u;
	idesc.levels = pd->mips;
	normal_img = xgpu_vulkan_image_create(&idesc);
	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	orm_img = normal_img ? xgpu_vulkan_image_create(&idesc) : NULL;
	if (!normal_img || !orm_img ||
		!xgpu_vulkan_image_storage(normal_img) || !xgpu_vulkan_image_storage(orm_img))
		goto fail;

	nview = synth_make_mip_view(normal_img, 0u);
	oview = synth_make_mip_view(orm_img, 0u);
	if (nview == VK_NULL_HANDLE || oview == VK_NULL_HANDLE)
		goto fail;

	memset(psizes, 0, sizeof(psizes));
	psizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	psizes[0].descriptorCount = 2u * pd->cell_count;
	psizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	psizes[1].descriptorCount = 2u * pd->cell_count;
	memset(&pinfo, 0, sizeof(pinfo));
	pinfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pinfo.maxSets = pd->cell_count;
	pinfo.poolSizeCount = 2u;
	pinfo.pPoolSizes = psizes;
	if (synth.vkCreateDescriptorPool(synth.vk_device, &pinfo, NULL, &pool) != VK_SUCCESS)
		goto fail;

	for (c = 0u; c < pd->cell_count; c++)
		layouts[c] = synth.human_set_layout;
	memset(&ainfo, 0, sizeof(ainfo));
	ainfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	ainfo.descriptorPool = pool;
	ainfo.descriptorSetCount = pd->cell_count;
	ainfo.pSetLayouts = layouts;
	if (synth.vkAllocateDescriptorSets(synth.vk_device, &ainfo, sets) != VK_SUCCESS)
		goto fail;

	for (c = 0u; c < pd->cell_count; c++)
	{
		struct xgpu_vulkan_image *sb = (cell_valid[c] && cell_base[c]) ? cell_base[c] : dummy_img;
		struct xgpu_vulkan_image *sm = (cell_valid[c] && cell_multi[c]) ? cell_multi[c] : sb;
		VkDescriptorImageInfo di[4];
		VkWriteDescriptorSet writes[4];
		uint32_t k;

		memset(di, 0, sizeof(di));
		di[0].imageView = nview;
		di[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		di[1].imageView = oview;
		di[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		di[2].sampler = synth.mask_sampler;
		di[2].imageView = xgpu_vulkan_image_view(sb);
		di[2].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		di[3].sampler = synth.mask_sampler;
		di[3].imageView = xgpu_vulkan_image_view(sm);
		di[3].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		if (di[2].imageView == VK_NULL_HANDLE || di[3].imageView == VK_NULL_HANDLE)
			goto fail;
		memset(writes, 0, sizeof(writes));
		for (k = 0u; k < 4u; k++)
		{
			writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			writes[k].dstSet = sets[c];
			writes[k].dstBinding = k;
			writes[k].descriptorCount = 1u;
			writes[k].descriptorType = (k < 2u) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
				VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			writes[k].pImageInfo = &di[k];
		}
		synth.vkUpdateDescriptorSets(synth.vk_device, 4u, writes, 0u, NULL);

		if (cell_valid[c] && cell_base[c])
		{
			int seen = 0;

			for (i = 0u; i < read_count; i++)
				if (reads[i] == cell_base[c]) seen = 1;
			if (!seen && read_count < SURFACE_QUAD_MAX_CELLS * 2u)
				reads[read_count++] = cell_base[c];
		}
		if (cell_valid[c] && cell_multi[c])
		{
			int seen = 0;

			for (i = 0u; i < read_count; i++)
				if (reads[i] == cell_multi[c]) seen = 1;
			if (!seen && read_count < SURFACE_QUAD_MAX_CELLS * 2u)
				reads[read_count++] = cell_multi[c];
		}
	}

	writtens[0] = normal_img;
	writtens[1] = orm_img;
	xgpu_vulkan_outside_kernel(kernel_name);
	cmd = xgpu_vulkan_outside_begin(reads, read_count, writtens, 2u);
	xgpu_vulkan_outside_kernel(NULL);
	synth.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);

	for (c = 0u; c < pd->cell_count; c++)
	{
		uint32_t params[4];

		params[0] = pd->sub_w;
		params[1] = pd->sub_h;
		params[2] = pd->cell_profiles[c];
		params[3] = (!pd->cell_clear_only[c] && cell_valid[c]) ? 1u : 0u;
		synth.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
			synth.human_pipe_layout, 0u, 1u, &sets[c], 0u, NULL);
		synth.vkCmdPushConstants(cmd, synth.human_pipe_layout,
			VK_SHADER_STAGE_COMPUTE_BIT, 0u, (uint32_t)sizeof(params), params);
		synth.vkCmdDispatch(cmd, (params[0] + 7u) / 8u, (params[1] + 7u) / 8u, 1u);
	}
	xgpu_vulkan_outside_end(cmd);

	views[0] = nview;
	views[1] = oview;
	synth_retire_push(pool, VK_NULL_HANDLE, views, 2u, xgpu_vulkan_serial());
	pool = VK_NULL_HANDLE;
	nview = VK_NULL_HANDLE;
	oview = VK_NULL_HANDLE;

	surface_synth_generate_mips(normal_img, orm_img);
	surface_synth_repack_pair(&normal_img, &orm_img, pack_tag);

	norm_slot = xgpu_vulkan_rt_register_host_image(normal_img, XGPU_VULKAN_RT_HOST_TEX_NORMAL);
	orm_slot = norm_slot ? xgpu_vulkan_rt_register_host_image(orm_img, XGPU_VULKAN_RT_HOST_TEX_MASK) : 0u;
	if (!norm_slot || !orm_slot)
	{
		if (norm_slot)
			xgpu_vulkan_rt_unregister_host_image(normal_img);
		if (orm_slot)
			xgpu_vulkan_rt_unregister_host_image(orm_img);
		xgpu_vulkan_image_destroy(normal_img);
		xgpu_vulkan_image_destroy(orm_img);
		return 0;
	}

	out_entry->normal_map = normal_img;
	out_entry->orm_map = orm_img;
	out_entry->norm_slot = norm_slot;
	out_entry->orm_slot = orm_slot;
	return 1;

fail:
	if (pool != VK_NULL_HANDLE)
		synth.vkDestroyDescriptorPool(synth.vk_device, pool, NULL);
	if (nview != VK_NULL_HANDLE)
		synth.vkDestroyImageView(synth.vk_device, nview, NULL);
	if (oview != VK_NULL_HANDLE)
		synth.vkDestroyImageView(synth.vk_device, oview, NULL);
	if (normal_img)
		xgpu_vulkan_image_destroy(normal_img);
	if (orm_img)
		xgpu_vulkan_image_destroy(orm_img);
	return 0;
}

static int surface_synth_bake_cov_weapons_pair(uint32_t pair_idx,
	struct xgpu_vulkan_image *cell_base[4], struct xgpu_vulkan_image *cell_multi[4],
	const uint8_t cell_valid[4], struct surface_human_entry *out_entry)
{
	if (pair_idx >= XGPU_ASSET_COV_WEAPONS_BAKE_COUNT)
		return 0;
	return surface_synth_bake_quad_compute(synth.cov_weapons_pipeline,
		"lt2_surface_bake_cov_weapons.comp", "cov_weapons_pbr_pack_rgba8",
		&surface_cov_weapons_pairs[pair_idx], cell_base, cell_multi, cell_valid, out_entry);
}

static void surface_synth_bake_cov_weapons_frame(void)
{
	uint32_t gen, mat_id, pair_idx;
	int pending = 0;
	int pair_present[XGPU_ASSET_COV_WEAPONS_BAKE_COUNT][4];
	uint32_t pair_mat[XGPU_ASSET_COV_WEAPONS_BAKE_COUNT][4];

	if (!surface_synth_enabled() || !surface_synth_cov_weapons_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.cov_weapons_scenery_gen)
	{
		synth.cov_weapons_scenery_gen = gen;
		synth.cov_weapons_scan_done = 0;
		synth.cov_weapons_retry_frames = 0u;
		memset(synth.cov_weapons_attached, 0, sizeof(synth.cov_weapons_attached));
		memset(synth.cov_weapons_claimed, 0, sizeof(synth.cov_weapons_claimed));
	}
	if (synth.cov_weapons_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.cov_weapons_pipeline == VK_NULL_HANDLE)
		return;

	memset(pair_present, 0, sizeof(pair_present));
	memset(pair_mat, 0, sizeof(pair_mat));
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, cell = 0u;
		int p;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_COV_WEAPONS)
			continue;
		p = surface_cov_weapons_profile_to_cell(prof, &cell);
		if (p < 0 || p >= (int)XGPU_ASSET_COV_WEAPONS_BAKE_COUNT || cell >= 4u)
			continue;
		if (!pair_present[p][cell])
		{
			pair_present[p][cell] = 1;
			pair_mat[p][cell] = mat_id;
		}
	}

	for (pair_idx = 0u; pair_idx < XGPU_ASSET_COV_WEAPONS_BAKE_COUNT; pair_idx++)
	{
		const struct surface_cov_weapons_pair_desc *pd = &surface_cov_weapons_pairs[pair_idx];
		struct surface_human_entry *cw = &synth.cov_weapons_cache[pair_idx];
		struct xgpu_vulkan_image *base[4] = { NULL, NULL, NULL, NULL };
		struct xgpu_vulkan_image *multi[4] = { NULL, NULL, NULL, NULL };
		uint8_t valid[4] = { 0u, 0u, 0u, 0u };
		uint32_t c;
		int any_present = 0, waiting = 0, any_ready = 0;

		for (c = 0u; c < pd->cell_count; c++)
			if (!pd->cell_clear_only[c] && pair_present[pair_idx][c])
				any_present = 1;
		if (!any_present)
			continue;
		if (cw->normal_map && cw->orm_map && cw->norm_slot && cw->orm_slot)
			continue;

		for (c = 0u; c < pd->cell_count; c++)
		{
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (pd->cell_clear_only[c] || !pair_present[pair_idx][c])
				continue;
			xgpu_vulkan_rt_textures_find_material(pair_mat[pair_idx][c]);
			src_b = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 0u);
			src_m = pd->cell_require_multi[c] ? xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 2u) : NULL;
			if (!src_b || (pd->cell_require_multi[c] && !src_m))
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			if (!bdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != pd->expected_src || bdesc->height != pd->expected_src)
				continue;
			if (pd->cell_require_multi[c])
			{
				mdesc = xgpu_vulkan_image_description(src_m);
				if (!mdesc || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
					mdesc->width != pd->expected_src || mdesc->height != pd->expected_src)
					continue;
			}
			base[c] = src_b;
			multi[c] = src_m;
			valid[c] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.cov_weapons_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
		{
			pending = 1;
			continue;
		}
		if (any_ready && surface_synth_bake_cov_weapons_pair(pair_idx, base, multi, valid, cw))
		{
			memcpy(synth.cov_weapons_cell_valid[pair_idx], valid, sizeof(valid));
			synth.cov_weapons_baked_count++;
		}
	}

	/* Atomically publish views, slots, and family 31 together only for verified baked cells. */
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, cell = 0u;
		int p;
		struct surface_human_entry *cw;

		if (synth.cov_weapons_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_COV_WEAPONS)
			continue;
		p = surface_cov_weapons_profile_to_cell(prof, &cell);
		if (p < 0 || p >= (int)XGPU_ASSET_COV_WEAPONS_BAKE_COUNT || cell >= 4u)
		{
			synth.cov_weapons_attached[mat_id] = 1u;
			continue;
		}
		cw = &synth.cov_weapons_cache[p];
		if (cw->normal_map && cw->orm_map && cw->norm_slot && cw->orm_slot &&
			synth.cov_weapons_cell_valid[p][cell])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, cw->norm_slot, cw->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_COV_WEAPONS);
			synth.cov_weapons_claimed[mat_id] = 1u;
			synth.cov_weapons_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.cov_weapons_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.cov_weapons_scan_done = 1;
		if (synth.cov_weapons_baked_count > 0u && !synth.cov_weapons_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u Covenant Weapons R1 tiled PBR atlases with Toksvig mips",
				synth.cov_weapons_baked_count);
			synth.cov_weapons_logged = 1;
		}
	}
}

/* MA5B Assault Rifle R1 (FAST family 32) Track 4 paired atlas plan (2 pairs = 4 bindless slots):
 *   pair 0 "body"  : 4096x2048, 12 mips (stops at 2x1), left = gun (512^2), right = grip (512^2)
 *   pair 1 "panel" : 2048x1024, 11 mips (stops at 2x1), left = display (256^2), right = ar lod (128x64) */
static const struct surface_elite_pair_desc surface_fp_ar_pairs[XGPU_ASSET_FP_AR_BAKE_COUNT] = {
	{ 4096u, 2048u, 12u, 2048u, 2048u, XGPU_SCENERY_FP_AR_GUN,     XGPU_SCENERY_FP_AR_GRIP },
	{ 2048u, 1024u, 11u, 1024u, 1024u, XGPU_SCENERY_FP_AR_DISPLAY, XGPU_SCENERY_FP_AR_LOD  },
};

static int surface_fp_ar_profile_to_pair(uint32_t prof, int *out_side, uint32_t *out_src_w, uint32_t *out_src_h)
{
	switch (prof)
	{
	case XGPU_SCENERY_FP_AR_GUN:
		if (out_side) *out_side = 0;
		if (out_src_w) *out_src_w = 512u;
		if (out_src_h) *out_src_h = 512u;
		return 0;
	case XGPU_SCENERY_FP_AR_GRIP:
		if (out_side) *out_side = 1;
		if (out_src_w) *out_src_w = 512u;
		if (out_src_h) *out_src_h = 512u;
		return 0;
	case XGPU_SCENERY_FP_AR_DISPLAY:
		if (out_side) *out_side = 0;
		if (out_src_w) *out_src_w = 256u;
		if (out_src_h) *out_src_h = 256u;
		return 1;
	case XGPU_SCENERY_FP_AR_LOD:
		if (out_side) *out_side = 1;
		if (out_src_w) *out_src_w = 128u;
		if (out_src_h) *out_src_h = 64u;
		return 1;
	default:
		return -1;
	}
}

static void surface_synth_bake_fp_ar_frame(void)
{
	uint32_t gen, mat_id, pair_idx;
	int pending = 0;
	int pair_present[XGPU_ASSET_FP_AR_BAKE_COUNT][2];
	uint32_t pair_mat[XGPU_ASSET_FP_AR_BAKE_COUNT][2];

	if (!surface_synth_enabled() || !surface_synth_fp_ar_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.fp_ar_scenery_gen)
	{
		synth.fp_ar_scenery_gen = gen;
		synth.fp_ar_scan_done = 0;
		synth.fp_ar_retry_frames = 0u;
		memset(synth.fp_ar_attached, 0, sizeof(synth.fp_ar_attached));
		memset(synth.fp_ar_claimed, 0, sizeof(synth.fp_ar_claimed));
	}
	if (synth.fp_ar_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.fp_ar_pipeline == VK_NULL_HANDLE)
		return;

	memset(pair_present, 0, sizeof(pair_present));
	memset(pair_mat, 0, sizeof(pair_mat));
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		int side = 0, p;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_FP_AR)
			continue;
		p = surface_fp_ar_profile_to_pair(prof, &side, NULL, NULL);
		if (p < 0 || p >= (int)XGPU_ASSET_FP_AR_BAKE_COUNT)
			continue;
		if (!pair_present[p][side])
		{
			pair_present[p][side] = 1;
			pair_mat[p][side] = mat_id;
		}
	}

	for (pair_idx = 0u; pair_idx < XGPU_ASSET_FP_AR_BAKE_COUNT; pair_idx++)
	{
		const struct surface_elite_pair_desc *pd = &surface_fp_ar_pairs[pair_idx];
		struct surface_human_entry *ae = &synth.fp_ar_cache[pair_idx];
		struct xgpu_vulkan_image *base[2] = { NULL, NULL };
		struct xgpu_vulkan_image *multi[2] = { NULL, NULL };
		uint8_t valid[2] = { 0u, 0u };
		int side, waiting = 0, any_ready = 0;

		if (!pair_present[pair_idx][0] && !pair_present[pair_idx][1])
			continue;
		if (ae->normal_map && ae->orm_map && ae->norm_slot && ae->orm_slot)
			continue;

		for (side = 0; side < 2; side++)
		{
			uint32_t prof = (side == 0) ? pd->prof_left : pd->prof_right;
			uint32_t req_w = 0u, req_h = 0u;
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (!pair_present[pair_idx][side])
				continue;
			(void)surface_fp_ar_profile_to_pair(prof, NULL, &req_w, &req_h);
			xgpu_vulkan_rt_textures_find_material(pair_mat[pair_idx][side]);
			src_b = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][side], 0u);
			src_m = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][side], 2u);
			if (!src_b || !src_m)
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			mdesc = xgpu_vulkan_image_description(src_m);
			if (!bdesc || !mdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != req_w || bdesc->height != req_h ||
				mdesc->width != req_w || mdesc->height != req_h)
				continue;
			base[side] = src_b;
			multi[side] = src_m;
			valid[side] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.fp_ar_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
		{
			pending = 1;
			continue;
		}
		if (any_ready && surface_synth_bake_paired_compute(synth.fp_ar_pipeline,
			"lt2_surface_bake_fp_ar.comp", "fp_ar_pbr_pack_rgba8",
			pd, base[0], multi[0], base[1], multi[1], ae))
		{
			synth.fp_ar_cell_valid[pair_idx][0] = valid[0];
			synth.fp_ar_cell_valid[pair_idx][1] = valid[1];
			synth.fp_ar_baked_count++;
		}
	}

	/* Atomically publish views, slots, and family 32 together only for verified baked cells. */
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		int side = 0, p;
		struct surface_human_entry *ae;

		if (synth.fp_ar_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_FP_AR)
			continue;
		p = surface_fp_ar_profile_to_pair(prof, &side, NULL, NULL);
		if (p < 0 || p >= (int)XGPU_ASSET_FP_AR_BAKE_COUNT)
		{
			synth.fp_ar_attached[mat_id] = 1u;
			continue;
		}
		ae = &synth.fp_ar_cache[p];
		if (ae->normal_map && ae->orm_map && ae->norm_slot && ae->orm_slot &&
			synth.fp_ar_cell_valid[p][side])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, ae->norm_slot, ae->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_FP_AR);
			synth.fp_ar_claimed[mat_id] = 1u;
			synth.fp_ar_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.fp_ar_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.fp_ar_scan_done = 1;
		if (synth.fp_ar_baked_count > 0u && !synth.fp_ar_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u MA5B Assault Rifle R1 paired PBR atlases with Toksvig mips",
				synth.fp_ar_baked_count);
			synth.fp_ar_logged = 1;
		}
	}
}

/* Forerunner Constructs R1 (FAST family 33) Track 4 paired atlas (1 pair = 2 bindless slots):
 *   1024x512, 10 mips (stops at 2x1), left = Monitor (512^2 base, 256^2 multi), right = Sentinel (512^2 base, 256^2 multi). */
static const struct surface_elite_pair_desc surface_forerunner_pair = {
	1024u, 512u, 10u, 512u, 512u, XGPU_SCENERY_FORERUNNER_MONITOR, XGPU_SCENERY_FORERUNNER_SENTINEL
};

static void surface_synth_bake_forerunner_frame(void)
{
	uint32_t gen, mat_id;
	int pending = 0;
	int side_present[2] = { 0, 0 };
	uint32_t side_mat[2] = { 0u, 0u };
	struct surface_human_entry *fe = &synth.forerunner_cache;

	if (!surface_synth_enabled() || !surface_synth_forerunner_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.forerunner_scenery_gen)
	{
		synth.forerunner_scenery_gen = gen;
		synth.forerunner_scan_done = 0;
		synth.forerunner_retry_frames = 0u;
		memset(synth.forerunner_attached, 0, sizeof(synth.forerunner_attached));
	}
	if (synth.forerunner_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.forerunner_pipeline == VK_NULL_HANDLE)
		return;

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_FORERUNNER)
			continue;
		if (prof > XGPU_SCENERY_FORERUNNER_SENTINEL)
			continue;
		if (!side_present[prof])
		{
			side_present[prof] = 1;
			side_mat[prof] = mat_id;
		}
	}

	if ((side_present[0] || side_present[1]) &&
		!(fe->normal_map && fe->orm_map && fe->norm_slot && fe->orm_slot))
	{
		struct xgpu_vulkan_image *base[2] = { NULL, NULL };
		struct xgpu_vulkan_image *multi[2] = { NULL, NULL };
		uint8_t valid[2] = { 0u, 0u };
		int side, waiting = 0, any_ready = 0;

		for (side = 0; side < 2; side++)
		{
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (!side_present[side])
				continue;
			xgpu_vulkan_rt_textures_find_material(side_mat[side]);
			src_b = xgpu_vulkan_rt_material_map(side_mat[side], 0u);
			src_m = xgpu_vulkan_rt_material_map(side_mat[side], 2u);
			if (!src_b || !src_m)
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			mdesc = xgpu_vulkan_image_description(src_m);
			if (!bdesc || !mdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != 512u || bdesc->height != 512u ||
				mdesc->width != 256u || mdesc->height != 256u)
				continue;
			base[side] = src_b;
			multi[side] = src_m;
			valid[side] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.forerunner_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
			pending = 1;
		else if (any_ready && surface_synth_bake_paired_compute(synth.forerunner_pipeline,
			"lt2_surface_bake_forerunner.comp", "forerunner_pbr_pack_rgba8",
			&surface_forerunner_pair, base[0], multi[0], base[1], multi[1], fe))
		{
			synth.forerunner_cell_valid[0] = valid[0];
			synth.forerunner_cell_valid[1] = valid[1];
		}
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;

		if (synth.forerunner_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_FORERUNNER)
			continue;
		if (prof > XGPU_SCENERY_FORERUNNER_SENTINEL)
		{
			synth.forerunner_attached[mat_id] = 1u;
			continue;
		}
		if (fe->normal_map && fe->orm_map && fe->norm_slot && fe->orm_slot &&
			synth.forerunner_cell_valid[prof])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, fe->norm_slot, fe->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_FORERUNNER);
			synth.forerunner_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.forerunner_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.forerunner_scan_done = 1;
		if (fe->normal_map && !synth.forerunner_logged)
		{
			host_logf(HOST_LOG_INFO,
				"surface_synth: baked Forerunner Constructs R1 1024x512 paired PBR atlas with 10 Toksvig mips");
			synth.forerunner_logged = 1;
		}
	}
}

/* Remaining Flood Forms R1 (FAST family 34) Track 4 paired atlas plan (2 pairs = 4 bindless slots):
 *   pair 0 "large" : 1024x512, 10 mips (2x1), left = Carrier (512/256), right = Keyes (512/512, D20 only)
 *   pair 1 "small" :  512x256,  9 mips (2x1), left = Infection (256/128), right = Tentacles (128/no-multi) */
static const struct surface_elite_pair_desc surface_flood_forms_pairs[XGPU_ASSET_FLOOD_FORMS_BAKE_COUNT] = {
	{ 1024u, 512u, 10u, 512u, 512u, XGPU_SCENERY_FLOOD_FORMS_CARRIER,   XGPU_SCENERY_FLOOD_FORMS_CAPTAIN   },
	{  512u, 256u,  9u, 256u, 256u, XGPU_SCENERY_FLOOD_FORMS_INFECTION, XGPU_SCENERY_FLOOD_FORMS_TENTACLES },
};

static int surface_flood_forms_profile_info(uint32_t prof, int *out_side, uint32_t *out_base, uint32_t *out_multi)
{
	switch (prof)
	{
	case XGPU_SCENERY_FLOOD_FORMS_CARRIER:
		if (out_side) *out_side = 0;
		if (out_base) *out_base = 512u;
		if (out_multi) *out_multi = 256u;
		return 0;
	case XGPU_SCENERY_FLOOD_FORMS_CAPTAIN:
		if (out_side) *out_side = 1;
		if (out_base) *out_base = 512u;
		if (out_multi) *out_multi = 512u;
		return 0;
	case XGPU_SCENERY_FLOOD_FORMS_INFECTION:
		if (out_side) *out_side = 0;
		if (out_base) *out_base = 256u;
		if (out_multi) *out_multi = 128u;
		return 1;
	case XGPU_SCENERY_FLOOD_FORMS_TENTACLES:
		if (out_side) *out_side = 1;
		if (out_base) *out_base = 128u;
		if (out_multi) *out_multi = 0u;
		return 1;
	default:
		return -1;
	}
}

static void surface_synth_bake_flood_forms_frame(void)
{
	uint32_t gen, mat_id, pair_idx;
	int pending = 0;
	int pair_present[XGPU_ASSET_FLOOD_FORMS_BAKE_COUNT][2];
	uint32_t pair_mat[XGPU_ASSET_FLOOD_FORMS_BAKE_COUNT][2];

	if (!surface_synth_enabled() || !surface_synth_flood_forms_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.flood_forms_scenery_gen)
	{
		synth.flood_forms_scenery_gen = gen;
		synth.flood_forms_scan_done = 0;
		synth.flood_forms_retry_frames = 0u;
		memset(synth.flood_forms_attached, 0, sizeof(synth.flood_forms_attached));
	}
	if (synth.flood_forms_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.flood_forms_pipeline == VK_NULL_HANDLE)
		return;

	memset(pair_present, 0, sizeof(pair_present));
	memset(pair_mat, 0, sizeof(pair_mat));
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		int side = 0, p;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_FLOOD_FORMS)
			continue;
		p = surface_flood_forms_profile_info(prof, &side, NULL, NULL);
		if (p < 0 || p >= (int)XGPU_ASSET_FLOOD_FORMS_BAKE_COUNT)
			continue;
		if (!pair_present[p][side])
		{
			pair_present[p][side] = 1;
			pair_mat[p][side] = mat_id;
		}
	}

	for (pair_idx = 0u; pair_idx < XGPU_ASSET_FLOOD_FORMS_BAKE_COUNT; pair_idx++)
	{
		const struct surface_elite_pair_desc *pd = &surface_flood_forms_pairs[pair_idx];
		struct surface_human_entry *ffe = &synth.flood_forms_cache[pair_idx];
		struct xgpu_vulkan_image *base[2] = { NULL, NULL };
		struct xgpu_vulkan_image *multi[2] = { NULL, NULL };
		uint8_t valid[2] = { 0u, 0u };
		int side, waiting = 0, any_ready = 0;

		if (!pair_present[pair_idx][0] && !pair_present[pair_idx][1])
			continue;
		if (ffe->normal_map && ffe->orm_map && ffe->norm_slot && ffe->orm_slot)
			continue;

		for (side = 0; side < 2; side++)
		{
			uint32_t prof = (side == 0) ? pd->prof_left : pd->prof_right;
			uint32_t req_b = 0u, req_m = 0u;
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (!pair_present[pair_idx][side])
				continue;
			(void)surface_flood_forms_profile_info(prof, NULL, &req_b, &req_m);
			xgpu_vulkan_rt_textures_find_material(pair_mat[pair_idx][side]);
			src_b = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][side], 0u);
			src_m = (req_m > 0u) ? xgpu_vulkan_rt_material_map(pair_mat[pair_idx][side], 2u) : NULL;
			if (!src_b || (req_m > 0u && !src_m))
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			if (!bdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != req_b || bdesc->height != req_b)
				continue;
			if (req_m > 0u)
			{
				mdesc = xgpu_vulkan_image_description(src_m);
				if (!mdesc || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
					mdesc->width != req_m || mdesc->height != req_m)
					continue;
			}
			base[side] = src_b;
			multi[side] = src_m;
			valid[side] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.flood_forms_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
		{
			pending = 1;
			continue;
		}
		if (any_ready && surface_synth_bake_paired_compute_ex(synth.flood_forms_pipeline,
			"lt2_surface_bake_flood_forms.comp", "flood_forms_pbr_pack_rgba8",
			pd, base[0], multi[0], base[1], multi[1], 0, ffe))
		{
			synth.flood_forms_cell_valid[pair_idx][0] = valid[0];
			synth.flood_forms_cell_valid[pair_idx][1] = valid[1];
			synth.flood_forms_baked_count++;
		}
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		int side = 0, p;
		struct surface_human_entry *ffe;

		if (synth.flood_forms_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_FLOOD_FORMS)
			continue;
		p = surface_flood_forms_profile_info(prof, &side, NULL, NULL);
		if (p < 0 || p >= (int)XGPU_ASSET_FLOOD_FORMS_BAKE_COUNT)
		{
			synth.flood_forms_attached[mat_id] = 1u;
			continue;
		}
		ffe = &synth.flood_forms_cache[p];
		if (ffe->normal_map && ffe->orm_map && ffe->norm_slot && ffe->orm_slot &&
			synth.flood_forms_cell_valid[p][side])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, ffe->norm_slot, ffe->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_FLOOD_FORMS);
			synth.flood_forms_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.flood_forms_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.flood_forms_scan_done = 1;
		if (synth.flood_forms_baked_count > 0u && !synth.flood_forms_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u Flood Remaining Forms R1 paired PBR atlases with Toksvig mips",
				synth.flood_forms_baked_count);
			synth.flood_forms_logged = 1;
		}
	}
}

/* Wave 6A: Captain Jacob Keyes R1 (FAST 35) 1024x1024 2x2 atlas (1 pair = 2 slots, 10 mips -> 2x2). */
static const struct surface_cov_weapons_pair_desc surface_captain_pair = {
	1024u, 1024u, 10u, 512u, 512u, 0u, 4u,
	{ XGPU_SCENERY_CAPTAIN_BODY, XGPU_SCENERY_CAPTAIN_HEAD,
	  XGPU_SCENERY_CAPTAIN_EYES, XGPU_SCENERY_CAPTAIN_PATCHES },
	{ 0u, 0u, 0u, 0u }, { 1u, 0u, 1u, 0u }
};

static void surface_synth_bake_captain_frame(void)
{
	static const uint32_t req_bw[4] = { 512u, 256u, 64u, 128u };
	static const uint32_t req_bh[4] = { 256u, 256u, 64u, 128u };
	static const uint32_t req_mw[4] = { 256u,   0u, 32u,   0u };
	static const uint32_t req_mh[4] = { 128u,   0u, 32u,   0u };
	uint32_t gen, mat_id, c;
	int pending = 0, any_present = 0;
	int cell_present[4] = { 0, 0, 0, 0 };
	uint32_t cell_mat[4] = { 0u, 0u, 0u, 0u };
	struct surface_human_entry *ce = &synth.captain_cache;

	if (!surface_synth_enabled() || !surface_synth_captain_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.captain_scenery_gen)
	{
		synth.captain_scenery_gen = gen;
		synth.captain_scan_done = 0;
		synth.captain_retry_frames = 0u;
		memset(synth.captain_attached, 0, sizeof(synth.captain_attached));
	}
	if (synth.captain_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.captain_pipeline == VK_NULL_HANDLE)
		return;

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_CAPTAIN || prof >= 4u)
			continue;
		if (!cell_present[prof])
		{
			cell_present[prof] = 1;
			cell_mat[prof] = mat_id;
			any_present = 1;
		}
	}

	if (any_present && !(ce->normal_map && ce->orm_map && ce->norm_slot && ce->orm_slot))
	{
		struct xgpu_vulkan_image *base[4] = { NULL, NULL, NULL, NULL };
		struct xgpu_vulkan_image *multi[4] = { NULL, NULL, NULL, NULL };
		uint8_t valid[4] = { 0u, 0u, 0u, 0u };
		int waiting = 0, any_ready = 0;

		for (c = 0u; c < 4u; c++)
		{
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (!cell_present[c])
				continue;
			xgpu_vulkan_rt_textures_find_material(cell_mat[c]);
			src_b = xgpu_vulkan_rt_material_map(cell_mat[c], 0u);
			src_m = (req_mw[c] > 0u) ? xgpu_vulkan_rt_material_map(cell_mat[c], 2u) : NULL;
			if (!src_b || (req_mw[c] > 0u && !src_m))
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			if (!bdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != req_bw[c] || bdesc->height != req_bh[c])
				continue;
			if (req_mw[c] > 0u)
			{
				mdesc = xgpu_vulkan_image_description(src_m);
				if (!mdesc || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
					mdesc->width != req_mw[c] || mdesc->height != req_mh[c])
					continue;
			}
			base[c] = src_b;
			multi[c] = src_m;
			valid[c] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.captain_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
			pending = 1;
		else if (any_ready && surface_synth_bake_quad_compute(synth.captain_pipeline,
			"lt2_surface_bake_captain.comp", "captain_pbr_pack_rgba8",
			&surface_captain_pair, base, multi, valid, ce))
			memcpy(synth.captain_cell_valid, valid, sizeof(valid));
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;

		if (synth.captain_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_CAPTAIN || prof >= 4u)
			continue;
		if (ce->normal_map && ce->orm_map && ce->norm_slot && ce->orm_slot &&
			synth.captain_cell_valid[prof])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, ce->norm_slot, ce->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_CAPTAIN);
			synth.captain_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.captain_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.captain_scan_done = 1;
		if (ce->normal_map && !synth.captain_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked Captain Keyes R1 1024x1024 2x2 PBR atlas with 10 Toksvig mips");
			synth.captain_logged = 1;
		}
	}
}

/* Wave 6B: Bumblebee Lifepod R1 (family 22) 2x 1024x1024 2x2 atlases (2 pairs = 4 slots, 10 mips -> 2x2). */
static const struct surface_cov_weapons_pair_desc surface_bumblebee_pairs[XGPU_ASSET_BUMBLEBEE_BAKE_COUNT] = {
	{ 1024u, 1024u, 10u, 512u, 512u, 512u, 4u,
		{ XGPU_SCENERY_BUMBLEBEE_HULL, XGPU_SCENERY_BUMBLEBEE_HULL_LOD,
		  XGPU_SCENERY_BUMBLEBEE_BURN, XGPU_SCENERY_BUMBLEBEE_CRASHED },
		{ 0u, 0u, 0u, 0u }, { 1u, 1u, 1u, 1u } },
	{ 1024u, 1024u, 10u, 512u, 512u, 512u, 4u,
		{ XGPU_SCENERY_BUMBLEBEE_INT_METAL, XGPU_SCENERY_BUMBLEBEE_INT_SEATS,
		  XGPU_SCENERY_BUMBLEBEE_INT_VINYL, XGPU_SCENERY_BUMBLEBEE_CLEAR },
		{ 0u, 0u, 0u, 1u }, { 1u, 1u, 1u, 0u } },
};

static void surface_synth_bake_bumblebee_frame(void)
{
	uint32_t gen, mat_id, pair_idx, c;
	int pending = 0;
	int pair_present[XGPU_ASSET_BUMBLEBEE_BAKE_COUNT][4];
	uint32_t pair_mat[XGPU_ASSET_BUMBLEBEE_BAKE_COUNT][4];

	if (!surface_synth_enabled() || !surface_synth_bumblebee_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.bumblebee_scenery_gen)
	{
		synth.bumblebee_scenery_gen = gen;
		synth.bumblebee_scan_done = 0;
		synth.bumblebee_retry_frames = 0u;
		memset(synth.bumblebee_attached, 0, sizeof(synth.bumblebee_attached));
	}
	if (synth.bumblebee_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.bumblebee_pipeline == VK_NULL_HANDLE)
		return;

	memset(pair_present, 0, sizeof(pair_present));
	memset(pair_mat, 0, sizeof(pair_mat));
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, p, cell;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_BUMBLEBEE || prof > 6u)
			continue;
		p = prof >> 2u;
		cell = prof & 3u;
		if (!pair_present[p][cell])
		{
			pair_present[p][cell] = 1;
			pair_mat[p][cell] = mat_id;
		}
	}

	for (pair_idx = 0u; pair_idx < XGPU_ASSET_BUMBLEBEE_BAKE_COUNT; pair_idx++)
	{
		const struct surface_cov_weapons_pair_desc *pd = &surface_bumblebee_pairs[pair_idx];
		struct surface_human_entry *be = &synth.bumblebee_cache[pair_idx];
		struct xgpu_vulkan_image *base[4] = { NULL, NULL, NULL, NULL };
		struct xgpu_vulkan_image *multi[4] = { NULL, NULL, NULL, NULL };
		uint8_t valid[4] = { 0u, 0u, 0u, 0u };
		int any_present = 0, waiting = 0, any_ready = 0;

		for (c = 0u; c < 4u; c++)
			if (!pd->cell_clear_only[c] && pair_present[pair_idx][c])
				any_present = 1;
		if (!any_present || (be->normal_map && be->orm_map && be->norm_slot && be->orm_slot))
			continue;

		for (c = 0u; c < 4u; c++)
		{
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (pd->cell_clear_only[c] || !pair_present[pair_idx][c])
				continue;
			xgpu_vulkan_rt_textures_find_material(pair_mat[pair_idx][c]);
			src_b = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 0u);
			src_m = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 2u);
			if (!src_b || !src_m)
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			mdesc = xgpu_vulkan_image_description(src_m);
			if (!bdesc || !mdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != 512u || bdesc->height != 512u ||
				mdesc->width != 256u || mdesc->height != 256u)
				continue;
			base[c] = src_b;
			multi[c] = src_m;
			valid[c] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.bumblebee_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
		{
			pending = 1;
			continue;
		}
		if (any_ready && surface_synth_bake_quad_compute(synth.bumblebee_pipeline,
			"lt2_surface_bake_lifepod.comp", "bumblebee_pbr_pack_rgba8",
			pd, base, multi, valid, be))
		{
			memcpy(synth.bumblebee_cell_valid[pair_idx], valid, sizeof(valid));
			synth.bumblebee_baked_count++;
		}
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, p, cell;
		struct surface_human_entry *be;

		if (synth.bumblebee_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_BUMBLEBEE || prof > 6u)
			continue;
		p = prof >> 2u;
		cell = prof & 3u;
		be = &synth.bumblebee_cache[p];
		if (be->normal_map && be->orm_map && be->norm_slot && be->orm_slot &&
			synth.bumblebee_cell_valid[p][cell])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, be->norm_slot, be->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_BUMBLEBEE);
			synth.bumblebee_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.bumblebee_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.bumblebee_scan_done = 1;
		if (synth.bumblebee_baked_count > 0u && !synth.bumblebee_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u Bumblebee Lifepod R1 2x2 PBR atlases with Toksvig mips",
				synth.bumblebee_baked_count);
			synth.bumblebee_logged = 1;
		}
	}
}

/* Wave 6C: Plasma Grenade & Energy Sword Handle R1 (FAST 36) 512x512 2x2 atlas (1 pair = 2 slots, 9 mips -> 2x2). */
static const struct surface_cov_weapons_pair_desc surface_cov_gear_pair = {
	512u, 512u, 9u, 256u, 256u, 0u, 4u,
	{ XGPU_SCENERY_COV_GEAR_PG_BODY, XGPU_SCENERY_COV_GEAR_PG_BUTTON,
	  XGPU_SCENERY_COV_GEAR_PG_LIGHT, XGPU_SCENERY_COV_GEAR_ES_HANDLE },
	{ 0u, 0u, 0u, 0u }, { 1u, 1u, 1u, 0u }
};

static void surface_synth_bake_cov_gear_frame(void)
{
	static const uint32_t req_b[4] = { 256u, 256u, 256u, 128u };
	static const uint32_t req_m[4] = { 256u, 256u, 256u,   0u };
	uint32_t gen, mat_id, c;
	int pending = 0, any_present = 0;
	int cell_present[4] = { 0, 0, 0, 0 };
	uint32_t cell_mat[4] = { 0u, 0u, 0u, 0u };
	struct surface_human_entry *ge = &synth.cov_gear_cache;

	if (!surface_synth_enabled() || !surface_synth_cov_gear_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.cov_gear_scenery_gen)
	{
		synth.cov_gear_scenery_gen = gen;
		synth.cov_gear_scan_done = 0;
		synth.cov_gear_retry_frames = 0u;
		memset(synth.cov_gear_attached, 0, sizeof(synth.cov_gear_attached));
	}
	if (synth.cov_gear_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.cov_gear_pipeline == VK_NULL_HANDLE)
		return;

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_COV_GEAR || prof >= 4u)
			continue;
		if (!cell_present[prof])
		{
			cell_present[prof] = 1;
			cell_mat[prof] = mat_id;
			any_present = 1;
		}
	}

	if (any_present && !(ge->normal_map && ge->orm_map && ge->norm_slot && ge->orm_slot))
	{
		struct xgpu_vulkan_image *base[4] = { NULL, NULL, NULL, NULL };
		struct xgpu_vulkan_image *multi[4] = { NULL, NULL, NULL, NULL };
		uint8_t valid[4] = { 0u, 0u, 0u, 0u };
		int waiting = 0, any_ready = 0;

		for (c = 0u; c < 4u; c++)
		{
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (!cell_present[c])
				continue;
			xgpu_vulkan_rt_textures_find_material(cell_mat[c]);
			src_b = xgpu_vulkan_rt_material_map(cell_mat[c], 0u);
			src_m = (req_m[c] > 0u) ? xgpu_vulkan_rt_material_map(cell_mat[c], 2u) : NULL;
			if (!src_b || (req_m[c] > 0u && !src_m))
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			if (!bdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != req_b[c] || bdesc->height != req_b[c])
				continue;
			if (req_m[c] > 0u)
			{
				mdesc = xgpu_vulkan_image_description(src_m);
				if (!mdesc || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
					mdesc->width != req_m[c] || mdesc->height != req_m[c])
					continue;
			}
			base[c] = src_b;
			multi[c] = src_m;
			valid[c] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.cov_gear_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
			pending = 1;
		else if (any_ready && surface_synth_bake_quad_compute(synth.cov_gear_pipeline,
			"lt2_surface_bake_cov_gear.comp", "cov_gear_pbr_pack_rgba8",
			&surface_cov_gear_pair, base, multi, valid, ge))
			memcpy(synth.cov_gear_cell_valid, valid, sizeof(valid));
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;

		if (synth.cov_gear_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_COV_GEAR || prof >= 4u)
			continue;
		if (ge->normal_map && ge->orm_map && ge->norm_slot && ge->orm_slot &&
			synth.cov_gear_cell_valid[prof])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, ge->norm_slot, ge->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_COV_GEAR);
			synth.cov_gear_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.cov_gear_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.cov_gear_scan_done = 1;
		if (ge->normal_map && !synth.cov_gear_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked Covenant Gear R1 512x512 2x2 PBR atlas with 9 Toksvig mips");
			synth.cov_gear_logged = 1;
		}
	}
}

/* Wave 7A: Master Chief First-Person Hands R2 (FAST 37) 4096x2048 paired atlas (1 pair = 2 slots, 12 mips -> 2x1). */
static const struct surface_elite_pair_desc surface_fp_hands_pair = {
	4096u, 2048u, 12u, 2048u, 2048u, XGPU_SCENERY_FP_HANDS_ARMOR, XGPU_SCENERY_FP_HANDS_RUBBER
};

static void surface_synth_bake_fp_hands_frame(void)
{
	uint32_t gen, mat_id;
	int pending = 0;
	int side_present[2] = { 0, 0 };
	uint32_t side_mat[2] = { 0u, 0u };
	struct surface_human_entry *he = &synth.fp_hands_cache;

	if (!surface_synth_enabled() || !surface_synth_fp_hands_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.fp_hands_scenery_gen)
	{
		synth.fp_hands_scenery_gen = gen;
		synth.fp_hands_scan_done = 0;
		synth.fp_hands_retry_frames = 0u;
		memset(synth.fp_hands_attached, 0, sizeof(synth.fp_hands_attached));
		memset(synth.fp_hands_claimed, 0, sizeof(synth.fp_hands_claimed));
	}
	if (synth.fp_hands_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.fp_hands_pipeline == VK_NULL_HANDLE)
		return;

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		int side;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_FP_HANDS || prof > 2u)
			continue;
		side = (prof == XGPU_SCENERY_FP_HANDS_RUBBER) ? 1 : 0;
		if (!side_present[side])
		{
			side_present[side] = 1;
			side_mat[side] = mat_id;
		}
	}

	if ((side_present[0] || side_present[1]) &&
		!(he->normal_map && he->orm_map && he->norm_slot && he->orm_slot))
	{
		struct xgpu_vulkan_image *base[2] = { NULL, NULL };
		struct xgpu_vulkan_image *multi[2] = { NULL, NULL };
		uint8_t valid[2] = { 0u, 0u };
		int side, waiting = 0, any_ready = 0;

		for (side = 0; side < 2; side++)
		{
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (!side_present[side])
				continue;
			xgpu_vulkan_rt_textures_find_material(side_mat[side]);
			src_b = xgpu_vulkan_rt_material_map(side_mat[side], 0u);
			src_m = xgpu_vulkan_rt_material_map(side_mat[side], 2u);
			if (!src_b || !src_m)
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			mdesc = xgpu_vulkan_image_description(src_m);
			if (!bdesc || !mdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != 512u || bdesc->height != 512u ||
				mdesc->width != 256u || mdesc->height != 256u)
				continue;
			base[side] = src_b;
			multi[side] = src_m;
			valid[side] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.fp_hands_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
			pending = 1;
		else if (any_ready && surface_synth_bake_paired_compute(synth.fp_hands_pipeline,
			"lt2_surface_bake_fp_hands.comp", "fp_hands_pbr_pack_rgba8",
			&surface_fp_hands_pair, base[0], multi[0], base[1], multi[1], he))
		{
			synth.fp_hands_cell_valid[0] = valid[0];
			synth.fp_hands_cell_valid[1] = valid[1];
		}
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;
		int side;

		if (synth.fp_hands_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_FP_HANDS || prof > 2u)
			continue;
		side = (prof == XGPU_SCENERY_FP_HANDS_RUBBER) ? 1 : 0;
		if (he->normal_map && he->orm_map && he->norm_slot && he->orm_slot &&
			synth.fp_hands_cell_valid[side])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, he->norm_slot, he->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_FP_HANDS);
			synth.fp_hands_attached[mat_id] = 1u;
			synth.fp_hands_claimed[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.fp_hands_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.fp_hands_scan_done = 1;
		if (he->normal_map && !synth.fp_hands_logged)
		{
			host_logf(HOST_LOG_INFO,
				"surface_synth: baked Master Chief FP Hands R1 2048x1024 paired PBR atlas with 11 Toksvig mips");
			synth.fp_hands_logged = 1;
		}
	}
}

/* Wave 7B: M6D Magnum Pistol R1 (FAST 38) pair0 2048x2048 2x2 atlas (1 pair = 2 slots, 11 mips -> 2x2).
 * Cell 0: silver (512x512 / 512x512), Cell 1: black (512x512 / no multi),
 * Cell 2: bullet (128x64 / no multi), Cell 3: p lod (128x128 / 128x128). */
static const struct surface_cov_weapons_pair_desc surface_magnum_pair = {
	2048u, 2048u, 11u, 1024u, 1024u, 0u, 4u,
	{ XGPU_SCENERY_MAGNUM_SILVER, XGPU_SCENERY_MAGNUM_BLACK,
	  XGPU_SCENERY_MAGNUM_BULLET, XGPU_SCENERY_MAGNUM_LOD },
	{ 0u, 0u, 0u, 0u }, { 1u, 0u, 0u, 1u }
};

static void surface_synth_bake_magnum_frame(void)
{
	static const uint32_t req_bw[4] = { 512u, 512u, 128u, 128u };
	static const uint32_t req_bh[4] = { 512u, 512u,  64u, 128u };
	static const uint32_t req_mw[4] = { 512u,   0u,   0u, 128u };
	static const uint32_t req_mh[4] = { 512u,   0u,   0u, 128u };
	uint32_t gen, mat_id, c;
	int pending = 0, any_present = 0;
	int cell_present[4] = { 0, 0, 0, 0 };
	uint32_t cell_mat[4] = { 0u, 0u, 0u, 0u };
	struct surface_human_entry *me = &synth.magnum_cache;

	if (!surface_synth_enabled() || !surface_synth_magnum_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.magnum_scenery_gen)
	{
		synth.magnum_scenery_gen = gen;
		synth.magnum_scan_done = 0;
		synth.magnum_retry_frames = 0u;
		memset(synth.magnum_attached, 0, sizeof(synth.magnum_attached));
		memset(synth.magnum_claimed, 0, sizeof(synth.magnum_claimed));
	}
	if (synth.magnum_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.magnum_pipeline == VK_NULL_HANDLE)
		return;

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_MAGNUM || prof >= 4u)
			continue;
		if (!cell_present[prof])
		{
			cell_present[prof] = 1;
			cell_mat[prof] = mat_id;
			any_present = 1;
		}
	}

	if (any_present && !(me->normal_map && me->orm_map && me->norm_slot && me->orm_slot))
	{
		struct xgpu_vulkan_image *base[4] = { NULL, NULL, NULL, NULL };
		struct xgpu_vulkan_image *multi[4] = { NULL, NULL, NULL, NULL };
		uint8_t valid[4] = { 0u, 0u, 0u, 0u };
		int waiting = 0, any_ready = 0;

		for (c = 0u; c < 4u; c++)
		{
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (!cell_present[c])
				continue;
			xgpu_vulkan_rt_textures_find_material(cell_mat[c]);
			src_b = xgpu_vulkan_rt_material_map(cell_mat[c], 0u);
			src_m = (req_mw[c] > 0u) ? xgpu_vulkan_rt_material_map(cell_mat[c], 2u) : NULL;
			if (!src_b || (req_mw[c] > 0u && !src_m))
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			if (!bdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != req_bw[c] || bdesc->height != req_bh[c])
				continue;
			if (req_mw[c] > 0u)
			{
				mdesc = xgpu_vulkan_image_description(src_m);
				if (!mdesc || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
					mdesc->width != req_mw[c] || mdesc->height != req_mh[c])
					continue;
			}
			base[c] = src_b;
			multi[c] = src_m;
			valid[c] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.magnum_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
			pending = 1;
		else if (any_ready && surface_synth_bake_quad_compute(synth.magnum_pipeline,
			"lt2_surface_bake_magnum.comp", "magnum_pbr_pack_rgba8",
			&surface_magnum_pair, base, multi, valid, me))
			memcpy(synth.magnum_cell_valid, valid, sizeof(valid));
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u;

		if (synth.magnum_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_MAGNUM || prof >= 4u)
			continue;
		if (me->normal_map && me->orm_map && me->norm_slot && me->orm_slot &&
			synth.magnum_cell_valid[prof])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, me->norm_slot, me->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_MAGNUM);
			synth.magnum_attached[mat_id] = 1u;
			synth.magnum_claimed[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.magnum_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.magnum_scan_done = 1;
		if (me->normal_map && !synth.magnum_logged)
		{
			host_logf(HOST_LOG_INFO,
				"surface_synth: baked M6D Magnum R1 2048x2048 2x2 PBR atlas with 11 Toksvig mips");
			synth.magnum_logged = 1;
		}
	}
}

/* Wave 7C: UNSC Heavy/Special Arsenal R1 (FAST 39) 5 retail pairs = 10 bindless slots (profiles 0..13):
 *   pair0 (2048x1024, 11 mips, 2x1): SG gun (0), SG light (1)
 *   pair1 (1024x1024, 10 mips, 2x2): SG shell (2), SG card (3), SG decal (4), SR decal (5)
 *   pair2 (2048x1024, 11 mips, 2x1): SR metal (6), SR grip (7)
 *   pair3 (2048x2048, 11 mips, 2x2): RL body (8), RL tubes (9), RL grip (10), RL ends (11, no multi)
 *   pair4 (1024x512,  10 mips, 2x1): RL decal (12, no multi), RL hull (13) */
static const struct surface_cov_weapons_pair_desc surface_unsc_arsenal_pairs[SURFACE_UNSC_ARSENAL_RETAIL_PAIRS] = {
	{ 2048u, 1024u, 11u, 1024u, 1024u, 0u, 2u,
		{ XGPU_SCENERY_UNSC_SG_GUN, XGPU_SCENERY_UNSC_SG_LIGHT, 0u, 0u },
		{ 0u, 0u, 1u, 1u }, { 1u, 1u, 0u, 0u } },
	{ 1024u, 1024u, 10u,  512u,  512u, 0u, 4u,
		{ XGPU_SCENERY_UNSC_SG_SHELL, XGPU_SCENERY_UNSC_SG_CARD,
		  XGPU_SCENERY_UNSC_SG_DECAL, XGPU_SCENERY_UNSC_SR_DECAL },
		{ 0u, 0u, 0u, 0u }, { 1u, 1u, 1u, 1u } },
	{ 2048u, 1024u, 11u, 1024u, 1024u, 0u, 2u,
		{ XGPU_SCENERY_UNSC_SR_METAL, XGPU_SCENERY_UNSC_SR_GRIP, 0u, 0u },
		{ 0u, 0u, 1u, 1u }, { 1u, 1u, 0u, 0u } },
	{ 2048u, 2048u, 11u, 1024u, 1024u, 0u, 4u,
		{ XGPU_SCENERY_UNSC_RL_BODY, XGPU_SCENERY_UNSC_RL_TUBES,
		  XGPU_SCENERY_UNSC_RL_GRIP, XGPU_SCENERY_UNSC_RL_ENDS },
		{ 0u, 0u, 0u, 0u }, { 1u, 1u, 1u, 0u } },
	{ 1024u,  512u, 10u,  512u,  512u, 0u, 2u,
		{ XGPU_SCENERY_UNSC_RL_DECAL, XGPU_SCENERY_UNSC_RL_HULL, 0u, 0u },
		{ 0u, 0u, 1u, 1u }, { 0u, 1u, 0u, 0u } },
};

static int surface_unsc_arsenal_profile_info(uint32_t prof, uint32_t *out_cell,
	uint32_t *out_bw, uint32_t *out_bh, uint32_t *out_mw, uint32_t *out_mh)
{
	static const uint8_t pair_lut[14] = { 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 3, 3, 4, 4 };
	static const uint8_t cell_lut[14] = { 0, 1, 0, 1, 2, 3, 0, 1, 0, 1, 2, 3, 0, 1 };
	static const uint16_t bw_lut[14]  = { 512, 512, 256, 128,  32, 128, 512, 512, 512, 512, 512, 64, 256, 128 };
	static const uint16_t bh_lut[14]  = { 512, 512, 128,  64, 128, 128, 512, 512, 512, 512, 512, 64, 256, 128 };
	static const uint16_t mw_lut[14]  = { 512, 512, 256, 128,  32, 128, 512, 512, 512, 512, 512,  0,   0, 128 };
	static const uint16_t mh_lut[14]  = { 512, 512, 128,  64, 128, 128, 512, 512, 512, 512, 512,  0,   0, 128 };

	if (prof >= 14u)
		return -1;
	if (out_cell) *out_cell = (uint32_t)cell_lut[prof];
	if (out_bw)   *out_bw   = (uint32_t)bw_lut[prof];
	if (out_bh)   *out_bh   = (uint32_t)bh_lut[prof];
	if (out_mw)   *out_mw   = (uint32_t)mw_lut[prof];
	if (out_mh)   *out_mh   = (uint32_t)mh_lut[prof];
	return (int)pair_lut[prof];
}

static void surface_synth_bake_unsc_arsenal_frame(void)
{
	uint32_t gen, mat_id, pair_idx, c;
	int pending = 0;
	int pair_present[SURFACE_UNSC_ARSENAL_RETAIL_PAIRS][4];
	uint32_t pair_mat[SURFACE_UNSC_ARSENAL_RETAIL_PAIRS][4];

	if (!surface_synth_enabled() || !surface_synth_unsc_arsenal_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.unsc_arsenal_scenery_gen)
	{
		synth.unsc_arsenal_scenery_gen = gen;
		synth.unsc_arsenal_scan_done = 0;
		synth.unsc_arsenal_retry_frames = 0u;
		memset(synth.unsc_arsenal_attached, 0, sizeof(synth.unsc_arsenal_attached));
		memset(synth.unsc_arsenal_claimed, 0, sizeof(synth.unsc_arsenal_claimed));
	}
	if (synth.unsc_arsenal_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.unsc_arsenal_pipeline == VK_NULL_HANDLE)
		return;

	memset(pair_present, 0, sizeof(pair_present));
	memset(pair_mat, 0, sizeof(pair_mat));
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, cell = 0u;
		int p;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_UNSC_ARSENAL)
			continue;
		p = surface_unsc_arsenal_profile_info(prof, &cell, NULL, NULL, NULL, NULL);
		if (p < 0 || p >= (int)SURFACE_UNSC_ARSENAL_RETAIL_PAIRS || cell >= 4u)
			continue;
		if (!pair_present[p][cell])
		{
			pair_present[p][cell] = 1;
			pair_mat[p][cell] = mat_id;
		}
	}

	for (pair_idx = 0u; pair_idx < SURFACE_UNSC_ARSENAL_RETAIL_PAIRS; pair_idx++)
	{
		const struct surface_cov_weapons_pair_desc *pd = &surface_unsc_arsenal_pairs[pair_idx];
		struct surface_human_entry *ue = &synth.unsc_arsenal_cache[pair_idx];
		struct xgpu_vulkan_image *base[4] = { NULL, NULL, NULL, NULL };
		struct xgpu_vulkan_image *multi[4] = { NULL, NULL, NULL, NULL };
		uint8_t valid[4] = { 0u, 0u, 0u, 0u };
		int any_present = 0, waiting = 0, any_ready = 0;

		for (c = 0u; c < pd->cell_count; c++)
			if (pair_present[pair_idx][c]) any_present = 1;
		if (!any_present || (ue->normal_map && ue->orm_map && ue->norm_slot && ue->orm_slot))
			continue;

		for (c = 0u; c < pd->cell_count; c++)
		{
			uint32_t prof = pd->cell_profiles[c];
			uint32_t req_bw = 0u, req_bh = 0u, req_mw = 0u, req_mh = 0u;
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (!pair_present[pair_idx][c])
				continue;
			(void)surface_unsc_arsenal_profile_info(prof, NULL, &req_bw, &req_bh, &req_mw, &req_mh);
			xgpu_vulkan_rt_textures_find_material(pair_mat[pair_idx][c]);
			src_b = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 0u);
			src_m = (req_mw > 0u) ? xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 2u) : NULL;
			if (!src_b || (req_mw > 0u && !src_m))
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			if (!bdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != req_bw || bdesc->height != req_bh)
				continue;
			if (req_mw > 0u)
			{
				mdesc = xgpu_vulkan_image_description(src_m);
				if (!mdesc || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
					mdesc->width != req_mw || mdesc->height != req_mh)
					continue;
			}
			base[c] = src_b;
			multi[c] = src_m;
			valid[c] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.unsc_arsenal_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
		{
			pending = 1;
			continue;
		}
		if (any_ready && surface_synth_bake_quad_compute(synth.unsc_arsenal_pipeline,
			"lt2_surface_bake_unsc_arsenal.comp", "unsc_arsenal_pbr_pack_rgba8",
			pd, base, multi, valid, ue))
		{
			memcpy(synth.unsc_arsenal_cell_valid[pair_idx], valid, sizeof(valid));
			synth.unsc_arsenal_baked_count++;
		}
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, cell = 0u;
		int p;
		struct surface_human_entry *ue;

		if (synth.unsc_arsenal_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_UNSC_ARSENAL)
			continue;
		p = surface_unsc_arsenal_profile_info(prof, &cell, NULL, NULL, NULL, NULL);
		if (p < 0 || p >= (int)SURFACE_UNSC_ARSENAL_RETAIL_PAIRS || cell >= 4u)
		{
			synth.unsc_arsenal_attached[mat_id] = 1u;
			continue;
		}
		ue = &synth.unsc_arsenal_cache[p];
		if (ue->normal_map && ue->orm_map && ue->norm_slot && ue->orm_slot &&
			synth.unsc_arsenal_cell_valid[p][cell])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, ue->norm_slot, ue->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_UNSC_ARSENAL);
			synth.unsc_arsenal_attached[mat_id] = 1u;
			synth.unsc_arsenal_claimed[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.unsc_arsenal_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.unsc_arsenal_scan_done = 1;
		if (synth.unsc_arsenal_baked_count > 0u && !synth.unsc_arsenal_logged)
		{
			host_logf(HOST_LOG_INFO,
				"surface_synth: baked %u UNSC Heavy Arsenal R1 PBR atlases with Toksvig mips",
				synth.unsc_arsenal_baked_count);
			synth.unsc_arsenal_logged = 1;
		}
	}
}

/* On-demand procedural 4096x2048 12-mip Track 4 atlases for verified refined FP geometry:
 *   Magnum R42 pair1 (profiles 4/5 -> mats 4084/4085)
 *   Sniper R9  pair5 (profiles 14/15 -> mats 4086/4087) */
static const struct surface_elite_pair_desc surface_magnum_r42_pair = {
	4096u, 2048u, 12u, 2048u, 2048u, 4u, 5u
};
static const struct surface_elite_pair_desc surface_sniper_r9_pair = {
	4096u, 2048u, 12u, 2048u, 2048u, 14u, 15u
};

static int surface_synth_publish_fp_refined_mats(int is_pistol)
{
	struct surface_human_entry *e = is_pistol ? &synth.magnum_r42_cache : &synth.sniper_r9_cache;
	const uint16_t *src = is_pistol ? synth.magnum_r42_src_mat : synth.sniper_r9_src_mat;
	uint32_t dst0 = is_pistol ? XGPU_SURFACE_SYNTH_MAGNUM_R42_SILVER_MAT_ID : XGPU_SURFACE_SYNTH_SNIPER_R9_METAL_MAT_ID;
	uint32_t dst1 = is_pistol ? XGPU_SURFACE_SYNTH_MAGNUM_R42_BLACK_MAT_ID : XGPU_SURFACE_SYNTH_SNIPER_R9_GRIP_MAT_ID;
	uint8_t fam = (uint8_t)(is_pistol ? XGPU_SCENERY_FAMILY_MAGNUM : XGPU_SCENERY_FAMILY_UNSC_ARSENAL);
	uint8_t prof0 = (uint8_t)(is_pistol ? 4u : 14u);
	uint8_t prof1 = (uint8_t)(is_pistol ? 5u : 15u);
	int ok0, ok1;

	if (!e->normal_map || !e->orm_map || !e->norm_slot || !e->orm_slot)
		return 0;
	if (!src[0] || !src[1])
		return 0;
	ok0 = xgpu_vulkan_lt2_materials_clone_synth_profile(dst0, src[0], e->norm_slot, e->orm_slot, fam, prof0);
	ok1 = xgpu_vulkan_lt2_materials_clone_synth_profile(dst1, src[1], e->norm_slot, e->orm_slot, fam, prof1);
	return (ok0 && ok1) ? 1 : 0;
}

int xgpu_vulkan_surface_synth_fp_refined_atlas(int is_pistol,
	uint16_t src_mat0, uint16_t src_mat1, uint16_t out_dst_mat[2])
{
	int *req = is_pistol ? &synth.magnum_r42_requested : &synth.sniper_r9_requested;
	int *failed = is_pistol ? &synth.magnum_r42_failed : &synth.sniper_r9_failed;
	uint16_t *src = is_pistol ? synth.magnum_r42_src_mat : synth.sniper_r9_src_mat;
	const char *env_fam = is_pistol ? "HALO_MAGNUM_R1" : "HALO_UNSC_ARSENAL_R1";
	const char *fam_val = getenv(env_fam);

	if (out_dst_mat)
	{
		out_dst_mat[0] = 0u;
		out_dst_mat[1] = 0u;
	}
	if (!surface_synth_enabled() || !surface_synth_fp_refined_charts_enabled())
		return 0;
	if (fam_val && fam_val[0] && strcmp(fam_val, "0") == 0)
		return 0;
	if (is_pistol ? !surface_synth_magnum_enabled() : !surface_synth_unsc_arsenal_enabled())
		return 0;
	if (*failed)
		return 0;
	if (src_mat0)
		src[0] = src_mat0;
	if (src_mat1)
		src[1] = src_mat1;
	*req = 1;
	if (!src[0] || !src[1])
		return -1;
	if (surface_synth_publish_fp_refined_mats(is_pistol))
	{
		if (out_dst_mat)
		{
			out_dst_mat[0] = (uint16_t)(is_pistol ?
				XGPU_SURFACE_SYNTH_MAGNUM_R42_SILVER_MAT_ID : XGPU_SURFACE_SYNTH_SNIPER_R9_METAL_MAT_ID);
			out_dst_mat[1] = (uint16_t)(is_pistol ?
				XGPU_SURFACE_SYNTH_MAGNUM_R42_BLACK_MAT_ID : XGPU_SURFACE_SYNTH_SNIPER_R9_GRIP_MAT_ID);
		}
		return 1;
	}
	return -1;
}

static void surface_synth_bake_fp_refined_frame(void)
{
	int is_pistol;

	if (!surface_synth_enabled() || !surface_synth_fp_refined_charts_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready())
		return;

	for (is_pistol = 1; is_pistol >= 0; is_pistol--)
	{
		int req = is_pistol ? synth.magnum_r42_requested : synth.sniper_r9_requested;
		int *failed = is_pistol ? &synth.magnum_r42_failed : &synth.sniper_r9_failed;
		int *logged = is_pistol ? &synth.magnum_r42_logged : &synth.sniper_r9_logged;
		uint32_t *ticks = is_pistol ? &synth.magnum_r42_bake_ticks : &synth.sniper_r9_bake_ticks;
		uint16_t *src = is_pistol ? synth.magnum_r42_src_mat : synth.sniper_r9_src_mat;
		struct surface_human_entry *e = is_pistol ? &synth.magnum_r42_cache : &synth.sniper_r9_cache;
		VkPipeline pipe = is_pistol ? synth.magnum_pipeline : synth.unsc_arsenal_pipeline;
		const struct surface_elite_pair_desc *pd = is_pistol ? &surface_magnum_r42_pair : &surface_sniper_r9_pair;
		struct xgpu_vulkan_image *dummy = NULL;

		if (!req || *failed)
			continue;
		if (pipe == VK_NULL_HANDLE)
		{
			*failed = 1;
			continue;
		}
		if (e->normal_map && e->orm_map && e->norm_slot && e->orm_slot)
		{
			(void)surface_synth_publish_fp_refined_mats(is_pistol);
			continue;
		}
		if (!src[0] || !src[1])
		{
			if (++(*ticks) > 30u)
				*failed = 1;
			continue;
		}
		xgpu_vulkan_rt_textures_find_material(src[0]);
		dummy = xgpu_vulkan_rt_material_map(src[0], 0u);
		if (!dummy)
			dummy = is_pistol ? synth.magnum_cache.normal_map : synth.unsc_arsenal_cache[2].normal_map;
		if (!dummy)
		{
			if (++(*ticks) > 30u)
				*failed = 1;
			continue;
		}
		if (!surface_synth_bake_paired_compute_ex(pipe,
			is_pistol ? "lt2_surface_bake_magnum.comp" : "lt2_surface_bake_unsc_arsenal.comp",
			is_pistol ? "magnum_r42_pbr_pack_rgba8" : "sniper_r9_pbr_pack_rgba8",
			pd, dummy, NULL, dummy, NULL, 0, e))
		{
			*failed = 1;
			host_logf(HOST_LOG_WARN, "surface_synth: failed to bake refined %s 4096x2048 chart atlas",
				is_pistol ? "M6D Magnum R42" : "SRS99C Sniper R9");
			continue;
		}
		if (surface_synth_publish_fp_refined_mats(is_pistol) && !*logged)
		{
			host_logf(HOST_LOG_INFO,
				"surface_synth: baked %s refined 4096x2048 procedural chart atlas (%s, 12 Toksvig mips, mats %u/%u)",
				is_pistol ? "M6D Magnum R42" : "SRS99C Sniper R9",
				is_pistol ? "pair1" : "pair5",
				is_pistol ? XGPU_SURFACE_SYNTH_MAGNUM_R42_SILVER_MAT_ID : XGPU_SURFACE_SYNTH_SNIPER_R9_METAL_MAT_ID,
				is_pistol ? XGPU_SURFACE_SYNTH_MAGNUM_R42_BLACK_MAT_ID : XGPU_SURFACE_SYNTH_SNIPER_R9_GRIP_MAT_ID);
			*logged = 1;
		}
	}
}

/* Wave 8A: Specials Pack R1 (FAST 40) 3 pairs = 6 bindless slots (profiles 0..8, clear 9). */
static const struct surface_cov_weapons_pair_desc surface_specials_pairs[XGPU_ASSET_SPECIALS_BAKE_COUNT] = {
	{ 2048u, 1024u, 11u, 1024u, 1024u, 0u, 2u,
		{ XGPU_SCENERY_SPECIALS_FT_GUN, XGPU_SCENERY_SPECIALS_FT_AMMO },
		{ 0u, 0u }, { 1u, 1u } },
	{ 1024u, 1024u, 10u,  512u,  512u, 0u, 4u,
		{ XGPU_SCENERY_SPECIALS_FR_METAL, XGPU_SCENERY_SPECIALS_FR_DULL,
		  XGPU_SCENERY_SPECIALS_FR_CASE, XGPU_SCENERY_SPECIALS_FR_AMMO },
		{ 0u, 0u, 0u, 0u }, { 1u, 0u, 1u, 1u } },
	{  512u,  512u,  9u,  256u,  256u, 0u, 4u,
		{ XGPU_SCENERY_SPECIALS_FT_DECALS, XGPU_SCENERY_SPECIALS_FT_METAL,
		  XGPU_SCENERY_SPECIALS_AI_CHIP, XGPU_SCENERY_SPECIALS_CLEAR },
		{ 0u, 0u, 0u, 1u }, { 0u, 1u, 1u, 0u } },
};

static int surface_specials_profile_info(uint32_t prof, uint32_t *out_cell,
	uint32_t *out_b, uint32_t *out_m)
{
	static const uint8_t pair_lut[9] = { 0, 0, 1, 1, 1, 1, 2, 2, 2 };
	static const uint8_t cell_lut[9] = { 0, 1, 0, 1, 2, 3, 0, 1, 2 };
	static const uint16_t b_lut[9]   = { 512, 512, 256, 256, 256, 256, 128, 128, 128 };
	static const uint16_t m_lut[9]   = { 512, 512, 256,   0, 256, 256,   0, 128, 128 };

	if (prof >= 9u)
		return -1;
	if (out_cell) *out_cell = (uint32_t)cell_lut[prof];
	if (out_b)    *out_b    = (uint32_t)b_lut[prof];
	if (out_m)    *out_m    = (uint32_t)m_lut[prof];
	return (int)pair_lut[prof];
}

static void surface_synth_bake_specials_frame(void)
{
	uint32_t gen, mat_id, pair_idx, c;
	int pending = 0;
	int pair_present[XGPU_ASSET_SPECIALS_BAKE_COUNT][4];
	uint32_t pair_mat[XGPU_ASSET_SPECIALS_BAKE_COUNT][4];

	if (!surface_synth_enabled() || !surface_synth_specials_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.specials_scenery_gen)
	{
		synth.specials_scenery_gen = gen;
		synth.specials_scan_done = 0;
		synth.specials_retry_frames = 0u;
		memset(synth.specials_attached, 0, sizeof(synth.specials_attached));
	}
	if (synth.specials_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.specials_pipeline == VK_NULL_HANDLE)
		return;

	memset(pair_present, 0, sizeof(pair_present));
	memset(pair_mat, 0, sizeof(pair_mat));
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, cell = 0u;
		int p;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_SPECIALS)
			continue;
		p = surface_specials_profile_info(prof, &cell, NULL, NULL);
		if (p < 0 || p >= (int)XGPU_ASSET_SPECIALS_BAKE_COUNT || cell >= 4u)
			continue;
		if (!pair_present[p][cell])
		{
			pair_present[p][cell] = 1;
			pair_mat[p][cell] = mat_id;
		}
	}

	for (pair_idx = 0u; pair_idx < XGPU_ASSET_SPECIALS_BAKE_COUNT; pair_idx++)
	{
		const struct surface_cov_weapons_pair_desc *pd = &surface_specials_pairs[pair_idx];
		struct surface_human_entry *se = &synth.specials_cache[pair_idx];
		struct xgpu_vulkan_image *base[4] = { NULL, NULL, NULL, NULL };
		struct xgpu_vulkan_image *multi[4] = { NULL, NULL, NULL, NULL };
		uint8_t valid[4] = { 0u, 0u, 0u, 0u };
		int any_present = 0, waiting = 0, any_ready = 0;

		for (c = 0u; c < pd->cell_count; c++)
			if (!pd->cell_clear_only[c] && pair_present[pair_idx][c]) any_present = 1;
		if (!any_present || (se->normal_map && se->orm_map && se->norm_slot && se->orm_slot))
			continue;

		for (c = 0u; c < pd->cell_count; c++)
		{
			uint32_t prof = pd->cell_profiles[c], req_b = 0u, req_m = 0u;
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (pd->cell_clear_only[c] || !pair_present[pair_idx][c])
				continue;
			(void)surface_specials_profile_info(prof, NULL, &req_b, &req_m);
			xgpu_vulkan_rt_textures_find_material(pair_mat[pair_idx][c]);
			src_b = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 0u);
			src_m = (req_m > 0u) ? xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 2u) : NULL;
			if (!src_b || (req_m > 0u && !src_m))
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			if (!bdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != req_b || bdesc->height != req_b)
				continue;
			if (req_m > 0u)
			{
				mdesc = xgpu_vulkan_image_description(src_m);
				if (!mdesc || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
					mdesc->width != req_m || mdesc->height != req_m)
					continue;
			}
			base[c] = src_b;
			multi[c] = src_m;
			valid[c] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.specials_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
		{
			pending = 1;
			continue;
		}
		if (any_ready && surface_synth_bake_quad_compute(synth.specials_pipeline,
			"lt2_surface_bake_specials.comp", "specials_pbr_pack_rgba8",
			pd, base, multi, valid, se))
		{
			memcpy(synth.specials_cell_valid[pair_idx], valid, sizeof(valid));
			synth.specials_baked_count++;
		}
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, cell = 0u;
		int p;
		struct surface_human_entry *se;

		if (synth.specials_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_SPECIALS)
			continue;
		p = surface_specials_profile_info(prof, &cell, NULL, NULL);
		if (p < 0 || p >= (int)XGPU_ASSET_SPECIALS_BAKE_COUNT || cell >= 4u)
		{
			synth.specials_attached[mat_id] = 1u;
			continue;
		}
		se = &synth.specials_cache[p];
		if (se->normal_map && se->orm_map && se->norm_slot && se->orm_slot &&
			synth.specials_cell_valid[p][cell])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, se->norm_slot, se->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_SPECIALS);
			synth.specials_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.specials_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.specials_scan_done = 1;
		if (synth.specials_baked_count > 0u && !synth.specials_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u Specials Pack R1 PBR atlases with Toksvig mips",
				synth.specials_baked_count);
			synth.specials_logged = 1;
		}
	}
}

/* Wave 8B: Objectives & Supplies R1 (FAST 41) 4 pairs = 8 bindless slots (profiles 0..17, pair3 2x4). */
static const struct surface_cov_weapons_pair_desc surface_objectives_pairs[XGPU_ASSET_OBJECTIVES_BAKE_COUNT] = {
	{ 2048u, 1024u, 11u, 1024u, 1024u, 0u, 2u,
		{ XGPU_SCENERY_OBJ_BALL_BONE, XGPU_SCENERY_OBJ_FLAG_FP },
		{ 0u, 0u }, { 1u, 1u } },
	{ 1024u, 1024u, 10u,  512u,  512u, 0u, 4u,
		{ XGPU_SCENERY_OBJ_FLAG_BLADE, XGPU_SCENERY_OBJ_FLAG_BRIGHT,
		  XGPU_SCENERY_OBJ_FLAG_HANDLE, XGPU_SCENERY_OBJ_RL_BODY },
		{ 0u, 0u, 0u, 0u }, { 1u, 1u, 1u, 1u } },
	{ 1024u, 1024u, 10u,  512u,  512u, 0u, 4u,
		{ XGPU_SCENERY_OBJ_RL_TUBES, XGPU_SCENERY_OBJ_RL_DECAL,
		  XGPU_SCENERY_OBJ_SG_METAL, XGPU_SCENERY_OBJ_SG_DECAL },
		{ 0u, 0u, 0u, 0u }, { 1u, 0u, 1u, 1u } },
	{ 1024u, 2048u, 10u,  512u,  512u, 0u, 8u,
		{ XGPU_SCENERY_OBJ_SR_METAL, XGPU_SCENERY_OBJ_SR_DECAL,
		  XGPU_SCENERY_OBJ_AR_BAG, XGPU_SCENERY_OBJ_AR_HANDLE,
		  XGPU_SCENERY_OBJ_AR_DECAL, XGPU_SCENERY_OBJ_P_BAG,
		  XGPU_SCENERY_OBJ_P_HANDLE, XGPU_SCENERY_OBJ_P_DECAL },
		{ 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u }, { 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u } },
};

static int surface_objectives_profile_info(uint32_t prof, uint32_t *out_cell,
	uint32_t *out_bw, uint32_t *out_bh, uint32_t *out_mw, uint32_t *out_mh)
{
	static const uint8_t pair_lut[18] = { 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3 };
	static const uint8_t cell_lut[18] = { 0, 1, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 4, 5, 6, 7 };
	static const uint16_t bw_lut[18]  = { 512,  64, 256, 256, 256, 256, 256, 256, 256, 256, 256, 256, 128, 128, 128, 128, 128, 128 };
	static const uint16_t bh_lut[18]  = { 512, 256, 256, 256, 256, 256, 256, 256, 256, 256, 256, 256, 128, 128, 128, 128, 128, 128 };
	static const uint16_t mw_lut[18]  = { 256,  64, 256, 256, 256, 256, 256,   0, 256, 256, 256, 256, 128, 128, 128, 128, 128, 128 };
	static const uint16_t mh_lut[18]  = { 256, 256, 256, 256, 256, 256, 256,   0, 256, 256, 256, 256, 128, 128, 128, 128, 128, 128 };

	if (prof >= 18u)
		return -1;
	if (out_cell) *out_cell = (uint32_t)cell_lut[prof];
	if (out_bw)   *out_bw   = (uint32_t)bw_lut[prof];
	if (out_bh)   *out_bh   = (uint32_t)bh_lut[prof];
	if (out_mw)   *out_mw   = (uint32_t)mw_lut[prof];
	if (out_mh)   *out_mh   = (uint32_t)mh_lut[prof];
	return (int)pair_lut[prof];
}

static void surface_synth_bake_objectives_frame(void)
{
	uint32_t gen, mat_id, pair_idx, c;
	int pending = 0;
	int pair_present[XGPU_ASSET_OBJECTIVES_BAKE_COUNT][SURFACE_QUAD_MAX_CELLS];
	uint32_t pair_mat[XGPU_ASSET_OBJECTIVES_BAKE_COUNT][SURFACE_QUAD_MAX_CELLS];

	if (!surface_synth_enabled() || !surface_synth_objectives_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.objectives_scenery_gen)
	{
		synth.objectives_scenery_gen = gen;
		synth.objectives_scan_done = 0;
		synth.objectives_retry_frames = 0u;
		memset(synth.objectives_attached, 0, sizeof(synth.objectives_attached));
	}
	if (synth.objectives_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.objectives_pipeline == VK_NULL_HANDLE)
		return;

	memset(pair_present, 0, sizeof(pair_present));
	memset(pair_mat, 0, sizeof(pair_mat));
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, cell = 0u;
		int p;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_OBJECTIVES)
			continue;
		p = surface_objectives_profile_info(prof, &cell, NULL, NULL, NULL, NULL);
		if (p < 0 || p >= (int)XGPU_ASSET_OBJECTIVES_BAKE_COUNT || cell >= SURFACE_QUAD_MAX_CELLS)
			continue;
		if (!pair_present[p][cell])
		{
			pair_present[p][cell] = 1;
			pair_mat[p][cell] = mat_id;
		}
	}

	for (pair_idx = 0u; pair_idx < XGPU_ASSET_OBJECTIVES_BAKE_COUNT; pair_idx++)
	{
		const struct surface_cov_weapons_pair_desc *pd = &surface_objectives_pairs[pair_idx];
		struct surface_human_entry *oe = &synth.objectives_cache[pair_idx];
		struct xgpu_vulkan_image *base[SURFACE_QUAD_MAX_CELLS];
		struct xgpu_vulkan_image *multi[SURFACE_QUAD_MAX_CELLS];
		uint8_t valid[SURFACE_QUAD_MAX_CELLS];
		int any_present = 0, waiting = 0, any_ready = 0;

		memset(base, 0, sizeof(base));
		memset(multi, 0, sizeof(multi));
		memset(valid, 0, sizeof(valid));
		for (c = 0u; c < pd->cell_count; c++)
			if (pair_present[pair_idx][c]) any_present = 1;
		if (!any_present || (oe->normal_map && oe->orm_map && oe->norm_slot && oe->orm_slot))
			continue;

		for (c = 0u; c < pd->cell_count; c++)
		{
			uint32_t prof = pd->cell_profiles[c], req_bw = 0u, req_bh = 0u, req_mw = 0u, req_mh = 0u;
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (!pair_present[pair_idx][c])
				continue;
			(void)surface_objectives_profile_info(prof, NULL, &req_bw, &req_bh, &req_mw, &req_mh);
			xgpu_vulkan_rt_textures_find_material(pair_mat[pair_idx][c]);
			src_b = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 0u);
			src_m = (req_mw > 0u) ? xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 2u) : NULL;
			if (!src_b || (req_mw > 0u && !src_m))
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			if (!bdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != req_bw || bdesc->height != req_bh)
				continue;
			if (req_mw > 0u)
			{
				mdesc = xgpu_vulkan_image_description(src_m);
				if (!mdesc || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
					mdesc->width != req_mw || mdesc->height != req_mh)
					continue;
			}
			base[c] = src_b;
			multi[c] = src_m;
			valid[c] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.objectives_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
		{
			pending = 1;
			continue;
		}
		if (any_ready && surface_synth_bake_quad_compute(synth.objectives_pipeline,
			"lt2_surface_bake_objectives.comp", "objectives_pbr_pack_rgba8",
			pd, base, multi, valid, oe))
		{
			memcpy(synth.objectives_cell_valid[pair_idx], valid, sizeof(valid));
			synth.objectives_baked_count++;
		}
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, cell = 0u;
		int p;
		struct surface_human_entry *oe;

		if (synth.objectives_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_OBJECTIVES)
			continue;
		p = surface_objectives_profile_info(prof, &cell, NULL, NULL, NULL, NULL);
		if (p < 0 || p >= (int)XGPU_ASSET_OBJECTIVES_BAKE_COUNT || cell >= SURFACE_QUAD_MAX_CELLS)
		{
			synth.objectives_attached[mat_id] = 1u;
			continue;
		}
		oe = &synth.objectives_cache[p];
		if (oe->normal_map && oe->orm_map && oe->norm_slot && oe->orm_slot &&
			synth.objectives_cell_valid[p][cell])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, oe->norm_slot, oe->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_OBJECTIVES);
			synth.objectives_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.objectives_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.objectives_scan_done = 1;
		if (synth.objectives_baked_count > 0u && !synth.objectives_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u Objectives & Supplies R1 PBR atlases with Toksvig mips",
				synth.objectives_baked_count);
			synth.objectives_logged = 1;
		}
	}
}

/* Wave 8C: Campaign Landmarks R1 (FAST 42) 4 2x2 pairs = 8 bindless slots (profiles 0..15). */
static const struct surface_cov_weapons_pair_desc surface_landmarks_pairs[XGPU_ASSET_LANDMARKS_BAKE_COUNT] = {
	{ 2048u, 2048u, 11u, 1024u, 1024u, 0u, 4u,
		{ XGPU_SCENERY_LM_A10_CRYO_DOOR, XGPU_SCENERY_LM_A10_SMALL_DOOR,
		  XGPU_SCENERY_LM_A10_TECH_RACK, XGPU_SCENERY_LM_A10_OXY_TANK },
		{ 0u, 0u, 0u, 0u }, { 1u, 1u, 1u, 1u } },
	{ 1024u, 1024u, 10u,  512u,  512u, 0u, 4u,
		{ XGPU_SCENERY_LM_B30_DOOR_LOCK, XGPU_SCENERY_LM_B30_LIGHT_FRAME,
		  XGPU_SCENERY_LM_B40_DOORLOCK, XGPU_SCENERY_LM_B40_DAMAGED },
		{ 0u, 0u, 0u, 0u }, { 1u, 1u, 1u, 0u } },
	{ 1024u, 1024u, 10u,  512u,  512u, 0u, 4u,
		{ XGPU_SCENERY_LM_A30_BRIDGE_FLAT, XGPU_SCENERY_LM_A30_BRIDGE_STRIP,
		  XGPU_SCENERY_LM_C20_PLATFORM, XGPU_SCENERY_LM_C20_MAINSHAFT },
		{ 0u, 0u, 0u, 0u }, { 1u, 1u, 1u, 1u } },
	{ 1024u, 1024u, 10u,  512u,  512u, 0u, 4u,
		{ XGPU_SCENERY_LM_C20_COPPER_A, XGPU_SCENERY_LM_C20_COPPER_GEN,
		  XGPU_SCENERY_LM_C20_PANELS_COP, XGPU_SCENERY_LM_C20_PANELS_GEN },
		{ 0u, 0u, 0u, 0u }, { 0u, 0u, 0u, 0u } },
};

static void surface_synth_bake_landmarks_frame(void)
{
	static const uint16_t bw_lut[16] = { 512, 512, 512, 256, 64, 256, 128, 256, 256, 512, 512, 256, 256, 256, 512, 512 };
	static const uint16_t bh_lut[16] = { 512, 512, 512, 256, 32, 256, 128, 256, 256, 256, 512, 256, 256, 256, 512, 512 };
	static const uint16_t mw_lut[16] = { 512, 512, 512, 256, 64, 256, 128,   0, 256, 512, 512, 128,   0,   0,   0,   0 };
	static const uint16_t mh_lut[16] = { 512, 512, 512, 256, 32, 256, 128,   0, 256, 256, 512, 128,   0,   0,   0,   0 };
	uint32_t gen, mat_id, pair_idx, c;
	int pending = 0;
	int pair_present[XGPU_ASSET_LANDMARKS_BAKE_COUNT][4];
	uint32_t pair_mat[XGPU_ASSET_LANDMARKS_BAKE_COUNT][4];

	if (!surface_synth_enabled() || !surface_synth_landmarks_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.landmarks_scenery_gen)
	{
		synth.landmarks_scenery_gen = gen;
		synth.landmarks_scan_done = 0;
		synth.landmarks_retry_frames = 0u;
		memset(synth.landmarks_attached, 0, sizeof(synth.landmarks_attached));
	}
	if (synth.landmarks_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.landmarks_pipeline == VK_NULL_HANDLE)
		return;

	memset(pair_present, 0, sizeof(pair_present));
	memset(pair_mat, 0, sizeof(pair_mat));
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, p, cell;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_LANDMARKS || prof >= 16u)
			continue;
		p = prof >> 2u;
		cell = prof & 3u;
		if (!pair_present[p][cell])
		{
			pair_present[p][cell] = 1;
			pair_mat[p][cell] = mat_id;
		}
	}

	for (pair_idx = 0u; pair_idx < XGPU_ASSET_LANDMARKS_BAKE_COUNT; pair_idx++)
	{
		const struct surface_cov_weapons_pair_desc *pd = &surface_landmarks_pairs[pair_idx];
		struct surface_human_entry *le = &synth.landmarks_cache[pair_idx];
		struct xgpu_vulkan_image *base[4] = { NULL, NULL, NULL, NULL };
		struct xgpu_vulkan_image *multi[4] = { NULL, NULL, NULL, NULL };
		uint8_t valid[4] = { 0u, 0u, 0u, 0u };
		int any_present = 0, waiting = 0, any_ready = 0;

		for (c = 0u; c < 4u; c++)
			if (pair_present[pair_idx][c]) any_present = 1;
		if (!any_present || (le->normal_map && le->orm_map && le->norm_slot && le->orm_slot))
			continue;

		for (c = 0u; c < 4u; c++)
		{
			uint32_t prof = pd->cell_profiles[c];
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (!pair_present[pair_idx][c])
				continue;
			xgpu_vulkan_rt_textures_find_material(pair_mat[pair_idx][c]);
			src_b = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 0u);
			src_m = (mw_lut[prof] > 0u) ? xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 2u) : NULL;
			if (!src_b || (mw_lut[prof] > 0u && !src_m))
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			if (!bdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != bw_lut[prof] || bdesc->height != bh_lut[prof])
				continue;
			if (mw_lut[prof] > 0u)
			{
				mdesc = xgpu_vulkan_image_description(src_m);
				if (!mdesc || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
					mdesc->width != mw_lut[prof] || mdesc->height != mh_lut[prof])
					continue;
			}
			base[c] = src_b;
			multi[c] = src_m;
			valid[c] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.landmarks_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
		{
			pending = 1;
			continue;
		}
		if (any_ready && surface_synth_bake_quad_compute(synth.landmarks_pipeline,
			"lt2_surface_bake_landmarks.comp", "landmarks_pbr_pack_rgba8",
			pd, base, multi, valid, le))
		{
			memcpy(synth.landmarks_cell_valid[pair_idx], valid, sizeof(valid));
			synth.landmarks_baked_count++;
		}
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, p, cell;
		struct surface_human_entry *le;

		if (synth.landmarks_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_LANDMARKS || prof >= 16u)
			continue;
		p = prof >> 2u;
		cell = prof & 3u;
		le = &synth.landmarks_cache[p];
		if (le->normal_map && le->orm_map && le->norm_slot && le->orm_slot &&
			synth.landmarks_cell_valid[p][cell])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, le->norm_slot, le->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_LANDMARKS);
			synth.landmarks_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.landmarks_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.landmarks_scan_done = 1;
		if (synth.landmarks_baked_count > 0u && !synth.landmarks_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u Campaign Landmarks R1 2x2 PBR atlases with Toksvig mips",
				synth.landmarks_baked_count);
			synth.landmarks_logged = 1;
		}
	}
}

/* Wave 9A: Covenant Ship Interiors R1 (FAST 43) 3 2x1 pairs = 6 bindless slots (profiles 0..5). */
static const struct surface_cov_weapons_pair_desc surface_ship_interiors_pairs[XGPU_ASSET_SHIP_INTERIORS_BAKE_COUNT] = {
	{ 2048u, 1024u, 11u, 1024u, 1024u, 0u, 2u,
		{ XGPU_SCENERY_SH9_SMALL_DOOR, XGPU_SCENERY_SH9_MUSTERING_DOOR },
		{ 0u, 0u }, { 1u, 1u } },
	{ 1024u,  512u, 10u,  512u,  512u, 0u, 2u,
		{ XGPU_SCENERY_SH9_LIGHT_CEILING, XGPU_SCENERY_SH9_LIGHT_GROUND },
		{ 0u, 0u }, { 1u, 1u } },
	{  512u,  256u,  9u,  256u,  256u, 0u, 2u,
		{ XGPU_SCENERY_SH9_FLOOR_SYMBOLS, XGPU_SCENERY_SH9_PIPE },
		{ 0u, 0u }, { 0u, 1u } },
};

static void surface_synth_bake_ship_interiors_frame(void)
{
	static const uint16_t bw_lut[6] = { 512, 512, 256, 128, 128, 128 };
	static const uint16_t bh_lut[6] = { 512, 512, 256, 256, 128, 128 };
	static const uint16_t mw_lut[6] = { 512, 256, 256,  64,   0, 128 };
	static const uint16_t mh_lut[6] = { 512, 256, 256, 128,   0, 128 };
	uint32_t gen, mat_id, pair_idx, c;
	int pending = 0;
	int pair_present[XGPU_ASSET_SHIP_INTERIORS_BAKE_COUNT][2];
	uint32_t pair_mat[XGPU_ASSET_SHIP_INTERIORS_BAKE_COUNT][2];

	if (!surface_synth_enabled() || !surface_synth_ship_interiors_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.ship_interiors_scenery_gen)
	{
		synth.ship_interiors_scenery_gen = gen;
		synth.ship_interiors_scan_done = 0;
		synth.ship_interiors_retry_frames = 0u;
		memset(synth.ship_interiors_attached, 0, sizeof(synth.ship_interiors_attached));
	}
	if (synth.ship_interiors_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.ship_interiors_pipeline == VK_NULL_HANDLE)
		return;

	memset(pair_present, 0, sizeof(pair_present));
	memset(pair_mat, 0, sizeof(pair_mat));
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, p, cell;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_SHIP_INTERIORS || prof >= 6u)
			continue;
		p = prof >> 1u;
		cell = prof & 1u;
		if (!pair_present[p][cell])
		{
			pair_present[p][cell] = 1;
			pair_mat[p][cell] = mat_id;
		}
	}

	for (pair_idx = 0u; pair_idx < XGPU_ASSET_SHIP_INTERIORS_BAKE_COUNT; pair_idx++)
	{
		const struct surface_cov_weapons_pair_desc *pd = &surface_ship_interiors_pairs[pair_idx];
		struct surface_human_entry *se = &synth.ship_interiors_cache[pair_idx];
		struct xgpu_vulkan_image *base[2] = { NULL, NULL };
		struct xgpu_vulkan_image *multi[2] = { NULL, NULL };
		uint8_t valid[2] = { 0u, 0u };
		int any_present = 0, waiting = 0, any_ready = 0;

		for (c = 0u; c < 2u; c++)
			if (pair_present[pair_idx][c]) any_present = 1;
		if (!any_present || (se->normal_map && se->orm_map && se->norm_slot && se->orm_slot))
			continue;

		for (c = 0u; c < 2u; c++)
		{
			uint32_t prof = pd->cell_profiles[c];
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (!pair_present[pair_idx][c])
				continue;
			xgpu_vulkan_rt_textures_find_material(pair_mat[pair_idx][c]);
			src_b = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 0u);
			src_m = (mw_lut[prof] > 0u) ? xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 2u) : NULL;
			if (!src_b || (mw_lut[prof] > 0u && !src_m))
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			if (!bdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != bw_lut[prof] || bdesc->height != bh_lut[prof])
				continue;
			if (mw_lut[prof] > 0u)
			{
				mdesc = xgpu_vulkan_image_description(src_m);
				if (!mdesc || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
					mdesc->width != mw_lut[prof] || mdesc->height != mh_lut[prof])
					continue;
			}
			base[c] = src_b;
			multi[c] = src_m;
			valid[c] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.ship_interiors_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
		{
			pending = 1;
			continue;
		}
		if (any_ready && surface_synth_bake_quad_compute(synth.ship_interiors_pipeline,
			"lt2_surface_bake_ship_interiors.comp", "ship_interiors_pbr_pack_rgba8",
			pd, base, multi, valid, se))
		{
			memcpy(synth.ship_interiors_cell_valid[pair_idx], valid, sizeof(valid));
			synth.ship_interiors_baked_count++;
		}
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, p, cell;
		struct surface_human_entry *se;

		if (synth.ship_interiors_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_SHIP_INTERIORS || prof >= 6u)
			continue;
		p = prof >> 1u;
		cell = prof & 1u;
		se = &synth.ship_interiors_cache[p];
		if (se->normal_map && se->orm_map && se->norm_slot && se->orm_slot &&
			synth.ship_interiors_cell_valid[p][cell])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, se->norm_slot, se->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_SHIP_INTERIORS);
			synth.ship_interiors_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.ship_interiors_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.ship_interiors_scan_done = 1;
		if (synth.ship_interiors_baked_count > 0u && !synth.ship_interiors_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u Covenant Ship Interiors R1 2x1 PBR atlases with Toksvig mips",
				synth.ship_interiors_baked_count);
			synth.ship_interiors_logged = 1;
		}
	}
}

/* Wave 9C: Campaign Finale R1 (FAST 45) 4 pairs = 8 bindless slots (profiles 0..13 baked, 14..15 cleared lenses). */
static const struct surface_cov_weapons_pair_desc surface_finale_pairs[XGPU_ASSET_FINALE_BAKE_COUNT] = {
	{ 2048u, 1024u, 11u, 1024u, 1024u, 0u, 2u,
		{ XGPU_SCENERY_FN9_HALO_GUTS, XGPU_SCENERY_FN9_HALO_OUTER },
		{ 0u, 0u }, { 1u, 1u } },
	{ 1024u,  512u, 10u,  512u,  512u, 0u, 2u,
		{ XGPU_SCENERY_FN9_BULLETIN_BOARD, XGPU_SCENERY_FN9_HALO_INNER },
		{ 0u, 0u }, { 1u, 1u } },
	{ 1024u, 1024u, 10u,  512u,  512u, 0u, 4u,
		{ XGPU_SCENERY_FN9_OBJ_CHAIR, XGPU_SCENERY_FN9_EYE_TEST,
		  XGPU_SCENERY_FN9_B40_CTORCH, XGPU_SCENERY_FN9_INDEX },
		{ 0u, 0u, 0u, 0u }, { 1u, 1u, 0u, 1u } },
	{  512u, 1024u,  9u,  256u,  256u, 0u, 8u,
		{ XGPU_SCENERY_FN9_BATON, XGPU_SCENERY_FN9_TUBEWIRE,
		  XGPU_SCENERY_FN9_LOCKPICK, XGPU_SCENERY_FN9_HELMET_CHIP,
		  XGPU_SCENERY_FN9_SMALL_ROCK, XGPU_SCENERY_FN9_C10_LILYPAD,
		  XGPU_SCENERY_FN9_LOCK_LIGHT, XGPU_SCENERY_FN9_SIGNAL_LIGHT },
		{ 0u, 0u, 0u, 0u, 0u, 0u, 1u, 1u }, { 1u, 0u, 1u, 1u, 1u, 0u, 0u, 0u } },
};

static int surface_finale_profile_info(uint32_t prof, uint32_t *out_cell,
	uint32_t *out_bw, uint32_t *out_bh, uint32_t *out_mw, uint32_t *out_mh)
{
	static const uint8_t pair_lut[14] = { 0, 0, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3 };
	static const uint8_t cell_lut[14] = { 0, 1, 0, 1, 0, 1, 2, 3, 0, 1, 2, 3, 4, 5 };
	static const uint16_t bw_lut[14]  = { 1024, 512, 512, 512, 256, 256, 256, 256,  32, 16, 128, 128, 128, 128 };
	static const uint16_t bh_lut[14]  = {  512, 256, 256,  32, 256, 256, 256, 256, 128, 16, 128,  64,  64, 128 };
	static const uint16_t mw_lut[14]  = { 1024, 256, 512, 512, 256,  16,   0, 128,  32,  0,  64, 128,  64,   0 };
	static const uint16_t mh_lut[14]  = {  512, 128, 256,  32, 256,  16,   0, 128, 128,  0,  64,  64,  32,   0 };

	if (prof >= 14u)
		return -1;
	if (out_cell) *out_cell = (uint32_t)cell_lut[prof];
	if (out_bw)   *out_bw   = (uint32_t)bw_lut[prof];
	if (out_bh)   *out_bh   = (uint32_t)bh_lut[prof];
	if (out_mw)   *out_mw   = (uint32_t)mw_lut[prof];
	if (out_mh)   *out_mh   = (uint32_t)mh_lut[prof];
	return (int)pair_lut[prof];
}

static void surface_synth_bake_finale_frame(void)
{
	uint32_t gen, mat_id, pair_idx, c;
	int pending = 0;
	int pair_present[XGPU_ASSET_FINALE_BAKE_COUNT][SURFACE_QUAD_MAX_CELLS];
	uint32_t pair_mat[XGPU_ASSET_FINALE_BAKE_COUNT][SURFACE_QUAD_MAX_CELLS];

	if (!surface_synth_enabled() || !surface_synth_finale_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	if (gen != synth.finale_scenery_gen)
	{
		synth.finale_scenery_gen = gen;
		synth.finale_scan_done = 0;
		synth.finale_retry_frames = 0u;
		memset(synth.finale_attached, 0, sizeof(synth.finale_attached));
	}
	if (synth.finale_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() || synth.finale_pipeline == VK_NULL_HANDLE)
		return;

	memset(pair_present, 0, sizeof(pair_present));
	memset(pair_mat, 0, sizeof(pair_mat));
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, cell = 0u;
		int p;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_FINALE)
			continue;
		p = surface_finale_profile_info(prof, &cell, NULL, NULL, NULL, NULL);
		if (p < 0 || p >= (int)XGPU_ASSET_FINALE_BAKE_COUNT || cell >= SURFACE_QUAD_MAX_CELLS)
			continue;
		if (!pair_present[p][cell])
		{
			pair_present[p][cell] = 1;
			pair_mat[p][cell] = mat_id;
		}
	}

	for (pair_idx = 0u; pair_idx < XGPU_ASSET_FINALE_BAKE_COUNT; pair_idx++)
	{
		const struct surface_cov_weapons_pair_desc *pd = &surface_finale_pairs[pair_idx];
		struct surface_human_entry *fe = &synth.finale_cache[pair_idx];
		struct xgpu_vulkan_image *base[SURFACE_QUAD_MAX_CELLS] = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
		struct xgpu_vulkan_image *multi[SURFACE_QUAD_MAX_CELLS] = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
		uint8_t valid[SURFACE_QUAD_MAX_CELLS] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
		int any_present = 0, waiting = 0, any_ready = 0;

		for (c = 0u; c < pd->cell_count; c++)
			if (!pd->cell_clear_only[c] && pair_present[pair_idx][c]) any_present = 1;
		if (!any_present || (fe->normal_map && fe->orm_map && fe->norm_slot && fe->orm_slot))
			continue;

		for (c = 0u; c < pd->cell_count; c++)
		{
			uint32_t prof = pd->cell_profiles[c], bw = 0u, bh = 0u, mw = 0u, mh = 0u;
			const struct xgpu_vulkan_image_description *bdesc, *mdesc;
			struct xgpu_vulkan_image *src_b, *src_m;

			if (pd->cell_clear_only[c] || !pair_present[pair_idx][c])
				continue;
			if (surface_finale_profile_info(prof, NULL, &bw, &bh, &mw, &mh) < 0)
				continue;
			xgpu_vulkan_rt_textures_find_material(pair_mat[pair_idx][c]);
			src_b = xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 0u);
			src_m = (mw > 0u) ? xgpu_vulkan_rt_material_map(pair_mat[pair_idx][c], 2u) : NULL;
			if (!src_b || (mw > 0u && !src_m))
			{
				waiting = 1;
				continue;
			}
			bdesc = xgpu_vulkan_image_description(src_b);
			if (!bdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D ||
				bdesc->width != bw || bdesc->height != bh)
				continue;
			if (mw > 0u)
			{
				mdesc = xgpu_vulkan_image_description(src_m);
				if (!mdesc || mdesc->type != XGPU_VULKAN_IMAGE_2D ||
					mdesc->width != mw || mdesc->height != mh)
					continue;
			}
			base[c] = src_b;
			multi[c] = src_m;
			valid[c] = 1u;
			any_ready = 1;
		}
		if (waiting && synth.finale_retry_frames + 1u < SURFACE_HUMAN_RETRY_LIMIT)
		{
			pending = 1;
			continue;
		}
		if (any_ready && surface_synth_bake_quad_compute(synth.finale_pipeline,
			"lt2_surface_bake_finale.comp", "finale_pbr_pack_rgba8",
			pd, base, multi, valid, fe))
		{
			memcpy(synth.finale_cell_valid[pair_idx], valid, sizeof(valid));
			synth.finale_baked_count++;
		}
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t prof = 0u, cell = 0u;
		int p;
		struct surface_human_entry *fe;

		if (synth.finale_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, &prof) != XGPU_SCENERY_FAMILY_FINALE)
			continue;
		p = surface_finale_profile_info(prof, &cell, NULL, NULL, NULL, NULL);
		if (p < 0 || p >= (int)XGPU_ASSET_FINALE_BAKE_COUNT || cell >= SURFACE_QUAD_MAX_CELLS)
		{
			synth.finale_attached[mat_id] = 1u;
			continue;
		}
		fe = &synth.finale_cache[p];
		if (fe->normal_map && fe->orm_map && fe->norm_slot && fe->orm_slot &&
			synth.finale_cell_valid[p][cell])
		{
			xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, fe->norm_slot, fe->orm_slot,
				(uint8_t)XGPU_SCENERY_FAMILY_FINALE);
			synth.finale_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.finale_retry_frames >= SURFACE_HUMAN_RETRY_LIMIT)
	{
		synth.finale_scan_done = 1;
		if (synth.finale_baked_count > 0u && !synth.finale_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u Campaign Finale R1 PBR atlases with Toksvig mips",
				synth.finale_baked_count);
			synth.finale_logged = 1;
		}
	}
}

int xgpu_vulkan_surface_synth_resolve_wave4_weapon(uint32_t mat_id,
	struct xgpu_surface_synth_result *out,
	uint32_t *out_draw_code)
{
	uint32_t fam, prof = 0u;

	if (out_draw_code)
		*out_draw_code = 0u;
	if (!out || mat_id >= PBR_MATERIALS_MAX || !surface_synth_enabled())
		return 0;
	fam = xgpu_vulkan_lt2_material_scenery(mat_id, &prof);
	if (fam == XGPU_SCENERY_FAMILY_COV_WEAPONS)
	{
		uint32_t cell = 0u;
		int p;
		struct surface_human_entry *cw;

		if (!surface_synth_cov_weapons_enabled())
			return 0;
		p = surface_cov_weapons_profile_to_cell(prof, &cell);
		if (p < 0 || p >= (int)XGPU_ASSET_COV_WEAPONS_BAKE_COUNT || cell >= 4u)
			return 0;
		if (!synth.cov_weapons_claimed[mat_id])
			return synth.cov_weapons_scan_done ? 0 : -1;
		cw = &synth.cov_weapons_cache[p];
		if (!cw->normal_map || !cw->orm_map || !cw->norm_slot || !cw->orm_slot ||
			!synth.cov_weapons_cell_valid[p][cell] || !synth.linear_sampler)
			return 0;
		out->normal_map = cw->normal_map;
		out->orm_map = cw->orm_map;
		out->sampler = synth.linear_sampler;
		out->norm_slot = cw->norm_slot;
		out->orm_slot = cw->orm_slot;
		out->baked_now = 0;
		if (out_draw_code)
			*out_draw_code = 1u + prof;
		return 1;
	}
	if (fam == XGPU_SCENERY_FAMILY_FP_AR)
	{
		int side = 0, p;
		struct surface_human_entry *ae;

		if (!surface_synth_fp_ar_enabled())
			return 0;
		p = surface_fp_ar_profile_to_pair(prof, &side, NULL, NULL);
		if (p < 0 || p >= (int)XGPU_ASSET_FP_AR_BAKE_COUNT)
			return 0;
		if (!synth.fp_ar_claimed[mat_id])
			return synth.fp_ar_scan_done ? 0 : -1;
		ae = &synth.fp_ar_cache[p];
		if (!ae->normal_map || !ae->orm_map || !ae->norm_slot || !ae->orm_slot ||
			!synth.fp_ar_cell_valid[p][side] || !synth.linear_sampler)
			return 0;
		out->normal_map = ae->normal_map;
		out->orm_map = ae->orm_map;
		out->sampler = synth.linear_sampler;
		out->norm_slot = ae->norm_slot;
		out->orm_slot = ae->orm_slot;
		out->baked_now = 0;
		if (out_draw_code)
			*out_draw_code = 13u + prof;
		return 1;
	}
	if (fam == XGPU_SCENERY_FAMILY_FP_HANDS)
	{
		int side;
		struct surface_human_entry *he;

		if (!surface_synth_fp_hands_enabled() || prof > 2u)
			return 0;
		side = (prof == XGPU_SCENERY_FP_HANDS_RUBBER) ? 1 : 0;
		if (!synth.fp_hands_claimed[mat_id])
			return synth.fp_hands_scan_done ? 0 : -1;
		he = &synth.fp_hands_cache;
		if (!he->normal_map || !he->orm_map || !he->norm_slot || !he->orm_slot ||
			!synth.fp_hands_cell_valid[side] || !synth.linear_sampler)
			return 0;
		out->normal_map = he->normal_map;
		out->orm_map = he->orm_map;
		out->sampler = synth.linear_sampler;
		out->norm_slot = he->norm_slot;
		out->orm_slot = he->orm_slot;
		out->baked_now = 0;
		if (out_draw_code)
			*out_draw_code = 17u + prof;
		return 1;
	}
	if (fam == XGPU_SCENERY_FAMILY_MAGNUM)
	{
		struct surface_human_entry *me;

		if (!surface_synth_magnum_enabled() || prof >= 4u)
			return 0;
		if (!synth.magnum_claimed[mat_id])
			return synth.magnum_scan_done ? 0 : -1;
		me = &synth.magnum_cache;
		if (!me->normal_map || !me->orm_map || !me->norm_slot || !me->orm_slot ||
			!synth.magnum_cell_valid[prof] || !synth.linear_sampler)
			return 0;
		out->normal_map = me->normal_map;
		out->orm_map = me->orm_map;
		out->sampler = synth.linear_sampler;
		out->norm_slot = me->norm_slot;
		out->orm_slot = me->orm_slot;
		out->baked_now = 0;
		if (out_draw_code)
			*out_draw_code = 20u + prof;
		return 1;
	}
	if (fam == XGPU_SCENERY_FAMILY_UNSC_ARSENAL)
	{
		uint32_t cell = 0u;
		int p;
		struct surface_human_entry *ue;

		if (!surface_synth_unsc_arsenal_enabled())
			return 0;
		p = surface_unsc_arsenal_profile_info(prof, &cell, NULL, NULL, NULL, NULL);
		if (p < 0 || p >= (int)SURFACE_UNSC_ARSENAL_RETAIL_PAIRS || cell >= 4u)
			return 0;
		if (!synth.unsc_arsenal_claimed[mat_id])
			return synth.unsc_arsenal_scan_done ? 0 : -1;
		ue = &synth.unsc_arsenal_cache[p];
		if (!ue->normal_map || !ue->orm_map || !ue->norm_slot || !ue->orm_slot ||
			!synth.unsc_arsenal_cell_valid[p][cell] || !synth.linear_sampler)
			return 0;
		out->normal_map = ue->normal_map;
		out->orm_map = ue->orm_map;
		out->sampler = synth.linear_sampler;
		out->norm_slot = ue->norm_slot;
		out->orm_slot = ue->orm_slot;
		out->baked_now = 0;
		if (out_draw_code)
			*out_draw_code = 24u + prof;
		return 1;
	}
	return 0;
}

static void surface_synth_query_terrain_env(int *out_has_sun, float out_sun_dir[3],
	int *out_has_water_z, float *out_water_z)
{
	const struct xgpu_vulkan_lt2_light *lights = NULL;
	int count, i;
	float best_luma = -1.0f;
	int has_sun = 0;
	float sun_dir[3] = { 0.42f, 0.35f, 0.837f };
	float water_z = 0.0f;
	int has_water_z = xgpu_vulkan_scenery_water_z(&water_z);

	count = xgpu_vulkan_lt2_lights_still(&lights);
	if (lights && count > 0)
	{
		for (i = 0; i < count; i++)
		{
			int shape = (int)(lights[i].axis[3] + 0.5f);
			float sx, sy, sz, slen, luma;

			if (shape != LT2_LIGHT_SUN)
				continue;
			sx = lights[i].axis[0];
			sy = lights[i].axis[1];
			sz = lights[i].axis[2];
			slen = sqrtf(sx * sx + sy * sy + sz * sz);
			if (!(slen > 1.0e-5f))
				continue;
			luma = 0.2126f * lights[i].colour[0] +
				0.7152f * lights[i].colour[1] +
				0.0722f * lights[i].colour[2];
			if (!has_sun || luma > best_luma)
			{
				best_luma = luma;
				sun_dir[0] = sx / slen;
				sun_dir[1] = sy / slen;
				sun_dir[2] = sz / slen;
				has_sun = 1;
			}
		}
	}

	if (out_has_sun)
		*out_has_sun = has_sun;
	if (out_sun_dir)
		memcpy(out_sun_dir, sun_dir, sizeof(sun_dir));
	if (out_has_water_z)
		*out_has_water_z = has_water_z;
	if (out_water_z)
		*out_water_z = has_water_z ? water_z : 0.0f;
}

static int surface_synth_publish_terrain_luts(void)
{
	static const uint32_t usages[SURFACE_TERRAIN_LUT_COUNT] = {
		XGPU_VULKAN_RT_HOST_TEX_NORMAL, /* 0: noise (RGBA8, snorm8-packed) */
		XGPU_VULKAN_RT_HOST_TEX_NORMAL, /* 1: voronoi (RGBA8, snorm8-packed) */
		XGPU_VULKAN_RT_HOST_TEX_NORMAL, /* 2: beach_ripple (RGBA8, snorm8-packed) */
		XGPU_VULKAN_RT_HOST_TEX_NORMAL, /* 3: beach_micro_norm (RGBA8) */
		XGPU_VULKAN_RT_HOST_TEX_MASK,   /* 4: beach_micro_orm (RGBA8) */
		XGPU_VULKAN_RT_HOST_TEX_NORMAL, /* 5: ground_micro_norm (RGBA8) */
		XGPU_VULKAN_RT_HOST_TEX_MASK,   /* 6: ground_micro_orm (RGBA8) */
		XGPU_VULKAN_RT_HOST_TEX_NORMAL, /* 7: turf_micro_norm (RGBA8: clumped canopy normals + POM height) */
		XGPU_VULKAN_RT_HOST_TEX_MASK,   /* 8: turf_micro_orm (RGBA8: thatch cavity AO, waxy-tip rough, tip density, albedo mod) */
		XGPU_VULKAN_RT_HOST_TEX_NORMAL, /* 9: rock_micro_norm (RGBA8) */
		XGPU_VULKAN_RT_HOST_TEX_MASK,   /* 10: rock_micro_orm (RGBA8) */
		XGPU_VULKAN_RT_HOST_TEX_NORMAL, /* 11: snow_micro_norm (RGBA8) */
		XGPU_VULKAN_RT_HOST_TEX_MASK,   /* 12: snow_micro_orm (RGBA8) */
		XGPU_VULKAN_RT_HOST_TEX_NORMAL, /* 13: cliff_strata_norm (RGBA8) */
		XGPU_VULKAN_RT_HOST_TEX_MASK,   /* 14: cliff_strata_orm (RGBA8) */
	};
	struct xgpu_pbr_material lut_mat;
	uint16_t slots[SURFACE_TERRAIN_LUT_COUNT];
	int has_sun = 0, has_water_z = 0;
	float sun_dir[3], water_z = 0.0f;
	uint32_t i;

	if (!xgpu_vulkan_rt_ready())
		return 0;
	for (i = 0u; i < SURFACE_TERRAIN_LUT_COUNT; i++)
	{
		if (!synth.terrain_imgs[i])
			return 0;
		slots[i] = xgpu_vulkan_rt_register_host_image(synth.terrain_imgs[i], usages[i]);
		if (slots[i] == 0u)
			return 0;
	}
	surface_synth_query_terrain_env(&has_sun, sun_dir, &has_water_z, &water_z);
	memcpy(synth.terrain_slots, slots, sizeof(slots));
	synth.terrain_has_sun = has_sun;
	memcpy(synth.terrain_sun_dir, sun_dir, sizeof(sun_dir));
	synth.terrain_has_water_z = has_water_z;
	synth.terrain_water_z = water_z;

	memset(&lut_mat, 0, sizeof(lut_mat));
	lut_mat.header = XGPU_SURFACE_SYNTH_TERRAIN_LUT_MAGIC;
	lut_mat.flags = (has_sun ? 1u : 0u) | (has_water_z ? 2u : 0u);
	lut_mat.slots_01 = (uint32_t)slots[0] | ((uint32_t)slots[1] << 16u);
	lut_mat.slots_23 = (uint32_t)slots[2] | ((uint32_t)slots[3] << 16u);
	lut_mat.slots_45 = (uint32_t)slots[4] | ((uint32_t)slots[5] << 16u);
	lut_mat.slots_67 = (uint32_t)slots[6] | ((uint32_t)slots[7] << 16u);
	lut_mat.slots_89 = (uint32_t)slots[8] | ((uint32_t)slots[9] << 16u);
	lut_mat.f0_perp_rg = (uint32_t)slots[10] | ((uint32_t)slots[11] << 16u);
	lut_mat.f0_perp_b_rough = (uint32_t)slots[12] | ((uint32_t)slots[13] << 16u);
	lut_mat.f0_para_rg = (uint32_t)slots[14];
	/* Words 16..19 carry live directional sun vector + BSP waterline Z for terrain/cliff/rock horizon shadows. */
	lut_mat.uv_scale_0[0] = sun_dir[0];
	lut_mat.uv_scale_0[1] = sun_dir[1];
	lut_mat.uv_scale_1[0] = sun_dir[2];
	lut_mat.uv_scale_1[1] = water_z;
	xgpu_vulkan_lt2_materials_set_synthetic(XGPU_SURFACE_SYNTH_TERRAIN_LUT_MAT_ID, &lut_mat);
	return 1;
}

static int surface_synth_bake_terrain_all(void)
{
	static const int is_orm[SURFACE_TERRAIN_LUT_COUNT] = {
		0, 0, 0, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1
	};
	static const uint32_t pass_primary[SURFACE_TERRAIN_PASS_COUNT] = {
		0u, 1u, 2u, 3u, 5u, 7u, 9u, 11u, 13u
	};
	static const uint32_t pass_orm[SURFACE_TERRAIN_PASS_COUNT] = {
		4u, 4u, 4u, 4u, 6u, 8u, 10u, 12u, 14u
	};
	uint32_t bake_size = XGPU_SURFACE_SYNTH_TERRAIN_BAKE_SIZE;
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *imgs[SURFACE_TERRAIN_LUT_COUNT];
	VkImageView views[SURFACE_TERRAIN_LUT_COUNT];
	VkDescriptorPoolSize psize;
	VkDescriptorPoolCreateInfo pinfo;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkDescriptorSetLayout layouts[SURFACE_TERRAIN_PASS_COUNT];
	VkDescriptorSet sets[SURFACE_TERRAIN_PASS_COUNT];
	VkDescriptorSetAllocateInfo ainfo;
	VkCommandBuffer cmd;
	uint32_t i, p;

	if (!surface_synth_compute_ready() || synth.terrain_pipeline == VK_NULL_HANDLE)
		return 0;

	memset(imgs, 0, sizeof(imgs));
	memset(views, 0, sizeof(views));

	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	idesc.width = bake_size;
	idesc.height = bake_size;
	idesc.depth_or_layers = 1u;
	idesc.levels = mip_count(bake_size, bake_size);

	for (i = 0u; i < SURFACE_TERRAIN_LUT_COUNT; i++)
	{
		idesc.format = is_orm[i] ? XGPU_VULKAN_FORMAT_RGBA8 : XGPU_VULKAN_FORMAT_RGBA16F;
		imgs[i] = xgpu_vulkan_image_create(&idesc);
		if (!imgs[i] || !xgpu_vulkan_image_storage(imgs[i]))
			goto fail;
		views[i] = synth_make_mip_view(imgs[i], 0u);
		if (views[i] == VK_NULL_HANDLE)
			goto fail;
	}

	memset(&psize, 0, sizeof(psize));
	psize.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	psize.descriptorCount = SURFACE_TERRAIN_PASS_COUNT * 2u;
	memset(&pinfo, 0, sizeof(pinfo));
	pinfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pinfo.maxSets = SURFACE_TERRAIN_PASS_COUNT;
	pinfo.poolSizeCount = 1u;
	pinfo.pPoolSizes = &psize;
	if (synth.vkCreateDescriptorPool(synth.vk_device, &pinfo, NULL, &pool) != VK_SUCCESS)
		goto fail;

	for (p = 0u; p < SURFACE_TERRAIN_PASS_COUNT; p++)
		layouts[p] = synth.terrain_set_layout;
	memset(&ainfo, 0, sizeof(ainfo));
	ainfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	ainfo.descriptorPool = pool;
	ainfo.descriptorSetCount = SURFACE_TERRAIN_PASS_COUNT;
	ainfo.pSetLayouts = layouts;
	if (synth.vkAllocateDescriptorSets(synth.vk_device, &ainfo, sets) != VK_SUCCESS)
		goto fail;

	for (p = 0u; p < SURFACE_TERRAIN_PASS_COUNT; p++)
	{
		VkDescriptorImageInfo di[2];
		VkWriteDescriptorSet writes[2];
		uint32_t k;

		memset(di, 0, sizeof(di));
		di[0].imageView = views[pass_primary[p]];
		di[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		di[1].imageView = views[pass_orm[p]];
		di[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		memset(writes, 0, sizeof(writes));
		for (k = 0u; k < 2u; k++)
		{
			writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			writes[k].dstSet = sets[p];
			writes[k].dstBinding = k;
			writes[k].descriptorCount = 1u;
			writes[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			writes[k].pImageInfo = &di[k];
		}
		synth.vkUpdateDescriptorSets(synth.vk_device, 2u, writes, 0u, NULL);
	}

	xgpu_vulkan_outside_kernel("lt2_surface_bake_terrain.comp");
	cmd = xgpu_vulkan_outside_begin(NULL, 0u, imgs, SURFACE_TERRAIN_LUT_COUNT);
	xgpu_vulkan_outside_kernel(NULL);
	synth.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, synth.terrain_pipeline);
	for (p = 0u; p < SURFACE_TERRAIN_PASS_COUNT; p++)
	{
		uint32_t params[4];

		params[0] = bake_size;
		params[1] = bake_size;
		params[2] = p;
		params[3] = 0u;
		synth.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
			synth.terrain_pipe_layout, 0u, 1u, &sets[p], 0u, NULL);
		synth.vkCmdPushConstants(cmd, synth.terrain_pipe_layout,
			VK_SHADER_STAGE_COMPUTE_BIT, 0u, (uint32_t)sizeof(params), params);
		synth.vkCmdDispatch(cmd, (bake_size + 7u) / 8u, (bake_size + 7u) / 8u, 1u);
	}
	xgpu_vulkan_outside_end(cmd);

	synth_retire_push(pool, VK_NULL_HANDLE, views, SURFACE_TERRAIN_LUT_COUNT, xgpu_vulkan_serial());
	pool = VK_NULL_HANDLE;
	memset(views, 0, sizeof(views));

	/* Linear box mips for signed noise, Voronoi bisector, and ripple slope/shadow LUTs */
	xgpu_vulkan_image_make_levels(imgs[0], 1);
	xgpu_vulkan_image_make_levels(imgs[1], 1);
	xgpu_vulkan_image_make_levels(imgs[2], 1);

	/* Physical Toksvig normal-variance roughness mip chains for all 6 biome micro-PBR pairs */
	surface_synth_generate_mips(imgs[3], imgs[4]);
	surface_synth_generate_mips(imgs[5], imgs[6]);
	surface_synth_generate_mips(imgs[7], imgs[8]);
	surface_synth_generate_mips(imgs[9], imgs[10]);
	surface_synth_generate_mips(imgs[11], imgs[12]);
	surface_synth_generate_mips(imgs[13], imgs[14]);

	/* Wave 60B + 74A: Repack all 15 terrain LUTs (9 RGBA16F primaries + 6 RGBA8 ORMs) into
	 * permanent sampled-only RGBA8 textures (no STORAGE_BIT -> hardware DCC enabled on all 15). */
	surface_synth_repack_sampled_rgba8(imgs, SURFACE_TERRAIN_LUT_COUNT, "terrain_lut_pack_rgba8");

	for (i = 0u; i < SURFACE_TERRAIN_LUT_COUNT; i++)
		synth.terrain_imgs[i] = imgs[i];
	if (!surface_synth_publish_terrain_luts())
	{
		for (i = 0u; i < SURFACE_TERRAIN_LUT_COUNT; i++)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.terrain_imgs[i]);
			xgpu_vulkan_image_destroy(synth.terrain_imgs[i]);
			synth.terrain_imgs[i] = NULL;
			synth.terrain_slots[i] = 0u;
		}
		return 0;
	}
	synth.terrain_baked = 1;
	return 1;

fail:
	if (pool != VK_NULL_HANDLE)
		synth.vkDestroyDescriptorPool(synth.vk_device, pool, NULL);
	for (i = 0u; i < SURFACE_TERRAIN_LUT_COUNT; i++)
	{
		if (views[i] != VK_NULL_HANDLE)
			synth.vkDestroyImageView(synth.vk_device, views[i], NULL);
		if (imgs[i])
			xgpu_vulkan_image_destroy(imgs[i]);
	}
	return 0;
}

static void surface_synth_bake_terrain_frame(void)
{
	uint32_t gen, mat_id;
	int needs_terrain = 0;

	if (!surface_synth_enabled() || !surface_synth_terrain_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_terrain_gen();
	if (gen == 0u)
		return;

	if (synth.terrain_baked)
	{
		uint16_t cur0 = xgpu_vulkan_rt_register_host_image(synth.terrain_imgs[0],
			XGPU_VULKAN_RT_HOST_TEX_NORMAL);
		int has_sun = 0, has_water_z = 0;
		float sun_dir[3], water_z = 0.0f;
		int env_changed;

		surface_synth_query_terrain_env(&has_sun, sun_dir, &has_water_z, &water_z);
		env_changed = (has_sun != synth.terrain_has_sun) ||
			(has_water_z != synth.terrain_has_water_z) ||
			(has_sun && (sun_dir[0] * synth.terrain_sun_dir[0] +
				sun_dir[1] * synth.terrain_sun_dir[1] +
				sun_dir[2] * synth.terrain_sun_dir[2]) < 0.9999f) ||
			(has_water_z && fabsf(water_z - synth.terrain_water_z) > 1.0e-3f);
		if (gen != synth.terrain_scenery_gen || cur0 != synth.terrain_slots[0] || env_changed)
		{
			synth.terrain_scenery_gen = gen;
			surface_synth_publish_terrain_luts();
		}
		return;
	}

	if (gen != synth.terrain_scenery_gen)
	{
		synth.terrain_scenery_gen = gen;
		synth.terrain_scan_done = 0;
	}
	if (synth.terrain_scan_done)
		return;

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		uint32_t fam = xgpu_vulkan_lt2_material_scenery(mat_id, NULL);

		if (fam == XGPU_SCENERY_FAMILY_TERRAIN ||
			fam == XGPU_SCENERY_FAMILY_CLIFF ||
			fam == XGPU_SCENERY_FAMILY_ROCK ||
			fam == XGPU_SCENERY_FAMILY_FLORA_BARK ||
			fam == XGPU_SCENERY_FAMILY_FLORA_LEAF)
		{
			needs_terrain = 1;
			break;
		}
	}
	if (!needs_terrain)
	{
		synth.terrain_scan_done = 1;
		return;
	}
	if (!surface_synth_compute_ready() || synth.terrain_pipeline == VK_NULL_HANDLE)
		return;

	if (surface_synth_bake_terrain_all() && !synth.terrain_logged)
	{
		host_logf(HOST_LOG_INFO,
			"surface_synth: baked %ux%u terrain/rock PBR LUTs (%u textures, 6 Toksvig pairs, slots %u..%u)",
			XGPU_SURFACE_SYNTH_TERRAIN_BAKE_SIZE, XGPU_SURFACE_SYNTH_TERRAIN_BAKE_SIZE,
			SURFACE_TERRAIN_LUT_COUNT,
			(unsigned)synth.terrain_slots[SURFACE_TERRAIN_LUT_COUNT - 1u],
			(unsigned)synth.terrain_slots[0]);
		synth.terrain_logged = 1;
	}
	synth.terrain_scan_done = 1;
}

static int surface_synth_publish_arch_luts(void)
{
	struct xgpu_pbr_material lut_mat;
	uint16_t slots[SURFACE_ARCH_LUT_COUNT];
	uint32_t i;

	if (!xgpu_vulkan_rt_ready())
		return 0;
	for (i = 0u; i < SURFACE_ARCH_LUT_COUNT; i++)
	{
		uint32_t usage = (i & 1u) ? XGPU_VULKAN_RT_HOST_TEX_MASK : XGPU_VULKAN_RT_HOST_TEX_NORMAL;

		if (!synth.arch_imgs[i])
			return 0;
		slots[i] = xgpu_vulkan_rt_register_host_image(synth.arch_imgs[i], usage);
		if (slots[i] == 0u)
			return 0;
	}
	memcpy(synth.arch_slots, slots, sizeof(slots));

	/* Exact PbrMaterials[4094] 4-faction LUT directory ABI:
	 *   words[0] (header):   0x41524300u ("ARC\0")
	 *   words[1] (flags):    slot_forerunner_norm | (slot_forerunner_orm << 16u)
	 *   words[2] (slots_01): slot_covenant_norm   | (slot_covenant_orm   << 16u)
	 *   words[3] (slots_23): slot_unsc_norm       | (slot_unsc_orm       << 16u)
	 *   words[4] (slots_45): slot_flood_norm      | (slot_flood_orm      << 16u) */
	memset(&lut_mat, 0, sizeof(lut_mat));
	lut_mat.header = XGPU_SURFACE_SYNTH_ARCH_LUT_MAGIC;
	lut_mat.flags = (uint32_t)slots[0] | ((uint32_t)slots[1] << 16u);
	lut_mat.slots_01 = (uint32_t)slots[2] | ((uint32_t)slots[3] << 16u);
	lut_mat.slots_23 = (uint32_t)slots[4] | ((uint32_t)slots[5] << 16u);
	lut_mat.slots_45 = (uint32_t)slots[6] | ((uint32_t)slots[7] << 16u);
	xgpu_vulkan_lt2_materials_set_synthetic(XGPU_SURFACE_SYNTH_ARCH_LUT_MAT_ID, &lut_mat);
	return 1;
}

static int surface_synth_bake_arch_all(void)
{
	uint32_t bake_size = XGPU_SURFACE_SYNTH_ARCH_BAKE_SIZE;
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *imgs[SURFACE_ARCH_LUT_COUNT];
	VkImageView views[SURFACE_ARCH_LUT_COUNT];
	VkDescriptorPoolSize psize;
	VkDescriptorPoolCreateInfo pinfo;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkDescriptorSetLayout layouts[SURFACE_ARCH_PASS_COUNT];
	VkDescriptorSet sets[SURFACE_ARCH_PASS_COUNT];
	VkDescriptorSetAllocateInfo ainfo;
	VkCommandBuffer cmd;
	uint32_t i, p;

	if (!surface_synth_compute_ready() || synth.arch_pipeline == VK_NULL_HANDLE)
		return 0;

	memset(imgs, 0, sizeof(imgs));
	memset(views, 0, sizeof(views));

	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	idesc.width = bake_size;
	idesc.height = bake_size;
	idesc.depth_or_layers = 1u;
	idesc.levels = mip_count(bake_size, bake_size);

	for (i = 0u; i < SURFACE_ARCH_LUT_COUNT; i++)
	{
		idesc.format = (i & 1u) ? XGPU_VULKAN_FORMAT_RGBA8 : XGPU_VULKAN_FORMAT_RGBA16F;
		imgs[i] = xgpu_vulkan_image_create(&idesc);
		if (!imgs[i] || !xgpu_vulkan_image_storage(imgs[i]))
			goto fail;
		views[i] = synth_make_mip_view(imgs[i], 0u);
		if (views[i] == VK_NULL_HANDLE)
			goto fail;
	}

	memset(&psize, 0, sizeof(psize));
	psize.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	psize.descriptorCount = SURFACE_ARCH_PASS_COUNT * 2u;
	memset(&pinfo, 0, sizeof(pinfo));
	pinfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pinfo.maxSets = SURFACE_ARCH_PASS_COUNT;
	pinfo.poolSizeCount = 1u;
	pinfo.pPoolSizes = &psize;
	if (synth.vkCreateDescriptorPool(synth.vk_device, &pinfo, NULL, &pool) != VK_SUCCESS)
		goto fail;

	for (p = 0u; p < SURFACE_ARCH_PASS_COUNT; p++)
		layouts[p] = synth.terrain_set_layout;
	memset(&ainfo, 0, sizeof(ainfo));
	ainfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	ainfo.descriptorPool = pool;
	ainfo.descriptorSetCount = SURFACE_ARCH_PASS_COUNT;
	ainfo.pSetLayouts = layouts;
	if (synth.vkAllocateDescriptorSets(synth.vk_device, &ainfo, sets) != VK_SUCCESS)
		goto fail;

	for (p = 0u; p < SURFACE_ARCH_PASS_COUNT; p++)
	{
		VkDescriptorImageInfo di[2];
		VkWriteDescriptorSet writes[2];
		uint32_t k;

		memset(di, 0, sizeof(di));
		di[0].imageView = views[p * 2u];
		di[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		di[1].imageView = views[p * 2u + 1u];
		di[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		memset(writes, 0, sizeof(writes));
		for (k = 0u; k < 2u; k++)
		{
			writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			writes[k].dstSet = sets[p];
			writes[k].dstBinding = k;
			writes[k].descriptorCount = 1u;
			writes[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			writes[k].pImageInfo = &di[k];
		}
		synth.vkUpdateDescriptorSets(synth.vk_device, 2u, writes, 0u, NULL);
	}

	xgpu_vulkan_outside_kernel("lt2_surface_bake_arch.comp");
	cmd = xgpu_vulkan_outside_begin(NULL, 0u, imgs, SURFACE_ARCH_LUT_COUNT);
	xgpu_vulkan_outside_kernel(NULL);
	synth.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, synth.arch_pipeline);
	for (p = 0u; p < SURFACE_ARCH_PASS_COUNT; p++)
	{
		uint32_t params[4];

		params[0] = bake_size;
		params[1] = bake_size;
		params[2] = p;
		params[3] = 0u;
		synth.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
			synth.terrain_pipe_layout, 0u, 1u, &sets[p], 0u, NULL);
		synth.vkCmdPushConstants(cmd, synth.terrain_pipe_layout,
			VK_SHADER_STAGE_COMPUTE_BIT, 0u, (uint32_t)sizeof(params), params);
		synth.vkCmdDispatch(cmd, (bake_size + 7u) / 8u, (bake_size + 7u) / 8u, 1u);
	}
	xgpu_vulkan_outside_end(cmd);

	synth_retire_push(pool, VK_NULL_HANDLE, views, SURFACE_ARCH_LUT_COUNT, xgpu_vulkan_serial());
	pool = VK_NULL_HANDLE;
	memset(views, 0, sizeof(views));

	/* Full physical Toksvig normal-variance roughness mip chains for all 4 faction pairs. */
	for (p = 0u; p < SURFACE_ARCH_PASS_COUNT; p++)
		surface_synth_generate_mips(imgs[p * 2u], imgs[p * 2u + 1u]);
	surface_synth_repack_sampled_rgba8(imgs, SURFACE_ARCH_LUT_COUNT, "arch_lut_pack_rgba8");

	for (i = 0u; i < SURFACE_ARCH_LUT_COUNT; i++)
		synth.arch_imgs[i] = imgs[i];
	if (!surface_synth_publish_arch_luts())
	{
		for (i = 0u; i < SURFACE_ARCH_LUT_COUNT; i++)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.arch_imgs[i]);
			xgpu_vulkan_image_destroy(synth.arch_imgs[i]);
			synth.arch_imgs[i] = NULL;
			synth.arch_slots[i] = 0u;
		}
		return 0;
	}
	synth.arch_generation = xgpu_vulkan_lt_kernels_generation();
	synth.arch_reloads = xgpu_vulkan_lt_shaders_reloads();
	synth.arch_baked = 1;
	return 1;

fail:
	if (pool != VK_NULL_HANDLE)
		synth.vkDestroyDescriptorPool(synth.vk_device, pool, NULL);
	for (i = 0u; i < SURFACE_ARCH_LUT_COUNT; i++)
	{
		if (views[i] != VK_NULL_HANDLE)
			synth.vkDestroyImageView(synth.vk_device, views[i], NULL);
		if (imgs[i])
			xgpu_vulkan_image_destroy(imgs[i]);
	}
	return 0;
}

static void surface_synth_bake_arch_frame(void)
{
	uint32_t gen, mat_id;
	int needs_arch = 0;

	if (!surface_synth_enabled() || !surface_synth_arch_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_arch_gen();
	if (gen == 0u)
		return;

	/* Re-publish cached device-lifetime 4-faction LUTs on map reload in 0 ms. */
	if (synth.arch_baked)
	{
		unsigned kgen = xgpu_vulkan_lt_kernels_generation();
		unsigned kreloads = xgpu_vulkan_lt_shaders_reloads();

		if (kgen != synth.arch_generation || kreloads != synth.arch_reloads)
		{
			uint32_t i;

			for (i = 0u; i < SURFACE_ARCH_LUT_COUNT; i++)
			{
				if (synth.arch_imgs[i])
				{
					xgpu_vulkan_rt_unregister_host_image(synth.arch_imgs[i]);
					xgpu_vulkan_image_destroy(synth.arch_imgs[i]);
					synth.arch_imgs[i] = NULL;
				}
				synth.arch_slots[i] = 0u;
			}
			synth.arch_baked = 0;
			synth.arch_scan_done = 0;
			synth.arch_retry_frames = 0u;
			synth.arch_logged = 0;
		}
		else
		{
			uint16_t cur0 = xgpu_vulkan_rt_register_host_image(synth.arch_imgs[0],
				XGPU_VULKAN_RT_HOST_TEX_NORMAL);

			if (gen != synth.arch_scenery_gen || cur0 != synth.arch_slots[0])
			{
				synth.arch_scenery_gen = gen;
				surface_synth_publish_arch_luts();
			}
			return;
		}
	}

	if (gen != synth.arch_scenery_gen)
	{
		synth.arch_scenery_gen = gen;
		synth.arch_scan_done = 0;
		synth.arch_retry_frames = 0u;
	}
	if (synth.arch_scan_done)
		return;

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		if (xgpu_vulkan_lt2_material_scenery(mat_id, NULL) == XGPU_SCENERY_FAMILY_ARCH)
		{
			needs_arch = 1;
			break;
		}
	}
	if (!needs_arch)
	{
		if (++synth.arch_retry_frames >= SURFACE_ARCH_RETRY_LIMIT)
			synth.arch_scan_done = 1;
		return;
	}
	if (!surface_synth_compute_ready() || synth.arch_pipeline == VK_NULL_HANDLE)
		return;

	if (surface_synth_bake_arch_all() && !synth.arch_logged)
	{
		host_logf(HOST_LOG_INFO,
			"surface_synth: baked %ux%u 4-faction arch PBR LUTs (%u textures, 4 Toksvig pairs, slots %u..%u)",
			XGPU_SURFACE_SYNTH_ARCH_BAKE_SIZE, XGPU_SURFACE_SYNTH_ARCH_BAKE_SIZE,
			SURFACE_ARCH_LUT_COUNT,
			(unsigned)synth.arch_slots[SURFACE_ARCH_LUT_COUNT - 1u],
			(unsigned)synth.arch_slots[0]);
		synth.arch_logged = 1;
	}
	synth.arch_scan_done = 1;
}

/* ---------- Hero UNSC Pillar of Autumn 2K BSP Tile Baker (On-Demand, Hardware Repeat) ---------- */

static int surface_synth_hero_bsp_unsc_enabled(void)
{
	const char *env = getenv("HALO_HERO_BSP");

	if (env && env[0])
		return strcmp(env, "0") != 0 && strcmp(env, "false") != 0 && strcmp(env, "off") != 0;
	env = getenv("HALO_HERO_BSP_UNSC");
	if (!env || !env[0])
		return 1;
	return strcmp(env, "0") != 0 && strcmp(env, "false") != 0 && strcmp(env, "off") != 0;
}

static void surface_unsc_bsp_bake_dims(uint32_t prof, uint32_t *out_w, uint32_t *out_h)
{
	/* Match each retail bitmap's natural aspect ratio so 4:1 trim/grate sheets keep crisp U texel density. */
	if (prof == 3u || prof == 6u || prof == 7u)
	{
		*out_w = 2048u;
		*out_h = 512u;
	}
	else if (prof == 8u)
	{
		*out_w = 1024u;
		*out_h = 512u;
	}
	else
	{
		*out_w = 1024u;
		*out_h = 1024u;
	}
}

static int surface_synth_bake_bsp_cad_profile(const struct bsp_cad_recipe *rec,
	struct xgpu_vulkan_image *src_base, struct xgpu_vulkan_image *src_bump,
	struct xgpu_vulkan_image *src_micro, struct surface_bsp_entry *out_entry)
{
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *albedo_img = NULL, *normal_img = NULL, *orm_img = NULL;
	struct xgpu_vulkan_image *triplet[3];
	struct xgpu_vulkan_buffer *op_buf = NULL;
	VkImageView aview = VK_NULL_HANDLE, nview = VK_NULL_HANDLE, oview = VK_NULL_HANDLE;
	VkImageView views[3];
	VkDescriptorPoolSize psizes[3];
	VkDescriptorPoolCreateInfo pinfo;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkDescriptorSetAllocateInfo ainfo;
	VkDescriptorSet set = VK_NULL_HANDLE;
	VkDescriptorImageInfo di[6];
	VkDescriptorBufferInfo dbi;
	VkWriteDescriptorSet writes[7];
	struct xgpu_vulkan_image *reads[3];
	struct xgpu_vulkan_image *writtens[3];
	VkCommandBuffer cmd;
	uint32_t ops_bytes;
	uint16_t albedo_slot = 0u, norm_slot = 0u, orm_slot = 0u;
	struct {
		uint32_t dims[4];
		float meta[4];
		float meta2[4];
	} push;
	uint32_t k;

	if (!rec || !rec->ops || rec->op_count == 0u || !src_base || !out_entry ||
		!surface_synth_ready() || !surface_synth_compute_ready() ||
		synth.bsp_cad_pipeline == VK_NULL_HANDLE)
		return 0;

	ops_bytes = rec->op_count * (uint32_t)sizeof(struct bsp_cad_op);
	op_buf = xgpu_vulkan_buffer_create_device(ops_bytes);
	if (!op_buf)
		return 0;
	xgpu_vulkan_buffer_write(op_buf, 0u, rec->ops, ops_bytes, 0);

	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	idesc.width = rec->bake_w;
	idesc.height = rec->bake_h;
	idesc.depth_or_layers = 1u;
	idesc.levels = mip_count(idesc.width, idesc.height);
	albedo_img = xgpu_vulkan_image_create(&idesc);
	idesc.format = XGPU_VULKAN_FORMAT_RGBA16F;
	normal_img = albedo_img ? xgpu_vulkan_image_create(&idesc) : NULL;
	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	orm_img = normal_img ? xgpu_vulkan_image_create(&idesc) : NULL;
	if (!albedo_img || !normal_img || !orm_img ||
		!xgpu_vulkan_image_storage(albedo_img) ||
		!xgpu_vulkan_image_storage(normal_img) ||
		!xgpu_vulkan_image_storage(orm_img))
		goto fail;

	aview = synth_make_mip_view(albedo_img, 0u);
	nview = synth_make_mip_view(normal_img, 0u);
	oview = synth_make_mip_view(orm_img, 0u);
	if (aview == VK_NULL_HANDLE || nview == VK_NULL_HANDLE || oview == VK_NULL_HANDLE)
		goto fail;

	memset(psizes, 0, sizeof(psizes));
	psizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	psizes[0].descriptorCount = 3u;
	psizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	psizes[1].descriptorCount = 3u;
	psizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	psizes[2].descriptorCount = 1u;
	memset(&pinfo, 0, sizeof(pinfo));
	pinfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pinfo.maxSets = 1u;
	pinfo.poolSizeCount = 3u;
	pinfo.pPoolSizes = psizes;
	if (synth.vkCreateDescriptorPool(synth.vk_device, &pinfo, NULL, &pool) != VK_SUCCESS)
		goto fail;

	memset(&ainfo, 0, sizeof(ainfo));
	ainfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	ainfo.descriptorPool = pool;
	ainfo.descriptorSetCount = 1u;
	ainfo.pSetLayouts = &synth.bsp_cad_set_layout;
	if (synth.vkAllocateDescriptorSets(synth.vk_device, &ainfo, &set) != VK_SUCCESS)
		goto fail;

	memset(di, 0, sizeof(di));
	di[0].imageView = aview;
	di[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	di[1].imageView = nview;
	di[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	di[2].imageView = oview;
	di[2].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	di[3].sampler = synth.mask_sampler;
	di[3].imageView = xgpu_vulkan_image_view(src_base);
	di[3].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	/* Both optional bindings require valid views even for CAD. */
	di[4] = di[3];
	if (src_bump)
		di[4].imageView = xgpu_vulkan_image_view(src_bump);
	di[5] = di[3];
	if (src_micro)
		di[5].imageView = xgpu_vulkan_image_view(src_micro);
	if (!di[3].imageView || !di[4].imageView || !di[5].imageView)
		goto fail;

	memset(&dbi, 0, sizeof(dbi));
	dbi.buffer = xgpu_vulkan_buffer_handle(op_buf);
	dbi.offset = 0u;
	dbi.range = ops_bytes;

	memset(writes, 0, sizeof(writes));
	for (k = 0u; k < 7u; k++)
	{
		writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[k].dstSet = set;
		writes[k].dstBinding = k;
		writes[k].descriptorCount = 1u;
		if (k < 3u)
		{
			writes[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			writes[k].pImageInfo = &di[k];
		}
		else if (k != 4u)
		{
			writes[k].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			writes[k].pImageInfo = &di[k == 3u ? 3u : k - 1u];
		}
		else
		{
			writes[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			writes[k].pBufferInfo = &dbi;
		}
	}
	synth.vkUpdateDescriptorSets(synth.vk_device, 7u, writes, 0u, NULL);

	reads[0] = src_base;
	reads[1] = src_bump ? src_bump : src_micro;
	reads[2] = src_micro;
	writtens[0] = albedo_img;
	writtens[1] = normal_img;
	writtens[2] = orm_img;
	xgpu_vulkan_outside_kernel("lt2_surface_bake_bsp_cad.comp");
	cmd = xgpu_vulkan_outside_begin(reads, 1u + (src_bump != NULL) + (src_micro != NULL), writtens, 3u);
	xgpu_vulkan_outside_kernel(NULL);

	memset(&push, 0, sizeof(push));
	push.dims[0] = rec->bake_w;
	push.dims[1] = rec->bake_h;
	push.dims[2] = rec->op_count;
	push.dims[3] = rec->base_mat;
	push.meta[0] = rec->aspect_u;
	push.meta[1] = rec->retail_color_w;
	push.meta[2] = rec->base_rgb[0];
	push.meta[3] = rec->base_rgb[1];
	push.meta2[0] = rec->base_rgb[2];
	push.meta2[1] = rec->weathering;

	synth.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, synth.bsp_cad_pipeline);
	synth.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
		synth.bsp_cad_pipe_layout, 0u, 1u, &set, 0u, NULL);
	synth.vkCmdPushConstants(cmd, synth.bsp_cad_pipe_layout,
		VK_SHADER_STAGE_COMPUTE_BIT, 0u, (uint32_t)sizeof(push), &push);
	synth.vkCmdDispatch(cmd, (rec->bake_w + 7u) / 8u, (rec->bake_h + 7u) / 8u, 1u);
	xgpu_vulkan_outside_end(cmd);

	/* Defer freeing transient CAD op buffer & descriptor pool until submission completes. */
	xgpu_vulkan_buffer_destroy(op_buf);
	op_buf = NULL;
	views[0] = aview;
	views[1] = nview;
	views[2] = oview;
	synth_retire_push(pool, VK_NULL_HANDLE, views, 3u, xgpu_vulkan_serial());
	pool = VK_NULL_HANDLE;
	aview = nview = oview = VK_NULL_HANDLE;

	/* Generate box mip chain for 2K CAD albedo and Toksvig mip chain for 2K normal+ORM. */
	xgpu_vulkan_image_make_levels(albedo_img, 1);
	surface_synth_generate_mips(normal_img, orm_img);
	triplet[0] = albedo_img;
	triplet[1] = normal_img;
	triplet[2] = orm_img;
	surface_synth_repack_sampled_rgba8(triplet, 3u, "bsp_cad_pack_rgba8");
	albedo_img = triplet[0];
	normal_img = triplet[1];
	orm_img = triplet[2];

	albedo_slot = xgpu_vulkan_rt_register_host_image(albedo_img, XGPU_VULKAN_RT_HOST_TEX_COLOR);
	norm_slot = albedo_slot ? xgpu_vulkan_rt_register_host_image(normal_img, XGPU_VULKAN_RT_HOST_TEX_NORMAL) : 0u;
	orm_slot = norm_slot ? xgpu_vulkan_rt_register_host_image(orm_img, XGPU_VULKAN_RT_HOST_TEX_MASK) : 0u;
	if (!albedo_slot || !norm_slot || !orm_slot)
	{
		if (albedo_slot)
			xgpu_vulkan_rt_unregister_host_image(albedo_img);
		if (norm_slot)
			xgpu_vulkan_rt_unregister_host_image(normal_img);
		if (orm_slot)
			xgpu_vulkan_rt_unregister_host_image(orm_img);
		xgpu_vulkan_image_destroy(albedo_img);
		xgpu_vulkan_image_destroy(normal_img);
		xgpu_vulkan_image_destroy(orm_img);
		return 0;
	}

	out_entry->albedo_map = albedo_img;
	out_entry->normal_map = normal_img;
	out_entry->orm_map = orm_img;
	out_entry->albedo_slot = albedo_slot;
	out_entry->norm_slot = norm_slot;
	out_entry->orm_slot = orm_slot;
	return 1;

fail:
	if (op_buf)
		xgpu_vulkan_buffer_destroy(op_buf);
	if (pool != VK_NULL_HANDLE)
		synth.vkDestroyDescriptorPool(synth.vk_device, pool, NULL);
	if (aview != VK_NULL_HANDLE)
		synth.vkDestroyImageView(synth.vk_device, aview, NULL);
	if (nview != VK_NULL_HANDLE)
		synth.vkDestroyImageView(synth.vk_device, nview, NULL);
	if (oview != VK_NULL_HANDLE)
		synth.vkDestroyImageView(synth.vk_device, oview, NULL);
	if (albedo_img)
		xgpu_vulkan_image_destroy(albedo_img);
	if (normal_img)
		xgpu_vulkan_image_destroy(normal_img);
	if (orm_img)
		xgpu_vulkan_image_destroy(orm_img);
	return 0;
}

static int surface_synth_bake_unsc_bsp_profile(uint32_t prof,
	struct xgpu_vulkan_image *src_base, struct xgpu_vulkan_image *src_bump,
	struct surface_bsp_entry *out_entry)
{
	uint32_t bake_w = 1024u, bake_h = 1024u;
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *normal_img = NULL, *orm_img = NULL;
	VkImageView nview = VK_NULL_HANDLE, oview = VK_NULL_HANDLE;
	VkImageView views[2];
	VkDescriptorPoolSize psizes[2];
	VkDescriptorPoolCreateInfo pinfo;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkDescriptorSetAllocateInfo ainfo;
	VkDescriptorSet set = VK_NULL_HANDLE;
	VkDescriptorImageInfo di[4];
	VkWriteDescriptorSet writes[4];
	struct xgpu_vulkan_image *reads[2];
	struct xgpu_vulkan_image *writtens[2];
	VkCommandBuffer cmd;
	uint32_t params[4];
	uint16_t norm_slot, orm_slot;
	uint32_t k;

	if (prof >= XGPU_HERO_BSP_UNSC_COUNT || !src_base || !out_entry ||
		!surface_synth_ready() || !surface_synth_compute_ready() ||
		synth.unsc_bsp_pipeline == VK_NULL_HANDLE)
		return 0;

	surface_unsc_bsp_bake_dims(prof, &bake_w, &bake_h);
	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.format = XGPU_VULKAN_FORMAT_RGBA16F;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	idesc.width = bake_w;
	idesc.height = bake_h;
	idesc.depth_or_layers = 1u;
	idesc.levels = mip_count(idesc.width, idesc.height);
	normal_img = xgpu_vulkan_image_create(&idesc);
	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	orm_img = normal_img ? xgpu_vulkan_image_create(&idesc) : NULL;
	if (!normal_img || !orm_img ||
		!xgpu_vulkan_image_storage(normal_img) || !xgpu_vulkan_image_storage(orm_img))
		goto fail;

	nview = synth_make_mip_view(normal_img, 0u);
	oview = synth_make_mip_view(orm_img, 0u);
	if (nview == VK_NULL_HANDLE || oview == VK_NULL_HANDLE)
		goto fail;

	memset(psizes, 0, sizeof(psizes));
	psizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	psizes[0].descriptorCount = 2u;
	psizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	psizes[1].descriptorCount = 2u;
	memset(&pinfo, 0, sizeof(pinfo));
	pinfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pinfo.maxSets = 1u;
	pinfo.poolSizeCount = 2u;
	pinfo.pPoolSizes = psizes;
	if (synth.vkCreateDescriptorPool(synth.vk_device, &pinfo, NULL, &pool) != VK_SUCCESS)
		goto fail;

	memset(&ainfo, 0, sizeof(ainfo));
	ainfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	ainfo.descriptorPool = pool;
	ainfo.descriptorSetCount = 1u;
	ainfo.pSetLayouts = &synth.human_set_layout;
	if (synth.vkAllocateDescriptorSets(synth.vk_device, &ainfo, &set) != VK_SUCCESS)
		goto fail;

	memset(di, 0, sizeof(di));
	di[0].imageView = nview;
	di[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	di[1].imageView = oview;
	di[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	di[2].sampler = synth.mask_sampler; /* LINEAR + WRAP + MIP_NONE for exact periodic mip-0 sampling */
	di[2].imageView = xgpu_vulkan_image_view(src_base);
	di[2].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	di[3].sampler = synth.mask_sampler;
	di[3].imageView = xgpu_vulkan_image_view(src_bump ? src_bump : src_base);
	di[3].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	if (di[2].imageView == VK_NULL_HANDLE || di[3].imageView == VK_NULL_HANDLE)
		goto fail;

	memset(writes, 0, sizeof(writes));
	for (k = 0u; k < 4u; k++)
	{
		writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[k].dstSet = set;
		writes[k].dstBinding = k;
		writes[k].descriptorCount = 1u;
		writes[k].descriptorType = (k < 2u) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
			VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[k].pImageInfo = &di[k];
	}
	synth.vkUpdateDescriptorSets(synth.vk_device, 4u, writes, 0u, NULL);

	reads[0] = src_base;
	reads[1] = src_bump ? src_bump : src_base;
	writtens[0] = normal_img;
	writtens[1] = orm_img;
	xgpu_vulkan_outside_kernel("lt2_surface_bake_unsc_bsp.comp");
	cmd = xgpu_vulkan_outside_begin(reads, 2u, writtens, 2u);
	xgpu_vulkan_outside_kernel(NULL);

	params[0] = bake_w;
	params[1] = bake_h;
	params[2] = prof;
	params[3] = (src_bump && src_bump != src_base) ? 1u : 0u;
	synth.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, synth.unsc_bsp_pipeline);
	synth.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
		synth.human_pipe_layout, 0u, 1u, &set, 0u, NULL);
	synth.vkCmdPushConstants(cmd, synth.human_pipe_layout,
		VK_SHADER_STAGE_COMPUTE_BIT, 0u, (uint32_t)sizeof(params), params);
	synth.vkCmdDispatch(cmd, (params[0] + 7u) / 8u, (params[1] + 7u) / 8u, 1u);
	xgpu_vulkan_outside_end(cmd);

	views[0] = nview;
	views[1] = oview;
	synth_retire_push(pool, VK_NULL_HANDLE, views, 2u, xgpu_vulkan_serial());
	pool = VK_NULL_HANDLE;
	nview = VK_NULL_HANDLE;
	oview = VK_NULL_HANDLE;

	/* Physical Toksvig normal-variance roughness mip chain + box-filtered POM height & albedo_mod. */
	surface_synth_generate_mips(normal_img, orm_img);
	surface_synth_repack_pair(&normal_img, &orm_img, "unsc_bsp_pack_rgba8");

	norm_slot = xgpu_vulkan_rt_register_host_image(normal_img, XGPU_VULKAN_RT_HOST_TEX_NORMAL);
	orm_slot = norm_slot ? xgpu_vulkan_rt_register_host_image(orm_img, XGPU_VULKAN_RT_HOST_TEX_MASK) : 0u;
	if (!norm_slot || !orm_slot)
	{
		if (norm_slot)
			xgpu_vulkan_rt_unregister_host_image(normal_img);
		if (orm_slot)
			xgpu_vulkan_rt_unregister_host_image(orm_img);
		xgpu_vulkan_image_destroy(normal_img);
		xgpu_vulkan_image_destroy(orm_img);
		return 0;
	}

	out_entry->albedo_map = NULL;
	out_entry->normal_map = normal_img;
	out_entry->orm_map = orm_img;
	out_entry->albedo_slot = 0u;
	out_entry->norm_slot = norm_slot;
	out_entry->orm_slot = orm_slot;
	return 1;

fail:
	if (pool != VK_NULL_HANDLE)
		synth.vkDestroyDescriptorPool(synth.vk_device, pool, NULL);
	if (nview != VK_NULL_HANDLE)
		synth.vkDestroyImageView(synth.vk_device, nview, NULL);
	if (oview != VK_NULL_HANDLE)
		synth.vkDestroyImageView(synth.vk_device, oview, NULL);
	if (normal_img)
		xgpu_vulkan_image_destroy(normal_img);
	if (orm_img)
		xgpu_vulkan_image_destroy(orm_img);
	return 0;
}

static uint32_t surface_arch_opaque(uint32_t mat_id, int *burn, uint32_t profile)
{
	struct xgpu_pbr_reconstruct_info info;
	if (!xgpu_vulkan_lt2_material_reconstruct_info(mat_id, &info) ||
		info.domain != PBR_DOMAIN_SENV || !info.is_arch || info.alpha_tested || info.bump_is_dx)
		return XGPU_HERO_BSP_NONE;
	*burn = 0;
	return profile;
}

/* Rat Race reuses a campaign circuit tag. Keep the campaign optically unchanged. */
static int surface_has_rat_cave(void)
{
	uint32_t id;
	for (id = 0u; id < PBR_MATERIALS_MAX; ++id)
	{
		const char *name = xgpu_vulkan_lt2_material_name(id);
		if (name && path_equal_folded(name, "levels/test/ratrace/shaders/rat cave floor"))
			return 1;
	}
	return 0;
}

static uint32_t surface_bsp_profile(uint32_t mat_id, const char *name, int *burn, int mp)
{
	uint32_t p = xgpu_vulkan_scenery_hero_bsp_profile(name, burn);
	const char *enable;
	int forerunner, covenant;

	if (p != XGPU_HERO_BSP_NONE || !name || !name[0])
		return p;
	/* Only the bake inputs match. Keep each tag's own reflection and glow. */
	if (mp)
	{
		if (path_equal_folded(name, "levels/test/chillout/shaders/chillout f-runner strips narrow"))
			name = "levels/b30/shaders/metal strips narrow";
		else if (path_equal_folded(name, "levels/test/chillout/shaders/chillout f-runner strips wide"))
			name = "levels/b30/shaders/metal strips wide";
		else if (path_equal_folded(name, "levels/test/chillout/shaders/chillout metal strips narrow"))
			name = "levels/a50/shaders/covenant metal strips narrow";
		else if (path_equal_folded(name, "levels/test/chillout/shaders/chillout metal strips wide"))
			name = "levels/a50/shaders/covenant metal strips wide";
	}
	enable = getenv("HALO_FORERUNNER_BAKE");
	forerunner = !enable || strcmp(enable, "0") != 0;
	if (forerunner)
	{
		for (p = 0; p < SURFACE_FR_COUNT; p++)
			if (path_equal_folded(name, surface_fr_tiles[p].name))
				break;
		if (p < SURFACE_FR_COUNT)
			return surface_arch_opaque(mat_id, burn, XGPU_HERO_BSP_TOTAL_COUNT + p);
	}
	enable = getenv("HALO_COVENANT_BAKE");
	covenant = !enable || strcmp(enable, "0") != 0;
	if (covenant)
	{
		for (p = 0; p < SURFACE_COV_COUNT; p++)
			if (path_equal_folded(name, surface_cov_tiles[p].tile.name))
				return surface_arch_opaque(mat_id, burn, SURFACE_COV_FIRST + p);
	}
	if (mp)
	{
		for (p = 0; p < SURFACE_MP_COUNT; ++p)
		{
			const struct surface_arch_tile *tile = &surface_mp_tiles[p];
			if (!path_equal_folded(name, tile->name))
				continue;
			if (tile->variant == 1u ? (forerunner && surface_has_rat_cave()) : covenant)
				return surface_arch_opaque(mat_id, burn, SURFACE_MP_FIRST + p);
		}
	}
	return XGPU_HERO_BSP_NONE;
}

static void surface_synth_bake_unsc_bsp_frame(void)
{
	uint32_t gen, mat_id, p, pass, job, count = 0u;
	uint32_t order[SURFACE_BSP_PROFILE_COUNT];
	uint32_t prof_mat[SURFACE_BSP_PROFILE_COUNT];
	int prof_is_burn[SURFACE_BSP_PROFILE_COUNT];
	int prof_present[SURFACE_BSP_PROFILE_COUNT];
	int any_present = 0, pending = 0, mp_enabled;
	const char *mp_env;

	if (!surface_synth_enabled() || !surface_synth_arch_enabled() || !surface_synth_hero_bsp_unsc_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_arch_gen();
	if (gen == 0u)
		return;
	if (gen != synth.unsc_bsp_scenery_gen)
	{
		synth.unsc_bsp_scenery_gen = gen;
		synth.unsc_bsp_scan_done = 0;
		synth.unsc_bsp_retry_frames = 0u;
	}
	if (synth.unsc_bsp_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() ||
		(synth.bsp_cad_pipeline == VK_NULL_HANDLE && synth.unsc_bsp_pipeline == VK_NULL_HANDLE))
		return;

	mp_env = getenv("HALO_MP_ARCH_BAKE");
	mp_enabled = !mp_env || strcmp(mp_env, "0") != 0;
	memset(prof_present, 0, sizeof(prof_present));
	memset(prof_mat, 0, sizeof(prof_mat));
	memset(prof_is_burn, 0, sizeof(prof_is_burn));

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		const char *name;
		uint32_t prof;
		int is_burn = 0;

		if (xgpu_vulkan_lt2_material_scenery(mat_id, NULL) != XGPU_SCENERY_FAMILY_ARCH)
			continue;
		name = xgpu_vulkan_lt2_material_name(mat_id);
		prof = surface_bsp_profile(mat_id, name, &is_burn, mp_enabled);
		if (prof >= SURFACE_BSP_PROFILE_COUNT)
			continue;
		any_present = 1;
		/* A local alias can supply the source only in the absence of the
		 * original. Allocate alias-only profiles after the existing tiles. */
		if (prof >= XGPU_HERO_BSP_TOTAL_COUNT && prof < SURFACE_MP_FIRST)
		{
			const char *canonical = prof < SURFACE_COV_FIRST ?
				surface_fr_tiles[prof - XGPU_HERO_BSP_TOTAL_COUNT].name :
				surface_cov_tiles[prof - SURFACE_COV_FIRST].tile.name;
			if (!path_equal_folded(name, canonical))
			{
				if (!prof_present[prof])
				{
					prof_present[prof] = 2;
					prof_mat[prof] = mat_id;
				}
				continue;
			}
		}
		/* Prefer clean (non-burn) source bitmap for baking relief; burn variants still receive
		 * the baked relief while preserving their own scorched retail albedo! */
		if (prof_present[prof] != 1 || (prof_is_burn[prof] && !is_burn))
		{
			prof_present[prof] = 1;
			prof_mat[prof] = mat_id;
			prof_is_burn[prof] = is_burn;
		}
	}

	if (!any_present)
	{
		if (++synth.unsc_bsp_retry_frames >= SURFACE_ARCH_RETRY_LIMIT)
			synth.unsc_bsp_scan_done = 1;
		return;
	}

	for (pass = 1u; pass <= 2u; ++pass)
		for (p = 0u; p < SURFACE_BSP_PROFILE_COUNT; ++p)
			if (prof_present[p] == (int)pass)
				order[count++] = p;

	for (job = 0u; job < count; ++job)
	{
		struct surface_bsp_entry *ue;
		struct xgpu_vulkan_image *src_base, *src_bump;
		const struct xgpu_vulkan_image_description *bdesc;
		const struct bsp_cad_recipe *cad_rec;

		p = order[job];
		ue = &synth.unsc_bsp_cache[p];
		if (ue->normal_map && ue->orm_map && ue->norm_slot && ue->orm_slot)
			continue;
		if (synth.unsc_bsp_baked_count >= SURFACE_HERO_BSP_ACTIVE_MAX)
			break;

		xgpu_vulkan_rt_textures_find_material(prof_mat[p]);
		src_base = xgpu_vulkan_rt_material_map(prof_mat[p], 0u);
		if (!src_base)
		{
			pending = 1;
			continue;
		}
		bdesc = xgpu_vulkan_image_description(src_base);
		/* Retail-data-only guard: skip user HD replacement packs (>1024px) */
		if (!bdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D ||
			bdesc->width > 1024u || bdesc->height > 1024u)
			continue;

		if (p >= XGPU_HERO_BSP_TOTAL_COUNT)
		{
			const struct surface_arch_tile *mp = p >= SURFACE_MP_FIRST ? &surface_mp_tiles[p - SURFACE_MP_FIRST] : NULL;
			const struct surface_cov_tile *cov = !mp && p >= SURFACE_COV_FIRST ? &surface_cov_tiles[p - SURFACE_COV_FIRST] : NULL;
			const struct surface_arch_tile *tile = mp ? mp : cov ? &cov->tile : &surface_fr_tiles[p - XGPU_HERO_BSP_TOTAL_COUNT];
			const char *family = mp ? "MP" : cov ? "Covenant" : "Forerunner";
			uint32_t divisor = cov ? cov->bump_div : 1u;
			const struct xgpu_vulkan_image_description *ndesc;
			struct xgpu_vulkan_image *micro = NULL;
			struct bsp_cad_recipe fr = { 0 };
			struct bsp_cad_op finish = { { tile->rough, tile->metal, tile->param0, tile->param1 },
				{ (float)tile->bump_repeat, (float)tile->variant, 0.0f, tile->micro_mean / 255.0f },
				{ (float)tile->copper, 0.0f, 0.0f, 0.0f } };
			uint32_t scale = tile->bump_repeat > 1u || (mp && (mp->variant == 1u || mp->variant == 2u)) ? 8u : (tile->width <= 256u ? 4u : 2u);

			if (bdesc->width != tile->width || bdesc->height != tile->height)
				continue;
			src_bump = NULL;
			if (tile->bump_repeat)
			{
				src_bump = xgpu_vulkan_rt_material_map(prof_mat[p], XGPU_WORLD_RT_EVAL_MAP_BUMP);
				if (!src_bump)
				{
					pending = 1;
					continue;
				}
				ndesc = xgpu_vulkan_image_description(src_bump);
				if (src_bump == src_base || !ndesc || ndesc->type != XGPU_VULKAN_IMAGE_2D ||
					ndesc->width != tile->width / divisor || ndesc->height != tile->height / divisor)
					continue;
			}

			if (tile->micro_repeat)
			{
				micro = xgpu_vulkan_rt_material_map(prof_mat[p], XGPU_WORLD_RT_EVAL_MAP_MICRO_DETAIL);
				ndesc = micro ? xgpu_vulkan_image_description(micro) : NULL;
				if (micro == src_base || micro == src_bump || !ndesc ||
					ndesc->type != XGPU_VULKAN_IMAGE_2D || ndesc->width != ndesc->height ||
					(ndesc->width != 128u && ndesc->width != 256u))
					micro = NULL;
				else
					finish.b[2] = (float)tile->micro_repeat;
			}
			fr.bake_w = tile->width * scale;
			fr.bake_h = tile->height * scale;
			fr.base_mat = mp ? 13u : cov ? 12u : 11u;
			fr.ops = &finish;
			fr.op_count = 1u;
			if (surface_synth_bake_bsp_cad_profile(&fr, src_base, src_bump, micro, ue))
			{
				host_logf(HOST_LOG_INFO, "surface_synth: %s %s %ux%u bump=%u micro=%u slots=%u/%u/%u",
					family, tile->name, fr.bake_w, fr.bake_h, tile->bump_repeat, micro ? tile->micro_repeat : 0u,
					ue->albedo_slot, ue->norm_slot, ue->orm_slot);
				synth.unsc_bsp_baked_count++;
				synth.unsc_bsp_cad_count++;
			}
			else
			{
				host_logf(HOST_LOG_WARN, "surface_synth: %s bake failed for %s", family, tile->name);
			}
			continue;
		}

		cad_rec = bsp_cad_find_recipe(p);
		if (cad_rec && synth.bsp_cad_pipeline != VK_NULL_HANDLE &&
			surface_synth_bake_bsp_cad_profile(cad_rec, src_base, NULL, NULL, ue))
		{
			synth.unsc_bsp_baked_count++;
			synth.unsc_bsp_cad_count++;
			continue;
		}
		if (p >= XGPU_HERO_BSP_UNSC_COUNT)
			continue;

		src_bump = xgpu_vulkan_rt_material_map(prof_mat[p], 1u);
		if (src_bump)
		{
			const struct xgpu_vulkan_image_description *ndesc = xgpu_vulkan_image_description(src_bump);
			if (!ndesc || ndesc->type != XGPU_VULKAN_IMAGE_2D ||
				ndesc->width > 1024u || ndesc->height > 1024u)
				src_bump = NULL;
		}

		if (surface_synth_bake_unsc_bsp_profile(p, src_base, src_bump, ue))
			synth.unsc_bsp_baked_count++;
	}

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		const char *name;
		uint32_t prof;
		int is_burn = 0;
		struct surface_bsp_entry *ue;

		if (synth.unsc_bsp_attached[mat_id])
			continue;
		if (xgpu_vulkan_lt2_material_scenery(mat_id, NULL) != XGPU_SCENERY_FAMILY_ARCH)
			continue;
		name = xgpu_vulkan_lt2_material_name(mat_id);
		prof = surface_bsp_profile(mat_id, name, &is_burn, mp_enabled);
		if (prof >= SURFACE_BSP_PROFILE_COUNT)
			continue;
		ue = &synth.unsc_bsp_cache[prof];
		if (ue->normal_map && ue->orm_map && ue->norm_slot && ue->orm_slot)
		{
			if (!is_burn && ue->albedo_slot != 0u)
			{
				xgpu_vulkan_lt2_materials_attach_synth_albedo(mat_id, ue->albedo_slot,
					ue->norm_slot, ue->orm_slot, (uint8_t)XGPU_SCENERY_FAMILY_ARCH);
			}
			else
			{
				xgpu_vulkan_lt2_materials_attach_synth_family(mat_id, ue->norm_slot, ue->orm_slot,
					(uint8_t)XGPU_SCENERY_FAMILY_ARCH);
			}
			synth.unsc_bsp_attached[mat_id] = 1u;
		}
	}

	if (!pending || ++synth.unsc_bsp_retry_frames >= SURFACE_ARCH_RETRY_LIMIT)
	{
		synth.unsc_bsp_scan_done = 1;
		if (synth.unsc_bsp_baked_count > 0u && !synth.unsc_bsp_logged)
		{
			host_logf(HOST_LOG_INFO,
				"surface_synth: baked %u Hero Arch BSP tiles (%u albedo+normal+ORM, %u fallback)",
				synth.unsc_bsp_baked_count, synth.unsc_bsp_cad_count,
				synth.unsc_bsp_baked_count - synth.unsc_bsp_cad_count);
			synth.unsc_bsp_logged = 1;
		}
	}
}

/* ---------- Strike 1: Generic Load-Time Analytical Surface Reconstruction (lt2_surface_reconstruct.comp) ---------- */

static int surface_synth_reconstruct_enabled(void)
{
	if (!synth.reconstruct_checked)
	{
		const char *env = getenv("HALO_SURFACE_RECONSTRUCT");

		synth.reconstruct_enabled = (!env || !env[0] ||
			(strcmp(env, "0") != 0 && strcmp(env, "off") != 0 && strcmp(env, "false") != 0));
		synth.reconstruct_checked = 1;
	}
	return synth.reconstruct_enabled;
}

static uint64_t surface_synth_reconstruct_vram_budget(void)
{
	const char *env = getenv("HALO_SURFACE_RECONSTRUCT_BUDGET_MB");
	struct xgpu_vulkan_fsr_device dev;
	uint64_t device_vram = 0ULL;
	uint32_t h;

	if (env && env[0])
	{
		unsigned long mb = strtoul(env, NULL, 10);

		if (mb >= 64ul && mb <= 8192ul)
			return (uint64_t)mb * 1024ULL * 1024ULL;
	}
	memset(&dev, 0, sizeof(dev));
	xgpu_vulkan_lt2_device(&dev);
	for (h = 0u; h < dev.memory.memoryHeapCount && h < VK_MAX_MEMORY_HEAPS; h++)
	{
		if ((dev.memory.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0u)
			device_vram += (uint64_t)dev.memory.memoryHeaps[h].size;
	}
	if (device_vram >= (12ULL * 1024ULL * 1024ULL * 1024ULL))
		return 1024ULL * 1024ULL * 1024ULL;
	if (device_vram >= (8ULL * 1024ULL * 1024ULL * 1024ULL))
		return 512ULL * 1024ULL * 1024ULL;
	return SURFACE_RECONSTRUCT_VRAM_BUDGET_DEFAULT_BYTES;
}

static uint32_t surface_synth_reconstruct_scale_override(void)
{
	const char *env = getenv("HALO_SURFACE_RECONSTRUCT_SCALE");

	if (!env || !env[0])
		return 0u;
	if (strcmp(env, "2") == 0)
		return 2u;
	if (strcmp(env, "4") == 0)
		return 4u;
	return 0u;
}

static int surface_synth_format_is_bc(uint32_t fmt)
{
	return fmt == XGPU_VULKAN_FORMAT_DXT1 ||
		fmt == XGPU_VULKAN_FORMAT_DXT3 ||
		fmt == XGPU_VULKAN_FORMAT_DXT5 ||
		fmt == XGPU_VULKAN_FORMAT_BC7 ||
		fmt == XGPU_VULKAN_FORMAT_ASTC;
}

static double surface_synth_now_ms(void)
{
#if defined(CLOCK_MONOTONIC)
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
		return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1.0e-6;
#endif
	return 0.0;
}

struct surface_reconstruct_job
{
	struct xgpu_vulkan_image *src_base;
	struct xgpu_vulkan_image *src_bump;
	uint32_t src_w, src_h;
	uint32_t dst_w, dst_h;
	uint32_t flags;
	uint32_t priority;
	struct xgpu_vulkan_image *albedo_map;
	struct xgpu_vulkan_image *normal_map;
	VkImageView aview;
	VkImageView nview;
	uint16_t albedo_slot;
	uint16_t norm_slot;
};

struct surface_reconstruct_push
{
	int32_t dst[2];
	uint32_t flags;
	float flat_limit;
	int32_t offset[2];
};

static uint64_t surface_reconstruct_job_vram_bytes(const struct surface_reconstruct_job *j)
{
	/* 2 x RGBA8 images (8 B/px) with full mip chain (~1.333x) */
	uint64_t mip0 = (uint64_t)j->dst_w * (uint64_t)j->dst_h * 8ULL;

	return mip0 + (mip0 / 3ULL);
}

static void surface_synth_reconstruct_frame(void)
{
	uint32_t gen, mat_id, i, j, k;
	struct surface_reconstruct_job jobs[SURFACE_RECONSTRUCT_MAX];
	uint32_t job_count = 0u;
	uint32_t scale_override;
	int pending = 0, any_eligible = 0, bench_sync = 0;
	uint32_t dbg_info = 0u, dbg_nobase = 0u, dbg_size = 0u, dbg_uv = 0u, dbg_cad = 0u;
	uint32_t max_dst_w = 0u, max_dst_h = 0u;
	uint64_t vram_budget = 0ULL;
	uint64_t total_vram = 0ULL, total_px = 0ULL;
	struct xgpu_vulkan_image *height_scratch = NULL;
	VkImageView hview = VK_NULL_HANDLE;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkDescriptorSet sets[SURFACE_RECONSTRUCT_MAX];
	struct xgpu_vulkan_image *reads[SURFACE_RECONSTRUCT_MAX * 2u];
	struct xgpu_vulkan_image *writtens[SURFACE_RECONSTRUCT_MAX * 2u + 1u];
	uint32_t read_count = 0u, written_count = 0u, attached_mats = 0u;
	uint64_t flush_limit = surface_synth_flush_limit_bytes();
	double t0_ms, t_disp_ms, t_end_ms;
	const char *bench_env;

	if (!surface_synth_enabled() || !surface_synth_reconstruct_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_arch_gen();
	if (gen == 0u)
		return;
	if (gen != synth.reconstruct_scenery_gen)
	{
		synth.reconstruct_scenery_gen = gen;
		synth.reconstruct_scan_done = 0;
		synth.reconstruct_retry_frames = 0u;
	}
	if (synth.reconstruct_scan_done)
		return;
	if (!surface_synth_ready() || !surface_synth_compute_ready() ||
		synth.reconstruct_pipeline == VK_NULL_HANDLE)
	{
		if (!synth.reconstruct_logged && synth.reconstruct_retry_frames == 10u)
		{
			host_logf(HOST_LOG_INFO,
				"surface_synth: Strike 1 waiting (ready=%d compute=%d pipe=%d)",
				surface_synth_ready(), surface_synth_compute_ready(),
				synth.reconstruct_pipeline != VK_NULL_HANDLE);
			synth.reconstruct_logged = 1;
		}
		synth.reconstruct_retry_frames++;
		return;
	}

	vram_budget = surface_synth_reconstruct_vram_budget();
	scale_override = surface_synth_reconstruct_scale_override();
	memset(jobs, 0, sizeof(jobs));
	memset(sets, 0, sizeof(sets));

	/* 1. Scan all eligible senv materials and collect unique (src_base, src_bump, flags) pairs. */
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		struct xgpu_pbr_reconstruct_info info;
		struct xgpu_vulkan_image *src_base, *src_bump = NULL;
		const struct xgpu_vulkan_image_description *bdesc, *ndesc = NULL;
		uint32_t flags = 0u, prio, scale, dst_w, dst_h;
		int dup = 0;

		if (synth.reconstruct_attached[mat_id])
			continue;
		if (!xgpu_vulkan_lt2_material_reconstruct_info(mat_id, &info))
			continue;
		dbg_info++;
		/* Skip materials claimed by Hero Arch 2K CAD tiles (e.g. UNSC a10 bulkheads). */
		if (info.is_arch && surface_synth_arch_enabled() && surface_synth_hero_bsp_unsc_enabled())
		{
			const char *mname = xgpu_vulkan_lt2_material_name(mat_id);

			if (xgpu_vulkan_scenery_hero_bsp_profile(mname, NULL) < XGPU_HERO_BSP_TOTAL_COUNT)
			{
				dbg_cad++;
				continue;
			}
		}
		any_eligible = 1;
		xgpu_vulkan_rt_textures_find_material(mat_id);
		src_base = xgpu_vulkan_rt_material_map(mat_id, XGPU_WORLD_RT_EVAL_MAP_BASE);
		if (!src_base)
		{
			dbg_nobase++;
			pending = 1;
			continue;
		}
		bdesc = xgpu_vulkan_image_description(src_base);
		/* Retail-data guard: skip tiny lookup textures, non-2D maps, and HD replacement packs (>512^2). */
		if (!bdesc || bdesc->type != XGPU_VULKAN_IMAGE_2D ||
			bdesc->width < 64u || bdesc->height < 64u ||
			bdesc->width > 1024u || bdesc->height > 1024u ||
			(uint64_t)bdesc->width * (uint64_t)bdesc->height > (512ULL * 512ULL))
		{
			dbg_size++;
			continue;
		}

		if (info.has_bump && info.bump_uv_matches_base)
		{
			src_bump = xgpu_vulkan_rt_material_map(mat_id, XGPU_WORLD_RT_EVAL_MAP_BUMP);
			if (!src_bump)
			{
				pending = 1;
				continue;
			}
			ndesc = xgpu_vulkan_image_description(src_bump);
			if (!ndesc || ndesc->type != XGPU_VULKAN_IMAGE_2D ||
				ndesc->width < 32u || ndesc->height < 32u ||
				ndesc->width > 1024u || ndesc->height > 1024u ||
				src_bump == src_base)
			{
				src_bump = NULL;
				ndesc = NULL;
			}
		}
		else if (info.has_bump && !info.bump_uv_matches_base)
		{
			/* Skip joint reconstruction when base and bump use unrelated UV transforms. */
			dbg_uv++;
			continue;
		}

		if (src_bump)
			flags |= 1u; /* bit 0: bump present */
		if (src_bump && info.bump_is_dx)
			flags |= 2u; /* bit 1: input already DX */
		if (surface_synth_format_is_bc(bdesc->format))
			flags |= 4u; /* bit 2: BC base */
		if (ndesc && surface_synth_format_is_bc(ndesc->format))
			flags |= 8u; /* bit 3: BC bump (P8 uploads as RGBA8 so left clear) */
		if (info.alpha_tested)
			flags |= 16u; /* bit 4: alpha cutout protection */

		/* Check if already baked in synth.reconstruct_cache[] */
		for (i = 0u; i < synth.reconstruct_count; i++)
		{
			if (synth.reconstruct_cache[i].src_base == src_base &&
				synth.reconstruct_cache[i].src_bump == src_bump &&
				synth.reconstruct_cache[i].flags == flags)
			{
				dup = 1;
				break;
			}
		}
		if (dup)
			continue;

		prio = ((info.domain == PBR_DOMAIN_SENV) ? 8u : 0u) +
			(info.is_arch ? 4u : 0u) + (src_bump ? 2u : 0u) + (info.alpha_tested ? 0u : 1u);

		/* Deduplicate within current pending job list (keep highest priority) */
		for (i = 0u; i < job_count; i++)
		{
			if (jobs[i].src_base == src_base &&
				jobs[i].src_bump == src_bump &&
				jobs[i].flags == flags)
			{
				if (prio > jobs[i].priority)
					jobs[i].priority = prio;
				dup = 1;
				break;
			}
		}
		if (dup)
			continue;

		/* Compute target upscale factor strictly in [2, 4] preserving source aspect ratio */
		if (scale_override == 2u)
			scale = 2u;
		else if (scale_override == 4u && bdesc->width <= 256u && bdesc->height <= 256u)
			scale = 4u;
		else if (bdesc->width <= 256u && bdesc->height <= 256u)
			scale = 4u;
		else
			scale = 2u;
		dst_w = bdesc->width * scale;
		dst_h = bdesc->height * scale;

		if (synth.reconstruct_count + job_count < SURFACE_RECONSTRUCT_MAX)
		{
			struct surface_reconstruct_job *jb = &jobs[job_count++];

			jb->src_base = src_base;
			jb->src_bump = src_bump;
			jb->src_w = bdesc->width;
			jb->src_h = bdesc->height;
			jb->dst_w = dst_w;
			jb->dst_h = dst_h;
			jb->flags = flags;
			jb->priority = prio;
		}
		else
		{
			/* Replace lowest-priority job if this material is higher priority (e.g. bumped ARCH) */
			uint32_t worst = 0u;

			for (i = 1u; i < job_count; i++)
				if (jobs[i].priority < jobs[worst].priority)
					worst = i;
			if (job_count > 0u && prio > jobs[worst].priority)
			{
				struct surface_reconstruct_job *jb = &jobs[worst];

				jb->src_base = src_base;
				jb->src_bump = src_bump;
				jb->src_w = bdesc->width;
				jb->src_h = bdesc->height;
				jb->dst_w = dst_w;
				jb->dst_h = dst_h;
				jb->flags = flags;
				jb->priority = prio;
			}
		}
	}

	if (!any_eligible)
	{
		if (++synth.reconstruct_retry_frames >= SURFACE_ARCH_RETRY_LIMIT)
			synth.reconstruct_scan_done = 1;
		return;
	}

	/* 2. Sort jobs by descending priority (bumped ARCH first) and enforce strict 256 MiB VRAM cap. */
	for (i = 0u; i < job_count; i++)
	{
		for (j = i + 1u; j < job_count; j++)
		{
			if (jobs[j].priority > jobs[i].priority)
			{
				struct surface_reconstruct_job tmp = jobs[i];

				jobs[i] = jobs[j];
				jobs[j] = tmp;
			}
		}
	}

	/* Compute existing cache VRAM + new jobs VRAM; step 4x jobs down to 2x from lowest priority if needed. */
	for (i = 0u; i < synth.reconstruct_count; i++)
	{
		const struct xgpu_vulkan_image_description *d = synth.reconstruct_cache[i].albedo_map ?
			xgpu_vulkan_image_description(synth.reconstruct_cache[i].albedo_map) : NULL;

		if (d)
		{
			uint64_t m0 = (uint64_t)d->width * (uint64_t)d->height * 8ULL;

			total_vram += m0 + (m0 / 3ULL);
		}
	}
	for (i = 0u; i < job_count; i++)
		total_vram += surface_reconstruct_job_vram_bytes(&jobs[i]);

	if (total_vram > vram_budget && scale_override != 4u)
	{
		for (i = job_count; i > 0u && total_vram > vram_budget; i--)
		{
			struct surface_reconstruct_job *jb = &jobs[i - 1u];

			if (jb->dst_w == jb->src_w * 4u && jb->dst_h == jb->src_h * 4u)
			{
				total_vram -= surface_reconstruct_job_vram_bytes(jb);
				jb->dst_w = jb->src_w * 2u;
				jb->dst_h = jb->src_h * 2u;
				total_vram += surface_reconstruct_job_vram_bytes(jb);
			}
		}
	}
	while (job_count > 0u && total_vram > vram_budget)
	{
		total_vram -= surface_reconstruct_job_vram_bytes(&jobs[job_count - 1u]);
		job_count--;
	}

	/* 3. Batch-allocate outputs, single shared transient R32F height scratch, and dispatch in bounded submits. */
	if (job_count > 0u)
	{
		VkDescriptorPoolSize psizes[2];
		VkDescriptorPoolCreateInfo pinfo;
		VkDescriptorSetLayout layouts[SURFACE_RECONSTRUCT_MAX];
		VkDescriptorSetAllocateInfo ainfo;
		VkCommandBuffer cmd;
		VkImageView retire_views[SURFACE_RECONSTRUCT_MAX * 2u + 1u];
		uint32_t retire_view_count = 0u;
		uint32_t batch_start = 0u;
		uint32_t batch_limit = (flush_limit > 0ULL) ? SURFACE_RECONSTRUCT_BATCH_MAX : job_count;

		if (flush_limit > 0ULL)
			surface_synth_flush_batch();

		t0_ms = surface_synth_now_ms();
		bench_env = getenv("HALO_SURFACE_RECONSTRUCT_BENCH");
		bench_sync = (bench_env && strcmp(bench_env, "1") == 0);

		for (i = 0u; i < job_count; i++)
		{
			if (jobs[i].dst_w > max_dst_w)
				max_dst_w = jobs[i].dst_w;
			if (jobs[i].dst_h > max_dst_h)
				max_dst_h = jobs[i].dst_h;
		}

		/* Single shared transient R32F height scratch (<= 8 MiB total, destroyed right after batch). */
		{
			struct xgpu_vulkan_image_description hdesc;

			memset(&hdesc, 0, sizeof(hdesc));
			hdesc.type = XGPU_VULKAN_IMAGE_2D;
			hdesc.format = XGPU_VULKAN_FORMAT_R32F;
			hdesc.usage = XGPU_VULKAN_USAGE_COMPUTE;
			hdesc.width = max_dst_w;
			hdesc.height = max_dst_h;
			hdesc.depth_or_layers = 1u;
			hdesc.levels = 1u;
			height_scratch = xgpu_vulkan_image_create(&hdesc);
			if (!height_scratch || !xgpu_vulkan_image_storage(height_scratch))
				goto batch_fail;
			hview = synth_make_mip_view(height_scratch, 0u);
			if (hview == VK_NULL_HANDLE)
				goto batch_fail;
		}

		for (i = 0u; i < job_count; i++)
		{
			struct xgpu_vulkan_image_description idesc;

			memset(&idesc, 0, sizeof(idesc));
			idesc.type = XGPU_VULKAN_IMAGE_2D;
			idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
			idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
			idesc.width = jobs[i].dst_w;
			idesc.height = jobs[i].dst_h;
			idesc.depth_or_layers = 1u;
			idesc.levels = mip_count(idesc.width, idesc.height);
			jobs[i].albedo_map = xgpu_vulkan_image_create(&idesc);
			jobs[i].normal_map = jobs[i].albedo_map ? xgpu_vulkan_image_create(&idesc) : NULL;
			if (!jobs[i].albedo_map || !jobs[i].normal_map ||
				!xgpu_vulkan_image_storage(jobs[i].albedo_map) ||
				!xgpu_vulkan_image_storage(jobs[i].normal_map))
				goto batch_fail;
			jobs[i].aview = synth_make_mip_view(jobs[i].albedo_map, 0u);
			jobs[i].nview = synth_make_mip_view(jobs[i].normal_map, 0u);
			if (jobs[i].aview == VK_NULL_HANDLE || jobs[i].nview == VK_NULL_HANDLE)
				goto batch_fail;
		}

		memset(psizes, 0, sizeof(psizes));
		psizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		psizes[0].descriptorCount = job_count * 2u;
		psizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		psizes[1].descriptorCount = job_count * 3u;
		memset(&pinfo, 0, sizeof(pinfo));
		pinfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
		pinfo.maxSets = job_count;
		pinfo.poolSizeCount = 2u;
		pinfo.pPoolSizes = psizes;
		if (synth.vkCreateDescriptorPool(synth.vk_device, &pinfo, NULL, &pool) != VK_SUCCESS)
			goto batch_fail;

		for (i = 0u; i < job_count; i++)
			layouts[i] = synth.reconstruct_set_layout;
		memset(&ainfo, 0, sizeof(ainfo));
		ainfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
		ainfo.descriptorPool = pool;
		ainfo.descriptorSetCount = job_count;
		ainfo.pSetLayouts = layouts;
		if (synth.vkAllocateDescriptorSets(synth.vk_device, &ainfo, sets) != VK_SUCCESS)
			goto batch_fail;

		for (i = 0u; i < job_count; i++)
		{
			VkDescriptorImageInfo di[5];
			VkWriteDescriptorSet writes[5];
			struct xgpu_vulkan_image *sbump = jobs[i].src_bump ? jobs[i].src_bump : jobs[i].src_base;

			memset(di, 0, sizeof(di));
			di[0].sampler = synth.mask_sampler;
			di[0].imageView = xgpu_vulkan_image_view(jobs[i].src_base);
			di[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
			di[1].sampler = synth.mask_sampler;
			di[1].imageView = xgpu_vulkan_image_view(sbump);
			di[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
			di[2].imageView = jobs[i].aview;
			di[2].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
			di[3].imageView = jobs[i].nview;
			di[3].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
			di[4].imageView = hview;
			di[4].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
			if (di[0].imageView == VK_NULL_HANDLE || di[1].imageView == VK_NULL_HANDLE)
				goto batch_fail;

			memset(writes, 0, sizeof(writes));
			for (k = 0u; k < 5u; k++)
			{
				writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				writes[k].dstSet = sets[i];
				writes[k].dstBinding = k;
				writes[k].descriptorCount = 1u;
				writes[k].descriptorType = (k < 2u) ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
					VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
				writes[k].pImageInfo = &di[k];
			}
			synth.vkUpdateDescriptorSets(synth.vk_device, 5u, writes, 0u, NULL);
		}

		while (batch_start < job_count)
		{
			uint32_t batch_end = batch_start;
			uint64_t chunk_bytes = 0ULL;

			read_count = 0u;
			written_count = 0u;
			while (batch_end < job_count && (batch_end - batch_start) < batch_limit)
			{
				uint64_t jb = surface_reconstruct_job_vram_bytes(&jobs[batch_end]);

				if (batch_end > batch_start && flush_limit > 0ULL && (chunk_bytes + jb) > flush_limit)
					break;
				reads[read_count++] = jobs[batch_end].src_base;
				if (jobs[batch_end].src_bump && jobs[batch_end].src_bump != jobs[batch_end].src_base)
					reads[read_count++] = jobs[batch_end].src_bump;
				writtens[written_count++] = jobs[batch_end].albedo_map;
				writtens[written_count++] = jobs[batch_end].normal_map;
				chunk_bytes += jb;
				batch_end++;
			}
			writtens[written_count++] = height_scratch;

			xgpu_vulkan_outside_kernel("lt2_surface_reconstruct.comp");
			cmd = xgpu_vulkan_outside_begin(reads, read_count, writtens, written_count);
			xgpu_vulkan_outside_kernel(NULL);

			synth.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, synth.reconstruct_pipeline);
			for (i = batch_start; i < batch_end; i++)
			{
				struct surface_reconstruct_push push;

				if (i > batch_start)
				{
					/* Serialize writes to the shared transient R32F height scratch (zero WAW hazard). */
					VkMemoryBarrier mbar;

					memset(&mbar, 0, sizeof(mbar));
					mbar.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
					mbar.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
					mbar.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
					synth.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
						VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0u, 1u, &mbar, 0u, NULL, 0u, NULL);
				}
				memset(&push, 0, sizeof(push));
				push.dst[0] = (int32_t)jobs[i].dst_w;
				push.dst[1] = (int32_t)jobs[i].dst_h;
				push.flags = jobs[i].flags;
				push.flat_limit = 6.5f / 127.0f;
				push.offset[0] = 0;
				push.offset[1] = 0;
				synth.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
					synth.reconstruct_pipe_layout, 0u, 1u, &sets[i], 0u, NULL);
				synth.vkCmdPushConstants(cmd, synth.reconstruct_pipe_layout,
					VK_SHADER_STAGE_COMPUTE_BIT, 0u, (uint32_t)sizeof(push), &push);
				synth.vkCmdDispatch(cmd, (jobs[i].dst_w + 15u) / 16u, (jobs[i].dst_h + 15u) / 16u, 1u);
				total_px += (uint64_t)jobs[i].dst_w * (uint64_t)jobs[i].dst_h;
			}
			xgpu_vulkan_outside_end(cmd);

			/* Generate hardware mip chains for albedo (box) and normal+spec (unnormalized vector average ->
			 * automatic Toksvig length shortening on distant carved slopes while keeping flat footprints 1.0). */
			for (i = batch_start; i < batch_end; i++)
			{
				xgpu_vulkan_image_make_levels(jobs[i].albedo_map, 1);
				xgpu_vulkan_image_make_levels(jobs[i].normal_map, 1);
			}

			if (flush_limit > 0ULL && batch_end < job_count)
			{
				xgpu_vulkan_wait(xgpu_vulkan_fence());
				synth_retire_drain();
				synth.batch_flushes++;
			}
			batch_start = batch_end;
		}

		t_disp_ms = surface_synth_now_ms();

		/* Retire descriptor pool, mip-0 storage views, and transient R32F height scratch cleanly
		 * against the final chunk's serial, then flush & reclaim. */
		for (i = 0u; i < job_count; i++)
		{
			retire_views[retire_view_count++] = jobs[i].aview;
			retire_views[retire_view_count++] = jobs[i].nview;
			jobs[i].aview = VK_NULL_HANDLE;
			jobs[i].nview = VK_NULL_HANDLE;
		}
		retire_views[retire_view_count++] = hview;
		hview = VK_NULL_HANDLE;
		{
			uint64_t serial = xgpu_vulkan_serial();
			uint32_t off = 0u;

			while (off < retire_view_count)
			{
				uint32_t chunk = retire_view_count - off;

				if (chunk > SURFACE_MAX_MIP_VIEWS)
					chunk = SURFACE_MAX_MIP_VIEWS;
				synth_retire_push(off == 0u ? pool : VK_NULL_HANDLE, VK_NULL_HANDLE,
					&retire_views[off], chunk, serial);
				off += chunk;
			}
			if (retire_view_count == 0u && pool != VK_NULL_HANDLE)
				synth_retire_push(pool, VK_NULL_HANDLE, NULL, 0u, serial);
		}
		pool = VK_NULL_HANDLE;
		xgpu_vulkan_image_destroy(height_scratch);
		height_scratch = NULL;

		if (bench_sync || flush_limit > 0ULL)
		{
			xgpu_vulkan_wait(xgpu_vulkan_fence());
			synth_retire_drain();
			if (flush_limit > 0ULL)
				synth.batch_flushes++;
		}
		t_end_ms = surface_synth_now_ms();

		/* Register bindless host slots and publish into synth.reconstruct_cache[] only after mips are ready. */
		for (i = 0u; i < job_count; i++)
		{
			uint16_t aslot = xgpu_vulkan_rt_register_host_image(jobs[i].albedo_map, XGPU_VULKAN_RT_HOST_TEX_COLOR);
			uint16_t nslot = aslot ?
				xgpu_vulkan_rt_register_host_image(jobs[i].normal_map, XGPU_VULKAN_RT_HOST_TEX_NORMAL) : 0u;

			if (!aslot || !nslot)
			{
				if (aslot)
					xgpu_vulkan_rt_unregister_host_image(jobs[i].albedo_map);
				if (nslot)
					xgpu_vulkan_rt_unregister_host_image(jobs[i].normal_map);
				xgpu_vulkan_image_destroy(jobs[i].albedo_map);
				xgpu_vulkan_image_destroy(jobs[i].normal_map);
				jobs[i].albedo_map = NULL;
				jobs[i].normal_map = NULL;
				continue;
			}
			synth.reconstruct_cache[synth.reconstruct_count].src_base = jobs[i].src_base;
			synth.reconstruct_cache[synth.reconstruct_count].src_bump = jobs[i].src_bump;
			synth.reconstruct_cache[synth.reconstruct_count].flags = jobs[i].flags;
			synth.reconstruct_cache[synth.reconstruct_count].albedo_map = jobs[i].albedo_map;
			synth.reconstruct_cache[synth.reconstruct_count].normal_map = jobs[i].normal_map;
			synth.reconstruct_cache[synth.reconstruct_count].albedo_slot = aslot;
			synth.reconstruct_cache[synth.reconstruct_count].norm_slot = nslot;
			synth.reconstruct_count++;
			jobs[i].albedo_map = NULL;
			jobs[i].normal_map = NULL;
		}
		goto attach_materials;

batch_fail:
		host_logf(HOST_LOG_INFO,
			"surface_synth: Strike 1 batch_fail (jobs=%u max_dst=%ux%u scratch=%d pool=%d)",
			job_count, max_dst_w, max_dst_h, height_scratch != NULL, pool != VK_NULL_HANDLE);
		if (pool != VK_NULL_HANDLE)
			synth.vkDestroyDescriptorPool(synth.vk_device, pool, NULL);
		if (hview != VK_NULL_HANDLE)
			synth.vkDestroyImageView(synth.vk_device, hview, NULL);
		if (height_scratch)
			xgpu_vulkan_image_destroy(height_scratch);
		for (i = 0u; i < job_count; i++)
		{
			if (jobs[i].aview != VK_NULL_HANDLE)
				synth.vkDestroyImageView(synth.vk_device, jobs[i].aview, NULL);
			if (jobs[i].nview != VK_NULL_HANDLE)
				synth.vkDestroyImageView(synth.vk_device, jobs[i].nview, NULL);
			if (jobs[i].albedo_map)
				xgpu_vulkan_image_destroy(jobs[i].albedo_map);
			if (jobs[i].normal_map)
				xgpu_vulkan_image_destroy(jobs[i].normal_map);
		}
		return;
	}
	else
	{
		t0_ms = t_disp_ms = t_end_ms = 0.0;
	}

attach_materials:
	/* 4. Attach reconstructed (albedo_slot, norm_slot) to every matching eligible material. */
	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
	{
		struct xgpu_pbr_reconstruct_info info;
		struct xgpu_vulkan_image *src_base, *src_bump = NULL;
		const struct xgpu_vulkan_image_description *bdesc, *ndesc = NULL;
		uint32_t flags = 0u;

		if (synth.reconstruct_attached[mat_id])
			continue;
		if (!xgpu_vulkan_lt2_material_reconstruct_info(mat_id, &info))
			continue;
		src_base = xgpu_vulkan_rt_material_map(mat_id, XGPU_WORLD_RT_EVAL_MAP_BASE);
		if (!src_base)
			continue;
		bdesc = xgpu_vulkan_image_description(src_base);
		if (!bdesc)
			continue;
		if (info.has_bump && info.bump_uv_matches_base)
		{
			src_bump = xgpu_vulkan_rt_material_map(mat_id, XGPU_WORLD_RT_EVAL_MAP_BUMP);
			ndesc = src_bump ? xgpu_vulkan_image_description(src_bump) : NULL;
			if (!ndesc || ndesc->type != XGPU_VULKAN_IMAGE_2D ||
				ndesc->width < 32u || ndesc->height < 32u ||
				ndesc->width > 1024u || ndesc->height > 1024u ||
				src_bump == src_base)
			{
				src_bump = NULL;
				ndesc = NULL;
			}
		}
		else if (info.has_bump && !info.bump_uv_matches_base)
			continue;

		if (src_bump)
			flags |= 1u;
		if (src_bump && info.bump_is_dx)
			flags |= 2u;
		if (surface_synth_format_is_bc(bdesc->format))
			flags |= 4u;
		if (ndesc && surface_synth_format_is_bc(ndesc->format))
			flags |= 8u;
		if (info.alpha_tested)
			flags |= 16u;

		for (i = 0u; i < synth.reconstruct_count; i++)
		{
			if (synth.reconstruct_cache[i].src_base == src_base &&
				synth.reconstruct_cache[i].src_bump == src_bump &&
				synth.reconstruct_cache[i].flags == flags)
			{
				xgpu_vulkan_lt2_materials_attach_reconstructed(mat_id,
					synth.reconstruct_cache[i].albedo_slot,
					synth.reconstruct_cache[i].norm_slot);
				synth.reconstruct_attached[mat_id] = 1u;
				attached_mats++;
				break;
			}
		}
	}

	if (job_count > 0u)
	{
		host_logf(HOST_LOG_INFO,
			"surface_synth: Strike 1 reconstructed %u pairs (%u/%u cached, %u mats, %.1f MiPx, %.1f MiB, record=%.2f ms, %s=%.2f ms)",
			job_count, synth.reconstruct_count, SURFACE_RECONSTRUCT_MAX, attached_mats,
			(double)total_px / 1048576.0, (double)total_vram / (1024.0 * 1024.0),
			t_disp_ms - t0_ms, (bench_sync || flush_limit > 0ULL) ? "gpu_wait_total" : "cpu_total", t_end_ms - t0_ms);
		synth.reconstruct_logged = 1;
	}

	if (!pending || ++synth.reconstruct_retry_frames >= SURFACE_ARCH_RETRY_LIMIT)
	{
		synth.reconstruct_scan_done = 1;
		if (synth.reconstruct_count == 0u && !synth.reconstruct_logged)
		{
			host_logf(HOST_LOG_INFO,
				"surface_synth: Strike 1 scan done with 0 pairs (info=%u cad=%u nobase=%u size=%u uv=%u jobs=%u pending=%d budget=%.0f MiB)",
				dbg_info, dbg_cad, dbg_nobase, dbg_size, dbg_uv, job_count, pending,
				(double)vram_budget / (1024.0 * 1024.0));
			synth.reconstruct_logged = 1;
		}
	}
}

/* ---------- Opt-in TRELLIS.2 2K Biome Rock PBR + Per-Rock OSNM (PbrMaterials[4093]) ---------- */

static uint16_t synth_f32_to_f16(float f)
{
	uint32_t bits;
	uint32_t sign, exp, mant;

	memcpy(&bits, &f, 4u);
	sign = (bits >> 16u) & 0x8000u;
	exp = (bits >> 23u) & 0xFFu;
	mant = bits & 0x007FFFFFu;
	if (exp == 0xFFu)
		return (uint16_t)(sign | 0x7C00u | (mant ? 1u : 0u));
	if (exp <= 112u)
		return (uint16_t)sign;
	if (exp >= 143u)
		return (uint16_t)(sign | 0x7BFFu);
	return (uint16_t)(sign | ((exp - 112u) << 10u) | (mant >> 13u));
}

static int surface_synth_trellis_probe_dir(const char *cand)
{
	char fpath[1024];
	FILE *fp;

	if (!cand || !cand[0])
		return 0;
	if (snprintf(fpath, sizeof(fpath), "%s/rock_face_03_pbr.tpbr", cand) >= (int)sizeof(fpath))
		return 0;
	fp = fopen(fpath, "rb");
	if (!fp)
		return 0;
	fclose(fp);
	return 1;
}

static const char *surface_synth_trellis_rocks_dir(void)
{
	static char resolved[1024];
	static int checked = 0;
	const char *env = getenv("HALO_RT_TRELLIS_ROCKS");

	if (env && env[0])
	{
		if (strcmp(env, "0") == 0 || strcmp(env, "off") == 0 || strcmp(env, "false") == 0)
			return NULL;
		if (strcmp(env, "1") != 0 && strcmp(env, "on") != 0 && strcmp(env, "true") != 0)
			return env;
	}
	if (!checked)
	{
		const char *data_root = getenv("HALO_DATA_ROOT");

		checked = 1;
		resolved[0] = '\0';
		if (data_root && data_root[0])
		{
			char cand[1024];

			if (snprintf(cand, sizeof(cand), "%s/trellis_rocks", data_root) < (int)sizeof(cand) &&
			    surface_synth_trellis_probe_dir(cand))
				snprintf(resolved, sizeof(resolved), "%s", cand);
		}
		if (!resolved[0] && surface_synth_trellis_probe_dir("assets/trellis_rocks"))
			snprintf(resolved, sizeof(resolved), "%s", "assets/trellis_rocks");
		if (!resolved[0] && surface_synth_trellis_probe_dir("share/openh1/trellis_rocks"))
			snprintf(resolved, sizeof(resolved), "%s", "share/openh1/trellis_rocks");
#if defined(__linux__)
		if (!resolved[0])
		{
			char exe[1024];
			ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1u);

			if (n > 0)
			{
				char *slash;

				exe[n] = '\0';
				slash = strrchr(exe, '/');
				if (slash)
				{
					char cand[1200];

					*slash = '\0';
					if (snprintf(cand, sizeof(cand), "%s/../share/openh1/trellis_rocks", exe) < (int)sizeof(cand) &&
					    surface_synth_trellis_probe_dir(cand))
						snprintf(resolved, sizeof(resolved), "%s", cand);
					else if (snprintf(cand, sizeof(cand), "%s/assets/trellis_rocks", exe) < (int)sizeof(cand) &&
					         surface_synth_trellis_probe_dir(cand))
						snprintf(resolved, sizeof(resolved), "%s", cand);
				}
			}
		}
#endif
	}
	return resolved[0] ? resolved : NULL;
}

static int synth_zstd_decompress(void *dst, size_t dst_cap, const void *src, size_t src_size)
{
#if defined(__linux__)
	typedef size_t (*zstd_dec_fn)(void *, size_t, const void *, size_t);
	typedef unsigned (*zstd_iserr_fn)(size_t);
	static zstd_dec_fn fn_dec = NULL;
	static zstd_iserr_fn fn_iserr = NULL;
	static int loaded = 0;

	if (!loaded)
	{
		void *lib = dlopen("libzstd.so.1", RTLD_NOW | RTLD_LOCAL);

		loaded = 1;
		if (!lib)
			lib = dlopen("libzstd.so", RTLD_NOW | RTLD_LOCAL);
		if (lib)
		{
			fn_dec = (zstd_dec_fn)dlsym(lib, "ZSTD_decompress");
			fn_iserr = (zstd_iserr_fn)dlsym(lib, "ZSTD_isError");
		}
	}
	if (!fn_dec || !fn_iserr)
		return 0;
	{
		size_t r = fn_dec(dst, dst_cap, src, src_size);

		return (!fn_iserr(r) && r == dst_cap) ? 1 : 0;
	}
#else
	(void)dst; (void)dst_cap; (void)src; (void)src_size;
	return 0;
#endif
}

static size_t surface_synth_bc7_mip_bytes(uint32_t w, uint32_t h)
{
	return (size_t)((w + 3u) / 4u) * (size_t)((h + 3u) / 4u) * 16u;
}

static size_t surface_synth_bc7_chain_bytes(uint32_t w, uint32_t h, uint32_t levels)
{
	size_t total = 0u;
	uint32_t lv;

	for (lv = 0u; lv < levels; lv++)
	{
		uint32_t mw = w >> lv;
		uint32_t mh = h >> lv;

		if (mw == 0u) mw = 1u;
		if (mh == 0u) mh = 1u;
		total += surface_synth_bc7_mip_bytes(mw, mh);
	}
	return total;
}

static struct xgpu_vulkan_image *surface_synth_upload_bc7_mips(uint32_t w, uint32_t h, uint32_t levels,
	const unsigned char *bc7_data, size_t bc7_bytes)
{
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *img;
	size_t off = 0u;
	uint32_t lv;

	if (levels == 0u || levels > 16u || bc7_bytes != surface_synth_bc7_chain_bytes(w, h, levels))
		return NULL;
	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.width = w;
	idesc.height = h;
	idesc.depth_or_layers = 1u;
	idesc.levels = levels;
	idesc.format = XGPU_VULKAN_FORMAT_BC7;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED;
	img = xgpu_vulkan_image_create(&idesc);
	if (!img)
		return NULL;
	for (lv = 0u; lv < levels; lv++)
	{
		uint32_t mw = w >> lv;
		uint32_t mh = h >> lv;
		size_t mb;
		uint32_t rb;

		if (mw == 0u) mw = 1u;
		if (mh == 0u) mh = 1u;
		mb = surface_synth_bc7_mip_bytes(mw, mh);
		rb = ((mw + 3u) / 4u) * 16u;
		xgpu_vulkan_image_upload(img, lv, 0u, 0u, 0u, 0u, mw, mh, 1u, bc7_data + off, rb, (uint32_t)mb);
		off += mb;
	}
	return img;
}

static int surface_synth_load_tpbr_file(const char *path, struct xgpu_vulkan_image *out_imgs[3])
{
	FILE *fp = fopen(path, "rb");
	uint32_t hdr[4];
	uint32_t w, h, levels;
	size_t texels, bytes, k;
	unsigned char *albedo_u8 = NULL, *normal_u8 = NULL, *orm_u8 = NULL;
	uint16_t *normal_f16 = NULL;
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *img_alb = NULL, *img_nrm = NULL, *img_orm = NULL;
	int ok = 0;

	if (!fp)
		return 0;
	if (fread(hdr, sizeof(uint32_t), 4u, fp) != 4u || hdr[0] != 0x54504252u || (hdr[1] != 1u && hdr[1] != 2u))
		goto done;
	w = hdr[2];
	h = hdr[3];
	if (w < 64u || w > 4096u || h < 64u || h > 4096u)
		goto done;

	if (hdr[1] == 2u)
	{
		/* v2: pre-mipmapped RDO-BC7 + zstd (5.3x less VRAM, 0 ms GPU mip bake) */
		uint32_t ext[4];
		size_t plane_bc7, total_bc7;
		unsigned char *comp_buf = NULL, *bc7_all = NULL;

		if (fread(ext, sizeof(uint32_t), 4u, fp) != 4u)
			goto done;
		levels = ext[0];
		plane_bc7 = (size_t)ext[2];
		total_bc7 = plane_bc7 * 3u;
		if (levels == 0u || levels > 16u ||
		    plane_bc7 != surface_synth_bc7_chain_bytes(w, h, levels) ||
		    ext[3] == 0u || ext[3] > 128u * 1024u * 1024u)
			goto done;
		comp_buf = (unsigned char *)malloc((size_t)ext[3]);
		bc7_all = (unsigned char *)malloc(total_bc7);
		if (comp_buf && bc7_all &&
		    fread(comp_buf, 1u, (size_t)ext[3], fp) == (size_t)ext[3] &&
		    synth_zstd_decompress(bc7_all, total_bc7, comp_buf, (size_t)ext[3]))
		{
			img_alb = surface_synth_upload_bc7_mips(w, h, levels, bc7_all, plane_bc7);
			img_nrm = surface_synth_upload_bc7_mips(w, h, levels, bc7_all + plane_bc7, plane_bc7);
			img_orm = surface_synth_upload_bc7_mips(w, h, levels, bc7_all + plane_bc7 * 2u, plane_bc7);
			if (img_alb && img_nrm && img_orm)
			{
				out_imgs[0] = img_alb;
				out_imgs[1] = img_nrm;
				out_imgs[2] = img_orm;
				img_alb = img_nrm = img_orm = NULL;
				ok = 1;
			}
		}
		free(comp_buf);
		free(bc7_all);
		goto done;
	}

	texels = (size_t)w * (size_t)h;
	bytes = texels * 4u;
	albedo_u8 = (unsigned char *)malloc(bytes);
	normal_u8 = (unsigned char *)malloc(bytes);
	orm_u8 = (unsigned char *)malloc(bytes);
	normal_f16 = (uint16_t *)malloc(texels * 4u * sizeof(uint16_t));
	if (!albedo_u8 || !normal_u8 || !orm_u8 || !normal_f16)
		goto done;
	if (fread(albedo_u8, 1u, bytes, fp) != bytes ||
	    fread(normal_u8, 1u, bytes, fp) != bytes ||
	    fread(orm_u8, 1u, bytes, fp) != bytes)
		goto done;
	for (k = 0u; k < texels * 4u; k++)
		normal_f16[k] = synth_f32_to_f16((float)normal_u8[k] * (1.0f / 255.0f));

	levels = mip_count(w, h);
	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.width = w;
	idesc.height = h;
	idesc.depth_or_layers = 1u;
	idesc.levels = levels;

	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED;
	img_alb = xgpu_vulkan_image_create(&idesc);

	idesc.format = XGPU_VULKAN_FORMAT_RGBA16F;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	img_nrm = xgpu_vulkan_image_create(&idesc);

	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	img_orm = xgpu_vulkan_image_create(&idesc);
	if (!img_alb || !img_nrm || !img_orm)
		goto done;

	xgpu_vulkan_image_upload(img_alb, 0u, 0u, 0u, 0u, 0u, w, h, 1u, albedo_u8, w * 4u, w * h * 4u);
	xgpu_vulkan_image_upload(img_nrm, 0u, 0u, 0u, 0u, 0u, w, h, 1u, normal_f16, w * 8u, w * h * 8u);
	xgpu_vulkan_image_upload(img_orm, 0u, 0u, 0u, 0u, 0u, w, h, 1u, orm_u8, w * 4u, w * h * 4u);
	xgpu_vulkan_image_make_levels(img_alb, 1u);
	surface_synth_generate_mips(img_nrm, img_orm);
	surface_synth_repack_pair(&img_nrm, &img_orm, "tpbr_pbr_pack_rgba8");

	out_imgs[0] = img_alb;
	out_imgs[1] = img_nrm;
	out_imgs[2] = img_orm;
	img_alb = img_nrm = img_orm = NULL;
	ok = 1;
done:
	if (img_alb) xgpu_vulkan_image_destroy(img_alb);
	if (img_nrm) xgpu_vulkan_image_destroy(img_nrm);
	if (img_orm) xgpu_vulkan_image_destroy(img_orm);
	free(albedo_u8);
	free(normal_u8);
	free(orm_u8);
	free(normal_f16);
	fclose(fp);
	return ok;
}

static struct xgpu_vulkan_image *surface_synth_load_timg_file(const char *path)
{
	FILE *fp = fopen(path, "rb");
	uint32_t hdr[4];
	uint32_t w, h, levels;
	size_t bytes;
	unsigned char *buf = NULL;
	struct xgpu_vulkan_image *img = NULL;

	if (!fp)
		return NULL;
	if (fread(hdr, sizeof(uint32_t), 4u, fp) == 4u && hdr[0] == 0x54494D47u &&
	    (hdr[1] == 1u || hdr[1] == 2u) &&
	    hdr[2] >= 64u && hdr[2] <= 4096u && hdr[3] >= 64u && hdr[3] <= 4096u)
	{
		w = hdr[2];
		h = hdr[3];
		if (hdr[1] == 2u)
		{
			/* v2: pre-mipmapped RDO-BC7 + zstd (4.0x less VRAM) */
			uint32_t ext[4];
			unsigned char *comp_buf = NULL;

			if (fread(ext, sizeof(uint32_t), 4u, fp) == 4u &&
			    ext[0] > 0u && ext[0] <= 16u &&
			    (size_t)ext[2] == surface_synth_bc7_chain_bytes(w, h, ext[0]) &&
			    ext[3] > 0u && ext[3] <= 64u * 1024u * 1024u)
			{
				comp_buf = (unsigned char *)malloc((size_t)ext[3]);
				buf = (unsigned char *)malloc((size_t)ext[2]);
				if (comp_buf && buf &&
				    fread(comp_buf, 1u, (size_t)ext[3], fp) == (size_t)ext[3] &&
				    synth_zstd_decompress(buf, (size_t)ext[2], comp_buf, (size_t)ext[3]))
				{
					img = surface_synth_upload_bc7_mips(w, h, ext[0], buf, (size_t)ext[2]);
				}
				free(comp_buf);
				free(buf);
			}
		}
		else
		{
			levels = mip_count(w, h);
			bytes = (size_t)w * (size_t)h * 4u;
			buf = (unsigned char *)malloc(bytes);
			if (buf && fread(buf, 1u, bytes, fp) == bytes)
			{
				struct xgpu_vulkan_image_description idesc;

				memset(&idesc, 0, sizeof(idesc));
				idesc.type = XGPU_VULKAN_IMAGE_2D;
				idesc.width = w;
				idesc.height = h;
				idesc.depth_or_layers = 1u;
				idesc.levels = levels;
				idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
				idesc.usage = XGPU_VULKAN_USAGE_SAMPLED;
				img = xgpu_vulkan_image_create(&idesc);
				if (img)
				{
					xgpu_vulkan_image_upload(img, 0u, 0u, 0u, 0u, 0u, w, h, 1u, buf, w * 4u, w * h * 4u);
					xgpu_vulkan_image_make_levels(img, 1u);
				}
			}
			free(buf);
		}
	}
	fclose(fp);
	return img;
}

/* The scanned beach ground (CC0 scans in place of the procedural beach LUTs), from
 * HALO_PT_BEACH_SCAN=<dir>: beach_ripple.timg (R height, GB slope snorm8, A raking occlusion, as
 * the ripple LUT) and, for the dry grain and the four layers over it (damp sand, grit drifts, shell
 * wrack, swash pebbles), <name>_n.timg (slope normal, A height) and <name>_o.timg (AO, roughness,
 * glint, luminance multiplier). Words 2..7 carry the slots in that order, two to a word; words
 * 16..21 the tiles' sizes in metres. A missing layer is slot 0 and is skipped. */
/* The beach's boulders as a mask over the sand near water level, in world units: R the collar
 * of grit and broken shell gathered at a boulder's foot, G the sand drifted into its lee (the
 * terrain's bank side, xgpu_terrain_eval_displacement's wind), B the scour ring at its foot. */
#define BEACH_MASK_MAX_ROCKS 2048u
#define BEACH_MASK_MAX_SIZE 2048u
static struct xgpu_vulkan_image *surface_synth_bake_beach_rock_mask(float water_z, int has_water_z,
	uint32_t *out_rocks, float box[4])
{
	static struct xgpu_scenery_rock_footprint rocks[BEACH_MASK_MAX_ROCKS];
	const float wu = 1.0f / 3.048f;  /* metres to world units */
	const float wx = 0.82f, wy = -0.572f;
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *img;
	unsigned char *buf;
	float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f, cell;
	uint32_t n, i, used = 0u, w, h;

	n = xgpu_vulkan_scenery_get_rocks(rocks, BEACH_MASK_MAX_ROCKS);
	for (i = 0u; i < n; i++)
	{
		float reach = rocks[i].radius * 3.2f + 2.0f * wu;

		if (has_water_z && rocks[i].cz - rocks[i].radius > water_z + 4.0f * wu)
			continue;
		rocks[used++] = rocks[i];
		if (rocks[i].cx - reach < x0) x0 = rocks[i].cx - reach;
		if (rocks[i].cy - reach < y0) y0 = rocks[i].cy - reach;
		if (rocks[i].cx + reach > x1) x1 = rocks[i].cx + reach;
		if (rocks[i].cy + reach > y1) y1 = rocks[i].cy + reach;
	}
	*out_rocks = n;
	if (used == 0u)
		return NULL;
	cell = fmaxf(0.10f * wu, fmaxf(x1 - x0, y1 - y0) / (float)BEACH_MASK_MAX_SIZE);
	w = (uint32_t)ceilf((x1 - x0) / cell);
	h = (uint32_t)ceilf((y1 - y0) / cell);
	if (w < 64u) w = 64u;
	if (h < 64u) h = 64u;
	if (w > BEACH_MASK_MAX_SIZE) w = BEACH_MASK_MAX_SIZE;
	if (h > BEACH_MASK_MAX_SIZE) h = BEACH_MASK_MAX_SIZE;
	buf = (unsigned char *)calloc((size_t)w * h, 4u);
	if (!buf)
		return NULL;
	for (i = 0u; i < used; i++)
	{
		const struct xgpu_scenery_rock_footprint *rk = &rocks[i];
		float rad = rk->radius, reach = rad * 3.2f + 2.0f * wu;
		int ix0 = (int)((rk->cx - reach - x0) / cell), ix1 = (int)((rk->cx + reach - x0) / cell);
		int iy0 = (int)((rk->cy - reach - y0) / cell), iy1 = (int)((rk->cy + reach - y0) / cell);
		int ix, iy;

		for (iy = iy0 < 0 ? 0 : iy0; iy <= iy1 && iy < (int)h; iy++)
		for (ix = ix0 < 0 ? 0 : ix0; ix <= ix1 && ix < (int)w; ix++)
		{
			float dx = x0 + ((float)ix + 0.5f) * cell - rk->cx;
			float dy = y0 + ((float)iy + 0.5f) * cell - rk->cy;
			float dist = sqrtf(dx * dx + dy * dy);
			float d_m = (dist - rad) * 3.048f, rad_m = rad * 3.048f;
			float q = (dx * wx + dy * wy) * 3.048f - rad_m * 0.6f;   /* metres downwind of its lee face */
			float lat = fabsf(dx * wy - dy * wx) * 3.048f;
			float len = rad_m * 2.6f + 0.6f;
			float collar = 0.0f, tail = 0.0f, scour = 0.0f, t;
			unsigned char *o = buf + ((size_t)iy * w + ix) * 4u;

			if (d_m > -0.15f)
			{
				t = fminf(fmaxf(d_m / 1.1f, 0.0f), 1.0f);
				collar = 1.0f - t * t * (3.0f - 2.0f * t);
				t = (d_m - 0.14f) / 0.09f;
				scour = expf(-t * t);
			}
			if (q > 0.0f && q < len)
			{
				float half_w = rad_m * 0.85f * (1.0f - q / len) + 0.05f;
				t = fminf(fmaxf(1.0f - lat / half_w, 0.0f), 1.0f);
				tail = t * t * (3.0f - 2.0f * t) * fminf(q / 0.3f, 1.0f);
			}
			if ((unsigned char)(collar * 255.0f) > o[0]) o[0] = (unsigned char)(collar * 255.0f);
			if ((unsigned char)(tail * 255.0f) > o[1]) o[1] = (unsigned char)(tail * 255.0f);
			if ((unsigned char)(scour * 255.0f) > o[2]) o[2] = (unsigned char)(scour * 255.0f);
			o[3] = 255u;
		}
	}
	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.width = w;
	idesc.height = h;
	idesc.depth_or_layers = 1u;
	idesc.levels = mip_count(w, h);
	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED;
	img = xgpu_vulkan_image_create(&idesc);
	if (img)
	{
		xgpu_vulkan_image_upload(img, 0u, 0u, 0u, 0u, 0u, w, h, 1u, buf, w * 4u, w * h * 4u);
		xgpu_vulkan_image_make_levels(img, 1u);
		box[0] = x0;
		box[1] = y0;
		box[2] = 1.0f / ((float)w * cell);
		box[3] = 1.0f / ((float)h * cell);
		host_logf(HOST_LOG_INFO, "surface_synth: [beach-scan] boulder mask: %u of %u boulders, %ux%u at %.2f m",
			(unsigned)used, (unsigned)n, (unsigned)w, (unsigned)h, (double)(cell * 3.048f));
	}
	free(buf);
	return img;
}

static void surface_synth_publish_beach_scan_frame(void)
{
	static const char *const names[SURFACE_BEACH_SCAN_COUNT] = {
		"beach_ripple.timg",
		"beach_grain_n.timg", "beach_grain_o.timg",
		"beach_damp_n.timg", "beach_damp_o.timg",
		"beach_drift_n.timg", "beach_drift_o.timg",
		"beach_shell_n.timg", "beach_shell_o.timg",
		"beach_pebble_n.timg", "beach_pebble_o.timg"
	};
	/* the scans' sizes on the ground: Poly Haven's, the ripples a 30 m scan at a third */
	static const float tiles_m[6] = { 10.0f, 2.0f, 1.87f, 3.94f, 3.0f, 2.17f };
	const char *dir = getenv("HALO_PT_BEACH_SCAN");
	struct xgpu_pbr_material mat;
	uint32_t words[32];
	uint16_t slots[SURFACE_BEACH_SCAN_COUNT];
	char fpath[1024];
	uint32_t gen, biome, i;
	int has_water_z = 0, water_changed;
	float water_z = 0.0f;

	if (!dir || !dir[0] || !xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_terrain_gen();
	if (gen == 0u)
		return;
	/* Gate strictly to beach-sand maps so non-beach maps (e.g. b40 snow) never upload
	 * 62 MB BC7 beach textures or bake a 21 MB boulder mask. */
	biome = xgpu_vulkan_lt2_materials_map_biome();
	if (biome != XGPU_SCENERY_TERRAIN_BEACH_SAND)
	{
		if (synth.beach_published)
		{
			struct xgpu_pbr_material zero_mat;

			memset(&zero_mat, 0, sizeof(zero_mat));
			xgpu_vulkan_lt2_materials_set_synthetic(XGPU_SURFACE_SYNTH_BEACH_SCAN_MAT_ID, &zero_mat);
			synth.beach_published = 0;
		}
		return;
	}
	if (xgpu_vulkan_scenery_water_z(&water_z))
		has_water_z = 1;
	else if (synth.terrain_has_water_z)
	{
		has_water_z = 1;
		water_z = synth.terrain_water_z;
	}
	water_changed = (has_water_z != synth.beach_mask_has_water_z) ||
		(has_water_z && fabsf(water_z - synth.beach_mask_water_z) > 1.0e-3f);
	if (synth.beach_published && synth.beach_scenery_gen == gen && !water_changed)
	{
		uint32_t cur_rocks = xgpu_vulkan_scenery_get_rocks(NULL, 0u);

		/* the boulders are solved over the first frames of a map: the mask follows them */
		if (cur_rocks == synth.beach_mask_rocks)
			return;
		if (synth.beach_mask_rocks > 0u && (synth.frame & 63u) != 0u)
			return;
	}
	if (!synth.beach_attempted)
	{
		synth.beach_attempted = 1;
		for (i = 0u; i < SURFACE_BEACH_SCAN_COUNT; i++)
		{
			if (snprintf(fpath, sizeof(fpath), "%s/%s", dir, names[i]) >= (int)sizeof(fpath))
				continue;
			synth.beach_imgs[i] = surface_synth_load_timg_file(fpath);
			if (!synth.beach_imgs[i])
				host_logf(i < 3u ? HOST_LOG_WARN : HOST_LOG_INFO,
					"surface_synth: [beach-scan] no %s", fpath);
		}
	}
	if (!synth.beach_imgs[0] || !synth.beach_imgs[1] || !synth.beach_imgs[2])
		return;
	for (i = 0u; i < SURFACE_BEACH_SCAN_COUNT; i++)
	{
		slots[i] = 0u;
		if (synth.beach_imgs[i])
		{
			slots[i] = xgpu_vulkan_rt_register_host_image(synth.beach_imgs[i],
				(i == 0u || (i & 1u)) ? XGPU_VULKAN_RT_HOST_TEX_NORMAL : XGPU_VULKAN_RT_HOST_TEX_MASK);
			if (slots[i] == 0u && i < 3u)
				return;
		}
	}
	/* a layer is both its textures or neither */
	for (i = 3u; i + 1u < SURFACE_BEACH_SCAN_COUNT; i += 2u)
	{
		if (!slots[i] || !slots[i + 1u])
			slots[i] = slots[i + 1u] = 0u;
	}
	{
		uint32_t nrocks = 0u;
		float box[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		struct xgpu_vulkan_image *mask = surface_synth_bake_beach_rock_mask(water_z,
			has_water_z, &nrocks, box);

		if (synth.beach_mask_img)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.beach_mask_img);
			xgpu_vulkan_image_destroy(synth.beach_mask_img);  /* deferred: its garbage list */
		}
		synth.beach_mask_img = mask;
		synth.beach_mask_rocks = nrocks;
		synth.beach_mask_has_water_z = has_water_z;
		synth.beach_mask_water_z = water_z;
		memcpy(synth.beach_mask_box, box, sizeof(box));
	}
	memset(words, 0, sizeof(words));
	words[0] = XGPU_SURFACE_SYNTH_BEACH_SCAN_MAGIC;
	if (synth.beach_mask_img)
	{
		uint16_t ms = xgpu_vulkan_rt_register_host_image(synth.beach_mask_img, XGPU_VULKAN_RT_HOST_TEX_MASK);

		words[7] |= (uint32_t)ms << 16u;
		memcpy(&words[22], synth.beach_mask_box, sizeof(synth.beach_mask_box));
	}
	for (i = 0u; i < SURFACE_BEACH_SCAN_COUNT; i++)
		words[2u + i / 2u] |= (uint32_t)slots[i] << ((i & 1u) ? 16u : 0u);
	for (i = 0u; i < 6u; i++)
		memcpy(&words[16u + i], &tiles_m[i], sizeof(float));
	{
		const char *tiles = getenv("HALO_PT_BEACH_SCAN_TILES");  /* "<ripple m>,<grain m>" */
		float rip_m, grain_m;

		if (tiles && sscanf(tiles, "%f,%f", &rip_m, &grain_m) == 2 &&
		    rip_m >= 1.0f && rip_m <= 64.0f && grain_m >= 0.25f && grain_m <= 16.0f)
		{
			memcpy(&words[16], &rip_m, sizeof(float));
			memcpy(&words[17], &grain_m, sizeof(float));
		}
	}
	memcpy(&mat, words, sizeof(mat));
	xgpu_vulkan_lt2_materials_set_synthetic(XGPU_SURFACE_SYNTH_BEACH_SCAN_MAT_ID, &mat);
	if (!synth.beach_published)
		host_logf(HOST_LOG_INFO, "surface_synth: [beach-scan] PbrMaterials[%u] ripple %u grain %u,%u "
			"damp %u drift %u shell %u pebble %u from %s",
			(unsigned)XGPU_SURFACE_SYNTH_BEACH_SCAN_MAT_ID, (unsigned)slots[0], (unsigned)slots[1],
			(unsigned)slots[2], (unsigned)slots[3], (unsigned)slots[5], (unsigned)slots[7],
			(unsigned)slots[9], dir);
	synth.beach_published = 1;
	synth.beach_scenery_gen = gen;
}

static void surface_synth_publish_trellis_rocks_frame(void)
{
	const char *dir = surface_synth_trellis_rocks_dir();
	uint32_t gen;
	char fpath[1024];
	struct xgpu_pbr_material rock_mat;
	uint16_t r0, r1, r2, s0, s1, s2, n0, n1, n2, m0, m1, m2, o0;

	if (!dir || !xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_terrain_gen();
	if (gen == 0u)
		return;
	if (synth.trellis_published && synth.trellis_scenery_gen == gen)
		return;

	if (!synth.trellis_loaded)
	{
		if (synth.trellis_attempted)
			return;
		synth.trellis_attempted = 1;
		if (snprintf(fpath, sizeof(fpath), "%s/rock_face_03_pbr.tpbr", dir) >= (int)sizeof(fpath) ||
		    !surface_synth_load_tpbr_file(fpath, synth.trellis_rock_imgs))
		{
			host_logf(HOST_LOG_WARN, "surface_synth: [trellis-rock] failed to load %s", fpath);
			return;
		}
		if (snprintf(fpath, sizeof(fpath), "%s/sandstone_pbr.tpbr", dir) < (int)sizeof(fpath))
			surface_synth_load_tpbr_file(fpath, synth.trellis_sandstone_imgs);
		if (snprintf(fpath, sizeof(fpath), "%s/snow_pbr.tpbr", dir) < (int)sizeof(fpath))
			surface_synth_load_tpbr_file(fpath, synth.trellis_snow_imgs);
		if (snprintf(fpath, sizeof(fpath), "%s/moss_pbr.tpbr", dir) < (int)sizeof(fpath))
			surface_synth_load_tpbr_file(fpath, synth.trellis_moss_imgs);
		if (snprintf(fpath, sizeof(fpath), "%s/a50_osnm.timg", dir) < (int)sizeof(fpath))
			synth.trellis_osnm_fallback_img = surface_synth_load_timg_file(fpath);
		synth.trellis_loaded = 1;
	}

	r0 = xgpu_vulkan_rt_register_host_image(synth.trellis_rock_imgs[0], XGPU_VULKAN_RT_HOST_TEX_COLOR);
	r1 = xgpu_vulkan_rt_register_host_image(synth.trellis_rock_imgs[1], XGPU_VULKAN_RT_HOST_TEX_NORMAL);
	r2 = xgpu_vulkan_rt_register_host_image(synth.trellis_rock_imgs[2], XGPU_VULKAN_RT_HOST_TEX_MASK);
	if (!r0 || !r1 || !r2)
		return;
	o0 = synth.trellis_osnm_fallback_img
		? xgpu_vulkan_rt_register_host_image(synth.trellis_osnm_fallback_img, XGPU_VULKAN_RT_HOST_TEX_NORMAL) : 0u;
	s0 = synth.trellis_sandstone_imgs[0] ? xgpu_vulkan_rt_register_host_image(synth.trellis_sandstone_imgs[0], XGPU_VULKAN_RT_HOST_TEX_COLOR) : 0u;
	s1 = synth.trellis_sandstone_imgs[1] ? xgpu_vulkan_rt_register_host_image(synth.trellis_sandstone_imgs[1], XGPU_VULKAN_RT_HOST_TEX_NORMAL) : 0u;
	s2 = synth.trellis_sandstone_imgs[2] ? xgpu_vulkan_rt_register_host_image(synth.trellis_sandstone_imgs[2], XGPU_VULKAN_RT_HOST_TEX_MASK) : 0u;
	n0 = synth.trellis_snow_imgs[0] ? xgpu_vulkan_rt_register_host_image(synth.trellis_snow_imgs[0], XGPU_VULKAN_RT_HOST_TEX_COLOR) : 0u;
	n1 = synth.trellis_snow_imgs[1] ? xgpu_vulkan_rt_register_host_image(synth.trellis_snow_imgs[1], XGPU_VULKAN_RT_HOST_TEX_NORMAL) : 0u;
	n2 = synth.trellis_snow_imgs[2] ? xgpu_vulkan_rt_register_host_image(synth.trellis_snow_imgs[2], XGPU_VULKAN_RT_HOST_TEX_MASK) : 0u;
	m0 = synth.trellis_moss_imgs[0] ? xgpu_vulkan_rt_register_host_image(synth.trellis_moss_imgs[0], XGPU_VULKAN_RT_HOST_TEX_COLOR) : 0u;
	m1 = synth.trellis_moss_imgs[1] ? xgpu_vulkan_rt_register_host_image(synth.trellis_moss_imgs[1], XGPU_VULKAN_RT_HOST_TEX_NORMAL) : 0u;
	m2 = synth.trellis_moss_imgs[2] ? xgpu_vulkan_rt_register_host_image(synth.trellis_moss_imgs[2], XGPU_VULKAN_RT_HOST_TEX_MASK) : 0u;

	memset(&rock_mat, 0, sizeof(rock_mat));
	rock_mat.header = XGPU_SURFACE_SYNTH_ROCK_PBR_MAGIC;
	rock_mat.slots_01 = (uint32_t)r0 | ((uint32_t)r1 << 16u);
	rock_mat.slots_23 = (uint32_t)r2 | ((uint32_t)o0 << 16u);
	rock_mat.slots_45 = (uint32_t)s0 | ((uint32_t)s1 << 16u);
	rock_mat.slots_67 = (uint32_t)s2 | ((uint32_t)n0 << 16u);
	rock_mat.slots_89 = (uint32_t)n1 | ((uint32_t)n2 << 16u);
	rock_mat.f0_perp_rg = (uint32_t)m0 | ((uint32_t)m1 << 16u);
	rock_mat.f0_perp_b_rough = (uint32_t)m2;
	xgpu_vulkan_lt2_materials_set_synthetic(XGPU_SURFACE_SYNTH_ROCK_PBR_MAT_ID, &rock_mat);

	synth.trellis_published = 1;
	synth.trellis_scenery_gen = gen;
	if (!synth.trellis_logged)
	{
		host_logf(HOST_LOG_INFO,
			"surface_synth: [trellis-rock] PbrMaterials[%u] rock(%u,%u,%u) sandstone(%u,%u,%u) snow(%u,%u,%u) moss(%u,%u,%u)",
			(unsigned)XGPU_SURFACE_SYNTH_ROCK_PBR_MAT_ID,
			(unsigned)r0, (unsigned)r1, (unsigned)r2,
			(unsigned)s0, (unsigned)s1, (unsigned)s2,
			(unsigned)n0, (unsigned)n1, (unsigned)n2,
			(unsigned)m0, (unsigned)m1, (unsigned)m2);
		synth.trellis_logged = 1;
	}
}

uint16_t xgpu_vulkan_surface_synth_register_trellis_osnm(const char *timg_path)
{
	uint32_t i;
	struct xgpu_vulkan_image *oi;
	uint16_t slot;

	if (!timg_path || !timg_path[0] || !xgpu_vulkan_rt_ready())
		return 0u;
	for (i = 0u; i < synth.trellis_osnm_cache_count; i++)
	{
		if (strcmp(synth.trellis_osnm_cache[i].path, timg_path) == 0)
			return synth.trellis_osnm_cache[i].slot;
	}
	if (synth.trellis_osnm_cache_count >= 64u)
		return 0u;
	oi = surface_synth_load_timg_file(timg_path);
	if (!oi)
		return 0u;
	slot = xgpu_vulkan_rt_register_host_image(oi, XGPU_VULKAN_RT_HOST_TEX_NORMAL);
	if (!slot)
	{
		xgpu_vulkan_image_destroy(oi);
		return 0u;
	}
	{
		uint32_t idx = synth.trellis_osnm_cache_count++;

		snprintf(synth.trellis_osnm_cache[idx].path, sizeof(synth.trellis_osnm_cache[idx].path), "%s", timg_path);
		synth.trellis_osnm_cache[idx].img = oi;
		synth.trellis_osnm_cache[idx].slot = slot;
		host_logf(HOST_LOG_INFO, "surface_synth: [trellis-rock] registered per-rock OSNM %s -> slot %u",
			timg_path, (unsigned)slot);
	}
	return slot;
}

static void surface_synth_reset_internal(int preserve_fp_requests)
{
	int i;
	uint32_t p;

	synth_retire_drain();
	for (i = 0; i < SURFACE_SYNTH_CACHE_SIZE; i++)
	{
		if (synth.cache[i].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.cache[i].normal_map);
			xgpu_vulkan_image_destroy(synth.cache[i].normal_map);
			synth.cache[i].normal_map = NULL;
		}
		if (synth.cache[i].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.cache[i].orm_map);
			xgpu_vulkan_image_destroy(synth.cache[i].orm_map);
			synth.cache[i].orm_map = NULL;
		}
		synth.cache[i].recipe_id = 0;
		synth.cache[i].src0 = NULL;
		synth.cache[i].src2 = NULL;
		synth.cache[i].src_w = 0;
		synth.cache[i].src_h = 0;
		synth.cache[i].norm_slot = 0u;
		synth.cache[i].orm_slot = 0u;
		synth.cache[i].used_frame = 0;
	}
	for (p = 0u; p < SURFACE_HUMAN_PROFILES_MAX; p++)
	{
		if (synth.human_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.human_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.human_cache[p].normal_map);
			synth.human_cache[p].normal_map = NULL;
		}
		if (synth.human_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.human_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.human_cache[p].orm_map);
			synth.human_cache[p].orm_map = NULL;
		}
		synth.human_cache[p].norm_slot = 0u;
		synth.human_cache[p].orm_slot = 0u;
	}
	memset(synth.human_attached, 0, sizeof(synth.human_attached));
	synth.human_scenery_gen = 0u;
	synth.human_baked_count = 0u;
	synth.human_retry_frames = 0u;
	synth.human_scan_done = 0;
	synth.human_logged = 0;
	if (synth.chief_cache.normal_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.chief_cache.normal_map);
		xgpu_vulkan_image_destroy(synth.chief_cache.normal_map);
		synth.chief_cache.normal_map = NULL;
	}
	if (synth.chief_cache.orm_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.chief_cache.orm_map);
		xgpu_vulkan_image_destroy(synth.chief_cache.orm_map);
		synth.chief_cache.orm_map = NULL;
	}
	synth.chief_cache.norm_slot = 0u;
	synth.chief_cache.orm_slot = 0u;
	memset(synth.chief_attached, 0, sizeof(synth.chief_attached));
	synth.chief_scenery_gen = 0u;
	synth.chief_retry_frames = 0u;
	synth.chief_variant_prof = 0u;
	synth.chief_scan_done = 0;
	synth.chief_logged = 0;
	for (p = 0u; p < XGPU_ASSET_ELITE_BAKE_COUNT; p++)
	{
		if (synth.elite_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.elite_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.elite_cache[p].normal_map);
			synth.elite_cache[p].normal_map = NULL;
		}
		if (synth.elite_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.elite_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.elite_cache[p].orm_map);
			synth.elite_cache[p].orm_map = NULL;
		}
		synth.elite_cache[p].norm_slot = 0u;
		synth.elite_cache[p].orm_slot = 0u;
	}
	memset(synth.elite_attached, 0, sizeof(synth.elite_attached));
	synth.elite_scenery_gen = 0u;
	synth.elite_baked_count = 0u;
	synth.elite_retry_frames = 0u;
	synth.elite_scan_done = 0;
	synth.elite_logged = 0;
	for (p = 0u; p < XGPU_ASSET_GRUNT_BAKE_COUNT; p++)
	{
		if (synth.grunt_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.grunt_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.grunt_cache[p].normal_map);
			synth.grunt_cache[p].normal_map = NULL;
		}
		if (synth.grunt_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.grunt_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.grunt_cache[p].orm_map);
			synth.grunt_cache[p].orm_map = NULL;
		}
		synth.grunt_cache[p].norm_slot = 0u;
		synth.grunt_cache[p].orm_slot = 0u;
	}
	memset(synth.grunt_attached, 0, sizeof(synth.grunt_attached));
	synth.grunt_scenery_gen = 0u;
	synth.grunt_baked_count = 0u;
	synth.grunt_retry_frames = 0u;
	synth.grunt_scan_done = 0;
	synth.grunt_logged = 0;
	if (synth.spirit_cache.normal_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.spirit_cache.normal_map);
		xgpu_vulkan_image_destroy(synth.spirit_cache.normal_map);
		synth.spirit_cache.normal_map = NULL;
	}
	if (synth.spirit_cache.orm_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.spirit_cache.orm_map);
		xgpu_vulkan_image_destroy(synth.spirit_cache.orm_map);
		synth.spirit_cache.orm_map = NULL;
	}
	synth.spirit_cache.norm_slot = 0u;
	synth.spirit_cache.orm_slot = 0u;
	memset(synth.spirit_attached, 0, sizeof(synth.spirit_attached));
	synth.spirit_scenery_gen = 0u;
	synth.spirit_retry_frames = 0u;
	synth.spirit_scan_done = 0;
	synth.spirit_logged = 0;
	for (p = 0u; p < XGPU_ASSET_FLOOD_BAKE_COUNT; p++)
	{
		if (synth.flood_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.flood_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.flood_cache[p].normal_map);
			synth.flood_cache[p].normal_map = NULL;
		}
		if (synth.flood_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.flood_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.flood_cache[p].orm_map);
			synth.flood_cache[p].orm_map = NULL;
		}
		synth.flood_cache[p].norm_slot = 0u;
		synth.flood_cache[p].orm_slot = 0u;
	}
	memset(synth.flood_attached, 0, sizeof(synth.flood_attached));
	synth.flood_scenery_gen = 0u;
	synth.flood_baked_count = 0u;
	synth.flood_retry_frames = 0u;
	synth.flood_scan_done = 0;
	synth.flood_logged = 0;
	for (p = 0u; p < XGPU_ASSET_HUNTER_BAKE_COUNT; p++)
	{
		if (synth.hunter_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.hunter_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.hunter_cache[p].normal_map);
			synth.hunter_cache[p].normal_map = NULL;
		}
		if (synth.hunter_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.hunter_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.hunter_cache[p].orm_map);
			synth.hunter_cache[p].orm_map = NULL;
		}
		synth.hunter_cache[p].norm_slot = 0u;
		synth.hunter_cache[p].orm_slot = 0u;
	}
	memset(synth.hunter_attached, 0, sizeof(synth.hunter_attached));
	synth.hunter_scenery_gen = 0u;
	synth.hunter_baked_count = 0u;
	synth.hunter_retry_frames = 0u;
	synth.hunter_scan_done = 0;
	synth.hunter_logged = 0;
	for (p = 0u; p < XGPU_ASSET_COV_WEAPONS_BAKE_COUNT; p++)
	{
		if (synth.cov_weapons_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.cov_weapons_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.cov_weapons_cache[p].normal_map);
			synth.cov_weapons_cache[p].normal_map = NULL;
		}
		if (synth.cov_weapons_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.cov_weapons_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.cov_weapons_cache[p].orm_map);
			synth.cov_weapons_cache[p].orm_map = NULL;
		}
		synth.cov_weapons_cache[p].norm_slot = 0u;
		synth.cov_weapons_cache[p].orm_slot = 0u;
	}
	memset(synth.cov_weapons_cell_valid, 0, sizeof(synth.cov_weapons_cell_valid));
	memset(synth.cov_weapons_attached, 0, sizeof(synth.cov_weapons_attached));
	memset(synth.cov_weapons_claimed, 0, sizeof(synth.cov_weapons_claimed));
	synth.cov_weapons_scenery_gen = 0u;
	synth.cov_weapons_baked_count = 0u;
	synth.cov_weapons_retry_frames = 0u;
	synth.cov_weapons_scan_done = 0;
	synth.cov_weapons_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_COV_WEAPONS);
	for (p = 0u; p < XGPU_ASSET_FP_AR_BAKE_COUNT; p++)
	{
		if (synth.fp_ar_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.fp_ar_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.fp_ar_cache[p].normal_map);
			synth.fp_ar_cache[p].normal_map = NULL;
		}
		if (synth.fp_ar_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.fp_ar_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.fp_ar_cache[p].orm_map);
			synth.fp_ar_cache[p].orm_map = NULL;
		}
		synth.fp_ar_cache[p].norm_slot = 0u;
		synth.fp_ar_cache[p].orm_slot = 0u;
	}
	memset(synth.fp_ar_cell_valid, 0, sizeof(synth.fp_ar_cell_valid));
	memset(synth.fp_ar_attached, 0, sizeof(synth.fp_ar_attached));
	memset(synth.fp_ar_claimed, 0, sizeof(synth.fp_ar_claimed));
	synth.fp_ar_scenery_gen = 0u;
	synth.fp_ar_baked_count = 0u;
	synth.fp_ar_retry_frames = 0u;
	synth.fp_ar_scan_done = 0;
	synth.fp_ar_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_FP_AR);
	if (synth.forerunner_cache.normal_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.forerunner_cache.normal_map);
		xgpu_vulkan_image_destroy(synth.forerunner_cache.normal_map);
		synth.forerunner_cache.normal_map = NULL;
	}
	if (synth.forerunner_cache.orm_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.forerunner_cache.orm_map);
		xgpu_vulkan_image_destroy(synth.forerunner_cache.orm_map);
		synth.forerunner_cache.orm_map = NULL;
	}
	synth.forerunner_cache.norm_slot = 0u;
	synth.forerunner_cache.orm_slot = 0u;
	memset(synth.forerunner_cell_valid, 0, sizeof(synth.forerunner_cell_valid));
	memset(synth.forerunner_attached, 0, sizeof(synth.forerunner_attached));
	synth.forerunner_scenery_gen = 0u;
	synth.forerunner_retry_frames = 0u;
	synth.forerunner_scan_done = 0;
	synth.forerunner_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_FORERUNNER);
	for (p = 0u; p < XGPU_ASSET_FLOOD_FORMS_BAKE_COUNT; p++)
	{
		if (synth.flood_forms_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.flood_forms_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.flood_forms_cache[p].normal_map);
			synth.flood_forms_cache[p].normal_map = NULL;
		}
		if (synth.flood_forms_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.flood_forms_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.flood_forms_cache[p].orm_map);
			synth.flood_forms_cache[p].orm_map = NULL;
		}
		synth.flood_forms_cache[p].norm_slot = 0u;
		synth.flood_forms_cache[p].orm_slot = 0u;
	}
	memset(synth.flood_forms_cell_valid, 0, sizeof(synth.flood_forms_cell_valid));
	memset(synth.flood_forms_attached, 0, sizeof(synth.flood_forms_attached));
	synth.flood_forms_scenery_gen = 0u;
	synth.flood_forms_baked_count = 0u;
	synth.flood_forms_retry_frames = 0u;
	synth.flood_forms_scan_done = 0;
	synth.flood_forms_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_FLOOD_FORMS);
	if (synth.captain_cache.normal_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.captain_cache.normal_map);
		xgpu_vulkan_image_destroy(synth.captain_cache.normal_map);
		synth.captain_cache.normal_map = NULL;
	}
	if (synth.captain_cache.orm_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.captain_cache.orm_map);
		xgpu_vulkan_image_destroy(synth.captain_cache.orm_map);
		synth.captain_cache.orm_map = NULL;
	}
	synth.captain_cache.norm_slot = 0u;
	synth.captain_cache.orm_slot = 0u;
	memset(synth.captain_cell_valid, 0, sizeof(synth.captain_cell_valid));
	memset(synth.captain_attached, 0, sizeof(synth.captain_attached));
	synth.captain_scenery_gen = 0u;
	synth.captain_retry_frames = 0u;
	synth.captain_scan_done = 0;
	synth.captain_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_CAPTAIN);
	for (p = 0u; p < XGPU_ASSET_BUMBLEBEE_BAKE_COUNT; p++)
	{
		if (synth.bumblebee_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.bumblebee_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.bumblebee_cache[p].normal_map);
			synth.bumblebee_cache[p].normal_map = NULL;
		}
		if (synth.bumblebee_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.bumblebee_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.bumblebee_cache[p].orm_map);
			synth.bumblebee_cache[p].orm_map = NULL;
		}
		synth.bumblebee_cache[p].norm_slot = 0u;
		synth.bumblebee_cache[p].orm_slot = 0u;
	}
	memset(synth.bumblebee_cell_valid, 0, sizeof(synth.bumblebee_cell_valid));
	memset(synth.bumblebee_attached, 0, sizeof(synth.bumblebee_attached));
	synth.bumblebee_scenery_gen = 0u;
	synth.bumblebee_baked_count = 0u;
	synth.bumblebee_retry_frames = 0u;
	synth.bumblebee_scan_done = 0;
	synth.bumblebee_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_BUMBLEBEE);
	if (synth.cov_gear_cache.normal_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.cov_gear_cache.normal_map);
		xgpu_vulkan_image_destroy(synth.cov_gear_cache.normal_map);
		synth.cov_gear_cache.normal_map = NULL;
	}
	if (synth.cov_gear_cache.orm_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.cov_gear_cache.orm_map);
		xgpu_vulkan_image_destroy(synth.cov_gear_cache.orm_map);
		synth.cov_gear_cache.orm_map = NULL;
	}
	synth.cov_gear_cache.norm_slot = 0u;
	synth.cov_gear_cache.orm_slot = 0u;
	memset(synth.cov_gear_cell_valid, 0, sizeof(synth.cov_gear_cell_valid));
	memset(synth.cov_gear_attached, 0, sizeof(synth.cov_gear_attached));
	synth.cov_gear_scenery_gen = 0u;
	synth.cov_gear_retry_frames = 0u;
	synth.cov_gear_scan_done = 0;
	synth.cov_gear_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_COV_GEAR);
	if (synth.fp_hands_cache.normal_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.fp_hands_cache.normal_map);
		xgpu_vulkan_image_destroy(synth.fp_hands_cache.normal_map);
		synth.fp_hands_cache.normal_map = NULL;
	}
	if (synth.fp_hands_cache.orm_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.fp_hands_cache.orm_map);
		xgpu_vulkan_image_destroy(synth.fp_hands_cache.orm_map);
		synth.fp_hands_cache.orm_map = NULL;
	}
	synth.fp_hands_cache.norm_slot = 0u;
	synth.fp_hands_cache.orm_slot = 0u;
	memset(synth.fp_hands_cell_valid, 0, sizeof(synth.fp_hands_cell_valid));
	memset(synth.fp_hands_attached, 0, sizeof(synth.fp_hands_attached));
	memset(synth.fp_hands_claimed, 0, sizeof(synth.fp_hands_claimed));
	synth.fp_hands_scenery_gen = 0u;
	synth.fp_hands_retry_frames = 0u;
	synth.fp_hands_scan_done = 0;
	synth.fp_hands_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_FP_HANDS);
	if (synth.magnum_cache.normal_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.magnum_cache.normal_map);
		xgpu_vulkan_image_destroy(synth.magnum_cache.normal_map);
		synth.magnum_cache.normal_map = NULL;
	}
	if (synth.magnum_cache.orm_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.magnum_cache.orm_map);
		xgpu_vulkan_image_destroy(synth.magnum_cache.orm_map);
		synth.magnum_cache.orm_map = NULL;
	}
	synth.magnum_cache.norm_slot = 0u;
	synth.magnum_cache.orm_slot = 0u;
	memset(synth.magnum_cell_valid, 0, sizeof(synth.magnum_cell_valid));
	memset(synth.magnum_attached, 0, sizeof(synth.magnum_attached));
	memset(synth.magnum_claimed, 0, sizeof(synth.magnum_claimed));
	synth.magnum_scenery_gen = 0u;
	synth.magnum_retry_frames = 0u;
	synth.magnum_scan_done = 0;
	synth.magnum_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_MAGNUM);
	for (p = 0u; p < SURFACE_UNSC_ARSENAL_RETAIL_PAIRS; p++)
	{
		if (synth.unsc_arsenal_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.unsc_arsenal_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.unsc_arsenal_cache[p].normal_map);
			synth.unsc_arsenal_cache[p].normal_map = NULL;
		}
		if (synth.unsc_arsenal_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.unsc_arsenal_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.unsc_arsenal_cache[p].orm_map);
			synth.unsc_arsenal_cache[p].orm_map = NULL;
		}
		synth.unsc_arsenal_cache[p].norm_slot = 0u;
		synth.unsc_arsenal_cache[p].orm_slot = 0u;
	}
	memset(synth.unsc_arsenal_cell_valid, 0, sizeof(synth.unsc_arsenal_cell_valid));
	memset(synth.unsc_arsenal_attached, 0, sizeof(synth.unsc_arsenal_attached));
	memset(synth.unsc_arsenal_claimed, 0, sizeof(synth.unsc_arsenal_claimed));
	synth.unsc_arsenal_scenery_gen = 0u;
	synth.unsc_arsenal_baked_count = 0u;
	synth.unsc_arsenal_retry_frames = 0u;
	synth.unsc_arsenal_scan_done = 0;
	synth.unsc_arsenal_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_UNSC_ARSENAL);
	if (synth.magnum_r42_cache.normal_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.magnum_r42_cache.normal_map);
		xgpu_vulkan_image_destroy(synth.magnum_r42_cache.normal_map);
		synth.magnum_r42_cache.normal_map = NULL;
	}
	if (synth.magnum_r42_cache.orm_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.magnum_r42_cache.orm_map);
		xgpu_vulkan_image_destroy(synth.magnum_r42_cache.orm_map);
		synth.magnum_r42_cache.orm_map = NULL;
	}
	synth.magnum_r42_cache.norm_slot = 0u;
	synth.magnum_r42_cache.orm_slot = 0u;
	synth.magnum_r42_failed = 0;
	synth.magnum_r42_logged = 0;
	synth.magnum_r42_bake_ticks = 0u;
	if (!preserve_fp_requests)
	{
		synth.magnum_r42_requested = 0;
		synth.magnum_r42_src_mat[0] = 0u;
		synth.magnum_r42_src_mat[1] = 0u;
	}
	if (synth.sniper_r9_cache.normal_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.sniper_r9_cache.normal_map);
		xgpu_vulkan_image_destroy(synth.sniper_r9_cache.normal_map);
		synth.sniper_r9_cache.normal_map = NULL;
	}
	if (synth.sniper_r9_cache.orm_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.sniper_r9_cache.orm_map);
		xgpu_vulkan_image_destroy(synth.sniper_r9_cache.orm_map);
		synth.sniper_r9_cache.orm_map = NULL;
	}
	synth.sniper_r9_cache.norm_slot = 0u;
	synth.sniper_r9_cache.orm_slot = 0u;
	synth.sniper_r9_failed = 0;
	synth.sniper_r9_logged = 0;
	synth.sniper_r9_bake_ticks = 0u;
	if (!preserve_fp_requests)
	{
		synth.sniper_r9_requested = 0;
		synth.sniper_r9_src_mat[0] = 0u;
		synth.sniper_r9_src_mat[1] = 0u;
	}
	for (p = 0u; p < XGPU_ASSET_SPECIALS_BAKE_COUNT; p++)
	{
		if (synth.specials_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.specials_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.specials_cache[p].normal_map);
			synth.specials_cache[p].normal_map = NULL;
		}
		if (synth.specials_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.specials_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.specials_cache[p].orm_map);
			synth.specials_cache[p].orm_map = NULL;
		}
		synth.specials_cache[p].norm_slot = 0u;
		synth.specials_cache[p].orm_slot = 0u;
	}
	memset(synth.specials_cell_valid, 0, sizeof(synth.specials_cell_valid));
	memset(synth.specials_attached, 0, sizeof(synth.specials_attached));
	synth.specials_scenery_gen = 0u;
	synth.specials_baked_count = 0u;
	synth.specials_retry_frames = 0u;
	synth.specials_scan_done = 0;
	synth.specials_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_SPECIALS);
	for (p = 0u; p < XGPU_ASSET_OBJECTIVES_BAKE_COUNT; p++)
	{
		if (synth.objectives_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.objectives_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.objectives_cache[p].normal_map);
			synth.objectives_cache[p].normal_map = NULL;
		}
		if (synth.objectives_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.objectives_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.objectives_cache[p].orm_map);
			synth.objectives_cache[p].orm_map = NULL;
		}
		synth.objectives_cache[p].norm_slot = 0u;
		synth.objectives_cache[p].orm_slot = 0u;
	}
	memset(synth.objectives_cell_valid, 0, sizeof(synth.objectives_cell_valid));
	memset(synth.objectives_attached, 0, sizeof(synth.objectives_attached));
	synth.objectives_scenery_gen = 0u;
	synth.objectives_baked_count = 0u;
	synth.objectives_retry_frames = 0u;
	synth.objectives_scan_done = 0;
	synth.objectives_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_OBJECTIVES);
	for (p = 0u; p < XGPU_ASSET_LANDMARKS_BAKE_COUNT; p++)
	{
		if (synth.landmarks_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.landmarks_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.landmarks_cache[p].normal_map);
			synth.landmarks_cache[p].normal_map = NULL;
		}
		if (synth.landmarks_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.landmarks_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.landmarks_cache[p].orm_map);
			synth.landmarks_cache[p].orm_map = NULL;
		}
		synth.landmarks_cache[p].norm_slot = 0u;
		synth.landmarks_cache[p].orm_slot = 0u;
	}
	memset(synth.landmarks_cell_valid, 0, sizeof(synth.landmarks_cell_valid));
	memset(synth.landmarks_attached, 0, sizeof(synth.landmarks_attached));
	synth.landmarks_scenery_gen = 0u;
	synth.landmarks_baked_count = 0u;
	synth.landmarks_retry_frames = 0u;
	synth.landmarks_scan_done = 0;
	synth.landmarks_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_LANDMARKS);
	for (p = 0u; p < XGPU_ASSET_SHIP_INTERIORS_BAKE_COUNT; p++)
	{
		if (synth.ship_interiors_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.ship_interiors_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.ship_interiors_cache[p].normal_map);
			synth.ship_interiors_cache[p].normal_map = NULL;
		}
		if (synth.ship_interiors_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.ship_interiors_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.ship_interiors_cache[p].orm_map);
			synth.ship_interiors_cache[p].orm_map = NULL;
		}
		synth.ship_interiors_cache[p].norm_slot = 0u;
		synth.ship_interiors_cache[p].orm_slot = 0u;
	}
	memset(synth.ship_interiors_cell_valid, 0, sizeof(synth.ship_interiors_cell_valid));
	memset(synth.ship_interiors_attached, 0, sizeof(synth.ship_interiors_attached));
	synth.ship_interiors_scenery_gen = 0u;
	synth.ship_interiors_baked_count = 0u;
	synth.ship_interiors_retry_frames = 0u;
	synth.ship_interiors_scan_done = 0;
	synth.ship_interiors_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_SHIP_INTERIORS);
	for (p = 0u; p < XGPU_ASSET_FINALE_BAKE_COUNT; p++)
	{
		if (synth.finale_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.finale_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.finale_cache[p].normal_map);
			synth.finale_cache[p].normal_map = NULL;
		}
		if (synth.finale_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.finale_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.finale_cache[p].orm_map);
			synth.finale_cache[p].orm_map = NULL;
		}
		synth.finale_cache[p].norm_slot = 0u;
		synth.finale_cache[p].orm_slot = 0u;
	}
	memset(synth.finale_cell_valid, 0, sizeof(synth.finale_cell_valid));
	memset(synth.finale_attached, 0, sizeof(synth.finale_attached));
	synth.finale_scenery_gen = 0u;
	synth.finale_baked_count = 0u;
	synth.finale_retry_frames = 0u;
	synth.finale_scan_done = 0;
	synth.finale_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_FINALE);
	memset(synth.weapon_attached, 0, sizeof(synth.weapon_attached));
	synth.weapon_scenery_gen = 0u;
	synth.weapon_baked_count = 0u;
	synth.weapon_retry_frames = 0u;
	synth.weapon_scan_done = 0;
	synth.weapon_logged = 0;
	if (synth.terrain_baked)
	{
		struct xgpu_pbr_material zero_lut;

		memset(&zero_lut, 0, sizeof(zero_lut));
		xgpu_vulkan_lt2_materials_set_synthetic(XGPU_SURFACE_SYNTH_TERRAIN_LUT_MAT_ID, &zero_lut);
	}
	for (p = 0u; p < SURFACE_TERRAIN_LUT_COUNT; p++)
	{
		if (synth.terrain_imgs[p])
		{
			xgpu_vulkan_rt_unregister_host_image(synth.terrain_imgs[p]);
			xgpu_vulkan_image_destroy(synth.terrain_imgs[p]);
			synth.terrain_imgs[p] = NULL;
		}
		synth.terrain_slots[p] = 0u;
	}
	synth.terrain_scenery_gen = 0u;
	synth.terrain_scan_done = 0;
	synth.terrain_baked = 0;
	synth.terrain_logged = 0;
	synth.terrain_has_sun = 0;
	memset(synth.terrain_sun_dir, 0, sizeof(synth.terrain_sun_dir));
	synth.terrain_has_water_z = 0;
	synth.terrain_water_z = 0.0f;
	if (synth.arch_baked)
	{
		struct xgpu_pbr_material zero_lut;
		unsigned kgen = xgpu_vulkan_lt_kernels_generation();
		unsigned kreloads = xgpu_vulkan_lt_shaders_reloads();

		memset(&zero_lut, 0, sizeof(zero_lut));
		xgpu_vulkan_lt2_materials_set_synthetic(XGPU_SURFACE_SYNTH_ARCH_LUT_MAT_ID, &zero_lut);
		/* Keep device-lifetime map-invariant arch LUTs alive across map unloads (0 ms on map reload);
		 * only destroy & re-bake on shader reload or kernel generation change. */
		if (kgen != synth.arch_generation || kreloads != synth.arch_reloads)
		{
			for (p = 0u; p < SURFACE_ARCH_LUT_COUNT; p++)
			{
				if (synth.arch_imgs[p])
				{
					xgpu_vulkan_rt_unregister_host_image(synth.arch_imgs[p]);
					xgpu_vulkan_image_destroy(synth.arch_imgs[p]);
					synth.arch_imgs[p] = NULL;
				}
				synth.arch_slots[p] = 0u;
			}
			synth.arch_baked = 0;
			synth.arch_logged = 0;
		}
	}
	synth.arch_scenery_gen = 0u;
	synth.arch_retry_frames = 0u;
	synth.arch_scan_done = 0;
	for (p = 0u; p < SURFACE_BSP_PROFILE_COUNT; p++)
	{
		if (synth.unsc_bsp_cache[p].albedo_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.unsc_bsp_cache[p].albedo_map);
			xgpu_vulkan_image_destroy(synth.unsc_bsp_cache[p].albedo_map);
			synth.unsc_bsp_cache[p].albedo_map = NULL;
		}
		if (synth.unsc_bsp_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.unsc_bsp_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.unsc_bsp_cache[p].normal_map);
			synth.unsc_bsp_cache[p].normal_map = NULL;
		}
		if (synth.unsc_bsp_cache[p].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.unsc_bsp_cache[p].orm_map);
			xgpu_vulkan_image_destroy(synth.unsc_bsp_cache[p].orm_map);
			synth.unsc_bsp_cache[p].orm_map = NULL;
		}
		synth.unsc_bsp_cache[p].albedo_slot = 0u;
		synth.unsc_bsp_cache[p].norm_slot = 0u;
		synth.unsc_bsp_cache[p].orm_slot = 0u;
	}
	memset(synth.unsc_bsp_attached, 0, sizeof(synth.unsc_bsp_attached));
	synth.unsc_bsp_scenery_gen = 0u;
	synth.unsc_bsp_retry_frames = 0u;
	synth.unsc_bsp_baked_count = 0u;
	synth.unsc_bsp_cad_count = 0u;
	synth.unsc_bsp_scan_done = 0;
	synth.unsc_bsp_logged = 0;
	xgpu_vulkan_lt2_materials_clear_synth_family((uint8_t)XGPU_SCENERY_FAMILY_ARCH);
	for (p = 0u; p < synth.reconstruct_count; p++)
	{
		if (synth.reconstruct_cache[p].albedo_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.reconstruct_cache[p].albedo_map);
			xgpu_vulkan_image_destroy(synth.reconstruct_cache[p].albedo_map);
			synth.reconstruct_cache[p].albedo_map = NULL;
		}
		if (synth.reconstruct_cache[p].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.reconstruct_cache[p].normal_map);
			xgpu_vulkan_image_destroy(synth.reconstruct_cache[p].normal_map);
			synth.reconstruct_cache[p].normal_map = NULL;
		}
		synth.reconstruct_cache[p].src_base = NULL;
		synth.reconstruct_cache[p].src_bump = NULL;
		synth.reconstruct_cache[p].flags = 0u;
		synth.reconstruct_cache[p].albedo_slot = 0u;
		synth.reconstruct_cache[p].norm_slot = 0u;
	}
	synth.reconstruct_count = 0u;
	memset(synth.reconstruct_attached, 0, sizeof(synth.reconstruct_attached));
	synth.reconstruct_scenery_gen = 0u;
	synth.reconstruct_retry_frames = 0u;
	synth.reconstruct_scan_done = 0;
	synth.reconstruct_logged = 0;
	xgpu_vulkan_lt2_materials_clear_reconstructed();
	if (synth.trellis_published)
	{
		struct xgpu_pbr_material zero_lut;

		memset(&zero_lut, 0, sizeof(zero_lut));
		xgpu_vulkan_lt2_materials_set_synthetic(XGPU_SURFACE_SYNTH_ROCK_PBR_MAT_ID, &zero_lut);
	}
	for (p = 0u; p < 3u; p++)
	{
		if (synth.trellis_rock_imgs[p])
		{
			xgpu_vulkan_rt_unregister_host_image(synth.trellis_rock_imgs[p]);
			xgpu_vulkan_image_destroy(synth.trellis_rock_imgs[p]);
			synth.trellis_rock_imgs[p] = NULL;
		}
		if (synth.trellis_sandstone_imgs[p])
		{
			xgpu_vulkan_rt_unregister_host_image(synth.trellis_sandstone_imgs[p]);
			xgpu_vulkan_image_destroy(synth.trellis_sandstone_imgs[p]);
			synth.trellis_sandstone_imgs[p] = NULL;
		}
		if (synth.trellis_snow_imgs[p])
		{
			xgpu_vulkan_rt_unregister_host_image(synth.trellis_snow_imgs[p]);
			xgpu_vulkan_image_destroy(synth.trellis_snow_imgs[p]);
			synth.trellis_snow_imgs[p] = NULL;
		}
		if (synth.trellis_moss_imgs[p])
		{
			xgpu_vulkan_rt_unregister_host_image(synth.trellis_moss_imgs[p]);
			xgpu_vulkan_image_destroy(synth.trellis_moss_imgs[p]);
			synth.trellis_moss_imgs[p] = NULL;
		}
	}
	if (synth.trellis_osnm_fallback_img)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.trellis_osnm_fallback_img);
		xgpu_vulkan_image_destroy(synth.trellis_osnm_fallback_img);
		synth.trellis_osnm_fallback_img = NULL;
	}
	for (p = 0u; p < synth.trellis_osnm_cache_count; p++)
	{
		if (synth.trellis_osnm_cache[p].img)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.trellis_osnm_cache[p].img);
			xgpu_vulkan_image_destroy(synth.trellis_osnm_cache[p].img);
			synth.trellis_osnm_cache[p].img = NULL;
		}
		synth.trellis_osnm_cache[p].slot = 0u;
		synth.trellis_osnm_cache[p].path[0] = '\0';
	}
	synth.trellis_osnm_cache_count = 0u;
	if (synth.beach_published)
	{
		struct xgpu_pbr_material zero_mat;

		memset(&zero_mat, 0, sizeof(zero_mat));
		xgpu_vulkan_lt2_materials_set_synthetic(XGPU_SURFACE_SYNTH_BEACH_SCAN_MAT_ID, &zero_mat);
	}
	for (p = 0u; p < SURFACE_BEACH_SCAN_COUNT; p++)
	{
		if (synth.beach_imgs[p])
		{
			xgpu_vulkan_rt_unregister_host_image(synth.beach_imgs[p]);
			xgpu_vulkan_image_destroy(synth.beach_imgs[p]);
			synth.beach_imgs[p] = NULL;
		}
	}
	if (synth.beach_mask_img)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.beach_mask_img);
		xgpu_vulkan_image_destroy(synth.beach_mask_img);
		synth.beach_mask_img = NULL;
	}
	synth.beach_mask_rocks = 0u;
	synth.beach_mask_has_water_z = 0;
	synth.beach_mask_water_z = 0.0f;
	synth.beach_scenery_gen = 0u;
	synth.beach_attempted = 0;
	synth.beach_published = 0;
	synth.trellis_scenery_gen = 0u;
	synth.trellis_attempted = 0;
	synth.trellis_loaded = 0;
	synth.trellis_published = 0;
	synth.trellis_logged = 0;
	synth.vertex_shader = VK_NULL_HANDLE;
	synth.fragment_shader = VK_NULL_HANDLE;
	synth.sampler = VK_NULL_HANDLE;
	synth.mask_sampler = VK_NULL_HANDLE;
	synth.linear_sampler = VK_NULL_HANDLE;
	synth.batch_bytes = 0ULL;
	synth.batch_jobs = 0u;
	synth.batch_flushes = 0u;
	synth.failed = 0;
}

void xgpu_vulkan_surface_synth_reset(void)
{
	surface_synth_reset_internal(0);
}

void xgpu_vulkan_surface_synth_frame(uint64_t frame)
{
	synth.frame = frame;
	synth.in_frame = 1;
	synth.batch_bytes = 0ULL;
	synth.batch_jobs = 0u;
	synth.batch_flushes = 0u;
	synth_retire_drain();
	surface_synth_bake_humans_frame();
	surface_synth_bake_chief_frame();
	surface_synth_bake_elites_frame();
	surface_synth_bake_grunts_frame();
	surface_synth_bake_spirit_frame();
	surface_synth_bake_flood_frame();
	surface_synth_bake_hunters_frame();
	surface_synth_bake_cov_weapons_frame();
	surface_synth_bake_fp_ar_frame();
	surface_synth_bake_forerunner_frame();
	surface_synth_bake_flood_forms_frame();
	surface_synth_bake_captain_frame();
	surface_synth_bake_bumblebee_frame();
	surface_synth_bake_cov_gear_frame();
	surface_synth_bake_fp_hands_frame();
	surface_synth_bake_magnum_frame();
	surface_synth_bake_unsc_arsenal_frame();
	surface_synth_bake_fp_refined_frame();
	surface_synth_bake_specials_frame();
	surface_synth_bake_objectives_frame();
	surface_synth_bake_landmarks_frame();
	surface_synth_bake_ship_interiors_frame();
	surface_synth_bake_finale_frame();
	surface_synth_bake_weapons_frame();
	surface_synth_bake_terrain_frame();
	surface_synth_bake_arch_frame();
	surface_synth_bake_unsc_bsp_frame();
	surface_synth_reconstruct_frame();
	surface_synth_publish_trellis_rocks_frame();
	surface_synth_publish_beach_scan_frame();
	if (surface_synth_flush_limit_bytes() > 0ULL)
		surface_synth_flush_batch();
	if (synth.batch_flushes > 0u)
		host_logf(HOST_LOG_INFO, "surface_synth: flushed %u load-bake batches (reclaimed transient staging VRAM)",
			synth.batch_flushes);
	synth.in_frame = 0;
}

static int surface_synth_ready(void)
{
	unsigned gen = xgpu_vulkan_lt_kernels_generation();
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();

	if ((synth.vertex_shader || synth.fragment_shader) &&
		(synth.generation != gen || synth.reloads != reloads))
	{
		/* Preserve on-demand refined FP weapon chart requests across hot shader reloads
		 * (e.g. halo_replay keep_held reload) so surface_synth_bake_fp_refined_frame()
		 * immediately re-bakes them from the reloaded compute pipelines. */
		surface_synth_reset_internal(synth.generation == gen);
	}
	if (synth.failed)
		return 0;
	if (!synth.fragment_shader)
	{
		synth.vertex_shader = xgpu_vulkan_lt_kernel("e1.vert");
		synth.fragment_shader = xgpu_vulkan_lt_kernel("surface_bake.frag");
		synth.generation = gen;
		synth.reloads = reloads;
		if (!synth.vertex_shader || !synth.fragment_shader)
		{
			synth.failed = 1;
			return 0;
		}
	}
	if (!synth.sampler)
	{
		struct xgpu_vulkan_sampler_description sdesc;

		memset(&sdesc, 0, sizeof(sdesc));
		sdesc.minify = XGPU_VULKAN_FILTER_LINEAR;
		sdesc.magnify = XGPU_VULKAN_FILTER_LINEAR;
		sdesc.mip = XGPU_VULKAN_MIP_LINEAR;
		sdesc.address[0] = XGPU_VULKAN_ADDRESS_WRAP;
		sdesc.address[1] = XGPU_VULKAN_ADDRESS_WRAP;
		sdesc.address[2] = XGPU_VULKAN_ADDRESS_WRAP;
		sdesc.anisotropy = 8;
		synth.sampler = xgpu_vulkan_sampler(&sdesc);
		sdesc.anisotropy = 1;
		synth.linear_sampler = xgpu_vulkan_sampler(&sdesc);
		sdesc.mip = XGPU_VULKAN_MIP_NONE;
		synth.mask_sampler = xgpu_vulkan_sampler(&sdesc);
		if (!synth.sampler || !synth.linear_sampler || !synth.mask_sampler)
		{
			synth.failed = 1;
			return 0;
		}
	}
	return 1;
}

/* ---------- Generic Mesh Dihedral Convex/Cavity Edge-Mask Extractor ---------- */

struct edge_pos_q
{
	int32_t x, y, z;
};

struct edge_key
{
	struct edge_pos_q a, b;
};

struct edge_link
{
	float pa[3], pb[3], pc[3];
	float uva[2], uvb[2];
	float fn[3];
};

struct edge_slot
{
	uint8_t count;
	struct edge_key key;
	struct edge_link links[2];
};

static int pos_q_cmp(struct edge_pos_q p, struct edge_pos_q q)
{
	if (p.x != q.x) return p.x < q.x ? -1 : 1;
	if (p.y != q.y) return p.y < q.y ? -1 : 1;
	if (p.z != q.z) return p.z < q.z ? -1 : 1;
	return 0;
}

static struct edge_pos_q quantize_pos(const float p[3])
{
	struct edge_pos_q q;

	q.x = (int32_t)floorf(p[0] * 10000.0f + 0.5f);
	q.y = (int32_t)floorf(p[1] * 10000.0f + 0.5f);
	q.z = (int32_t)floorf(p[2] * 10000.0f + 0.5f);
	return q;
}

static uint32_t edge_key_hash(const struct edge_key *k)
{
	uint32_t h = 2166136261u;
	const uint32_t vals[6] = {
		(uint32_t)k->a.x, (uint32_t)k->a.y, (uint32_t)k->a.z,
		(uint32_t)k->b.x, (uint32_t)k->b.y, (uint32_t)k->b.z
	};
	int i;

	for (i = 0; i < 6; i++)
	{
		h ^= vals[i];
		h *= 16777619u;
	}
	h ^= h >> 16;
	return h;
}

static int edge_key_eq(const struct edge_key *x, const struct edge_key *y)
{
	return memcmp(x, y, sizeof(*x)) == 0;
}

static float smoothstep_f(float a, float b, float x)
{
	float t;

	if (fabsf(b - a) < 1.0e-8f)
		return x >= b ? 1.0f : 0.0f;
	t = (x - a) / (b - a);
	if (t < 0.0f) t = 0.0f;
	if (t > 1.0f) t = 1.0f;
	return t * t * (3.0f - 2.0f * t);
}

static int read_vertex_pos_uv(const struct xgpu_surface_synth_mesh *mesh,
	const unsigned char *vbase, uint32_t vlimit, int32_t raw_idx,
	float out_pos[3], float out_uv[2])
{
	int32_t v = raw_idx + mesh->vertex_offset;
	uint64_t byte_off;
	const unsigned char *vp;
	float raw_uv[2] = { 0.0f, 0.0f };

	if (v < 0)
		return 0;
	byte_off = (uint64_t)mesh->vertex_offset_bytes + (uint64_t)(uint32_t)v * (uint64_t)mesh->vertex_stride;
	if (byte_off + mesh->vertex_stride > (uint64_t)vlimit)
		return 0;
	vp = vbase + byte_off;

	if (mesh->pos_format == VK_FORMAT_R32G32B32_SFLOAT ||
		mesh->pos_format == VK_FORMAT_R32G32B32A32_SFLOAT)
	{
		if (mesh->pos_offset + 12u > mesh->vertex_stride)
			return 0;
		memcpy(out_pos, vp + mesh->pos_offset, 12);
	}
	else
	{
		return 0;
	}

	if (mesh->uv_format == VK_FORMAT_R32G32_SFLOAT ||
		mesh->uv_format == VK_FORMAT_R32G32B32_SFLOAT ||
		mesh->uv_format == VK_FORMAT_R32G32B32A32_SFLOAT)
	{
		if (mesh->uv_offset + 8u > mesh->vertex_stride)
			return 0;
		memcpy(raw_uv, vp + mesh->uv_offset, 8);
	}
	else if (mesh->uv_format == VK_FORMAT_R16G16_SNORM ||
		mesh->uv_format == VK_FORMAT_R16G16B16A16_SNORM)
	{
		int16_t s[2];

		if (mesh->uv_offset + 4u > mesh->vertex_stride)
			return 0;
		memcpy(s, vp + mesh->uv_offset, 4);
		raw_uv[0] = (float)s[0] / 32767.0f;
		raw_uv[1] = (float)s[1] / 32767.0f;
	}
	else if (mesh->uv_format == VK_FORMAT_R16G16_SINT ||
		mesh->uv_format == VK_FORMAT_R16G16_SSCALED)
	{
		int16_t s[2];

		if (mesh->uv_offset + 4u > mesh->vertex_stride)
			return 0;
		memcpy(s, vp + mesh->uv_offset, 4);
		raw_uv[0] = (float)s[0];
		raw_uv[1] = (float)s[1];
	}
	else
	{
		return 0;
	}

	if (fabsf(mesh->uv_u[0]) + fabsf(mesh->uv_u[1]) > 1.0e-6f &&
		fabsf(mesh->uv_v[0]) + fabsf(mesh->uv_v[1]) > 1.0e-6f)
	{
		out_uv[0] = raw_uv[0] * mesh->uv_u[0] + raw_uv[1] * mesh->uv_u[1] + mesh->uv_u[3];
		out_uv[1] = raw_uv[0] * mesh->uv_v[0] + raw_uv[1] * mesh->uv_v[1] + mesh->uv_v[3];
	}
	else
	{
		out_uv[0] = raw_uv[0];
		out_uv[1] = raw_uv[1];
	}
	return 1;
}

static void rasterize_edge_segment(float *mask_rg, uint32_t size, int channel,
	const float uva[2], const float uvb[2], float weight, float radius_512)
{
	float scale = (float)size;
	float sx = uva[0] * scale, sy = uva[1] * scale;
	float ex = uvb[0] * scale, ey = uvb[1] * scale;
	float dx = ex - sx, dy = ey - sy;
	float len2 = dx * dx + dy * dy;
	float rad = radius_512 * (scale / 512.0f);
	float pad = rad + 1.0f;
	int x0, y0, x1, y1, ix, iy;

	/* Skip degenerate micro-edges and wild UV wrap jumps */
	if (len2 < 0.36f * (scale / 512.0f) * (scale / 512.0f) || len2 > scale * scale * 0.65f)
		return;
	x0 = (int)floorf((sx < ex ? sx : ex) - pad);
	x1 = (int)ceilf((sx > ex ? sx : ex) + pad);
	y0 = (int)floorf((sy < ey ? sy : ey) - pad);
	y1 = (int)ceilf((sy > ey ? sy : ey) + pad);
	if (x1 - x0 > (int)size) x1 = x0 + (int)size;
	if (y1 - y0 > (int)size) y1 = y0 + (int)size;

	for (iy = y0; iy <= y1; iy++)
	{
		int wy = iy & ((int)size - 1);
		float py = (float)iy + 0.5f;

		for (ix = x0; ix <= x1; ix++)
		{
			int wx = ix & ((int)size - 1);
			float px = (float)ix + 0.5f;
			float ux = px - sx, uy = py - sy;
			float t = (ux * dx + uy * dy) / len2;
			float rx, ry, dist, val;
			size_t idx;

			if (t < 0.0f) t = 0.0f;
			if (t > 1.0f) t = 1.0f;
			rx = ux - t * dx;
			ry = uy - t * dy;
			dist = sqrtf(rx * rx + ry * ry);
			if (dist >= rad)
				continue;
			val = weight * smoothstep_f(rad, 0.0f, dist);
			idx = ((size_t)wy * (size_t)size + (size_t)wx) * 2u + (size_t)channel;
			if (val > mask_rg[idx])
				mask_rg[idx] = val;
		}
	}
}

/* Build a temporary 512x512 RGBA8 image storing R=convex dihedral edge mask,
 * G=concave cavity edge mask, extracted generically from the draw's 3D mesh. */
static struct xgpu_vulkan_image *surface_synth_build_edge_mask(const struct xgpu_surface_synth_mesh *mesh)
{
	const unsigned char *vbase = NULL;
	const uint16_t *indices = NULL;
	uint32_t vlimit = 0u, max_tris, cap, mask, i, tcount = 0u, sharp_edges = 0u;
	struct edge_slot *table = NULL;
	float *mask_rg = NULL;
	uint8_t *rgba = NULL;
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *img = NULL;

	if (!mesh || !mesh->valid || mesh->index_count < 3u || !mesh->vertex_stride)
		return NULL;

	if (mesh->vertex_buffer)
	{
		vbase = (const unsigned char *)xgpu_vulkan_buffer_contents(mesh->vertex_buffer);
		vlimit = mesh->vertex_limit_bytes;
	}
	else if (mesh->vertex_data)
	{
		vbase = (const unsigned char *)mesh->vertex_data;
		vlimit = mesh->vertex_limit_bytes;
	}
	if (!vbase || !vlimit)
		return NULL;

	if (mesh->index_buffer)
	{
		const unsigned char *ibase = (const unsigned char *)xgpu_vulkan_buffer_contents(mesh->index_buffer);
		if (!ibase)
			return NULL;
		indices = (const uint16_t *)(ibase + mesh->index_offset_bytes);
	}
	else
	{
		indices = mesh->indices;
	}

	max_tris = (mesh->primitive == XGPU_SURFACE_SYNTH_PRIM_TRI_STRIP) ?
		(mesh->index_count >= 2u ? mesh->index_count - 2u : 0u) :
		(mesh->index_count / 3u);
	if (max_tris == 0u || max_tris > SURFACE_EDGE_MAX_TRIS)
		return NULL;

	cap = 256u;
	while (cap < max_tris * 6u)
		cap <<= 1u;
	mask = cap - 1u;
	table = (struct edge_slot *)calloc(cap, sizeof(*table));
	if (!table)
		return NULL;

	/* Walk triangles and insert each undirected 3D edge into the adjacency table */
	for (i = 0; i < max_tris; i++)
	{
		int32_t tri[3];
		float p[3][3], uv[3][2];
		float e1[3], e2[3], fn[3], fn_len;
		int j;

		if (mesh->primitive == XGPU_SURFACE_SYNTH_PRIM_TRI_STRIP)
		{
			uint16_t i0 = indices ? indices[i] : (uint16_t)i;
			uint16_t i1 = indices ? indices[i + 1u] : (uint16_t)(i + 1u);
			uint16_t i2 = indices ? indices[i + 2u] : (uint16_t)(i + 2u);
			if (i0 == 0xFFFFu || i1 == 0xFFFFu || i2 == 0xFFFFu || i0 == i1 || i1 == i2 || i0 == i2)
				continue;
			if (i & 1u)
			{
				tri[0] = (int32_t)i0;
				tri[1] = (int32_t)i2;
				tri[2] = (int32_t)i1;
			}
			else
			{
				tri[0] = (int32_t)i0;
				tri[1] = (int32_t)i1;
				tri[2] = (int32_t)i2;
			}
		}
		else
		{
			uint16_t i0 = indices ? indices[i * 3u] : (uint16_t)(i * 3u);
			uint16_t i1 = indices ? indices[i * 3u + 1u] : (uint16_t)(i * 3u + 1u);
			uint16_t i2 = indices ? indices[i * 3u + 2u] : (uint16_t)(i * 3u + 2u);
			if (i0 == i1 || i1 == i2 || i0 == i2)
				continue;
			tri[0] = (int32_t)i0;
			tri[1] = (int32_t)i1;
			tri[2] = (int32_t)i2;
		}

		if (!read_vertex_pos_uv(mesh, vbase, vlimit, tri[0], p[0], uv[0]) ||
			!read_vertex_pos_uv(mesh, vbase, vlimit, tri[1], p[1], uv[1]) ||
			!read_vertex_pos_uv(mesh, vbase, vlimit, tri[2], p[2], uv[2]))
			continue;

		/* Match Halo's CW winding: fn = normalize(cross(p2 - p0, p1 - p0)) */
		e1[0] = p[2][0] - p[0][0]; e1[1] = p[2][1] - p[0][1]; e1[2] = p[2][2] - p[0][2];
		e2[0] = p[1][0] - p[0][0]; e2[1] = p[1][1] - p[0][1]; e2[2] = p[1][2] - p[0][2];
		fn[0] = e1[1] * e2[2] - e1[2] * e2[1];
		fn[1] = e1[2] * e2[0] - e1[0] * e2[2];
		fn[2] = e1[0] * e2[1] - e1[1] * e2[0];
		fn_len = sqrtf(fn[0] * fn[0] + fn[1] * fn[1] + fn[2] * fn[2]);
		if (fn_len < 1.0e-10f)
			continue;
		fn[0] /= fn_len; fn[1] /= fn_len; fn[2] /= fn_len;
		tcount++;

		for (j = 0; j < 3; j++)
		{
			int ia = j, ib = (j + 1) % 3, ic = (j + 2) % 3;
			struct edge_pos_q qa = quantize_pos(p[ia]);
			struct edge_pos_q qb = quantize_pos(p[ib]);
			struct edge_key key;
			uint32_t h;

			if (pos_q_cmp(qa, qb) <= 0)
			{
				key.a = qa;
				key.b = qb;
			}
			else
			{
				key.a = qb;
				key.b = qa;
			}
			h = edge_key_hash(&key) & mask;
			for (;;)
			{
				struct edge_slot *s = &table[h];
				if (s->count == 0u)
				{
					s->key = key;
					s->count = 1u;
					memcpy(s->links[0].pa, p[ia], 12);
					memcpy(s->links[0].pb, p[ib], 12);
					memcpy(s->links[0].pc, p[ic], 12);
					memcpy(s->links[0].uva, uv[ia], 8);
					memcpy(s->links[0].uvb, uv[ib], 8);
					memcpy(s->links[0].fn, fn, 12);
					break;
				}
				if (edge_key_eq(&s->key, &key))
				{
					if (s->count == 1u)
					{
						memcpy(s->links[1].pa, p[ia], 12);
						memcpy(s->links[1].pb, p[ib], 12);
						memcpy(s->links[1].pc, p[ic], 12);
						memcpy(s->links[1].uva, uv[ia], 8);
						memcpy(s->links[1].uvb, uv[ib], 8);
						memcpy(s->links[1].fn, fn, 12);
					}
					if (s->count < 255u)
						s->count++;
					break;
				}
				h = (h + 1u) & mask;
			}
		}
	}

	if (tcount == 0u)
	{
		free(table);
		return NULL;
	}

	mask_rg = (float *)calloc((size_t)SURFACE_EDGE_MASK_SIZE * SURFACE_EDGE_MASK_SIZE * 2u, sizeof(float));
	rgba = (uint8_t *)malloc((size_t)SURFACE_EDGE_MASK_SIZE * SURFACE_EDGE_MASK_SIZE * 4u);
	if (!mask_rg || !rgba)
	{
		free(table);
		free(mask_rg);
		free(rgba);
		return NULL;
	}

	for (i = 0; i < cap; i++)
	{
		const struct edge_slot *s = &table[i];
		float ndot, angle;
		int side;

		if (s->count != 2u)
			continue;
		ndot = s->links[0].fn[0] * s->links[1].fn[0] +
			s->links[0].fn[1] * s->links[1].fn[1] +
			s->links[0].fn[2] * s->links[1].fn[2];
		angle = sqrtf(fmaxf(0.0f, (1.0f - ndot) * 0.5f));
		/* Threshold 0.13 captures both raw 90-deg creases AND Phase 3 multi-strip beveled fillets
		 * (~16..26 deg per strip) while keeping flat panels (angle ~ 0) completely clean. */
		if (angle < 0.13f)
			continue;
		sharp_edges++;

		for (side = 0; side < 2; side++)
		{
			const struct edge_link *cur = &s->links[side];
			const struct edge_link *other = &s->links[1 - side];
			float dc[3] = {
				cur->pc[0] - cur->pa[0],
				cur->pc[1] - cur->pa[1],
				cur->pc[2] - cur->pa[2]
			};
			/* mode 0 = convex sharp edge (wear), mode 1 = concave inner crease (cavity AO) */
			int mode = (dc[0] * other->fn[0] + dc[1] * other->fn[1] + dc[2] * other->fn[2]) > 0.0f ? 1 : 0;
			float radius = mode ? 1.7f : 1.15f;
			float w = smoothstep_f(0.11f, 0.32f, angle) * fmaxf(angle, 0.48f);

			rasterize_edge_segment(mask_rg, SURFACE_EDGE_MASK_SIZE, mode, cur->uva, cur->uvb, w, radius);
		}
	}
	free(table);

	for (i = 0; i < SURFACE_EDGE_MASK_SIZE * SURFACE_EDGE_MASK_SIZE; i++)
	{
		float r = mask_rg[i * 2u];
		float g = mask_rg[i * 2u + 1u];
		if (r > 1.0f) r = 1.0f;
		if (g > 1.0f) g = 1.0f;
		rgba[i * 4u + 0u] = (uint8_t)floorf(r * 255.0f + 0.5f);
		rgba[i * 4u + 1u] = (uint8_t)floorf(g * 255.0f + 0.5f);
		rgba[i * 4u + 2u] = 0u;
		rgba[i * 4u + 3u] = 255u;
	}
	free(mask_rg);

	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
	idesc.width = SURFACE_EDGE_MASK_SIZE;
	idesc.height = SURFACE_EDGE_MASK_SIZE;
	idesc.depth_or_layers = 1;
	idesc.levels = 1;
	img = xgpu_vulkan_image_create(&idesc);
	if (img)
	{
		uint32_t row = SURFACE_EDGE_MASK_SIZE * 4u;
		xgpu_vulkan_image_upload(img, 0, 0, 0, 0, 0,
			SURFACE_EDGE_MASK_SIZE, SURFACE_EDGE_MASK_SIZE, 1,
			rgba, row, row * SURFACE_EDGE_MASK_SIZE);
		host_logf(HOST_LOG_INFO, "vulkan: surface synth edge-mask extracted (%u tris, %u sharp edges)",
			tcount, sharp_edges);
	}
	free(rgba);
	return img;
}

static struct surface_cache_entry *surface_synth_bake_entry(
	const struct xgpu_asset_bake_entry *recipe,
	const struct xgpu_vulkan_image_description *src_desc,
	const struct xgpu_vulkan_texture *stage0,
	const struct xgpu_vulkan_texture *stage1,
	const struct xgpu_vulkan_texture *stage2_real,
	const struct xgpu_surface_synth_mesh *mesh,
	void (*before_bake)(void),
	int unbind_targets_after,
	int slot)
{
	const struct xgpu_vulkan_image *src0, *src2;
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *normal_img = NULL, *orm_img = NULL, *edge_mask_img = NULL;
	struct xgpu_vulkan_pipeline_description bpipe;
	struct xgpu_vulkan_draw bdraw;
	struct xgpu_vulkan_dynamic_state bdyn;
	struct xgpu_spirv_uniforms *bu;
	struct surface_cache_entry *e;

	if (!recipe || !src_desc || !stage0 || !stage0->image || slot < 0 || slot >= SURFACE_SYNTH_CACHE_SIZE)
		return NULL;
	src0 = stage0->image;
	src2 = (stage2_real && stage2_real->image) ? stage2_real->image : src0;

	/* Cache miss: allocate mipmapped RGBA16F HDR normal & RGBA8 ORM images (with COMPUTE storage
	 * usage for Toksvig normal-variance mip-chain generation) and optional dihedral edge mask */
	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.format = XGPU_VULKAN_FORMAT_RGBA16F;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET | XGPU_VULKAN_USAGE_COMPUTE;
	idesc.width = recipe->bake_width;
	idesc.height = recipe->bake_height;
	idesc.depth_or_layers = 1;
	idesc.levels = mip_count(recipe->bake_width, recipe->bake_height);
	normal_img = xgpu_vulkan_image_create(&idesc);
	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	orm_img = normal_img ? xgpu_vulkan_image_create(&idesc) : NULL;
	if (!normal_img || !orm_img)
	{
		if (normal_img)
			xgpu_vulkan_image_destroy(normal_img);
		if (orm_img)
			xgpu_vulkan_image_destroy(orm_img);
		return NULL;
	}

	if (recipe->needs_edge_mask && mesh && mesh->valid)
		edge_mask_img = surface_synth_build_edge_mask(mesh);

	memset(&bpipe, 0, sizeof(bpipe));
	bpipe.vertex_shader = synth.vertex_shader;
	bpipe.pixel_shader = synth.fragment_shader;
	bpipe.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	bpipe.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
	bpipe.color_mask = 15;
	bpipe.motion_format = XGPU_VULKAN_FORMAT_RGBA8;
	bpipe.motion_mask = 15;
	bpipe.samples = 1;

	memset(&bdraw, 0, sizeof(bdraw));
	bdraw.pipeline = xgpu_vulkan_pipeline(&bpipe);
	bu = bdraw.pipeline ? (struct xgpu_spirv_uniforms *)xgpu_vulkan_upload(
		SURFACE_SYNTH_UNIFORMS_SIZE, 256, &bdraw.uniforms) : NULL;
	if (!bu)
	{
		if (edge_mask_img)
			xgpu_vulkan_image_destroy(edge_mask_img);
		xgpu_vulkan_image_destroy(normal_img);
		xgpu_vulkan_image_destroy(orm_img);
		return NULL;
	}

	memset(bu, 0, SURFACE_SYNTH_UNIFORMS_SIZE);
	bu->texture_scale[0][0] = 1.0f / (float)recipe->bake_width;
	bu->texture_scale[0][1] = 1.0f / (float)recipe->bake_height;
	bu->material[0] = (float)recipe->recipe_id;
	bu->material[1] = (float)src_desc->width;
	bu->material[2] = (float)src_desc->height;
	bu->material[3] = (float)recipe->bake_width;
	bu->material[4] = (float)recipe->bake_height;
	bu->material[5] = edge_mask_img ? 1.0f : 0.0f;
	bu->material[6] = (stage2_real && stage2_real->image) ? 1.0f : 0.0f;

	bdraw.constants = bdraw.uniforms;
	bdraw.textures[0] = *stage0;
	bdraw.textures[1] = (stage1 && stage1->image) ? *stage1 : *stage0;
	bdraw.textures[2] = (stage2_real && stage2_real->image) ? *stage2_real : *stage0;
	if (edge_mask_img)
	{
		bdraw.textures[3].image = edge_mask_img;
		bdraw.textures[3].kind = XGPU_VULKAN_IMAGE_2D;
		bdraw.textures[3].sampler = synth.mask_sampler;
	}
	else
	{
		bdraw.textures[3] = *stage0;
	}

	memset(&bdyn, 0, sizeof(bdyn));
	bdyn.viewport[2] = bdyn.scissor[2] = (int32_t)recipe->bake_width;
	bdyn.viewport[3] = bdyn.scissor[3] = (int32_t)recipe->bake_height;
	bdyn.depth_range[1] = 1.0f;
	bdraw.dynamic = &bdyn;
	bdraw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	bdraw.count = 3;
	bdraw.kind[0] = 0xfa;
	bdraw.kind[1] = 'S';

	if (before_bake)
		before_bake();
	xgpu_vulkan_set_extra_targets(&orm_img, 1, normal_img);
	xgpu_vulkan_set_target_views(normal_img, NULL, 0, 1);
	xgpu_vulkan_draw(&bdraw);
	xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
	if (unbind_targets_after)
		xgpu_vulkan_set_target_views(NULL, NULL, 0, 1);
	if (recipe->toksvig_mips)
		surface_synth_generate_mips(normal_img, orm_img);
	else
	{
		xgpu_vulkan_image_make_levels(normal_img, 1);
		xgpu_vulkan_image_make_levels(orm_img, 1);
	}
	surface_synth_repack_pair(&normal_img, &orm_img, "weapon_pbr_pack_rgba8");

	/* Temporary edge mask is safely garbage-collected by xgpu_vulkan_image_destroy after GPU completes. */
	if (edge_mask_img)
		xgpu_vulkan_image_destroy(edge_mask_img);

	e = &synth.cache[slot];
	if (e->normal_map)
	{
		xgpu_vulkan_rt_unregister_host_image(e->normal_map);
		xgpu_vulkan_image_destroy(e->normal_map);
		e->normal_map = NULL;
	}
	if (e->orm_map)
	{
		xgpu_vulkan_rt_unregister_host_image(e->orm_map);
		xgpu_vulkan_image_destroy(e->orm_map);
		e->orm_map = NULL;
	}

	e->recipe_id = recipe->recipe_id;
	e->src0 = src0;
	e->src2 = src2;
	e->src_w = src_desc->width;
	e->src_h = src_desc->height;
	e->normal_map = normal_img;
	e->orm_map = orm_img;
	e->norm_slot = 0u;
	e->orm_slot = 0u;
	e->used_frame = synth.frame;
	surface_synth_register_cache_slots(e, 1);

	{
		const struct xgpu_vulkan_image_description *fdesc = xgpu_vulkan_image_description(normal_img);
		const char *nfmt = (fdesc && fdesc->format == XGPU_VULKAN_FORMAT_RGBA8) ? "RGBA8" : "RGBA16F";

		host_logf(HOST_LOG_INFO, "vulkan: surface synth baked '%s' (%ux%u %s+ORM, %u mips, recipe %u, edge_mask=%d)",
			recipe->material_name, recipe->bake_width, recipe->bake_height, nfmt, idesc.levels, recipe->recipe_id,
			edge_mask_img ? 1 : 0);
	}
	return e;
}

static void surface_synth_bake_weapon_material(uint32_t mat_id, uint32_t *bakes_this_frame, int *pending)
{
	const struct xgpu_asset_bake_entry *recipe;
	const char *mat_name;
	struct xgpu_vulkan_image *src_base, *src_detail, *src_multi, *src_multi_real;
	const struct xgpu_vulkan_image_description *sdesc, *ddesc;
	const struct xgpu_vulkan_image *src2;
	struct surface_cache_entry *e;
	int slot = -1;

	if (mat_id >= PBR_MATERIALS_MAX || synth.weapon_attached[mat_id])
		return;
	mat_name = xgpu_vulkan_lt2_material_name(mat_id);
	if (!mat_name || !mat_name[0])
		return;
	recipe = recipe_find(mat_name);
	if (!recipe)
	{
		synth.weapon_attached[mat_id] = 1u;
		return;
	}
	if (xgpu_vulkan_lt2_material_scenery(mat_id, NULL) == XGPU_SCENERY_FAMILY_ROCK)
	{
		synth.weapon_attached[mat_id] = 1u;
		return;
	}
	if (synth.cov_weapons_claimed[mat_id] || synth.fp_ar_claimed[mat_id] ||
		synth.fp_hands_claimed[mat_id] || synth.magnum_claimed[mat_id] ||
		synth.unsc_arsenal_claimed[mat_id])
	{
		synth.weapon_attached[mat_id] = 1u;
		return;
	}
	if ((surface_synth_cov_weapons_enabled() &&
		 xgpu_vulkan_lt2_material_scenery(mat_id, NULL) == XGPU_SCENERY_FAMILY_COV_WEAPONS &&
		 !synth.cov_weapons_scan_done) ||
		(surface_synth_fp_ar_enabled() &&
		 xgpu_vulkan_lt2_material_scenery(mat_id, NULL) == XGPU_SCENERY_FAMILY_FP_AR &&
		 !synth.fp_ar_scan_done) ||
		(surface_synth_fp_hands_enabled() &&
		 xgpu_vulkan_lt2_material_scenery(mat_id, NULL) == XGPU_SCENERY_FAMILY_FP_HANDS &&
		 !synth.fp_hands_scan_done) ||
		(surface_synth_magnum_enabled() &&
		 xgpu_vulkan_lt2_material_scenery(mat_id, NULL) == XGPU_SCENERY_FAMILY_MAGNUM &&
		 !synth.magnum_scan_done) ||
		(surface_synth_unsc_arsenal_enabled() &&
		 xgpu_vulkan_lt2_material_scenery(mat_id, NULL) == XGPU_SCENERY_FAMILY_UNSC_ARSENAL &&
		 !synth.unsc_arsenal_scan_done))
	{
		if (pending)
			*pending = 1;
		return;
	}
	xgpu_vulkan_rt_textures_find_material(mat_id);
	src_base = xgpu_vulkan_rt_material_map(mat_id, 0u);
	if (!src_base)
	{
		if (pending)
			*pending = 1;
		return;
	}
	sdesc = xgpu_vulkan_image_description(src_base);
	if (!recipe_matches_src_desc(recipe, sdesc))
	{
		synth.weapon_attached[mat_id] = 1u;
		return;
	}
	src_detail = xgpu_vulkan_rt_material_map(mat_id, 1u);
	ddesc = src_detail ? xgpu_vulkan_image_description(src_detail) : NULL;
	if (!ddesc || ddesc->type != XGPU_VULKAN_IMAGE_2D)
		src_detail = NULL;
	src_multi = xgpu_vulkan_rt_material_map(mat_id, 2u);
	src_multi_real = surface_image_is_real_map(src_multi) ? src_multi : NULL;
	src2 = src_multi_real ? src_multi_real : src_base;

	e = surface_synth_cache_find(recipe->recipe_id, src_base, src2,
		sdesc->width, sdesc->height, &slot);
	if (e)
	{
		e->used_frame = synth.frame;
		surface_synth_register_cache_slots(e, 1);
		if (e->norm_slot && e->orm_slot)
			xgpu_vulkan_lt2_materials_attach_synth(mat_id, e->norm_slot, e->orm_slot);
		synth.weapon_attached[mat_id] = 1u;
		return;
	}
	if (*bakes_this_frame >= SURFACE_WEAPON_BAKES_PER_FRAME)
	{
		if (pending)
			*pending = 1;
		return;
	}
	if (slot < 0)
	{
		synth.weapon_attached[mat_id] = 1u;
		return;
	}
	{
		struct xgpu_vulkan_texture stage0_tex, stage1_tex, stage2_tex;

		memset(&stage0_tex, 0, sizeof(stage0_tex));
		stage0_tex.image = src_base;
		stage0_tex.kind = XGPU_VULKAN_IMAGE_2D;
		stage0_tex.sampler = synth.mask_sampler;

		memset(&stage1_tex, 0, sizeof(stage1_tex));
		stage1_tex.image = src_detail ? src_detail : src_base;
		stage1_tex.kind = XGPU_VULKAN_IMAGE_2D;
		stage1_tex.sampler = synth.mask_sampler;

		memset(&stage2_tex, 0, sizeof(stage2_tex));
		stage2_tex.image = src_multi_real;
		stage2_tex.kind = XGPU_VULKAN_IMAGE_2D;
		stage2_tex.sampler = synth.mask_sampler;

		e = surface_synth_bake_entry(recipe, sdesc, &stage0_tex,
			src_detail ? &stage1_tex : NULL, src_multi_real ? &stage2_tex : NULL,
			NULL, NULL, 1, slot);
	}
	if (e && e->norm_slot && e->orm_slot)
	{
		xgpu_vulkan_lt2_materials_attach_synth(mat_id, e->norm_slot, e->orm_slot);
		synth.weapon_baked_count++;
		(*bakes_this_frame)++;
	}
	synth.weapon_attached[mat_id] = 1u;
}

/* Wave 74A: Lazy on-demand FP weapon & Cyborg hands baker (default; set
 * HALO_SURFACE_BAKE_WEAPONS_EAGER=1 for legacy load-time pre-bake of all 24 recipes).
 * Bakes ONLY weapon/hand recipes actively referenced by live XGPU_WORLD_AO_INSTANCE_FIRST_PERSON
 * instances at full native 2048^2 (repacked to sampled-only RGBA8 with DCC enabled), avoiding
 * baking unequipped/unpicked-up weapons while populating FP-VisBuf PT shading cleanly. */
static void surface_synth_bake_weapons_frame(void)
{
	uint32_t gen, mat_id, bakes_this_frame = 0u;
	int pending = 0;

	if (!surface_synth_enabled() || !surface_synth_weapons_enabled())
		return;
	if (!xgpu_vulkan_rt_ready() || xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF)
		return;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen == 0u)
		return;
	/* Check shader readiness before early-out so hot shader reloads re-trigger baking. */
	if (!surface_synth_ready())
		return;
	if (gen != synth.weapon_scenery_gen)
	{
		synth.weapon_scenery_gen = gen;
		synth.weapon_scan_done = 0;
		synth.weapon_retry_frames = 0u;
		memset(synth.weapon_attached, 0, sizeof(synth.weapon_attached));
	}

	if (!surface_synth_weapons_eager())
	{
		uint16_t fp_mats[SURFACE_FP_MATS_MAX];
		uint32_t fp_count = xgpu_vulkan_rt_fp_active_materials(fp_mats, SURFACE_FP_MATS_MAX);
		uint32_t i;

		for (i = 0u; i < fp_count; i++)
			surface_synth_bake_weapon_material((uint32_t)fp_mats[i], &bakes_this_frame, &pending);
		if (bakes_this_frame > 0u && !synth.weapon_logged)
		{
			host_logf(HOST_LOG_INFO,
				"surface_synth: lazy-baked %u active FP weapon/hand PBR maps (RGBA8 DCC-on, Toksvig mips)",
				synth.weapon_baked_count);
			synth.weapon_logged = 1;
		}
		return;
	}

	if (synth.weapon_scan_done)
		return;

	for (mat_id = 0u; mat_id < PBR_MATERIALS_MAX; mat_id++)
		surface_synth_bake_weapon_material(mat_id, &bakes_this_frame, &pending);

	if (!pending || ++synth.weapon_retry_frames >= SURFACE_WEAPON_RETRY_LIMIT)
	{
		synth.weapon_scan_done = 1;
		if (synth.weapon_baked_count > 0u && !synth.weapon_logged)
		{
			host_logf(HOST_LOG_INFO, "surface_synth: baked %u FP weapon/hand PBR maps with Toksvig mips",
				synth.weapon_baked_count);
			synth.weapon_logged = 1;
		}
	}
}

int xgpu_vulkan_surface_synth_resolve(const char *material_name,
	const struct xgpu_vulkan_texture *stage0,
	const struct xgpu_vulkan_texture *stage1,
	const struct xgpu_vulkan_texture *stage2,
	const struct xgpu_surface_synth_mesh *mesh,
	void (*before_bake)(void),
	struct xgpu_surface_synth_result *out)
{
	const struct xgpu_asset_bake_entry *recipe;
	const struct xgpu_vulkan_image_description *src_desc;
	const struct xgpu_vulkan_image *src0, *src2;
	const struct xgpu_vulkan_texture *stage2_real;
	struct surface_cache_entry *e;
	int slot = -1;

	if (!out || !surface_synth_enabled() || !stage0 || !stage0->image)
		return 0;
	recipe = recipe_find(material_name);
	if (!recipe)
		return 0;
	src0 = stage0->image;
	src_desc = xgpu_vulkan_image_description(src0);
	if (!recipe_matches_src_desc(recipe, src_desc))
		return 0;
	if (!surface_synth_ready())
		return 0;
	stage2_real = (stage2 && surface_image_is_real_map(stage2->image)) ? stage2 : NULL;
	src2 = stage2_real ? stage2_real->image : src0;

	/* Fast cache lookup (hits load-time pre-baked FP weapon/hand entries at zero cost) */
	e = surface_synth_cache_find(recipe->recipe_id, src0, src2,
		src_desc->width, src_desc->height, &slot);
	if (e)
	{
		e->used_frame = synth.frame;
		surface_synth_register_cache_slots(e, 0);
		out->normal_map = e->normal_map;
		out->orm_map = e->orm_map;
		out->sampler = synth.sampler;
		out->norm_slot = e->norm_slot;
		out->orm_slot = e->orm_slot;
		out->baked_now = 0;
		return 1;
	}
	if (slot < 0)
		return 0;

	e = surface_synth_bake_entry(recipe, src_desc, stage0, stage1, stage2_real,
		mesh, before_bake, 0, slot);
	if (!e)
		return 0;

	out->normal_map = e->normal_map;
	out->orm_map = e->orm_map;
	out->sampler = synth.sampler;
	out->norm_slot = e->norm_slot;
	out->orm_slot = e->orm_slot;
	out->baked_now = 1;
	return 1;
}
