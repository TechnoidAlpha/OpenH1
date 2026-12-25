/*
XGPU_VULKAN_SCENERY.H

Host-side scenery classification helpers and BSP ground-contact solver for
procedural rock PBR (lt/scenery_rock.glsl) and first-person weapon/glove
finishes (lt/fp_weapon_finish.glsl).
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_SCENERY_H
#define __HALO_LINUX_XGPU_VULKAN_SCENERY_H

#include <stdint.h>

/* Shared bit contract in legacy PT_MAT_WORD_FLAGS (bits 16..27) and material_draw.frag pt_flags (bits 16..27):
 *   bits 16..23: scenery family ID (8 bits, 0..255)
 *   bits 24..27: legacy scenery profile (4 bits, 0..15)
 *   bits 28..31: reserved (0, keeping IEEE 754 float exponent <= 0x1F in draw.model_lights[0].w)
 * Canonical 128B PbrMaterial (xgpu_pbr_material_abi.h) widens profile to full 8 bits (0..255)
 * via PBR_HDR_ASTRA_PROF (XGPU_SCENERY_PROFILE_MASK_8BIT). */
#define XGPU_SCENERY_FAMILY_SHIFT        16u
#define XGPU_SCENERY_FAMILY_MASK         255u
#define XGPU_SCENERY_PROFILE_SHIFT       24u
#define XGPU_SCENERY_PROFILE_MASK        15u
#define XGPU_SCENERY_PROFILE_MASK_8BIT   255u

#define XGPU_SCENERY_FAMILY_NONE         0u
#define XGPU_SCENERY_FAMILY_ROCK         1u
#define XGPU_SCENERY_FAMILY_FP_SHOTGUN   2u
#define XGPU_SCENERY_FAMILY_FP_PISTOL    3u
#define XGPU_SCENERY_FAMILY_FP_GLOVE     4u
#define XGPU_SCENERY_FAMILY_TERRAIN      5u
#define XGPU_SCENERY_FAMILY_FRAG_GRENADE 6u
#define XGPU_SCENERY_FAMILY_CLIFF        7u
#define XGPU_SCENERY_FAMILY_FLORA_BARK   8u
#define XGPU_SCENERY_FAMILY_FLORA_LEAF   9u
#define XGPU_SCENERY_FAMILY_FP_LAUNCHER  10u
#define XGPU_SCENERY_FAMILY_WARTHOG      11u
#define XGPU_SCENERY_FAMILY_PELICAN      12u
#define XGPU_SCENERY_FAMILY_SCORPION     13u
#define XGPU_SCENERY_FAMILY_JACKAL       14u
#define XGPU_SCENERY_FAMILY_COV_SCENERY  15u
#define XGPU_SCENERY_FAMILY_GHOST        16u
#define XGPU_SCENERY_FAMILY_PICKUPS      17u
#define XGPU_SCENERY_FAMILY_BANSHEE      18u
#define XGPU_SCENERY_FAMILY_WRAITH       19u
#define XGPU_SCENERY_FAMILY_SHADE        20u
#define XGPU_SCENERY_FAMILY_SPIRIT       21u
#define XGPU_SCENERY_FAMILY_BUMBLEBEE    22u
#define XGPU_SCENERY_FAMILY_HUMAN        23u
#define XGPU_SCENERY_FAMILY_CHIEF        24u
#define XGPU_SCENERY_FAMILY_FP_SNIPER    25u
#define XGPU_SCENERY_FAMILY_ARCH         26u
#define XGPU_SCENERY_FAMILY_ELITE        27u
#define XGPU_SCENERY_FAMILY_GRUNT        28u
#define XGPU_SCENERY_FAMILY_FLOOD        29u
#define XGPU_SCENERY_FAMILY_HUNTER       30u
#define XGPU_SCENERY_FAMILY_COV_WEAPONS  31u
#define XGPU_SCENERY_FAMILY_FP_AR        32u
#define XGPU_SCENERY_FAMILY_FORERUNNER   33u
#define XGPU_SCENERY_FAMILY_FLOOD_FORMS  34u
#define XGPU_SCENERY_FAMILY_CAPTAIN      35u
#define XGPU_SCENERY_FAMILY_COV_GEAR     36u
#define XGPU_SCENERY_FAMILY_FP_HANDS     37u
#define XGPU_SCENERY_FAMILY_MAGNUM       38u
#define XGPU_SCENERY_FAMILY_UNSC_ARSENAL 39u
#define XGPU_SCENERY_FAMILY_SPECIALS     40u
#define XGPU_SCENERY_FAMILY_OBJECTIVES   41u
#define XGPU_SCENERY_FAMILY_LANDMARKS    42u
#define XGPU_SCENERY_FAMILY_SHIP_INTERIORS 43u
#define XGPU_SCENERY_FAMILY_ARENA_PROPS  44u
#define XGPU_SCENERY_FAMILY_FINALE       45u

/* Covenant Elite R1 Track 4 UV-zone profiles (family XGPU_SCENERY_FAMILY_ELITE = 27u;
 * profile 6 is reserved and never assigned). */
#define XGPU_SCENERY_ELITE_SPECIAL       0u
#define XGPU_SCENERY_ELITE_ARMS          1u
#define XGPU_SCENERY_ELITE_HEAD          2u
#define XGPU_SCENERY_ELITE_HEADA         3u
#define XGPU_SCENERY_ELITE_LEGS          4u
#define XGPU_SCENERY_ELITE_LEGSA         5u
#define XGPU_SCENERY_ELITE_TORSO         7u

/* Covenant Grunt R1 Track 4 UV-zone profiles (family XGPU_SCENERY_FAMILY_GRUNT = 28u). */
#define XGPU_SCENERY_GRUNT_ARMS_LEGS     0u
#define XGPU_SCENERY_GRUNT_DIFFUSE       1u
#define XGPU_SCENERY_GRUNT_HEAD_BACK     2u
#define XGPU_SCENERY_GRUNT_TORSO         3u

/* Covenant Spirit Dropship R1 Track 4 profiles (family XGPU_SCENERY_FAMILY_SPIRIT = 21u). */
#define XGPU_SCENERY_SPIRIT_HULL         0u
#define XGPU_SCENERY_SPIRIT_FRESNEL      1u

/* Flood Combat Forms R1 Track 4 UV-zone profiles (family XGPU_SCENERY_FAMILY_FLOOD = 29u). */
#define XGPU_SCENERY_FLOOD_ELITE         0u
#define XGPU_SCENERY_FLOOD_ELITE_DAMAGED 1u
#define XGPU_SCENERY_FLOOD_HUMAN         2u
#define XGPU_SCENERY_FLOOD_HUMAN_DAMAGED 3u

/* Covenant Hunter R1 Track 4 UV-zone profiles (family XGPU_SCENERY_FAMILY_HUNTER = 30u). */
#define XGPU_SCENERY_HUNTER_GUN          0u
#define XGPU_SCENERY_HUNTER_LIMBS        1u
#define XGPU_SCENERY_HUNTER_SHIELD       2u
#define XGPU_SCENERY_HUNTER_HEAD         3u
#define XGPU_SCENERY_HUNTER_TORSO        4u

/* Covenant Weapons R1 Track 4 tiled profiles (family XGPU_SCENERY_FAMILY_COV_WEAPONS = 31u;
 * Plasma Rifle, Plasma Pistol, Needler FP + World LOD; profiles 12..13 are clear-only cells). */
#define XGPU_SCENERY_COV_WEAPONS_PR_GUN       0u
#define XGPU_SCENERY_COV_WEAPONS_PR_DULL      1u
#define XGPU_SCENERY_COV_WEAPONS_PR_LUMINOUS  2u
#define XGPU_SCENERY_COV_WEAPONS_PR_AMBER     3u
#define XGPU_SCENERY_COV_WEAPONS_PR_LOD       4u
#define XGPU_SCENERY_COV_WEAPONS_PP_SHINEY    5u
#define XGPU_SCENERY_COV_WEAPONS_PP_DULL      6u
#define XGPU_SCENERY_COV_WEAPONS_PP_LUMINOUS  7u
#define XGPU_SCENERY_COV_WEAPONS_PP_LOD       8u
#define XGPU_SCENERY_COV_WEAPONS_ND_GUN       9u
#define XGPU_SCENERY_COV_WEAPONS_ND_DULL      10u
#define XGPU_SCENERY_COV_WEAPONS_ND_LOD       11u
#define XGPU_SCENERY_COV_WEAPONS_CLEAR_PISTOL 12u
#define XGPU_SCENERY_COV_WEAPONS_CLEAR_WORLD  13u

/* MA5B Assault Rifle R1 Track 4 tiled profiles (family XGPU_SCENERY_FAMILY_FP_AR = 32u). */
#define XGPU_SCENERY_FP_AR_GUN           0u
#define XGPU_SCENERY_FP_AR_GRIP          1u
#define XGPU_SCENERY_FP_AR_DISPLAY       2u
#define XGPU_SCENERY_FP_AR_LOD           3u

/* Forerunner Constructs R1 Track 4 paired profiles (family XGPU_SCENERY_FAMILY_FORERUNNER = 33u). */
#define XGPU_SCENERY_FORERUNNER_MONITOR  0u
#define XGPU_SCENERY_FORERUNNER_SENTINEL 1u

/* Remaining Flood Forms R1 Track 4 paired profiles (family XGPU_SCENERY_FAMILY_FLOOD_FORMS = 34u). */
#define XGPU_SCENERY_FLOOD_FORMS_CARRIER   0u
#define XGPU_SCENERY_FLOOD_FORMS_CAPTAIN   1u
#define XGPU_SCENERY_FLOOD_FORMS_INFECTION 2u
#define XGPU_SCENERY_FLOOD_FORMS_TENTACLES 3u

/* Captain Jacob Keyes R1 Track 4 2x2 profiles (family XGPU_SCENERY_FAMILY_CAPTAIN = 35u). */
#define XGPU_SCENERY_CAPTAIN_BODY        0u
#define XGPU_SCENERY_CAPTAIN_HEAD        1u
#define XGPU_SCENERY_CAPTAIN_EYES        2u
#define XGPU_SCENERY_CAPTAIN_PATCHES     3u

/* Bumblebee Escape Pod R1 Track 4 2x2 profiles (family XGPU_SCENERY_FAMILY_BUMBLEBEE = 22u). */
#define XGPU_SCENERY_BUMBLEBEE_HULL      0u
#define XGPU_SCENERY_BUMBLEBEE_HULL_LOD  1u
#define XGPU_SCENERY_BUMBLEBEE_BURN      2u
#define XGPU_SCENERY_BUMBLEBEE_CRASHED   3u
#define XGPU_SCENERY_BUMBLEBEE_INT_METAL 4u
#define XGPU_SCENERY_BUMBLEBEE_INT_SEATS 5u
#define XGPU_SCENERY_BUMBLEBEE_INT_VINYL 6u
#define XGPU_SCENERY_BUMBLEBEE_CLEAR     7u

/* Covenant Plasma Grenade & Energy Sword Handle R1 (family XGPU_SCENERY_FAMILY_COV_GEAR = 36u). */
#define XGPU_SCENERY_COV_GEAR_PG_BODY    0u
#define XGPU_SCENERY_COV_GEAR_PG_BUTTON  1u
#define XGPU_SCENERY_COV_GEAR_PG_LIGHT   2u
#define XGPU_SCENERY_COV_GEAR_ES_HANDLE  3u

/* Master Chief First-Person Hands R1 (family XGPU_SCENERY_FAMILY_FP_HANDS = 37u;
 * armor=0 campaign, rubber=1 everywhere, armor_mp=2 MP tint on cell 0). */
#define XGPU_SCENERY_FP_HANDS_ARMOR      0u
#define XGPU_SCENERY_FP_HANDS_RUBBER     1u
#define XGPU_SCENERY_FP_HANDS_ARMOR_MP   2u

/* M6D Magnum Pistol R1 (family XGPU_SCENERY_FAMILY_MAGNUM = 38u;
 * pair0 retail FP + world LOD profiles 0..3; pair1 R42 profiles 4..5 reserved). */
#define XGPU_SCENERY_MAGNUM_SILVER       0u
#define XGPU_SCENERY_MAGNUM_BLACK        1u
#define XGPU_SCENERY_MAGNUM_BULLET       2u
#define XGPU_SCENERY_MAGNUM_LOD          3u

/* UNSC Heavy/Special Arsenal R1 (family XGPU_SCENERY_FAMILY_UNSC_ARSENAL = 39u;
 * pair0..4 retail M90 Shotgun, SRS99C Sniper, M19 SPNKr Rocket Launcher profiles 0..13). */
#define XGPU_SCENERY_UNSC_SG_GUN         0u
#define XGPU_SCENERY_UNSC_SG_LIGHT       1u
#define XGPU_SCENERY_UNSC_SG_SHELL       2u
#define XGPU_SCENERY_UNSC_SG_CARD        3u
#define XGPU_SCENERY_UNSC_SG_DECAL       4u
#define XGPU_SCENERY_UNSC_SR_DECAL       5u
#define XGPU_SCENERY_UNSC_SR_METAL       6u
#define XGPU_SCENERY_UNSC_SR_GRIP        7u
#define XGPU_SCENERY_UNSC_RL_BODY        8u
#define XGPU_SCENERY_UNSC_RL_TUBES       9u
#define XGPU_SCENERY_UNSC_RL_GRIP        10u
#define XGPU_SCENERY_UNSC_RL_ENDS        11u
#define XGPU_SCENERY_UNSC_RL_DECAL       12u
#define XGPU_SCENERY_UNSC_RL_HULL        13u

/* Wave 8A: Specials Pack R1 (family 40u: Fuel Rod Gun, Flamethrower, Cortana AI Chip). */
#define XGPU_SCENERY_SPECIALS_FT_GUN     0u
#define XGPU_SCENERY_SPECIALS_FT_AMMO    1u
#define XGPU_SCENERY_SPECIALS_FR_METAL   2u
#define XGPU_SCENERY_SPECIALS_FR_DULL    3u
#define XGPU_SCENERY_SPECIALS_FR_CASE    4u
#define XGPU_SCENERY_SPECIALS_FR_AMMO    5u
#define XGPU_SCENERY_SPECIALS_FT_DECALS  6u
#define XGPU_SCENERY_SPECIALS_FT_METAL   7u
#define XGPU_SCENERY_SPECIALS_AI_CHIP    8u
#define XGPU_SCENERY_SPECIALS_CLEAR      9u

/* Wave 8B: Multiplayer Objectives & UNSC Supplies R1 (family 41u: Oddball, CTF Flag, Ammo Packs). */
#define XGPU_SCENERY_OBJ_BALL_BONE       0u
#define XGPU_SCENERY_OBJ_FLAG_FP         1u
#define XGPU_SCENERY_OBJ_FLAG_BLADE      2u
#define XGPU_SCENERY_OBJ_FLAG_BRIGHT     3u
#define XGPU_SCENERY_OBJ_FLAG_HANDLE     4u
#define XGPU_SCENERY_OBJ_RL_BODY         5u
#define XGPU_SCENERY_OBJ_RL_TUBES        6u
#define XGPU_SCENERY_OBJ_RL_DECAL        7u
#define XGPU_SCENERY_OBJ_SG_METAL        8u
#define XGPU_SCENERY_OBJ_SG_DECAL        9u
#define XGPU_SCENERY_OBJ_SR_METAL        10u
#define XGPU_SCENERY_OBJ_SR_DECAL        11u
#define XGPU_SCENERY_OBJ_AR_BAG          12u
#define XGPU_SCENERY_OBJ_AR_HANDLE       13u
#define XGPU_SCENERY_OBJ_AR_DECAL        14u
#define XGPU_SCENERY_OBJ_P_BAG           15u
#define XGPU_SCENERY_OBJ_P_HANDLE        16u
#define XGPU_SCENERY_OBJ_P_DECAL         17u

/* Wave 8C: Campaign Interior Landmarks R1 (family 42u: UNSC & Forerunner doors/consoles/fixtures). */
#define XGPU_SCENERY_LM_A10_CRYO_DOOR    0u
#define XGPU_SCENERY_LM_A10_SMALL_DOOR   1u
#define XGPU_SCENERY_LM_A10_TECH_RACK    2u
#define XGPU_SCENERY_LM_A10_OXY_TANK     3u
#define XGPU_SCENERY_LM_B30_DOOR_LOCK    4u
#define XGPU_SCENERY_LM_B30_LIGHT_FRAME  5u
#define XGPU_SCENERY_LM_B40_DOORLOCK     6u
#define XGPU_SCENERY_LM_B40_DAMAGED      7u
#define XGPU_SCENERY_LM_A30_BRIDGE_FLAT  8u
#define XGPU_SCENERY_LM_A30_BRIDGE_STRIP 9u
#define XGPU_SCENERY_LM_C20_PLATFORM     10u
#define XGPU_SCENERY_LM_C20_MAINSHAFT    11u
#define XGPU_SCENERY_LM_C20_COPPER_A     12u
#define XGPU_SCENERY_LM_C20_COPPER_GEN   13u
#define XGPU_SCENERY_LM_C20_PANELS_COP   14u
#define XGPU_SCENERY_LM_C20_PANELS_GEN   15u

/* Wave 9A: Covenant Ship Interiors & Devices R1 (family 43u: A50/D20/C10/Damnation doors, lamps, pipe). */
#define XGPU_SCENERY_SH9_SMALL_DOOR      0u
#define XGPU_SCENERY_SH9_MUSTERING_DOOR  1u
#define XGPU_SCENERY_SH9_LIGHT_CEILING   2u
#define XGPU_SCENERY_SH9_LIGHT_GROUND    3u
#define XGPU_SCENERY_SH9_FLOOR_SYMBOLS   4u
#define XGPU_SCENERY_SH9_PIPE            5u

/* Wave 9B: Multiplayer Arena Props R1 (family 44u: 0-slot material-only alert siren lenses). */
#define XGPU_SCENERY_AR9_WIZARD_SIREN    0u
#define XGPU_SCENERY_AR9_A10_SIREN       1u

/* Wave 9C: Campaign Landmarks & The Maw Finale R1 (family 45u: 0..13 baked + 14..15 material-only lenses). */
#define XGPU_SCENERY_FN9_HALO_GUTS       0u
#define XGPU_SCENERY_FN9_HALO_OUTER      1u
#define XGPU_SCENERY_FN9_BULLETIN_BOARD  2u
#define XGPU_SCENERY_FN9_HALO_INNER      3u
#define XGPU_SCENERY_FN9_OBJ_CHAIR       4u
#define XGPU_SCENERY_FN9_EYE_TEST        5u
#define XGPU_SCENERY_FN9_B40_CTORCH      6u
#define XGPU_SCENERY_FN9_INDEX           7u
#define XGPU_SCENERY_FN9_BATON           8u
#define XGPU_SCENERY_FN9_TUBEWIRE        9u
#define XGPU_SCENERY_FN9_LOCKPICK        10u
#define XGPU_SCENERY_FN9_HELMET_CHIP     11u
#define XGPU_SCENERY_FN9_SMALL_ROCK      12u
#define XGPU_SCENERY_FN9_C10_LILYPAD     13u
#define XGPU_SCENERY_FN9_LOCK_LIGHT      14u
#define XGPU_SCENERY_FN9_SIGNAL_LIGHT    15u

/* Halo Architecture (PBR_DOMAIN_SENV) 8-bit astra_prof encoding:
 *   bits 5..7: faction   (0..3 = XGPU_ARCH_FACTION_*)
 *   bits 0..4: archetype (0..7 = XGPU_ARCH_TYPE_*) */
#define XGPU_ARCH_FACTION_SHIFT          5u
#define XGPU_ARCH_FACTION_MASK           0x07u
#define XGPU_ARCH_TYPE_MASK              0x1Fu
#define XGPU_ARCH_PACK_PROFILE(faction, archetype) \
	((((uint32_t)(faction) & XGPU_ARCH_FACTION_MASK) << XGPU_ARCH_FACTION_SHIFT) | \
	 ((uint32_t)(archetype) & XGPU_ARCH_TYPE_MASK))

#define XGPU_ARCH_FACTION_FORERUNNER     0u
#define XGPU_ARCH_FACTION_COVENANT       1u
#define XGPU_ARCH_FACTION_UNSC           2u
#define XGPU_ARCH_FACTION_FLOOD          3u

#define XGPU_ARCH_TYPE_METAL_PANEL       0u
#define XGPU_ARCH_TYPE_POLISHED_FLOOR    1u
#define XGPU_ARCH_TYPE_TRIM_STRIP        2u
#define XGPU_ARCH_TYPE_CONCRETE_STONE    3u
#define XGPU_ARCH_TYPE_COPPER_ALLOY      4u
#define XGPU_ARCH_TYPE_GRATE_CUTOUT      5u
#define XGPU_ARCH_TYPE_BIOMASS_FLESH     6u
#define XGPU_ARCH_TYPE_MATTE_STRUCT      7u

/* Rock biome profiles (matching lt/scenery_rock.glsl, 0..4 backward-compatible with clutter/terrain) */
#define XGPU_SCENERY_ROCK_BEACH              0u
#define XGPU_SCENERY_ROCK_DESERT             1u
#define XGPU_SCENERY_ROCK_FOREST             2u
#define XGPU_SCENERY_ROCK_SNOW               3u
#define XGPU_SCENERY_ROCK_VOLCANIC           4u

/* Canonical per-surface Terrain physical archetypes (family XGPU_SCENERY_FAMILY_TERRAIN = 5u;
 * 0..4 intentionally alias XGPU_SCENERY_ROCK_* for clutter & surface-sim compatibility). */
#define XGPU_SCENERY_TERRAIN_BEACH_SAND      XGPU_SCENERY_ROCK_BEACH     /* 0u: wet/dry coastal sand + coastal turf (b30) */
#define XGPU_SCENERY_TERRAIN_DESERT_HARDPAN  XGPU_SCENERY_ROCK_DESERT    /* 1u: windblown silt, alkali hardpan, straw hills (bloodgulch, a50, d40) */
#define XGPU_SCENERY_TERRAIN_FOREST_LOAM     XGPU_SCENERY_ROCK_FOREST    /* 2u: organic loam/thatch + mossy turf (a30, beavercreek, c10 moss) */
#define XGPU_SCENERY_TERRAIN_SNOW_DRIFT      XGPU_SCENERY_ROCK_SNOW      /* 3u: sastrugi powder/crust snow + exposed rock blend (b40, c40, sidewinder) */
#define XGPU_SCENERY_TERRAIN_VOLCANIC_ASH    XGPU_SCENERY_ROCK_VOLCANIC  /* 4u: fractured basalt crust + matte charcoal ash (d20) */
#define XGPU_SCENERY_TERRAIN_GLACIAL_ICE     5u                          /* 5u: mirror-crisp clearcoat over parallax fracture veins (sidewinder/b40 ice) */
#define XGPU_SCENERY_TERRAIN_SWAMP_MUD       6u                          /* 6u: saturated mud, hollow moisture darkening & mirror puddles (c10 swamp, a30 riverbed) */

/* Canonical per-surface Cliff physical archetypes (family XGPU_SCENERY_FAMILY_CLIFF = 7u;
 * 0..4 alias XGPU_SCENERY_ROCK_*; 5..6 add glacial ice walls & wind-sculpted snow ledges). */
#define XGPU_SCENERY_CLIFF_COASTAL_SANDSTONE XGPU_SCENERY_ROCK_BEACH     /* 0u: warm salt-weathered coastal sandstone (b30 cliffs) */
#define XGPU_SCENERY_CLIFF_SANDSTONE         XGPU_SCENERY_ROCK_DESERT    /* 1u: stratified sedimentary desert sandstone (a50, bloodgulch) */
#define XGPU_SCENERY_CLIFF_GRANITE_SLATE     XGPU_SCENERY_ROCK_FOREST    /* 2u: weathered alpine granite/slate + moss ledges (a30, beavercreek) */
#define XGPU_SCENERY_CLIFF_SNOW_ROCK         XGPU_SCENERY_ROCK_SNOW      /* 3u: dark fractured alpine cliff rock + snow cap (b40_cliff_wall) */
#define XGPU_SCENERY_CLIFF_BASALT            XGPU_SCENERY_ROCK_VOLCANIC  /* 4u: fractured dark volcanic basalt (d20 cliffs) */
#define XGPU_SCENERY_CLIFF_ICE               5u                          /* 5u: glacial blue-ice/snow-ledge cliff (sidewinder cliff) */
#define XGPU_SCENERY_CLIFF_SNOW_LEDGE        6u                          /* 6u: wind-sculpted snowbank & snow-draped cliff ledges (b40_cliff_snow) */

/* Pistol profiles */
#define XGPU_SCENERY_PISTOL_SILVER       0u
#define XGPU_SCENERY_PISTOL_BLACK        1u

/* Frag grenade R2 profiles */
#define XGPU_SCENERY_FRAG_BODY           0u
#define XGPU_SCENERY_FRAG_UPPER          1u

/* SPNKr Rocket Launcher R5 profiles */
#define XGPU_SCENERY_LAUNCHER_GRIP       0u
#define XGPU_SCENERY_LAUNCHER_BODY       1u
#define XGPU_SCENERY_LAUNCHER_TUBES      2u

/* SRS99C-S2 AM Sniper Rifle R9 profiles (matching lt/fp_sniper_finish.glsl) */
#define XGPU_SCENERY_SNIPER_METAL        0u
#define XGPU_SCENERY_SNIPER_GRIP         1u

/* Warthog R8 profiles (matching lt/vehicle_warthog.glsl) */
#define XGPU_SCENERY_WARTHOG_HULL           0u
#define XGPU_SCENERY_WARTHOG_TIRES          1u
#define XGPU_SCENERY_WARTHOG_TURRET         2u
#define XGPU_SCENERY_WARTHOG_LIGHTS         3u
#define XGPU_SCENERY_WARTHOG_WINDSHIELD     4u
#define XGPU_SCENERY_WARTHOG_DECAL_SPEED    5u
#define XGPU_SCENERY_WARTHOG_DECAL_BUTTONS  6u
#define XGPU_SCENERY_WARTHOG_DECAL_SENSOR   7u
#define XGPU_SCENERY_WARTHOG_DECAL_VELOCITY 8u
#define XGPU_SCENERY_WARTHOG_METER_ENGINE   9u
#define XGPU_SCENERY_WARTHOG_METER_SENSOR   10u
#define XGPU_SCENERY_WARTHOG_METER_SPEED    11u
#define XGPU_SCENERY_WARTHOG_AMMO_BELT      12u

/* D77-TC Pelican R6 profiles (matching lt/vehicle_pelican.glsl) */
#define XGPU_SCENERY_PELICAN_HULL           0u
#define XGPU_SCENERY_PELICAN_BAY            1u
#define XGPU_SCENERY_PELICAN_BAY_FLOOR      2u
#define XGPU_SCENERY_PELICAN_BAY_SEAT_NET   3u
#define XGPU_SCENERY_PELICAN_DECALS         4u
#define XGPU_SCENERY_PELICAN_COCKPIT        5u
#define XGPU_SCENERY_PELICAN_GLASS          6u

/* M808B Scorpion R4 profiles (matching lt/vehicle_scorpion.glsl) */
#define XGPU_SCENERY_SCORPION_HULL          0u
#define XGPU_SCENERY_SCORPION_HULL_DARKENED 1u
#define XGPU_SCENERY_SCORPION_HULL_DOUBLE   2u
#define XGPU_SCENERY_SCORPION_HEADLIGHT     3u
#define XGPU_SCENERY_SCORPION_TREAD         4u

/* Covenant Jackal R4 actor & carried shield profiles (matching lt/actor_jackal.glsl) */
#define XGPU_SCENERY_JACKAL_TEETH           0u
#define XGPU_SCENERY_JACKAL_HEAD            1u
#define XGPU_SCENERY_JACKAL_EYES            2u
#define XGPU_SCENERY_JACKAL_ARMS            3u
#define XGPU_SCENERY_JACKAL_TORSO           4u
#define XGPU_SCENERY_JACKAL_LEGS            5u
#define XGPU_SCENERY_JACKAL_SHIELD          6u

/* Covenant Scenery R3 profiles (matching lt/scenery_covenant.glsl) */
#define XGPU_SCENERY_COV_STORAGE            0u
#define XGPU_SCENERY_COV_STORAGE_LARGE      1u
#define XGPU_SCENERY_COV_UPLINK_CASING      2u
#define XGPU_SCENERY_COV_UPLINK_MAST        3u
#define XGPU_SCENERY_COV_FIELD_ENGINE       4u
#define XGPU_SCENERY_COV_FIELD_SHELL        5u
#define XGPU_SCENERY_COV_FIELD_SHIELD       6u
#define XGPU_SCENERY_COV_METAL              7u

/* Type-32 RAV Covenant Ghost R7 profiles (family 16u, matching lt/vehicle_ghost.glsl) */
#define XGPU_SCENERY_GHOST_HULL             0u
#define XGPU_SCENERY_GHOST_SELF_ILLUM       1u
#define XGPU_SCENERY_GHOST_DIFFUSE_SHINE    2u

/* Pickups: Health Pack R3 + Active Camouflage + Overshield (family 17u, lt/scenery_pickups.glsl) */
#define XGPU_SCENERY_PICKUP_HEALTH_PACK     0u
#define XGPU_SCENERY_PICKUP_CAMO_CORE       1u
#define XGPU_SCENERY_PICKUP_CAMO_GLASS      2u
#define XGPU_SCENERY_PICKUP_CAMO_EDGE       3u
#define XGPU_SCENERY_PICKUP_SHIELD_CORE     4u
#define XGPU_SCENERY_PICKUP_SHIELD_GLASS    5u
#define XGPU_SCENERY_PICKUP_SHIELD_EDGE     6u

/* Type-26 GSA Covenant Banshee R3 profiles (family 18u, lt/vehicle_banshee.glsl) */
#define XGPU_SCENERY_BANSHEE_HULL           0u
#define XGPU_SCENERY_BANSHEE_BURNED         7u

/* Type-25 Covenant Wraith R4 profiles (family 19u, lt/vehicle_wraith.glsl) */
#define XGPU_SCENERY_WRAITH_SHINY           0u
#define XGPU_SCENERY_WRAITH_DIFFUSE         1u

/* Type-26 ASG Covenant Shade Turret R5 profiles (family 20u, lt/vehicle_shade.glsl) */
#define XGPU_SCENERY_SHADE_BASE             0u
#define XGPU_SCENERY_SHADE_WEAPON           1u
#define XGPU_SCENERY_SHADE_BEAM             2u

/* UNSC Human character R6/Crew-R4/Pilot-R4 profiles (family 23u, lt/actor_human.glsl) */
#define XGPU_SCENERY_HUMAN_MARINE_HELMET    0u
#define XGPU_SCENERY_HUMAN_MARINE_HUD       1u
#define XGPU_SCENERY_HUMAN_MARINE_ARMS      2u
#define XGPU_SCENERY_HUMAN_MARINE_LEGS      3u
#define XGPU_SCENERY_HUMAN_MARINE_TORSO     4u
#define XGPU_SCENERY_HUMAN_FIELD_BODY       5u
#define XGPU_SCENERY_HUMAN_FIELD_HAT        6u
#define XGPU_SCENERY_HUMAN_CREW_BODY        7u
#define XGPU_SCENERY_HUMAN_PILOT_BODY       8u
#define XGPU_SCENERY_HUMAN_FACE             9u
#define XGPU_SCENERY_HUMAN_EYES             10u
#define XGPU_SCENERY_HUMAN_TEETH            11u

/* Master Chief R15 campaign profiles (family 24u, lt/actor_chief.glsl) */
#define XGPU_SCENERY_CHIEF_ARMOR            0u
#define XGPU_SCENERY_CHIEF_VISOR            1u

/* Standalone double-precision port of tools/rock_study/contact.py::contact().
 * rock_tris_xyz:   rock_tri_count * 9 floats (world-space triangles)
 * ground_tris_xyz: ground_tri_count * 9 floats (nearby terrain triangles)
 * out_plane[4]:    { dz/dx, dz/dy, z_intercept, 1.0f } on hit,
 *                  { 0.0f, 0.0f, -1.0e6f, 0.0f } on rejection/miss.
 * Returns 1 if a valid closed contact contour & plane was fit, 0 otherwise. */
int xgpu_vulkan_scenery_fit_rock_contact(
	const float *rock_tris_xyz, uint32_t rock_tri_count,
	const float *ground_tris_xyz, uint32_t ground_tri_count,
	float out_plane[4]);

/* Biome detection & shader classification helpers (pure C, also standalone-safe).
 * names[0..count-1]: raw shader tag paths (NULL entries skipped).
 * Returns biome profile 0..4, or UINT32_MAX if unknown / Custom Edition. */
uint32_t xgpu_vulkan_scenery_detect_map_biome(const char *const *names, uint32_t count);

/* Return 1 iff loaded shader names belong to a retail campaign map:
 * at least one shader starts with levels/{a10,a30,a50,b30,b40,c10,c20,c40,d20,d40}/
 * and zero start with levels/test/ or levels/ui/. */
int xgpu_vulkan_scenery_is_campaign_map(const char *const *names, uint32_t count);

/* Classify active map scope from loaded shader tag names:
 *   1: retail campaign map (levels/{a10..d40}/, no levels/test/ or levels/ui/)
 *   2: retail multiplayer map (levels/test/, no levels/ui/ or campaign prefixes)
 *   0: UI / menu preview (levels/ui/) or unrecognized / custom map */
int xgpu_vulkan_scenery_map_scope(const char *const *names, uint32_t count);

/* Classify a single shader tag path given detected map_biome (0..4 or UINT32_MAX).
 * Returns XGPU_SCENERY_FAMILY_* (0..255) and writes full 8-bit profile (0..255) to *out_profile if non-NULL. */
uint32_t xgpu_vulkan_scenery_classify_shader(const char *name, uint32_t map_biome, uint32_t *out_profile);

/* Campaign-aware shader classification (gates campaign-only studies such as Master Chief R15
 * so multiplayer maps sharing characters/cyborg/shaders/{armor,visor} stay untouched). */
uint32_t xgpu_vulkan_scenery_classify_shader_ex(const char *name, uint32_t map_biome,
	int is_campaign, uint32_t *out_profile);

/* Classify a single shader tag path into full 8-bit family (0..255) and profile (0..255)
 * ready for canonical 128B PbrMaterial header packing (PBR_HDR_ASTRA_FAM / PBR_HDR_ASTRA_PROF). */
void xgpu_vulkan_scenery_classify_shader_u8(const char *name, uint32_t map_biome,
	uint8_t *out_family, uint8_t *out_profile);

void xgpu_vulkan_scenery_classify_shader_ex_u8(const char *name, uint32_t map_biome,
	int is_campaign, uint8_t *out_family, uint8_t *out_profile);

/* Classify an unclassified PBR_DOMAIN_SENV architectural shader tag path into
 * XGPU_SCENERY_FAMILY_ARCH (26u) with 8-bit astra_prof = (faction << 5) | archetype.
 * Guarded by HALO_SCENERY_ARCH (default ON = 1). Returns 1 on match and writes
 * *out_profile if non-NULL; returns 0 for non-BSP, sky, water, glass, mirror, or lamps. */
int xgpu_vulkan_scenery_classify_arch_shader(const char *name, uint32_t eval_bits,
	float spec_bright, int has_normal, uint32_t *out_profile);

/* Hero UNSC Pillar of Autumn BSP tile profiles (10 seamless 2K normal+height / ORM+albedo_mod
 * pairs baked on-demand when present in a10/d40; evaluated with 5-step POM in arch_pbr.glsl). */
/* Hero Architectural BSP 2K CAD-Tile Registry (UNSC 0..9, Forerunner 10..19, Covenant 20..27).
 * Mapped strictly to Bungie's retail BSP shader paths; baked on-demand per map load via ONE
 * generic metadata-driven GPU CAD baker (lt2_surface_bake_bsp_cad.comp + rt_bsp_cad_meta.h). */
#define XGPU_HERO_BSP_UNSC_COUNT       10u
#define XGPU_HERO_BSP_FORERUNNER_BASE  10u
#define XGPU_HERO_BSP_FORERUNNER_COUNT 10u
#define XGPU_HERO_BSP_COVENANT_BASE    20u
#define XGPU_HERO_BSP_COVENANT_COUNT   8u
#define XGPU_HERO_BSP_FORERUNNER_NARROW_EXT 28u
#define XGPU_HERO_BSP_TOTAL_COUNT      29u
#define XGPU_HERO_BSP_UNSC_NONE        0xFFFFFFFFu
#define XGPU_HERO_BSP_NONE             0xFFFFFFFFu
uint32_t xgpu_vulkan_scenery_hero_bsp_unsc_profile(const char *name, int *out_is_burn);
uint32_t xgpu_vulkan_scenery_hero_bsp_profile(const char *name, int *out_is_burn);

/* Return 1 if shader name is a walkable ground/terrain shader for rock contact. */
int xgpu_vulkan_scenery_is_ground_shader(const char *name);

/* Grounded rock footprint exported for terrain sand-collar displacement & clutter clearance. */
struct xgpu_scenery_rock_footprint
{
	float cx, cy, cz;
	float radius;
	float plane[4];
};
uint32_t xgpu_vulkan_scenery_get_rocks(struct xgpu_scenery_rock_footprint *out, uint32_t max_out);

#ifndef XGPU_SCENERY_STANDALONE
/* Begin/refresh BSP walkable ground spatial grid for the active scene build.
 * hit_words: RT hit table CPU mirror (rt.hit_words), hit_words_count: rt.hit_used.
 * hit_mesh_base: RT_HIT_MESH offset in hit_words.
 * bsp_mesh_id / bsp_tri_count: active structure BSP mesh (0 if none).
 * mat_gen: monotonic generation from xgpu_vulkan_lt2_materials_terrain_gen(). */
void xgpu_vulkan_scenery_scene_begin(const uint32_t *hit_words, uint32_t hit_words_count,
	uint32_t hit_mesh_base, uint32_t bsp_mesh_id, uint32_t bsp_tri_count, uint32_t mat_gen);


/* Evaluate/cache ground-contact plane for one rigid non-skinned instance during RT scene build. */
void xgpu_vulkan_scenery_instance(const uint32_t *hit_words, uint32_t hit_words_count,
	uint32_t hit_mesh_base, uint32_t object_key, uint32_t mesh_id, uint32_t mesh_tri_count,
	const float transform[3][4]);

/* Finalize one scene build (emits one-time summary log per BSP generation). */
void xgpu_vulkan_scenery_scene_end(void);

/* Query cached ground-contact plane for a rock object_key.
 * Writes { 0.0f, 0.0f, -1.0e6f, 0.0f } and returns 0 on miss. */
int xgpu_vulkan_scenery_ground_plane(uint32_t object_key, float out_plane[4]);

/* Reset BSP grid, rock mesh flags, and instance plane cache on map/mesh clear. */
void xgpu_vulkan_scenery_reset(void);

/* Query detected horizontal BSP waterline elevation (world Z); returns 1 if valid, 0 otherwise. */
int xgpu_vulkan_scenery_water_z(float *out_water_z);
#endif

#endif
