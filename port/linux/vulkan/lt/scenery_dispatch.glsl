// SCENERY_DISPATCH.GLSL
//
// Single unified procedural PBR shader dispatch for all Astra model studies
// (scenery, FP weapons, vehicles, actors, pickups). Shared identically across:
//   - lt/material_draw.frag         (Mode 0 raster primary; #define SCENERY_DISPATCH_FRAGMENT)
//   - lt/pt_eval_pbr.glsl           (Mode 1/2 RT primary & secondary; #define SCENERY_DISPATCH_COMPUTE_SAFE)
//   - lt/lt2_visbuf_classify.comp   (#define SCENERY_DISPATCH_IDS_ONLY)
//
// Adding a new Astra study requires editing ONLY this file (1 #include + 1 else-if branch).

// Optional compile-time family-bucket specialization macros (Pillar #1A):
//   SCENERY_DISPATCH_IDS_ONLY                 : family ID constants + scenery_primary_shade_bucket() only
//   SCENERY_DISPATCH_ONLY_ROCK_FLORA          : ROCK, FLORA_BARK, FLORA_LEAF only (alias: SCENERY_DISPATCH_ONLY_TERRAIN)
//   SCENERY_DISPATCH_ONLY_VEHICLES_UNSC       : WARTHOG, PELICAN, SCORPION (legacy combined)
//   SCENERY_DISPATCH_ONLY_VEHICLE_WARTHOG     : WARTHOG only
//   SCENERY_DISPATCH_ONLY_VEHICLES_UNSC_HEAVY : PELICAN, SCORPION only
//   SCENERY_DISPATCH_ONLY_VEHICLES_COV_LIGHT  : GHOST, BANSHEE (legacy combined)
//   SCENERY_DISPATCH_ONLY_VEHICLE_GHOST       : GHOST only
//   SCENERY_DISPATCH_ONLY_VEHICLE_BANSHEE     : BANSHEE only
//   SCENERY_DISPATCH_ONLY_VEHICLES_COV_HEAVY  : WRAITH, SHADE, SPIRIT (legacy combined)
//   SCENERY_DISPATCH_ONLY_VEHICLE_WRAITH      : WRAITH only
//   SCENERY_DISPATCH_ONLY_VEHICLE_SHADE       : SHADE only
//   SCENERY_DISPATCH_ONLY_PROPS_COV           : COV_SCENERY, PICKUPS only
//   SCENERY_DISPATCH_ONLY_FP_WEAPONS          : FP_SHOTGUN, FP_PISTOL, FP_GLOVE, FRAG_GRENADE, FP_LAUNCHER, FP_SNIPER only
//   SCENERY_DISPATCH_ONLY_ACTOR_HUMAN         : HUMAN only
//   SCENERY_DISPATCH_ONLY_ACTOR_JACKAL        : JACKAL only
//   SCENERY_DISPATCH_ONLY_ACTOR_CHIEF         : CHIEF only
//   SCENERY_DISPATCH_ONLY_ACTORS_FP           : legacy combined actors + FP weapons
// When none of SCENERY_DISPATCH_ONLY_* are defined, all studies compile identically as before.

#ifndef SCENERY_DISPATCH_IDS_GLSL
#define SCENERY_DISPATCH_IDS_GLSL

// Widened scenery family/profile bitfield contract (matching xgpu_vulkan_scenery.h & lt2_material.glsl):
//   bits 16..23: family ID (8 bits, 0..255)
//   bits 24..27: profile   (4 bits, 0..15)
#ifndef PT_MAT_SCENERY_FAMILY_SHIFT
#define PT_MAT_SCENERY_FAMILY_SHIFT       16u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_MASK
#define PT_MAT_SCENERY_FAMILY_MASK        255u
#endif
#ifndef PT_MAT_SCENERY_PROFILE_SHIFT
#define PT_MAT_SCENERY_PROFILE_SHIFT      24u
#endif
#ifndef PT_MAT_SCENERY_PROFILE_MASK
#define PT_MAT_SCENERY_PROFILE_MASK       15u
#endif

#ifndef PT_MAT_SCENERY_FAMILY_NONE
#define PT_MAT_SCENERY_FAMILY_NONE        0u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_ROCK
#define PT_MAT_SCENERY_FAMILY_ROCK        1u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FP_SHOTGUN
#define PT_MAT_SCENERY_FAMILY_FP_SHOTGUN  2u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FP_PISTOL
#define PT_MAT_SCENERY_FAMILY_FP_PISTOL   3u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FP_GLOVE
#define PT_MAT_SCENERY_FAMILY_FP_GLOVE    4u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_TERRAIN
#define PT_MAT_SCENERY_FAMILY_TERRAIN     5u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FRAG_GRENADE
#define PT_MAT_SCENERY_FAMILY_FRAG_GRENADE 6u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_CLIFF
#define PT_MAT_SCENERY_FAMILY_CLIFF       7u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FLORA_BARK
#define PT_MAT_SCENERY_FAMILY_FLORA_BARK  8u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FLORA_LEAF
#define PT_MAT_SCENERY_FAMILY_FLORA_LEAF  9u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FP_LAUNCHER
#define PT_MAT_SCENERY_FAMILY_FP_LAUNCHER 10u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_WARTHOG
#define PT_MAT_SCENERY_FAMILY_WARTHOG     11u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_PELICAN
#define PT_MAT_SCENERY_FAMILY_PELICAN     12u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_SCORPION
#define PT_MAT_SCENERY_FAMILY_SCORPION    13u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_JACKAL
#define PT_MAT_SCENERY_FAMILY_JACKAL      14u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_COV_SCENERY
#define PT_MAT_SCENERY_FAMILY_COV_SCENERY 15u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_GHOST
#define PT_MAT_SCENERY_FAMILY_GHOST       16u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_PICKUPS
#define PT_MAT_SCENERY_FAMILY_PICKUPS     17u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_BANSHEE
#define PT_MAT_SCENERY_FAMILY_BANSHEE     18u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_WRAITH
#define PT_MAT_SCENERY_FAMILY_WRAITH      19u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_SHADE
#define PT_MAT_SCENERY_FAMILY_SHADE       20u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_SPIRIT
#define PT_MAT_SCENERY_FAMILY_SPIRIT      21u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_BUMBLEBEE
#define PT_MAT_SCENERY_FAMILY_BUMBLEBEE   22u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_HUMAN
#define PT_MAT_SCENERY_FAMILY_HUMAN       23u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_CHIEF
#define PT_MAT_SCENERY_FAMILY_CHIEF       24u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FP_SNIPER
#define PT_MAT_SCENERY_FAMILY_FP_SNIPER   25u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_ARCH
#define PT_MAT_SCENERY_FAMILY_ARCH        26u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_ELITE
#define PT_MAT_SCENERY_FAMILY_ELITE       27u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_GRUNT
#define PT_MAT_SCENERY_FAMILY_GRUNT       28u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FLOOD
#define PT_MAT_SCENERY_FAMILY_FLOOD       29u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_HUNTER
#define PT_MAT_SCENERY_FAMILY_HUNTER      30u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_COV_WEAPONS
#define PT_MAT_SCENERY_FAMILY_COV_WEAPONS 31u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FP_AR
#define PT_MAT_SCENERY_FAMILY_FP_AR       32u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FORERUNNER
#define PT_MAT_SCENERY_FAMILY_FORERUNNER  33u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FLOOD_FORMS
#define PT_MAT_SCENERY_FAMILY_FLOOD_FORMS 34u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_CAPTAIN
#define PT_MAT_SCENERY_FAMILY_CAPTAIN     35u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_COV_GEAR
#define PT_MAT_SCENERY_FAMILY_COV_GEAR    36u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FP_HANDS
#define PT_MAT_SCENERY_FAMILY_FP_HANDS    37u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_MAGNUM
#define PT_MAT_SCENERY_FAMILY_MAGNUM      38u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_UNSC_ARSENAL
#define PT_MAT_SCENERY_FAMILY_UNSC_ARSENAL 39u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_SPECIALS
#define PT_MAT_SCENERY_FAMILY_SPECIALS    40u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_OBJECTIVES
#define PT_MAT_SCENERY_FAMILY_OBJECTIVES  41u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_LANDMARKS
#define PT_MAT_SCENERY_FAMILY_LANDMARKS   42u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_SHIP_INTERIORS
#define PT_MAT_SCENERY_FAMILY_SHIP_INTERIORS 43u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_ARENA_PROPS
#define PT_MAT_SCENERY_FAMILY_ARENA_PROPS 44u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_FINALE
#define PT_MAT_SCENERY_FAMILY_FINALE      45u
#endif

#define SCENERY_SHADE_BUCKET_TERRAIN            0u
#define SCENERY_SHADE_BUCKET_VEHICLES_UNSC      1u
#define SCENERY_SHADE_BUCKET_VEHICLES_COV_LIGHT 2u
#define SCENERY_SHADE_BUCKET_VEHICLES_COV_HEAVY 3u
#define SCENERY_SHADE_BUCKET_PROPS_COV          4u
#define SCENERY_SHADE_BUCKET_ACTORS_FP          5u
#define SCENERY_SHADE_BUCKET_ARCH               7u
#define SCENERY_SHADE_BUCKET_FAST               (~0u)

// Extended specialist buckets (8..15) decoupled from the monolithic TERRAIN, ACTORS_FP, and
// multi-vehicle kernels so zero primary compute buckets hit the 255-register spill cliff or thrash L1I.
#define PRIM_SHADE_BUCKET_ROCK_FLORA            8u
#define PRIM_SHADE_BUCKET_FP_WEAPONS            9u
#define PRIM_SHADE_BUCKET_ACTOR_HUMAN           10u
#define PRIM_SHADE_BUCKET_ACTOR_JACKAL          11u
#define PRIM_SHADE_BUCKET_ACTOR_CHIEF           12u
#define PRIM_SHADE_BUCKET_VEHICLES_UNSC_HEAVY   13u
#define PRIM_SHADE_BUCKET_VEHICLE_BANSHEE       14u
#define PRIM_SHADE_BUCKET_VEHICLE_SHADE         15u
#define PRIM_SHADE_BUCKET_COUNT                 16u

// Primary compute shade bucket classifier (single source of truth shared across
// lt2_visbuf_classify.comp and all 16 lt2_pt_primary_shade_*.comp kernels):
//   0u  = TERRAIN            (pure BSP TERRAIN, CLIFF)
//   1u  = VEHICLES_UNSC      (WARTHOG)
//   2u  = VEHICLES_COV_LIGHT (GHOST)
//   3u  = VEHICLES_COV_HEAVY (WRAITH, SPIRIT)
//   4u  = PROPS_COV          (COV_SCENERY, PICKUPS)
//   5u  = ACTORS_FP          (pure relief / rubber-metal models & FP weapons with fam == 0)
//   7u  = ARCH               (BSP + model architecture: Forerunner / Covenant / UNSC / Flood)
//   8u  = ROCK_FLORA         (ROCK, FLORA_BARK, FLORA_LEAF)
//   9u  = FP_WEAPONS         (FP_SHOTGUN, FP_PISTOL[is_fp], FP_GLOVE[is_fp], FRAG_GRENADE, FP_LAUNCHER, FP_SNIPER)
//   10u = ACTOR_HUMAN        (HUMAN)
//   11u = ACTOR_JACKAL       (JACKAL)
//   12u = ACTOR_CHIEF        (CHIEF)
//   13u = VEHICLES_UNSC_HEAVY (PELICAN, SCORPION, BUMBLEBEE)
//   14u = VEHICLE_BANSHEE    (BANSHEE)
//   15u = VEHICLE_SHADE      (SHADE)
//   ~0u = FAST               (plain pixel: BSP, models, or plain FP weapons with fam == 0 & !has_relief_or_rm)
uint scenery_primary_shade_bucket(uint fam, bool has_relief_or_rm, bool is_fp)
{
    if (fam == PT_MAT_SCENERY_FAMILY_NONE)
        return has_relief_or_rm ? SCENERY_SHADE_BUCKET_ACTORS_FP : SCENERY_SHADE_BUCKET_FAST;
    // All Track 4 baked-atlas families (Spirit, Bumblebee, and Elite..Landmarks+) shade in the
    // lightweight FAST bucket (Bucket 6) so the 14 legacy specialist kernels compile with PBR_EVAL_NO_TRACK4.
    if (fam == PT_MAT_SCENERY_FAMILY_SPIRIT ||
        fam == PT_MAT_SCENERY_FAMILY_BUMBLEBEE ||
        fam >= PT_MAT_SCENERY_FAMILY_ELITE)
        return SCENERY_SHADE_BUCKET_FAST;
    if (fam == PT_MAT_SCENERY_FAMILY_ARCH)
        return SCENERY_SHADE_BUCKET_ARCH;
    if (fam == PT_MAT_SCENERY_FAMILY_TERRAIN ||
        fam == PT_MAT_SCENERY_FAMILY_CLIFF)
        return SCENERY_SHADE_BUCKET_TERRAIN;
    if (fam == PT_MAT_SCENERY_FAMILY_ROCK ||
        fam == PT_MAT_SCENERY_FAMILY_FLORA_BARK ||
        fam == PT_MAT_SCENERY_FAMILY_FLORA_LEAF)
        return PRIM_SHADE_BUCKET_ROCK_FLORA;
    if (fam == PT_MAT_SCENERY_FAMILY_FP_SHOTGUN ||
        fam == PT_MAT_SCENERY_FAMILY_FRAG_GRENADE ||
        fam == PT_MAT_SCENERY_FAMILY_FP_LAUNCHER ||
        fam == PT_MAT_SCENERY_FAMILY_FP_SNIPER)
        return PRIM_SHADE_BUCKET_FP_WEAPONS;
    if (fam == PT_MAT_SCENERY_FAMILY_FP_PISTOL ||
        fam == PT_MAT_SCENERY_FAMILY_FP_GLOVE)
        return is_fp ? PRIM_SHADE_BUCKET_FP_WEAPONS
            : (has_relief_or_rm ? SCENERY_SHADE_BUCKET_ACTORS_FP : SCENERY_SHADE_BUCKET_FAST);
    if (fam == PT_MAT_SCENERY_FAMILY_HUMAN)
        return PRIM_SHADE_BUCKET_ACTOR_HUMAN;
    if (fam == PT_MAT_SCENERY_FAMILY_JACKAL)
        return PRIM_SHADE_BUCKET_ACTOR_JACKAL;
    if (fam == PT_MAT_SCENERY_FAMILY_CHIEF)
        return PRIM_SHADE_BUCKET_ACTOR_CHIEF;
    if (fam == PT_MAT_SCENERY_FAMILY_WARTHOG)
        return SCENERY_SHADE_BUCKET_VEHICLES_UNSC;
    if (fam == PT_MAT_SCENERY_FAMILY_PELICAN ||
        fam == PT_MAT_SCENERY_FAMILY_SCORPION)
        return PRIM_SHADE_BUCKET_VEHICLES_UNSC_HEAVY;
    if (fam == PT_MAT_SCENERY_FAMILY_GHOST)
        return SCENERY_SHADE_BUCKET_VEHICLES_COV_LIGHT;
    if (fam == PT_MAT_SCENERY_FAMILY_BANSHEE)
        return PRIM_SHADE_BUCKET_VEHICLE_BANSHEE;
    if (fam == PT_MAT_SCENERY_FAMILY_WRAITH)
        return SCENERY_SHADE_BUCKET_VEHICLES_COV_HEAVY;
    if (fam == PT_MAT_SCENERY_FAMILY_SHADE)
        return PRIM_SHADE_BUCKET_VEHICLE_SHADE;
    if (fam == PT_MAT_SCENERY_FAMILY_COV_SCENERY ||
        fam == PT_MAT_SCENERY_FAMILY_PICKUPS)
        return SCENERY_SHADE_BUCKET_PROPS_COV;
    return has_relief_or_rm ? SCENERY_SHADE_BUCKET_ACTORS_FP : SCENERY_SHADE_BUCKET_FAST;
}

#endif // SCENERY_DISPATCH_IDS_GLSL

#ifndef SCENERY_DISPATCH_IDS_ONLY
#ifndef SCENERY_DISPATCH_GLSL
#define SCENERY_DISPATCH_GLSL

#if !defined(SCENERY_DISPATCH_ONLY_TERRAIN) && !defined(SCENERY_DISPATCH_ONLY_ROCK_FLORA) && !defined(SCENERY_DISPATCH_ONLY_VEHICLES_UNSC) && !defined(SCENERY_DISPATCH_ONLY_VEHICLE_WARTHOG) && !defined(SCENERY_DISPATCH_ONLY_VEHICLES_UNSC_HEAVY) && !defined(SCENERY_DISPATCH_ONLY_VEHICLES_COV_LIGHT) && !defined(SCENERY_DISPATCH_ONLY_VEHICLE_GHOST) && !defined(SCENERY_DISPATCH_ONLY_VEHICLE_BANSHEE) && !defined(SCENERY_DISPATCH_ONLY_VEHICLES_COV_HEAVY) && !defined(SCENERY_DISPATCH_ONLY_VEHICLE_WRAITH) && !defined(SCENERY_DISPATCH_ONLY_VEHICLE_SHADE) && !defined(SCENERY_DISPATCH_ONLY_PROPS_COV) && !defined(SCENERY_DISPATCH_ONLY_ACTORS_FP) && !defined(SCENERY_DISPATCH_ONLY_FP_WEAPONS) && !defined(SCENERY_DISPATCH_ONLY_ACTOR_HUMAN) && !defined(SCENERY_DISPATCH_ONLY_ACTOR_JACKAL) && !defined(SCENERY_DISPATCH_ONLY_ACTOR_CHIEF)
#define SCENERY_DISPATCH_HAS_TERRAIN
#define SCENERY_DISPATCH_HAS_VEHICLE_WARTHOG
#define SCENERY_DISPATCH_HAS_VEHICLES_UNSC_HEAVY
#define SCENERY_DISPATCH_HAS_VEHICLE_GHOST
#define SCENERY_DISPATCH_HAS_VEHICLE_BANSHEE
#define SCENERY_DISPATCH_HAS_VEHICLE_WRAITH
#define SCENERY_DISPATCH_HAS_VEHICLE_SHADE
#define SCENERY_DISPATCH_HAS_PROPS_COV
#define SCENERY_DISPATCH_HAS_FP_WEAPONS
#define SCENERY_DISPATCH_HAS_ACTOR_JACKAL
#define SCENERY_DISPATCH_HAS_ACTOR_HUMAN
#define SCENERY_DISPATCH_HAS_ACTOR_CHIEF
#else
#if defined(SCENERY_DISPATCH_ONLY_TERRAIN) || defined(SCENERY_DISPATCH_ONLY_ROCK_FLORA)
#define SCENERY_DISPATCH_HAS_TERRAIN
#endif
#if defined(SCENERY_DISPATCH_ONLY_VEHICLES_UNSC) || defined(SCENERY_DISPATCH_ONLY_VEHICLE_WARTHOG)
#define SCENERY_DISPATCH_HAS_VEHICLE_WARTHOG
#endif
#if defined(SCENERY_DISPATCH_ONLY_VEHICLES_UNSC) || defined(SCENERY_DISPATCH_ONLY_VEHICLES_UNSC_HEAVY)
#define SCENERY_DISPATCH_HAS_VEHICLES_UNSC_HEAVY
#endif
#if defined(SCENERY_DISPATCH_ONLY_VEHICLES_COV_LIGHT) || defined(SCENERY_DISPATCH_ONLY_VEHICLE_GHOST)
#define SCENERY_DISPATCH_HAS_VEHICLE_GHOST
#endif
#if defined(SCENERY_DISPATCH_ONLY_VEHICLES_COV_LIGHT) || defined(SCENERY_DISPATCH_ONLY_VEHICLE_BANSHEE)
#define SCENERY_DISPATCH_HAS_VEHICLE_BANSHEE
#endif
#if defined(SCENERY_DISPATCH_ONLY_VEHICLES_COV_HEAVY) || defined(SCENERY_DISPATCH_ONLY_VEHICLE_WRAITH)
#define SCENERY_DISPATCH_HAS_VEHICLE_WRAITH
#endif
#if defined(SCENERY_DISPATCH_ONLY_VEHICLES_COV_HEAVY) || defined(SCENERY_DISPATCH_ONLY_VEHICLE_SHADE)
#define SCENERY_DISPATCH_HAS_VEHICLE_SHADE
#endif
#ifdef SCENERY_DISPATCH_ONLY_PROPS_COV
#define SCENERY_DISPATCH_HAS_PROPS_COV
#endif
#if defined(SCENERY_DISPATCH_ONLY_ACTORS_FP) || defined(SCENERY_DISPATCH_ONLY_FP_WEAPONS)
#define SCENERY_DISPATCH_HAS_FP_WEAPONS
#endif
#if defined(SCENERY_DISPATCH_ONLY_ACTORS_FP) || defined(SCENERY_DISPATCH_ONLY_ACTOR_JACKAL)
#define SCENERY_DISPATCH_HAS_ACTOR_JACKAL
#endif
#if defined(SCENERY_DISPATCH_ONLY_ACTORS_FP) || defined(SCENERY_DISPATCH_ONLY_ACTOR_HUMAN)
#define SCENERY_DISPATCH_HAS_ACTOR_HUMAN
#endif
#if defined(SCENERY_DISPATCH_ONLY_ACTORS_FP) || defined(SCENERY_DISPATCH_ONLY_ACTOR_CHIEF)
#define SCENERY_DISPATCH_HAS_ACTOR_CHIEF
#endif
#endif

// ---------- Study PBR shader includes (single source of truth)

#ifdef SCENERY_DISPATCH_COMPUTE_SAFE
#ifndef FPW_COMPUTE_SAFE
#define FPW_COMPUTE_SAFE
#endif
#endif

#ifdef SCENERY_DISPATCH_HAS_TERRAIN
#include "scenery_rock.glsl"
#include "scenery_flora.glsl"
#endif
#ifdef SCENERY_DISPATCH_HAS_FP_WEAPONS
#include "fp_weapon_finish.glsl"
#include "fp_launcher_finish.glsl"
#include "fp_sniper_finish.glsl"
#endif
#ifdef SCENERY_DISPATCH_HAS_ACTOR_JACKAL
#include "actor_jackal.glsl"
#endif
#ifdef SCENERY_DISPATCH_HAS_ACTOR_HUMAN
#include "actor_human.glsl"
#endif
#ifdef SCENERY_DISPATCH_HAS_ACTOR_CHIEF
#include "actor_chief.glsl"
#endif
#ifdef SCENERY_DISPATCH_HAS_VEHICLE_WARTHOG
#include "vehicle_warthog.glsl"
#endif
#ifdef SCENERY_DISPATCH_HAS_VEHICLES_UNSC_HEAVY
#include "vehicle_pelican.glsl"
#include "vehicle_scorpion.glsl"
#endif
#ifdef SCENERY_DISPATCH_HAS_VEHICLE_GHOST
#include "vehicle_ghost.glsl"
#endif
#ifdef SCENERY_DISPATCH_HAS_VEHICLE_BANSHEE
#include "vehicle_banshee.glsl"
#endif
#ifdef SCENERY_DISPATCH_HAS_VEHICLE_WRAITH
#include "vehicle_wraith.glsl"
#endif
#ifdef SCENERY_DISPATCH_HAS_VEHICLE_SHADE
#include "vehicle_shade.glsl"
#endif
#ifdef SCENERY_DISPATCH_HAS_PROPS_COV
#include "scenery_covenant.glsl"
#include "scenery_pickups.glsl"
#endif

// ---------- Unified input/output structs

struct ScenerySurfaceIn
{
    uint sc_fam;
    int sc_prof;
    int quality;          // 2 = primary / sharp specular, 1 = secondary rough bounce
    bool has_derivs;      // true in primary (use dpx/dpy/dux/duy for tangent frames); false in secondary (use tbn_t/b)
    bool has_local;       // true when to_world instance transform is available
    bool has_local_geo;   // true when local_pos & local_geo_n are directly interpolated from vertex buffer
    bool has_bind_pos;    // true when true bind-pose vertex position bind_pos is available (skinned-invariant)
    bool has_orm;         // true when ORM texture was sampled
    bool has_synth_pbr;   // true when Track 4 synth PBR maps are bound
    bool is_fp;           // true for first-person weapon viewmodels
    bool is_secondary;    // true in RT secondary hit shading (wf_shade_model / ser_model)
    bool foliage_in;      // incoming foliage flag (leaf tissue only)
    float foliage_trans_in; // incoming Astra species transmitted diffuse share [0.0..0.50] (0.0 for non-foliage)
    vec3 world_pos;
    vec3 local_pos;
    vec3 bind_pos;        // true rest/bind-pose vertex position (model space, WU)
    vec3 local_geo_n;
    mat4x3 to_world;
    vec3 face_n;          // unit geometric normal (world space)
    vec3 flat_n;          // flat triangle normal aligned with face_n
    vec3 shaded_n;        // unit shaded/vertex normal (world space)
    vec3 eye_pos;         // camera / ray origin (world space)
    vec3 view_dir;        // unit vector from surface toward eye / ray origin
    vec3 tbn_t;           // vertex tangent (world space)
    vec3 tbn_b;           // vertex bitangent (world space)
    vec3 dpx;             // d(world_pos)/dx
    vec3 dpy;             // d(world_pos)/dy
    vec3 dnx;             // d(face_n)/dx
    vec3 dny;             // d(face_n)/dy
    vec2 uv;              // base-scaled UV
    vec2 dux;             // d(uv)/dx
    vec2 duy;             // d(uv)/dy
    float px;             // pixel / ray-cone world footprint
    float ground_h;       // height above rock ground-contact plane (1.0e6 if unavailable)
    vec4 b0;              // stock base texture (sRGB)
    vec4 b2;              // stock multipurpose texture
    vec4 orm;             // ORM map (R=AO, G=roughness, B=metallic/wear)
    float norm_a;         // alpha channel of baked normal map (e.g. Chief signed plate contour sd)
    vec3 raw_diffuse;     // clamped linear diffuse prior to ORM/synth modulation
    vec3 diffuse;         // linear diffuse
    vec3 specular;        // pre-dispatch F0
    vec3 grazing;         // pre-dispatch F90
    vec3 emission;        // classic emission
    float roughness;      // pre-dispatch roughness
    float b2_mask;        // multipurpose R / specular mask
    float b2_detail;      // multipurpose B / detail mask
    vec3 ill_rgb;         // classic self-illumination RGB (for secondary multi_est)
    bool has_vertex_ao;   // true when baked per-vertex AO (TRELLIS rock) is present
    float vertex_ao;      // interpolated baked per-vertex AO in [0, 1]
    bool has_osnm_uv;     // true when per-rock 1024px OSNM UV2 is packed in tangent slot
    uint osnm_slot;       // bindless hit_textures[] slot for per-rock OSNM
    vec2 osnm_uv;
    vec2 osnm_dux;
    vec2 osnm_duy;
#ifndef SCENERY_DISPATCH_FRAGMENT
    bool has_albedo;      // true when albedo_slot is valid in hit_textures[] (compute mode)
    uint albedo_slot;     // bindless hit_textures[] slot for LOD/gradient taps (pistol/glove)
#endif
};

struct ScenerySurfaceOut
{
    vec3 diffuse;
    vec3 emission;
    vec3 normal;
    float roughness;
    vec3 f0;
    vec3 f90;
    bool foliage;
    float foliage_trans;  // energy-conserving transmitted diffuse share [0.0..0.50] (0.0 for non-foliage)
    float skin_sss;       // continuous human skin SSS coverage [0.0..1.0] (0.0 for non-skin)
    bool disable_toksvig;
};

// Invert rigid/scaled 4x3 instance transform to recover Halo model-space coordinates
// (decoupled from scenery_covenant.glsl so VEHICLES_COV compiles standalone without PROPS_COV).
vec3 scenery_dispatch_world_to_local(mat4x3 to_world, vec3 wp)
{
    vec3 c0 = to_world[0];
    vec3 c1 = to_world[1];
    vec3 c2 = to_world[2];
    vec3 d = wp - to_world[3];
    return vec3(
        dot(d, c0) / max(dot(c0, c0), 1.0e-12),
        dot(d, c1) / max(dot(c1, c1), 1.0e-12),
        dot(d, c2) / max(dot(c2, c2), 1.0e-12));
}

// Evaluates any registered model scenery/vehicle/weapon/actor PBR study.
// Returns true if s.sc_fam was handled and `o` populated; false to fall through to default model PBR.
bool scenery_dispatch_model(ScenerySurfaceIn s, out ScenerySurfaceOut o)
{
    o.diffuse = s.diffuse;
    o.emission = s.emission;
    o.normal = s.shaded_n;
    o.roughness = s.roughness;
    o.f0 = s.specular;
    o.f90 = s.grazing;
    // Only leaf tissue (PT_MAT_SCENERY_FAMILY_FLORA_LEAF) emits foliage transmission;
    // bark, stems, trunks, rocks, weapons, vehicles, and actors stay strictly opaque.
    o.foliage = false;
    o.foliage_trans = 0.0;
    o.skin_sss = 0.0;
    o.disable_toksvig = false;

#ifdef SCENERY_DISPATCH_HAS_TERRAIN
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_ROCK)
    {
#if defined(HIT_TEXTURES) && defined(PBR_MAT_WORD)
        if (s.has_vertex_ao && scenery_rock_trellis_available())
        {
            vec3 lp = s.has_local_geo ? s.local_pos
                : (s.has_local ? scenery_dispatch_world_to_local(s.to_world, s.world_pos) : s.world_pos);
            vec3 rock_base = s.raw_diffuse;
#ifndef SCENERY_DISPATCH_FRAGMENT
            if (s.sc_prof != 0 && s.has_albedo && s.albedo_slot > 0u && s.albedo_slot < HIT_TEXTURES)
            {
                // High-mip smooth retail sample: keeps Halo 1's exact per-rock/per-map color palette
                // while eliminating 2001 blurry cow-spots and UV-island sawtooth seams.
                uint a_slot = min(s.albedo_slot, HIT_TEXTURES - 1u);
                vec3 m4 = pow(clamp(textureLod(hit_textures[nonuniformEXT(a_slot)], s.uv, 4.0).rgb, 0.0, 1.0), vec3(2.2));
                vec3 m5 = pow(clamp(textureLod(hit_textures[nonuniformEXT(a_slot)], s.uv, 5.0).rgb, 0.0, 1.0), vec3(2.2));
                vec3 smooth_col = mix(m4, m5, 0.5);
                float sl = max(dot(smooth_col, vec3(0.2126, 0.7152, 0.0722)), 0.02);
                float rl = max(dot(s.raw_diffuse, vec3(0.2126, 0.7152, 0.0722)), 0.02);
                vec3 raw_chroma = clamp(s.raw_diffuse / rl, vec3(0.4), vec3(2.2));
                vec3 sm_chroma  = clamp(smooth_col / sl, vec3(0.4), vec3(2.2));
                rock_base = (s.sc_prof == 1)
                    ? sl * mix(sm_chroma, raw_chroma, 0.45)
                    : mix(m5, s.raw_diffuse, 0.15);
            }
#endif
            scenery_rock_trellis_eval(s.quality, s.world_pos, lp, s.to_world, s.has_local,
                s.face_n, s.eye_pos, rock_base, s.px, s.has_derivs, s.dpx, s.dpy,
                s.ground_h, s.sc_prof, s.vertex_ao,
                s.has_osnm_uv, s.osnm_slot, s.osnm_uv, s.osnm_dux, s.osnm_duy,
                o.diffuse, o.normal, o.roughness, o.f0, o.f90);
            o.disable_toksvig = true;
            return true;
        }
#endif
        scenery_rock_eval(s.quality, s.world_pos, s.face_n, s.eye_pos,
            s.raw_diffuse, s.px, s.ground_h, s.sc_prof,
            o.diffuse, o.normal, o.roughness, o.f0, o.f90);
        o.disable_toksvig = true;
        return true;
    }
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_FLORA_BARK)
    {
        flora_bark_eval(s.quality, s.sc_prof, s.world_pos, s.face_n, s.shaded_n,
            s.eye_pos, s.raw_diffuse, s.px,
            o.diffuse, o.normal, o.roughness, o.f0, o.f90);
        o.foliage = false;
        o.foliage_trans = 0.0;
        o.disable_toksvig = true;
        return true;
    }
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_FLORA_LEAF)
    {
        float fl_tr;
        flora_leaf_eval(s.quality, s.sc_prof, s.world_pos, s.face_n, s.shaded_n,
            s.eye_pos, s.raw_diffuse, s.px,
            o.diffuse, o.normal, o.roughness, o.f0, o.f90, fl_tr);
        // Preserve flora_leaf_eval's per-texel tissue/snow-powder attenuation [0..1] while
        // anchoring nominal species transmission to Astra's exact energy-conserving shares
        // from PbrMatCold.clearcoat_or_trans (0.24 grass, 0.16 shrub/fern/leafy, 0.12 palm, 0.06 pine).
        float legacy_base = (s.sc_prof == 3) ? 0.14 : 0.32;
        float tissue_mod = clamp(fl_tr / legacy_base, 0.0, 1.0);
        float species_trans = (s.foliage_trans_in > 0.001)
            ? clamp(s.foliage_trans_in, 0.0, 0.50)
            : ((s.sc_prof == 3) ? 0.18 : 0.34);
        float eff_trans = clamp(species_trans * tissue_mod, 0.0, 0.50);
        o.foliage = eff_trans > 0.005;
        o.foliage_trans = o.foliage ? eff_trans : 0.0;
        o.disable_toksvig = true;
        return true;
    }
#endif
#ifdef SCENERY_DISPATCH_HAS_FP_WEAPONS
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_FP_SHOTGUN)
    {
        vec4 sg_orm = s.has_orm ? s.orm : vec4(1.0, 0.47, 0.0, 0.0);
        fpw_apply_shotgun_ex(s.uv, s.dux, s.duy, s.dpx, s.dpy,
            s.b0, s.b2, sg_orm, s.face_n, s.shaded_n,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90);
        return true;
    }
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_FP_PISTOL && s.is_fp)
    {
#ifdef SCENERY_DISPATCH_FRAGMENT
        vec3 soft_b0 = textureLod(stage0, s.uv, 2.35).rgb;
#else
        vec3 soft_b0 = s.has_albedo
            ? textureLod(hit_textures[nonuniformEXT(min(s.albedo_slot, HIT_TEXTURES - 1u))], s.uv, 2.35).rgb
            : s.b0.rgb;
#endif
        vec4 pi_orm = s.has_orm ? s.orm : vec4(1.0, 0.52, 0.0, 0.0);
        fpw_apply_pistol_ex(s.sc_prof == 1, s.uv, s.dux, s.duy, s.dpx, s.dpy,
            s.b0, soft_b0, pi_orm, s.face_n, s.shaded_n,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90);
        return true;
    }
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_FP_GLOVE && s.is_fp)
    {
#ifdef SCENERY_DISPATCH_FRAGMENT
        vec3 soft_b0 = textureLod(stage0, s.uv, 2.0).rgb;
        fpw_apply_glove_rubber(s.uv, s.b0, soft_b0, s.raw_diffuse, s.face_n, s.world_pos,
            o.diffuse, o.normal, o.roughness, o.f0, o.f90);
#else
        vec3 soft_b0 = s.b0.rgb;
        vec2 dseam_dxy = vec2(0.0);
        if (s.has_albedo)
        {
            uint slot = min(s.albedo_slot, HIT_TEXTURES - 1u);
            soft_b0 = textureLod(hit_textures[nonuniformEXT(slot)], s.uv, 2.0).rgb;
            float seam0 = dot(s.b0.rgb - soft_b0, vec3(0.25, 0.60, 0.15));
            vec3 b0_x = textureGrad(hit_textures[nonuniformEXT(slot)], s.uv + s.dux, s.dux, s.duy).rgb;
            vec3 b0_y = textureGrad(hit_textures[nonuniformEXT(slot)], s.uv + s.duy, s.dux, s.duy).rgb;
            vec3 sb_x = textureLod(hit_textures[nonuniformEXT(slot)], s.uv + s.dux, 2.0).rgb;
            vec3 sb_y = textureLod(hit_textures[nonuniformEXT(slot)], s.uv + s.duy, 2.0).rgb;
            dseam_dxy = vec2(
                dot(b0_x - sb_x, vec3(0.25, 0.60, 0.15)) - seam0,
                dot(b0_y - sb_y, vec3(0.25, 0.60, 0.15)) - seam0);
        }
        fpw_apply_glove_rubber_ex(s.uv, s.dux, s.duy, s.dpx, s.dpy, dseam_dxy,
            s.b0, soft_b0, s.raw_diffuse, s.face_n,
            o.diffuse, o.normal, o.roughness, o.f0, o.f90);
#endif
        return true;
    }
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_FRAG_GRENADE)
    {
        vec3 grad_u, grad_v;
        float curv_studio = 0.0;
        if (s.has_derivs)
        {
            fpw_frag_tangent_grads(s.face_n, s.dpx, s.dpy, s.dux, s.duy, grad_u, grad_v);
            curv_studio = fpw_frag_curv_studio(s.dpx, s.dpy, s.dnx, s.dny);
        }
        else
        {
            grad_u = s.tbn_t;
            grad_v = s.tbn_b;
        }
        float fg_wear = (!s.has_synth_pbr && s.has_orm) ? s.orm.b : 0.0;
        fpw_apply_frag_grenade(s.sc_prof, s.uv, s.raw_diffuse, fg_wear,
            s.face_n, grad_u, grad_v, curv_studio,
            o.diffuse, o.normal, o.roughness, o.f0, o.f90);
        return true;
    }
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_FP_SNIPER)
    {
#ifdef SCENERY_DISPATCH_FRAGMENT
        vec3 sn_soft_b0 = textureLod(stage0, s.uv, 2.3).rgb;
#else
        vec3 sn_soft_b0 = s.has_albedo
            ? textureLod(hit_textures[nonuniformEXT(min(s.albedo_slot, HIT_TEXTURES - 1u))], s.uv, 2.3).rgb
            : s.b0.rgb;
#endif
        vec4 sn_orm = s.has_orm ? s.orm : vec4(1.0, 0.49, 0.0, 0.0);
        mat3 sn_l2w = s.has_local ? mat3(s.to_world) : mat3(1.0);
        vec3 sn_lp = s.has_local_geo
            ? s.local_pos
            : (s.has_local ? scenery_dispatch_world_to_local(s.to_world, s.world_pos) : vec3(0.0));
        fp_sniper_r9_eval(s.sc_prof, s.has_local || s.has_local_geo, sn_lp, sn_l2w,
            s.uv, s.dux, s.duy, s.dpx, s.dpy, s.has_derivs,
            s.b0.rgb, sn_soft_b0, sn_orm, s.face_n, s.shaded_n, s.view_dir, s.tbn_t, s.tbn_b,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90);
        return true;
    }
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_FP_LAUNCHER)
    {
        vec3 grad_u, grad_v;
        if (s.has_derivs)
        {
            fpl_tangent_grads(s.face_n, s.dpx, s.dpy, s.dux, s.duy, grad_u, grad_v);
        }
        else
        {
            grad_u = s.tbn_t;
            grad_v = s.tbn_b;
        }
        float rl_ao = (!s.has_synth_pbr && s.has_orm) ? s.orm.r : 1.0;
        fpl_apply_launcher(s.sc_prof, s.uv, s.dux, s.duy, s.b0.rgb, rl_ao, s.emission,
            s.face_n, grad_u, grad_v, 1,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90);
        return true;
    }
#endif
#ifdef SCENERY_DISPATCH_HAS_ACTOR_JACKAL
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_JACKAL)
    {
        vec3 grad_u, grad_v;
        if (s.has_derivs)
        {
            jackal_tangent_grads(s.face_n, s.dpx, s.dpy, s.dux, s.duy, grad_u, grad_v);
        }
        else
        {
            grad_u = s.tbn_t;
            grad_v = s.tbn_b;
        }
        vec3 jk_b0 = s.is_secondary ? pow(max(s.diffuse, vec3(0.0)), vec3(1.0 / 2.2)) : s.b0.rgb;
        vec3 jk_b2 = s.is_secondary
            ? vec3(clamp(s.b2_mask, 0.0, 1.0), any(greaterThan(s.emission, vec3(0.01))) ? 0.65 : 0.0, 0.0)
            : s.b2.rgb;
        jackal_pbr_eval(s.sc_prof, s.quality, s.uv, s.dux, s.duy, jk_b0, jk_b2, s.emission,
            s.face_n, s.shaded_n, grad_u, grad_v,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90);
        return true;
    }
#endif
#ifdef SCENERY_DISPATCH_HAS_ACTOR_HUMAN
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_HUMAN)
    {
        vec3 grad_u, grad_v;
        if (s.has_derivs)
        {
            human_tangent_grads(s.face_n, s.dpx, s.dpy, s.dux, s.duy, grad_u, grad_v);
        }
        else
        {
            grad_u = s.tbn_t;
            grad_v = s.tbn_b;
        }
        vec3 hm_b0 = s.is_secondary ? pow(max(s.diffuse, vec3(0.0)), vec3(1.0 / 2.2)) : s.b0.rgb;
        vec3 hm_b2 = s.is_secondary
            ? vec3(clamp(s.b2_mask, 0.0, 1.0), any(greaterThan(s.emission, vec3(0.01))) ? 0.65 : 0.0, 0.0)
            : s.b2.rgb;
        human_pbr_eval(s.sc_prof, s.quality, s.uv, s.dux, s.duy,
            s.raw_diffuse, hm_b0, hm_b2, s.emission,
            s.face_n, s.shaded_n, grad_u, grad_v,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90, o.skin_sss);
        return true;
    }
#endif
#ifdef SCENERY_DISPATCH_HAS_ACTOR_CHIEF
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_CHIEF)
    {
        vec3 grad_u, grad_v;
        if (s.has_derivs)
        {
            chief_tangent_grads(s.face_n, s.dpx, s.dpy, s.dux, s.duy, grad_u, grad_v);
        }
        else
        {
            grad_u = s.tbn_t;
            grad_v = s.tbn_b;
        }
        vec3 ch_b0 = s.is_secondary ? pow(max(s.diffuse, vec3(0.0)), vec3(1.0 / 2.2)) : s.b0.rgb;
        vec3 ch_b2 = s.is_secondary
            ? vec3(clamp(s.b2_mask, 0.0, 1.0), any(greaterThan(s.emission, vec3(0.01))) ? 0.65 : 0.0, 0.0)
            : s.b2.rgb;
        chief_pbr_eval(s.sc_prof, s.quality, s.uv, s.dux, s.duy,
            s.bind_pos, s.has_bind_pos, s.to_world,
            s.has_synth_pbr, s.orm, s.norm_a,
            ch_b0, ch_b2, s.raw_diffuse, s.emission,
            s.face_n, s.flat_n, s.shaded_n, s.view_dir, s.px,
            grad_u, grad_v,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90, o.skin_sss);
        o.skin_sss = 0.0;
        o.foliage = false;
        o.foliage_trans = 0.0;
        return true;
    }
#endif
#ifdef SCENERY_DISPATCH_HAS_VEHICLE_WARTHOG
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_WARTHOG)
    {
        vec3 p_bind = vec3(0.0);
        mat3 l2w = mat3(1.0);
        vec3 wh_T, wh_B;
        if (s.has_local)
        {
            l2w = mat3(s.to_world);
            vec3 p_loc = s.has_local_geo
                ? s.local_pos
                : (transpose(l2w) * (s.world_pos - s.to_world[3]));
            p_bind = p_loc + vec3(0.0, 0.0, 0.42);
            wh_T = s.tbn_t;
            wh_B = s.tbn_b;
        }
        else if (s.has_derivs)
        {
            wh_tangent_from_derivs(s.face_n, s.dpx, s.dpy, s.dux, s.duy, wh_T, wh_B);
        }
        else
        {
            wh_T = s.tbn_t;
            wh_B = s.tbn_b;
        }
        warthog_pbr_eval_ex(s.sc_prof, p_bind, s.has_local, l2w, s.uv,
            s.face_n, s.shaded_n, wh_T, wh_B,
            s.raw_diffuse, s.roughness, s.specular, s.grazing, s.emission,
            s.b2_mask, s.b2_detail, s.px,
            o.diffuse, o.normal, o.roughness, o.f0, o.f90, o.emission);
        return true;
    }
#endif
#ifdef SCENERY_DISPATCH_HAS_VEHICLES_UNSC_HEAVY
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_PELICAN)
    {
        mat3 pel_l2w = mat3(1.0);
        vec3 pel_lp = vec3(0.0), pel_ln = vec3(0.0);
        vec3 pel_t, pel_b;
        if (s.has_local)
        {
            pel_l2w = mat3(s.to_world);
            mat3 pel_w2l = inverse(pel_l2w);
            pel_lp = pel_w2l * (s.world_pos - s.to_world[3]);
            pel_ln = normalize(pel_w2l * s.face_n);
            pel_t = s.tbn_t;
            pel_b = s.tbn_b;
        }
        else if (s.has_derivs)
        {
            pelican_tangent_frame(s.face_n, s.dpx, s.dpy, s.dux, s.duy, pel_t, pel_b);
        }
        else
        {
            pel_t = s.tbn_t;
            pel_b = s.tbn_b;
        }
        float pel_ao = (!s.has_synth_pbr && s.has_orm) ? s.orm.r : 1.0;
        vec3 pel_multi = s.is_secondary
            ? vec3(clamp(s.b2_mask, 0.0, 1.0), any(greaterThan(s.emission, vec3(0.01))) ? 1.0 : 0.0, 1.0)
            : s.b2.rgb;
        pelican_pbr_eval(s.sc_prof, s.has_local, pel_lp, pel_ln, pel_l2w,
            s.face_n, pel_t, pel_b, s.uv, abs(s.dux) + abs(s.duy), s.px,
            s.raw_diffuse, pel_multi, pel_ao, s.emission, s.quality,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90);
        return true;
    }
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_SCORPION)
    {
        mat3 sc_R = mat3(1.0);
        vec3 p_obj = s.world_pos;
        vec3 ng_obj = s.face_n;
        if (s.has_local_geo)
        {
            sc_R = mat3(s.to_world);
            p_obj = s.local_pos;
            ng_obj = s.local_geo_n;
        }
        else if (s.has_local)
        {
            sc_R = mat3(s.to_world);
            float s2 = max(dot(sc_R[0], sc_R[0]), 1.0e-10);
            mat3 inv_R = transpose(sc_R) * (1.0 / s2);
            p_obj = inv_R * (s.world_pos - s.to_world[3]);
            ng_obj = normalize(inv_R * s.face_n);
        }
        vec3 sc_T, sc_B, sc_n_in;
        float sc_bevel;
        if (s.has_derivs)
        {
            scorpion_tangent_basis(s.face_n, s.dpx, s.dpy, s.dux, s.duy, sc_T, sc_B);
            sc_bevel = scorpion_edge_bevel(s.dpx, s.dpy, s.dnx, s.dny, s.face_n, s.flat_n);
            sc_n_in = s.face_n;
        }
        else
        {
            sc_T = s.tbn_t;
            sc_B = s.tbn_b;
            sc_bevel = scorpion_edge_bevel(vec3(0.0), vec3(0.0), vec3(0.0), vec3(0.0), s.shaded_n, s.face_n);
            sc_n_in = s.shaded_n;
        }
        vec3 sc_b0 = s.is_secondary ? clamp(s.b0.rgb, vec3(0.0), vec3(1.0)) : s.b0.rgb;
        vec3 sc_b2 = s.is_secondary
            ? vec3(clamp(s.b2_mask, 0.0, 1.0), max(s.ill_rgb.r, max(s.ill_rgb.g, s.ill_rgb.b)), 0.0)
            : s.b2.rgb;
        scorpion_pbr_eval(s.quality, s.sc_prof, s.has_local, p_obj, ng_obj, sc_R,
            sc_n_in, sc_T, sc_B, s.uv, sc_b0, sc_b2, s.emission, sc_bevel,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90);
        return true;
    }
#endif
#ifdef SCENERY_DISPATCH_HAS_VEHICLE_GHOST
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_GHOST)
    {
        vec3 gh_T, gh_B;
        if (s.has_derivs)
        {
            ghost_tangent_basis(s.face_n, s.dpx, s.dpy, s.dux, s.duy, gh_T, gh_B);
        }
        else
        {
            gh_T = s.tbn_t;
            gh_B = s.tbn_b;
        }
        vec3 gh_b0 = s.is_secondary ? clamp(s.b0.rgb, vec3(0.0), vec3(1.0)) : s.b0.rgb;
        vec3 gh_b2 = s.is_secondary
            ? vec3(clamp(s.b2_mask, 0.0, 1.0), max(s.ill_rgb.r, max(s.ill_rgb.g, s.ill_rgb.b)), 0.0)
            : s.b2.rgb;
        // Vehicle-relative underside only. Without a local frame use the R7 baseline.
        float gh_z = 1.0;
        if (s.has_local_geo)
            gh_z = s.local_geo_n.z;
        else if (s.has_local)
            gh_z = dot(s.face_n, s.to_world[2]) * inversesqrt(max(dot(s.to_world[2], s.to_world[2]), 1.0e-10));
        ghost_pbr_eval(s.quality, s.sc_prof, gh_z, s.uv, s.dux, s.duy, gh_b0, gh_b2, s.emission,
            s.face_n, s.shaded_n, s.view_dir, gh_T, gh_B,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90);
        return true;
    }
#endif
#ifdef SCENERY_DISPATCH_HAS_VEHICLE_BANSHEE
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_BANSHEE)
    {
        mat3 bn_l2w = mat3(1.0);
        vec3 bn_lp = s.world_pos;
        if (s.has_local_geo)
        {
            bn_l2w = mat3(s.to_world);
            bn_lp = s.local_pos;
        }
        else if (s.has_local)
        {
            bn_l2w = mat3(s.to_world);
            bn_lp = scenery_dispatch_world_to_local(s.to_world, s.world_pos);
        }
        vec3 bn_T, bn_B;
        float bn_bevel;
        if (s.has_derivs)
        {
            banshee_tangent_basis(s.face_n, s.dpx, s.dpy, s.dux, s.duy, bn_T, bn_B);
            bn_bevel = banshee_edge_bevel(s.dpx, s.dpy, s.dnx, s.dny, s.face_n, s.flat_n);
        }
        else
        {
            bn_T = s.tbn_t;
            bn_B = s.tbn_b;
            bn_bevel = banshee_edge_bevel(vec3(0.0), vec3(0.0), vec3(0.0), vec3(0.0), s.shaded_n, s.face_n);
        }
        vec3 bn_b0 = s.is_secondary ? clamp(s.b0.rgb, vec3(0.0), vec3(1.0)) : s.b0.rgb;
        vec3 bn_b2 = s.is_secondary
            ? vec3(clamp(s.b2_mask, 0.0, 1.0), max(s.ill_rgb.r, max(s.ill_rgb.g, s.ill_rgb.b)), 0.0)
            : s.b2.rgb;
        banshee_pbr_eval_ex(s.quality, s.sc_prof, s.has_local, bn_lp, bn_l2w,
            s.uv, s.dux, s.duy, bn_b0, bn_b2, s.emission,
            s.face_n, s.shaded_n, s.view_dir, bn_T, bn_B, bn_bevel,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90);
        return true;
    }
#endif
#ifdef SCENERY_DISPATCH_HAS_VEHICLE_WRAITH
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_WRAITH)
    {
        vec3 wr_T, wr_B;
        if (s.has_derivs)
        {
            wraith_tangent_basis(s.face_n, s.dpx, s.dpy, s.dux, s.duy, wr_T, wr_B);
        }
        else
        {
            wr_T = s.tbn_t;
            wr_B = s.tbn_b;
        }
        vec3 wr_b0 = s.is_secondary ? clamp(s.b0.rgb, vec3(0.0), vec3(1.0)) : s.b0.rgb;
        vec3 wr_b2 = s.is_secondary
            ? vec3(clamp(s.b2_mask, 0.0, 1.0), max(s.ill_rgb.r, max(s.ill_rgb.g, s.ill_rgb.b)), 0.0)
            : s.b2.rgb;
        wraith_pbr_eval(s.quality, s.sc_prof, s.uv, s.dux, s.duy, wr_b0, wr_b2, s.emission,
            s.face_n, s.shaded_n, s.view_dir, wr_T, wr_B,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90);
        return true;
    }
#endif
#ifdef SCENERY_DISPATCH_HAS_VEHICLE_SHADE
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_SHADE)
    {
        mat3 sh_l2w = mat3(1.0);
        vec3 sh_lp = s.world_pos;
        if (s.has_local_geo)
        {
            sh_l2w = mat3(s.to_world);
            sh_lp = s.local_pos;
        }
        else if (s.has_local)
        {
            sh_l2w = mat3(s.to_world);
            sh_lp = scenery_dispatch_world_to_local(s.to_world, s.world_pos);
        }
        vec3 sh_T, sh_B;
        float sh_bevel;
        if (s.has_derivs)
        {
            shade_tangent_basis(s.face_n, s.dpx, s.dpy, s.dux, s.duy, sh_T, sh_B);
            sh_bevel = shade_edge_bevel(s.dpx, s.dpy, s.dnx, s.dny, s.face_n, s.flat_n);
        }
        else
        {
            sh_T = s.tbn_t;
            sh_B = s.tbn_b;
            sh_bevel = shade_edge_bevel(vec3(0.0), vec3(0.0), vec3(0.0), vec3(0.0), s.shaded_n, s.face_n);
        }
        vec3 sh_b0 = s.is_secondary ? clamp(s.b0.rgb, vec3(0.0), vec3(1.0)) : s.b0.rgb;
        vec3 sh_b2 = s.is_secondary
            ? vec3(clamp(s.b2_mask, 0.0, 1.0), max(s.ill_rgb.r, max(s.ill_rgb.g, s.ill_rgb.b)), 0.0)
            : s.b2.rgb;
        shade_pbr_eval(s.quality, s.sc_prof, s.has_local, sh_lp, sh_l2w,
            s.face_n, s.shaded_n, s.view_dir, sh_T, sh_B, s.uv,
            sh_b0, sh_b2, s.emission, sh_bevel,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90);
        return true;
    }
#endif
#ifdef SCENERY_DISPATCH_HAS_PROPS_COV
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_COV_SCENERY)
    {
        vec3 grad_u, grad_v;
        float cov_bevel;
        if (s.has_derivs)
        {
            cov_tangent_grads(s.face_n, s.dpx, s.dpy, s.dux, s.duy, grad_u, grad_v);
            cov_bevel = cov_edge_bevel(s.dpx, s.dpy, s.dnx, s.dny, s.face_n, s.flat_n);
        }
        else
        {
            grad_u = s.tbn_t;
            grad_v = s.tbn_b;
            cov_bevel = cov_edge_bevel(vec3(0.0), vec3(0.0), vec3(0.0), vec3(0.0), s.shaded_n, s.face_n);
        }
        vec3 obj_p = s.has_local_geo
            ? s.local_pos
            : (s.has_local ? cov_world_to_local(s.to_world, s.world_pos) : s.world_pos);
        cov_scenery_pbr_eval_ex(s.quality, s.sc_prof, s.world_pos, obj_p, s.has_local || s.has_local_geo,
            s.uv, s.dux, s.duy, s.raw_diffuse, s.emission,
            s.face_n, s.shaded_n, s.eye_pos, grad_u, grad_v, s.px, cov_bevel,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90);
        return true;
    }
    if (s.sc_fam == PT_MAT_SCENERY_FAMILY_PICKUPS)
    {
        vec3 grad_u, grad_v;
        if (s.has_derivs)
        {
            cov_tangent_grads(s.face_n, s.dpx, s.dpy, s.dux, s.duy, grad_u, grad_v);
        }
        else
        {
            grad_u = s.tbn_t;
            grad_v = s.tbn_b;
        }
        vec3 obj_p = s.has_local_geo ? s.local_pos
            : (s.has_local ? cov_world_to_local(s.to_world, s.world_pos) : s.world_pos);
        pickups_pbr_eval(s.quality, s.sc_prof, s.world_pos, obj_p, s.has_local,
            s.uv, s.dux, s.duy, s.raw_diffuse, s.emission,
            s.face_n, s.shaded_n, s.eye_pos, grad_u, grad_v, s.px,
            o.diffuse, o.emission, o.normal, o.roughness, o.f0, o.f90);
        return true;
    }
#endif

    return false;
}

#endif // SCENERY_DISPATCH_GLSL
#endif // !SCENERY_DISPATCH_IDS_ONLY
