/*
XGPU_VULKAN_ASSET_MANIFEST.H

Unified Data-Driven Asset Study Manifest Registry (docs/asset-handoff-spec.md).

Single source of truth shared between:
  - port/linux/vulkan/xgpu_vulkan_surface_synth.c  (Track 4 FP weapon/hand & Human GPU baking + Toksvig mips)
  - port/linux/vulkan/xgpu_vulkan_lt2_materials.c  (Canonical 128B PbrMaterial header & manifest validation)
  - tools/test_asset_manifest.py                   (Automated contract & Track 4 bindless budget verification)

Contract encoded from docs/asset-handoff-spec.md:
  1. Retail-data-only: all bakes operate strictly over retail Halo CE shader tags & UVs.
  2. Track 4 bindless slot pool: host-managed range [640..1023] = 384 slots (2 slots per baked normal+ORM pair).
  3. Toksvig normal-variance roughness broadening across full mip chains for every load-time bake.
  4. 2-Tier / 6-Bucket primary compute shade classification matching lt/scenery_dispatch.glsl.
  5. Explicit LOD, parametric bone-attachment, transmissive-glass, and dynamic-emitter gates per study.

Onboarding a new Astra study (Chief R9, Elites, Grunts, Flood, Spirit, Bumblebee):
  - Add one declarative row to xgpu_asset_study_manifest[].
  - If Track 4 baked, append its bake entries to xgpu_asset_bake_manifest[] or xgpu_asset_human_profile_manifest[].
  - Run pytest tools/test_asset_manifest.py to verify power-of-two resolutions, Toksvig flags,
    unique shader tag paths, valid family/profile/recipe IDs, and Track 4 384-slot headroom.
*/

#ifndef XGPU_VULKAN_ASSET_MANIFEST_H
#define XGPU_VULKAN_ASSET_MANIFEST_H

#include <stddef.h>
#include <stdint.h>

#include "xgpu_vulkan_scenery.h"
#include "xgpu_vulkan_surface_synth.h"

#if defined(__GNUC__) || defined(__clang__)
#define XGPU_ASSET_MANIFEST_MAYBE_UNUSED __attribute__((unused))
#else
#define XGPU_ASSET_MANIFEST_MAYBE_UNUSED
#endif

/* ---------- Track 4 bindless texture pool contract (xgpu_vulkan_rt.c / xgpu_vulkan_rt.h) */

#define XGPU_ASSET_TRACK4_BINDLESS_FIRST   640u
#define XGPU_ASSET_TRACK4_BINDLESS_LAST    1023u
#define XGPU_ASSET_TRACK4_BINDLESS_BUDGET  384u  /* 1024 - 640 */
#define XGPU_ASSET_TRACK4_SLOTS_PER_BAKE   2u    /* 1 RGBA16F normal map + 1 RGBA8 ORM map */

/* Valid ID ranges for automated validation and compile-time checks */
#define XGPU_ASSET_RECIPE_ID_MIN           ((uint32_t)XGPU_SURFACE_SYNTH_CYBORG_ARMOR_HANDS)
#define XGPU_ASSET_RECIPE_ID_MAX           ((uint32_t)XGPU_SURFACE_SYNTH_COVENANT_LUMINOUS)
#define XGPU_ASSET_FAMILY_MAX              XGPU_SCENERY_FAMILY_FINALE
#define XGPU_ASSET_HUMAN_PROFILE_MAX_ID    XGPU_SCENERY_HUMAN_TEETH
#define XGPU_ASSET_CHIEF_BAKE_COUNT        1u
#define XGPU_ASSET_ELITE_BAKE_COUNT        5u
#define XGPU_ASSET_GRUNT_BAKE_COUNT        3u
#define XGPU_ASSET_SPIRIT_BAKE_COUNT       1u
#define XGPU_ASSET_FLOOD_BAKE_COUNT        2u
#define XGPU_ASSET_HUNTER_BAKE_COUNT       5u
#define XGPU_ASSET_COV_WEAPONS_BAKE_COUNT  4u
#define XGPU_ASSET_FP_AR_BAKE_COUNT        2u
#define XGPU_ASSET_FORERUNNER_BAKE_COUNT   1u
#define XGPU_ASSET_FLOOD_FORMS_BAKE_COUNT  2u
#define XGPU_ASSET_CAPTAIN_BAKE_COUNT      1u
#define XGPU_ASSET_BUMBLEBEE_BAKE_COUNT    2u
#define XGPU_ASSET_COV_GEAR_BAKE_COUNT     1u
#define XGPU_ASSET_FP_HANDS_BAKE_COUNT     1u
#define XGPU_ASSET_MAGNUM_BAKE_COUNT       2u
#define XGPU_ASSET_UNSC_ARSENAL_BAKE_COUNT 6u
#define XGPU_ASSET_SPECIALS_BAKE_COUNT     3u
#define XGPU_ASSET_OBJECTIVES_BAKE_COUNT   4u
#define XGPU_ASSET_LANDMARKS_BAKE_COUNT    4u
#define XGPU_ASSET_SHIP_INTERIORS_BAKE_COUNT 3u
#define XGPU_ASSET_FINALE_BAKE_COUNT       4u

/* Canonical family & human profile ID snapshots for cross-header _Static_assert checks */
#define XGPU_ASSET_MANIFEST_FAM_FRAG_GRENADE        6u
#define XGPU_ASSET_MANIFEST_FAM_WARTHOG             11u
#define XGPU_ASSET_MANIFEST_FAM_PELICAN             12u
#define XGPU_ASSET_MANIFEST_FAM_SCORPION            13u
#define XGPU_ASSET_MANIFEST_FAM_JACKAL              14u
#define XGPU_ASSET_MANIFEST_FAM_COV_SCENERY         15u
#define XGPU_ASSET_MANIFEST_FAM_GHOST               16u
#define XGPU_ASSET_MANIFEST_FAM_PICKUPS             17u
#define XGPU_ASSET_MANIFEST_FAM_BANSHEE             18u
#define XGPU_ASSET_MANIFEST_FAM_WRAITH              19u
#define XGPU_ASSET_MANIFEST_FAM_SHADE               20u
#define XGPU_ASSET_MANIFEST_FAM_SPIRIT              21u
#define XGPU_ASSET_MANIFEST_FAM_BUMBLEBEE           22u
#define XGPU_ASSET_MANIFEST_FAM_HUMAN               23u
#define XGPU_ASSET_MANIFEST_FAM_CHIEF               24u
#define XGPU_ASSET_MANIFEST_FAM_ELITE               27u
#define XGPU_ASSET_MANIFEST_FAM_GRUNT               28u
#define XGPU_ASSET_MANIFEST_FAM_FLOOD               29u
#define XGPU_ASSET_MANIFEST_FAM_HUNTER              30u
#define XGPU_ASSET_MANIFEST_FAM_COV_WEAPONS         31u
#define XGPU_ASSET_MANIFEST_FAM_FP_AR               32u
#define XGPU_ASSET_MANIFEST_FAM_FORERUNNER          33u
#define XGPU_ASSET_MANIFEST_FAM_FLOOD_FORMS         34u
#define XGPU_ASSET_MANIFEST_FAM_CAPTAIN             35u
#define XGPU_ASSET_MANIFEST_FAM_COV_GEAR            36u
#define XGPU_ASSET_MANIFEST_FAM_FP_HANDS            37u
#define XGPU_ASSET_MANIFEST_FAM_MAGNUM              38u
#define XGPU_ASSET_MANIFEST_FAM_UNSC_ARSENAL        39u
#define XGPU_ASSET_MANIFEST_FAM_SPECIALS            40u
#define XGPU_ASSET_MANIFEST_FAM_OBJECTIVES          41u
#define XGPU_ASSET_MANIFEST_FAM_LANDMARKS           42u
#define XGPU_ASSET_MANIFEST_FAM_SHIP_INTERIORS      43u
#define XGPU_ASSET_MANIFEST_FAM_ARENA_PROPS         44u
#define XGPU_ASSET_MANIFEST_FAM_FINALE              45u

#define XGPU_ASSET_MANIFEST_HUMAN_PROF_MARINE_HELMET 0u
#define XGPU_ASSET_MANIFEST_HUMAN_PROF_MARINE_ARMS   2u
#define XGPU_ASSET_MANIFEST_HUMAN_PROF_MARINE_LEGS   3u
#define XGPU_ASSET_MANIFEST_HUMAN_PROF_MARINE_TORSO  4u
#define XGPU_ASSET_MANIFEST_HUMAN_PROF_FIELD_BODY    5u
#define XGPU_ASSET_MANIFEST_HUMAN_PROF_FIELD_HAT     6u
#define XGPU_ASSET_MANIFEST_HUMAN_PROF_CREW_BODY     7u
#define XGPU_ASSET_MANIFEST_HUMAN_PROF_PILOT_BODY    8u

/* ---------- Primary shade bucket, bake mode, and study gate flags */

/* Must match SCENERY_SHADE_BUCKET_* in port/linux/vulkan/lt/scenery_dispatch.glsl */
enum xgpu_asset_shade_bucket
{
	XGPU_ASSET_BUCKET_TERRAIN            = 0u,
	XGPU_ASSET_BUCKET_VEHICLES_UNSC      = 1u,
	XGPU_ASSET_BUCKET_VEHICLES_COV_LIGHT = 2u,
	XGPU_ASSET_BUCKET_VEHICLES_COV_HEAVY = 3u,
	XGPU_ASSET_BUCKET_PROPS_COV          = 4u,
	XGPU_ASSET_BUCKET_ACTORS_FP          = 5u,
	XGPU_ASSET_BUCKET_COUNT              = 6u,
};

enum xgpu_asset_bake_mode
{
	XGPU_ASSET_BAKE_PROCEDURAL_3D = 0u, /* 100% compute-safe 3D/UV procedural PBR at shade time */
	XGPU_ASSET_BAKE_BAKED_TOKSVIG = 1u, /* Load-time Track 4 GPU bake + Toksvig normal-variance mips */
	XGPU_ASSET_BAKE_MODE_COUNT    = 2u,
};

/* Study integration & geometry gate flags (docs/asset-handoff-spec.md sections 1, 4, 5) */
#define XGPU_ASSET_FLAG_NONE                 0u
#define XGPU_ASSET_FLAG_GEOMETRY_REFINED     (1u << 0u) /* load-time model_tessellate.c geometry study */
#define XGPU_ASSET_FLAG_MULTI_LOD            (1u << 1u) /* multi-LOD refinement / hysteretic BLAS LOD */
#define XGPU_ASSET_FLAG_HIGHEST_LOD_ONLY     (1u << 2u) /* LOD0 / highest-LOD geometry refinement */
#define XGPU_ASSET_FLAG_BONE_ATTACHMENT      (1u << 3u) /* parametric bone attachment (model_attachments.inc) */
#define XGPU_ASSET_FLAG_TRANSMISSIVE_ATTACH  (1u << 4u) /* transmissive glass attachment or optical glass pane */
#define XGPU_ASSET_FLAG_DYNAMIC_EMITTER      (1u << 5u) /* node-attached dynamic emitters (lt_lights.c) */
#define XGPU_ASSET_FLAG_BAKED_TOKSVIG        (1u << 6u) /* load-time Track 4 GPU bake + Toksvig mips */

/* ---------- 1. FP Weapon & Cyborg Hands Track 4 Bake Manifest (24 recipes) */

struct xgpu_asset_bake_entry
{
	const char *material_name; /* Retail Halo CE shader tag path (folded '/' comparison) */
	uint32_t recipe_id;        /* enum xgpu_surface_synth_recipe (1..17) */
	uint32_t bake_width;       /* Power-of-two target bake width */
	uint32_t bake_height;      /* Power-of-two target bake height */
	uint32_t expected_src_w;   /* 0 = any <= max_src_dim */
	uint32_t expected_src_h;   /* 0 = any <= max_src_dim */
	uint32_t max_src_dim;      /* Protects custom high-res mod packs when expected == 0 */
	int needs_edge_mask;       /* 1 = extract 3D dihedral convex/cavity edge mask on cache miss */
	int toksvig_mips;          /* 1 = Toksvig normal-variance roughness broadening across mips */
	const char *asset_id;      /* Canonical weapon/actor asset identifier */
};

/* Data-driven FP weapon & Cyborg hands bake table (matched case-insensitively across '/' and '\\'). */
XGPU_ASSET_MANIFEST_MAYBE_UNUSED
static const struct xgpu_asset_bake_entry xgpu_asset_bake_manifest[] = {
	/* Master Chief FP Hands (Cyborg) */
	{
		"characters/cyborg/fp/shaders/armor hands",
		XGPU_SURFACE_SYNTH_CYBORG_ARMOR_HANDS,
		2048u, 2048u, 512u, 512u, 512u, 0, 1,
		"cyborg_fp_hands"
	},
	{
		"characters/cyborg/fp/shaders/cyborg hands",
		XGPU_SURFACE_SYNTH_CYBORG_ARMOR_HANDS,
		2048u, 2048u, 512u, 512u, 512u, 0, 1,
		"cyborg_fp_hands"
	},
	{
		"characters/cyborg/fp/shaders/rubber hands",
		XGPU_SURFACE_SYNTH_CYBORG_RUBBER_HANDS,
		2048u, 2048u, 512u, 512u, 512u, 0, 1,
		"cyborg_fp_hands"
	},
	/* MA5B Assault Rifle (UNSC) */
	{
		"weapons/assault rifle/fp/shaders/gun",
		XGPU_SURFACE_SYNTH_AR_GUN,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"ma5b_assault_rifle"
	},
	{
		"weapons/assault rifle/fp/shaders/grip",
		XGPU_SURFACE_SYNTH_AR_GRIP,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"ma5b_assault_rifle"
	},
	{
		"weapons/assault rifle/fp/shaders/display",
		XGPU_SURFACE_SYNTH_AR_DISPLAY,
		1024u, 1024u, 0u, 0u, 512u, 0, 1,
		"ma5b_assault_rifle"
	},
	/* M6D Pistol (UNSC) */
	{
		"weapons/pistol/fp/shaders/silver",
		XGPU_SURFACE_SYNTH_PISTOL_SILVER,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"m6d_pistol"
	},
	{
		"weapons/pistol/fp/shaders/black",
		XGPU_SURFACE_SYNTH_PISTOL_BLACK,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"m6d_pistol"
	},
	/* M90 Shotgun (UNSC) */
	{
		"weapons/shotgun/shaders/shotgun gun",
		XGPU_SURFACE_SYNTH_SHOTGUN_GUN,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"m90_shotgun"
	},
	{
		"weapons/shotgun/shaders/shotgun shell",
		XGPU_SURFACE_SYNTH_SHOTGUN_SHELL,
		1024u, 512u, 0u, 0u, 512u, 0, 1,
		"m90_shotgun"
	},
	/* S2 AM Sniper Rifle (UNSC) */
	{
		"weapons/sniper rifle/shaders/sniper rifle metal",
		XGPU_SURFACE_SYNTH_SNIPER_METAL,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"s2am_sniper_rifle"
	},
	{
		"weapons/sniper rifle/shaders/sniper rifle grip",
		XGPU_SURFACE_SYNTH_SNIPER_GRIP,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"s2am_sniper_rifle"
	},
	/* M19 SSM Rocket Launcher (UNSC) */
	{
		"weapons/rocket launcher/shaders/rocket launcher tubes",
		XGPU_SURFACE_SYNTH_ROCKET_TUBES,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"m19_rocket_launcher"
	},
	{
		"weapons/rocket launcher/shaders/rocket launcher body",
		XGPU_SURFACE_SYNTH_ROCKET_BODY,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"m19_rocket_launcher"
	},
	{
		"weapons/rocket launcher/shaders/rocket launcher grip",
		XGPU_SURFACE_SYNTH_ROCKET_GRIP,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"m19_rocket_launcher"
	},
	/* Covenant Plasma Rifle */
	{
		"weapons/plasma rifle/fp/shaders/gun",
		XGPU_SURFACE_SYNTH_COVENANT_CARAPACE,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"plasma_rifle"
	},
	{
		"weapons/plasma rifle/fp/shaders/dull",
		XGPU_SURFACE_SYNTH_COVENANT_ALLOY,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"plasma_rifle"
	},
	{
		"weapons/plasma rifle/fp/shaders/amber",
		XGPU_SURFACE_SYNTH_COVENANT_ALLOY,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"plasma_rifle"
	},
	{
		"weapons/plasma rifle/fp/shaders/luminous",
		XGPU_SURFACE_SYNTH_COVENANT_LUMINOUS,
		1024u, 1024u, 512u, 512u, 512u, 0, 1,
		"plasma_rifle"
	},
	/* Covenant Plasma Pistol */
	{
		"weapons/plasma pistol/shaders/pp shiney",
		XGPU_SURFACE_SYNTH_COVENANT_CARAPACE,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"plasma_pistol"
	},
	{
		"weapons/plasma pistol/shaders/pp dull",
		XGPU_SURFACE_SYNTH_COVENANT_ALLOY,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"plasma_pistol"
	},
	{
		"weapons/plasma pistol/shaders/pp luminous",
		XGPU_SURFACE_SYNTH_COVENANT_LUMINOUS,
		1024u, 1024u, 512u, 512u, 512u, 0, 1,
		"plasma_pistol"
	},
	/* Covenant Needler */
	{
		"weapons/needler/shaders/needler gun",
		XGPU_SURFACE_SYNTH_COVENANT_CARAPACE,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"needler"
	},
	{
		"weapons/needler/shaders/needler dull",
		XGPU_SURFACE_SYNTH_COVENANT_ALLOY,
		2048u, 2048u, 512u, 512u, 512u, 1, 1,
		"needler"
	},
};

#define XGPU_ASSET_BAKE_MANIFEST_COUNT \
	((uint32_t)(sizeof(xgpu_asset_bake_manifest) / sizeof(xgpu_asset_bake_manifest[0])))

/* ---------- 2. Human UV-Chart Track 4 Bake Profile Manifest (8 profiles) */

struct xgpu_asset_human_profile_entry
{
	const char *study_name;     /* Canonical Astra study name */
	uint32_t profile_id;        /* XGPU_SCENERY_HUMAN_* */
	uint32_t bake_size;         /* Square power-of-two bake resolution */
	int toksvig_mips;           /* 1 = Toksvig normal-variance mip chain */
	uint32_t lod0_tri_budget;   /* Empirical LOD0 triangle reference budget */
	int has_bone_attachment;    /* 1 = parametric bone attachment (e.g. Pilot R4 visor on bip01 head) */
};

XGPU_ASSET_MANIFEST_MAYBE_UNUSED
static const struct xgpu_asset_human_profile_entry xgpu_asset_human_profile_manifest[] = {
	{
		"Armored Marine R6",
		XGPU_SCENERY_HUMAN_MARINE_HELMET,
		XGPU_SURFACE_SYNTH_HUMAN_BAKE_SIZE,
		1, 4096u, 0
	},
	{
		"Armored Marine R6",
		XGPU_SCENERY_HUMAN_MARINE_ARMS,
		XGPU_SURFACE_SYNTH_HUMAN_BAKE_SIZE,
		1, 4096u, 0
	},
	{
		"Armored Marine R6",
		XGPU_SCENERY_HUMAN_MARINE_LEGS,
		XGPU_SURFACE_SYNTH_HUMAN_BAKE_SIZE,
		1, 4096u, 0
	},
	{
		"Armored Marine R6",
		XGPU_SCENERY_HUMAN_MARINE_TORSO,
		XGPU_SURFACE_SYNTH_HUMAN_BAKE_SIZE,
		1, 6144u, 0
	},
	{
		"Field Marine R6",
		XGPU_SCENERY_HUMAN_FIELD_BODY,
		XGPU_SURFACE_SYNTH_HUMAN_BAKE_SIZE,
		1, 6144u, 0
	},
	{
		"Field Marine R6",
		XGPU_SCENERY_HUMAN_FIELD_HAT,
		XGPU_SURFACE_SYNTH_HUMAN_BAKE_SIZE,
		1, 2048u, 0
	},
	{
		"Crewman R4",
		XGPU_SCENERY_HUMAN_CREW_BODY,
		XGPU_SURFACE_SYNTH_HUMAN_BAKE_SIZE,
		1, 6144u, 0
	},
	{
		"Pilot R4",
		XGPU_SCENERY_HUMAN_PILOT_BODY,
		XGPU_SURFACE_SYNTH_HUMAN_BAKE_SIZE,
		1, 6144u, 1
	},
};

#define XGPU_ASSET_HUMAN_PROFILE_MANIFEST_COUNT \
	((uint32_t)(sizeof(xgpu_asset_human_profile_manifest) / sizeof(xgpu_asset_human_profile_manifest[0])))

/* ---------- 3. Integrated Astra Asset Study Manifest (16 studies) */

struct xgpu_asset_study_manifest
{
	const char *asset_slug;       /* Handoff slug (build/handoff/<asset-slug>/) */
	const char *study_name;       /* Canonical Astra study & revision label */
	uint32_t scenery_family;      /* XGPU_SCENERY_FAMILY_* (1..24) */
	uint32_t shade_bucket;        /* enum xgpu_asset_shade_bucket (0..5) */
	uint32_t bake_mode;           /* enum xgpu_asset_bake_mode */
	uint32_t flags;               /* Bitmask of XGPU_ASSET_FLAG_* */
	uint32_t bake_slots_reserved; /* Track 4 bindless slots reserved (2 per baked normal+ORM map) */
};

/* Single declarative registry of all integrated Astra studies.
 * Onboarding Chief R9, Elites, Grunts, or Flood adds one row here + optional bake rows above. */
XGPU_ASSET_MANIFEST_MAYBE_UNUSED
static const struct xgpu_asset_study_manifest xgpu_asset_study_manifest[] = {
	/* UNSC Vehicles (bucket: vehicles_unsc) */
	{
		"pelican-r6",
		"Pelican R6",
		XGPU_SCENERY_FAMILY_PELICAN,
		XGPU_ASSET_BUCKET_VEHICLES_UNSC,
		XGPU_ASSET_BAKE_PROCEDURAL_3D,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_HIGHEST_LOD_ONLY |
			XGPU_ASSET_FLAG_TRANSMISSIVE_ATTACH | XGPU_ASSET_FLAG_DYNAMIC_EMITTER,
		0u
	},
	{
		"warthog-r8",
		"Warthog",
		XGPU_SCENERY_FAMILY_WARTHOG,
		XGPU_ASSET_BUCKET_VEHICLES_UNSC,
		XGPU_ASSET_BAKE_PROCEDURAL_3D,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_MULTI_LOD |
			XGPU_ASSET_FLAG_TRANSMISSIVE_ATTACH,
		0u
	},
	{
		"scorpion-r4",
		"Scorpion",
		XGPU_SCENERY_FAMILY_SCORPION,
		XGPU_ASSET_BUCKET_VEHICLES_UNSC,
		XGPU_ASSET_BAKE_PROCEDURAL_3D,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_MULTI_LOD,
		0u
	},
	/* Covenant Vehicles (buckets: vehicles_cov_light, vehicles_cov_heavy) */
	{
		"ghost-r7",
		"Ghost R7",
		XGPU_SCENERY_FAMILY_GHOST,
		XGPU_ASSET_BUCKET_VEHICLES_COV_LIGHT,
		XGPU_ASSET_BAKE_PROCEDURAL_3D,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_MULTI_LOD,
		0u
	},
	{
		"banshee-r3",
		"Banshee R3",
		XGPU_SCENERY_FAMILY_BANSHEE,
		XGPU_ASSET_BUCKET_VEHICLES_COV_LIGHT,
		XGPU_ASSET_BAKE_PROCEDURAL_3D,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_MULTI_LOD,
		0u
	},
	{
		"wraith-r4",
		"Wraith R4",
		XGPU_SCENERY_FAMILY_WRAITH,
		XGPU_ASSET_BUCKET_VEHICLES_COV_HEAVY,
		XGPU_ASSET_BAKE_PROCEDURAL_3D,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_MULTI_LOD,
		0u
	},
	{
		"shade-r5",
		"Shade R5",
		XGPU_SCENERY_FAMILY_SHADE,
		XGPU_ASSET_BUCKET_VEHICLES_COV_HEAVY,
		XGPU_ASSET_BAKE_PROCEDURAL_3D,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_MULTI_LOD,
		0u
	},
	/* Covenant & Pickup Props (bucket: props_cov) */
	{
		"pickups-r3",
		"Pickups R3",
		XGPU_SCENERY_FAMILY_PICKUPS,
		XGPU_ASSET_BUCKET_PROPS_COV,
		XGPU_ASSET_BAKE_PROCEDURAL_3D,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_MULTI_LOD |
			XGPU_ASSET_FLAG_TRANSMISSIVE_ATTACH,
		0u
	},
	{
		"covenant-scenery-r3",
		"Covenant Scenery R3",
		XGPU_SCENERY_FAMILY_COV_SCENERY,
		XGPU_ASSET_BUCKET_PROPS_COV,
		XGPU_ASSET_BAKE_PROCEDURAL_3D,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_HIGHEST_LOD_ONLY,
		0u
	},
	/* Actors & Weapons (bucket: actors_fp) */
	{
		"jackal-r4",
		"Jackal R4",
		XGPU_SCENERY_FAMILY_JACKAL,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_PROCEDURAL_3D,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_HIGHEST_LOD_ONLY,
		0u
	},
	{
		"frag-r2",
		"Frag R2",
		XGPU_SCENERY_FAMILY_FRAG_GRENADE,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_PROCEDURAL_3D,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_MULTI_LOD,
		0u
	},
	{
		"armored-marine-r6",
		"Armored Marine R6",
		XGPU_SCENERY_FAMILY_HUMAN,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		8u /* 4 UV-chart profiles x 2 slots (normal + ORM) */
	},
	{
		"field-marine-r6",
		"Field Marine R6",
		XGPU_SCENERY_FAMILY_HUMAN,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		4u /* 2 UV-chart profiles x 2 slots (normal + ORM) */
	},
	{
		"crewman-r4",
		"Crewman R4",
		XGPU_SCENERY_FAMILY_HUMAN,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		2u /* 1 UV-chart profile x 2 slots (normal + ORM) */
	},
	{
		"pilot-r4",
		"Pilot R4",
		XGPU_SCENERY_FAMILY_HUMAN,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG | XGPU_ASSET_FLAG_BONE_ATTACHMENT |
			XGPU_ASSET_FLAG_TRANSMISSIVE_ATTACH,
		2u /* 1 UV-chart profile x 2 slots (normal + ORM) */
	},
	{
		"chief-r15",
		"Master Chief R15",
		XGPU_SCENERY_FAMILY_CHIEF,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_MULTI_LOD |
			XGPU_ASSET_FLAG_BONE_ATTACHMENT | XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		2u /* 1 campaign armor 2048x2048 atlas+gutter bake x 2 slots (normal+sd + ORM) */
	},
	{
		"elite-r1",
		"Covenant Elite R1",
		XGPU_SCENERY_FAMILY_ELITE,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		10u /* 5 paired load-time bakes (special/arms/head+heada/legs+legsa/torso) x 2 slots */
	},
	{
		"grunt-r1",
		"Covenant Grunt R1",
		XGPU_SCENERY_FAMILY_GRUNT,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		6u /* 3 paired load-time bakes (limbs/diffuse+head_back/torso) x 2 slots */
	},
	{
		"spirit-r1",
		"Covenant Spirit R1",
		XGPU_SCENERY_FAMILY_SPIRIT,
		XGPU_ASSET_BUCKET_VEHICLES_COV_HEAVY,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		2u /* 1 shared 1024x1024 hull/fresnel bake x 2 slots */
	},
	{
		"flood-r1",
		"Flood Combat R1",
		XGPU_SCENERY_FAMILY_FLOOD,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		4u /* 2 paired 1024x512 intact+damaged bakes (elite/human) x 2 slots */
	},
	{
		"hunter-r1",
		"Covenant Hunter R1",
		XGPU_SCENERY_FAMILY_HUNTER,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		10u /* 5 load-time bakes (gun/limbs/shield/head/torso) x 2 slots */
	},
	{
		"cov-weapons-r1",
		"Covenant Weapons R1",
		XGPU_SCENERY_FAMILY_COV_WEAPONS,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		8u /* 4 tiled atlases (rifle/pistol/needler/world) x 2 slots */
	},
	{
		"ar-r1",
		"MA5B Assault Rifle R1",
		XGPU_SCENERY_FAMILY_FP_AR,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		4u /* 2 paired atlases (body 4096x2048 + panel 2048x1024) x 2 slots */
	},
	{
		"forerunner-r1",
		"Forerunner Constructs R1",
		XGPU_SCENERY_FAMILY_FORERUNNER,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		2u /* 1 paired 1024x512 atlas (Monitor left + Sentinel right) x 2 slots */
	},
	{
		"flood-forms-r1",
		"Flood Remaining Forms R1",
		XGPU_SCENERY_FAMILY_FLOOD_FORMS,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		4u /* 2 paired atlases (Carrier+Keyes 1024x512 + Infection+Tentacles 512x256) x 2 slots */
	},
	{
		"captain-r1",
		"Captain Keyes R1",
		XGPU_SCENERY_FAMILY_CAPTAIN,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		2u /* 1 2x2 1024x1024 atlas (body/head/eyes/patches) x 2 slots */
	},
	{
		"lifepod-r1",
		"Bumblebee Lifepod R1",
		XGPU_SCENERY_FAMILY_BUMBLEBEE,
		XGPU_ASSET_BUCKET_VEHICLES_UNSC,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		4u /* 2 2x2 1024x1024 atlases (hulls + interior) x 2 slots */
	},
	{
		"cov-gear-r1",
		"Covenant Gear R1",
		XGPU_SCENERY_FAMILY_COV_GEAR,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		2u /* 1 2x2 512x512 atlas (plasma grenade + sword handle) x 2 slots */
	},
	{
		"fp-hands-r1",
		"Master Chief FP Hands R1",
		XGPU_SCENERY_FAMILY_FP_HANDS,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		2u /* 1 2x1 2048x1024 paired atlas (armor + rubber) x 2 slots */
	},
	{
		"magnum-r1",
		"M6D Magnum R1",
		XGPU_SCENERY_FAMILY_MAGNUM,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		4u /* pair0 retail 2x2 2048x2048 + optional pair1 R42 procedural 4096x2048 x 2 slots */
	},
	{
		"unsc-arsenal-r1",
		"UNSC Heavy Arsenal R1",
		XGPU_SCENERY_FAMILY_UNSC_ARSENAL,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_GEOMETRY_REFINED | XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		12u /* 5 retail pairs + optional pair5 Sniper R9 procedural 4096x2048 x 2 slots */
	},
	{
		"specials-r1",
		"Specials Pack R1",
		XGPU_SCENERY_FAMILY_SPECIALS,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		6u /* 3 pairs (Fuel Rod Gun, Flamethrower, Cortana AI Chip) x 2 slots */
	},
	{
		"objectives-r1",
		"Objectives & Supplies R1",
		XGPU_SCENERY_FAMILY_OBJECTIVES,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		8u /* 4 pairs (Oddball, CTF Flag, 5 UNSC ammo families, pair3 2x4) x 2 slots */
	},
	{
		"landmarks-r1",
		"Campaign Landmarks R1",
		XGPU_SCENERY_FAMILY_LANDMARKS,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		8u /* 4 2x2 pairs (UNSC & Forerunner doors, consoles, bridge, Library) x 2 slots */
	},
	{
		"ship-interiors-r1",
		"Covenant Ship Interiors R1",
		XGPU_SCENERY_FAMILY_SHIP_INTERIORS,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		6u /* 3 2x1 pairs (A50/D20/C10/Damnation doors, ceiling/ground lamps, pipe) x 2 slots */
	},
	{
		"arena-props-r1",
		"Arena Props R1",
		XGPU_SCENERY_FAMILY_ARENA_PROPS,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_PROCEDURAL_3D,
		XGPU_ASSET_FLAG_NONE,
		0u /* 0 slots: textureless alert siren lenses (Wizard, A10, D40) */
	},
	{
		"finale-r1",
		"Campaign Finale R1",
		XGPU_SCENERY_FAMILY_FINALE,
		XGPU_ASSET_BUCKET_ACTORS_FP,
		XGPU_ASSET_BAKE_BAKED_TOKSVIG,
		XGPU_ASSET_FLAG_BAKED_TOKSVIG,
		8u /* 4 pairs (Destroyed Halo, Index, A10/B40/C10 props + 2 textureless Maw lenses) x 2 slots */
	},
};

#define XGPU_ASSET_STUDY_MANIFEST_COUNT \
	((uint32_t)(sizeof(xgpu_asset_study_manifest) / sizeof(xgpu_asset_study_manifest[0])))

/* ---------- Inline lookup & classification helpers */

static inline int xgpu_asset_is_power_of_two(uint32_t value)
{
	return value != 0u && (value & (value - 1u)) == 0u;
}

static inline const struct xgpu_asset_human_profile_entry *xgpu_asset_manifest_find_human_profile(uint32_t profile_id)
{
	uint32_t i;

	for (i = 0u; i < XGPU_ASSET_HUMAN_PROFILE_MANIFEST_COUNT; i++)
	{
		if (xgpu_asset_human_profile_manifest[i].profile_id == profile_id)
			return &xgpu_asset_human_profile_manifest[i];
	}
	return NULL;
}

static inline const struct xgpu_asset_study_manifest *xgpu_asset_manifest_find_study_by_family(uint32_t scenery_family)
{
	uint32_t i;

	for (i = 0u; i < XGPU_ASSET_STUDY_MANIFEST_COUNT; i++)
	{
		if (xgpu_asset_study_manifest[i].scenery_family == scenery_family)
			return &xgpu_asset_study_manifest[i];
	}
	return NULL;
}

/* Canonical primary compute shade bucket for a scenery family ID (exact C mirror of
 * lt/scenery_dispatch.glsl::scenery_primary_shade_bucket). */
static inline uint32_t xgpu_asset_manifest_family_bucket(uint32_t scenery_family)
{
	if (scenery_family == XGPU_SCENERY_FAMILY_TERRAIN ||
		scenery_family == XGPU_SCENERY_FAMILY_CLIFF ||
		scenery_family == XGPU_SCENERY_FAMILY_ROCK ||
		scenery_family == XGPU_SCENERY_FAMILY_FLORA_BARK ||
		scenery_family == XGPU_SCENERY_FAMILY_FLORA_LEAF)
		return (uint32_t)XGPU_ASSET_BUCKET_TERRAIN;
	if (scenery_family == XGPU_SCENERY_FAMILY_WARTHOG ||
		scenery_family == XGPU_SCENERY_FAMILY_PELICAN ||
		scenery_family == XGPU_SCENERY_FAMILY_SCORPION ||
		scenery_family == XGPU_SCENERY_FAMILY_BUMBLEBEE)
		return (uint32_t)XGPU_ASSET_BUCKET_VEHICLES_UNSC;
	if (scenery_family == XGPU_SCENERY_FAMILY_GHOST ||
		scenery_family == XGPU_SCENERY_FAMILY_BANSHEE)
		return (uint32_t)XGPU_ASSET_BUCKET_VEHICLES_COV_LIGHT;
	if (scenery_family == XGPU_SCENERY_FAMILY_WRAITH ||
		scenery_family == XGPU_SCENERY_FAMILY_SHADE ||
		scenery_family == XGPU_SCENERY_FAMILY_SPIRIT)
		return (uint32_t)XGPU_ASSET_BUCKET_VEHICLES_COV_HEAVY;
	if (scenery_family == XGPU_SCENERY_FAMILY_COV_SCENERY ||
		scenery_family == XGPU_SCENERY_FAMILY_PICKUPS)
		return (uint32_t)XGPU_ASSET_BUCKET_PROPS_COV;
	return (uint32_t)XGPU_ASSET_BUCKET_ACTORS_FP;
}

static inline const char *xgpu_asset_manifest_bucket_name(uint32_t bucket)
{
	switch (bucket)
	{
	case XGPU_ASSET_BUCKET_TERRAIN:            return "terrain";
	case XGPU_ASSET_BUCKET_VEHICLES_UNSC:      return "vehicles_unsc";
	case XGPU_ASSET_BUCKET_VEHICLES_COV_LIGHT: return "vehicles_cov_light";
	case XGPU_ASSET_BUCKET_VEHICLES_COV_HEAVY: return "vehicles_cov_heavy";
	case XGPU_ASSET_BUCKET_PROPS_COV:          return "props_cov";
	case XGPU_ASSET_BUCKET_ACTORS_FP:          return "actors_fp";
	default:                                   return "unknown";
	}
}

static inline const char *xgpu_asset_manifest_bake_mode_name(uint32_t bake_mode)
{
	switch (bake_mode)
	{
	case XGPU_ASSET_BAKE_PROCEDURAL_3D: return "procedural_3d";
	case XGPU_ASSET_BAKE_BAKED_TOKSVIG: return "baked_toksvig";
	default:                            return "unknown";
	}
}

#endif /* XGPU_VULKAN_ASSET_MANIFEST_H */
