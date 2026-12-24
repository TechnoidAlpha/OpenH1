/*
RT_HANDOFF_MANIFEST.H

Data-driven runtime manifest ABI & loader for compiled Astra asset handoffs
(.h1h binary format, magic "H1HM", emitted by tools/compile_handoff.py).

Format Version 2 (with 100% v1 binary backward compatibility):
  - (folded_model_tag, variant) identity so Campaign / Multiplayer / Menu /
    First-Person variants coexist without overwriting one another.
  - Explicit quality_policy (DISTANCE_TIERED / FIXED_NEAR / FIXED_COMPACT)
    with a dedicated compact_tier record (never overloading Mid).
  - Explicit revisioned recipe providers (recipe_kind + recipe_version) and
    NO_GENERIC_BEVEL guard for authored replacements.
  - Lossless external geometry/atlas.json charts keyed by (part_id, chart_id)
    supporting MIN_MAX_P (Pistol R42), SIGNED_UV512 (Sniper R9), and
    PROVIDER_DEFINED (Chief R15) layouts with explicit gutters.
  - Per-part retail fingerprints (vertex/tri counts, canonical UV SHA-256,
    protected face count + canonical selection CRC-32).
  - Rigid batch descriptors (part_id, node_index, node_name_hash, rigid_flag,
    tri_count, scale_hint).
  - Declarative optic / attachment / display-hook descriptors.
  - Optional versioned surface-correspondence stream flags.

All binary .h1h structs are little-endian fixed-size PODs with explicit padding
and compile-time _Static_assert checks guaranteeing byte-for-byte ABI parity
between Python struct.pack and C11 across Linux, Android, macOS, and Windows.
*/

#ifndef __HALO_VULKAN_RT_HANDOFF_MANIFEST_H
#define __HALO_VULKAN_RT_HANDOFF_MANIFEST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- Binary format magic, version & fixed limits ---------- */

#define RT_HANDOFF_MAGIC_0             'H'
#define RT_HANDOFF_MAGIC_1             '1'
#define RT_HANDOFF_MAGIC_2             'H'
#define RT_HANDOFF_MAGIC_3             'M'
#define RT_HANDOFF_FORMAT_VERSION_V1   1u
#define RT_HANDOFF_FORMAT_VERSION      2u
#define RT_HANDOFF_LOD_TIERS           4u /* 0=Near, 1=Mid, 2=Crowd, 3=Far */

/* Asset categories */
enum
{
	RT_HANDOFF_CAT_OTHER       = 0u,
	RT_HANDOFF_CAT_ACTOR       = 1u,
	RT_HANDOFF_CAT_VEHICLE     = 2u,
	RT_HANDOFF_CAT_WEAPON      = 3u,
	RT_HANDOFF_CAT_SCENERY     = 4u,
	RT_HANDOFF_CAT_ENVIRONMENT = 5u
};

/* Model variant identity (paired with folded tag_path as the registry key) */
enum
{
	RT_HANDOFF_VARIANT_ANY          = 0u,
	RT_HANDOFF_VARIANT_CAMPAIGN     = 1u,
	RT_HANDOFF_VARIANT_MULTIPLAYER  = 2u,
	RT_HANDOFF_VARIANT_MENU         = 3u,
	RT_HANDOFF_VARIANT_FIRST_PERSON = 4u
};

/* Quality selection policy (separates fixed weapon quality from distance-tiered LODs) */
enum
{
	RT_HANDOFF_QUALITY_DISTANCE_TIERED = 0u, /* 3P actors/vehicles: Near / Mid / Crowd / Far */
	RT_HANDOFF_QUALITY_FIXED_NEAR      = 1u, /* Held FP weapons: fixed Near (compact_tier optional) */
	RT_HANDOFF_QUALITY_FIXED_COMPACT   = 2u  /* Held FP weapons: fixed Compact (uses compact_tier, never Mid) */
};

/* Selected tier constants */
enum
{
	RT_HANDOFF_TIER_NEAR    = 0u,
	RT_HANDOFF_TIER_MID     = 1u,
	RT_HANDOFF_TIER_CROWD   = 2u,
	RT_HANDOFF_TIER_FAR     = 3u,
	RT_HANDOFF_TIER_COMPACT = 4u
};

/* Explicit revisioned recipe provider IDs (0..20 match RT_RECIPE_* in rt_mesh_refine.h;
 * 21+ are distinct authored study providers that NEVER invoke legacy generic beveling). */
enum
{
	RT_HANDOFF_RECIPE_NONE               = 0u,
	RT_HANDOFF_RECIPE_CHIEF_R15          = 1u,
	RT_HANDOFF_RECIPE_MARINE_ARMORED     = 2u,
	RT_HANDOFF_RECIPE_MARINE_FIELD       = 3u,
	RT_HANDOFF_RECIPE_CREWMAN            = 4u,
	RT_HANDOFF_RECIPE_PILOT_R4           = 5u,
	RT_HANDOFF_RECIPE_JACKAL_R4          = 6u,
	RT_HANDOFF_RECIPE_WARTHOG_R8         = 7u,
	RT_HANDOFF_RECIPE_PELICAN_R6         = 8u,
	RT_HANDOFF_RECIPE_FP_SNIPER_LEGACY   = 9u,
	RT_HANDOFF_RECIPE_FP_PLASMA_RIFLE    = 10u,
	RT_HANDOFF_RECIPE_FP_PLASMA_PISTOL   = 11u,
	RT_HANDOFF_RECIPE_FP_NEEDLER         = 12u,
	RT_HANDOFF_RECIPE_FP_ASSAULT_RIFLE   = 13u,
	RT_HANDOFF_RECIPE_FP_PISTOL_LEGACY   = 14u,
	RT_HANDOFF_RECIPE_FP_SHOTGUN         = 15u,
	RT_HANDOFF_RECIPE_FP_ROCKET_LAUNCHER = 16u,
	RT_HANDOFF_RECIPE_FP_CYBORG_HANDS    = 17u,
	RT_HANDOFF_RECIPE_GENERIC_PN         = 18u,
	RT_HANDOFF_RECIPE_GENERIC_BEVEL      = 19u,
	RT_HANDOFF_RECIPE_GENERIC_RELIEF     = 20u,
	RT_HANDOFF_RECIPE_PISTOL_R42         = 21u, /* Revision 42 authored Pistol study provider */
	RT_HANDOFF_RECIPE_SNIPER_R9          = 22u, /* Revision 9 authored Sniper study provider */
	RT_HANDOFF_RECIPE_GHOST_R7           = 23u, /* Revision 7 dedicated Ghost host provider */
	RT_HANDOFF_RECIPE_ELITE_R1           = 24u, /* Revision 1 Covenant Elite Near host provider */
	RT_HANDOFF_RECIPE_GRUNT_R1           = 25u  /* Revision 1 Covenant Grunt Near host provider */
};

/* Asset flags */
#define RT_HANDOFF_ASSET_CAMPAIGN_ONLY       (1u << 0u)
#define RT_HANDOFF_ASSET_REQUIRES_SKINNED    (1u << 1u)
#define RT_HANDOFF_ASSET_FAR_ENABLED         (1u << 2u)
#define RT_HANDOFF_ASSET_FALLBACK_CROWD      (1u << 3u)
#define RT_HANDOFF_ASSET_NO_GENERIC_BEVEL    (1u << 4u)
#define RT_HANDOFF_ASSET_RIGID_SPLIT_ALLOWED (1u << 5u)
#define RT_HANDOFF_ASSET_MP_CHANGE_COLOR     (1u << 6u)
#define RT_HANDOFF_ASSET_PROVIDER_LAYOUT     (1u << 7u)
#define RT_HANDOFF_ASSET_ROUTE_DEDICATED     (1u << 8u) /* Manifest expects dedicated native host recipe */
#define RT_HANDOFF_ASSET_ROUTE_GENERIC       (1u << 9u) /* Manifest intentionally routes to generic PN/bevel/relief */

/* Integration gate flags (docs/asset-handoff-spec.md Section 1) */
#define RT_HANDOFF_GATE_MATERIALS                (1u << 0u)
#define RT_HANDOFF_GATE_BAKE_TEXTURES            (1u << 1u)
#define RT_HANDOFF_GATE_GEOMETRY_REFINEMENT      (1u << 2u)
#define RT_HANDOFF_GATE_TRANSMISSIVE_ATTACHMENTS (1u << 3u)
#define RT_HANDOFF_GATE_DYNAMIC_EMITTERS         (1u << 4u)
#define RT_HANDOFF_GATE_LOD_TIERS                (1u << 5u)
#define RT_HANDOFF_GATE_IN_GAME_VERIFICATION     (1u << 6u)

/* LOD tier flags */
#define RT_HANDOFF_LOD_ENABLED     (1u << 0u)
#define RT_HANDOFF_LOD_HAS_UV_HASH (1u << 1u)
#define RT_HANDOFF_LOD_TEST_ONLY   (1u << 2u)

/* Bake specification flags & channel packing modes */
#define RT_HANDOFF_BAKE_ENABLED      (1u << 0u)
#define RT_HANDOFF_BAKE_TOKSVIG_MIPS (1u << 1u)
#define RT_HANDOFF_BAKE_EDGE_MASK    (1u << 2u)
#define RT_HANDOFF_BAKE_SKIN_SSS     (1u << 3u)

enum
{
	RT_HANDOFF_PACK_NONE         = 0u,
	RT_HANDOFF_PACK_TRACK4_STD   = 1u, /* RGBA16F tangent normal+height/sd, RGBA8 ORM+mask */
	RT_HANDOFF_PACK_CHIEF_ATLAS  = 2u, /* 512x512 atlas + 20-cell gutter + ORM/crest */
	RT_HANDOFF_PACK_HUMAN_SSS    = 3u, /* Track 4 human normal + ORM + continuous skin SSS mask */
	RT_HANDOFF_PACK_WEAPON_ATLAS = 4u  /* Track 4 weapon normal/height + ORM/albedo-mul */
};

/* Atlas coordinate encoding modes (v2) */
enum
{
	RT_HANDOFF_ATLAS_COORD_NONE             = 0u,
	RT_HANDOFF_ATLAS_COORD_MIN_MAX_P        = 1u, /* Pistol R42: min_p/max_p per (part, chart) */
	RT_HANDOFF_ATLAS_COORD_SIGNED_UV512     = 2u, /* Sniper R9: signed min_uv512/max_uv512 per (part, zone) */
	RT_HANDOFF_ATLAS_COORD_PROVIDER_DEFINED = 3u  /* Chief R15: provider-defined chart/contour layout */
};

/* Atlas chart flags (v2) */
#define RT_HANDOFF_CHART_TOP_LEFT_ORIGIN   (1u << 0u)
#define RT_HANDOFF_CHART_NEGATIVE_U_GRID   (1u << 1u) /* Sniper R9 negative-U 4x4 grid local decode */
#define RT_HANDOFF_CHART_ZONE35_RIGHT_HALF (1u << 2u) /* Sniper R9 zone 35 right half of material 8 */
#define RT_HANDOFF_CHART_POSITIVE_BRANCH   (1u << 3u) /* Sniper R9 zones 32-34 positive scope/face/wheel */
#define RT_HANDOFF_CHART_OPTIC_INSERT      (1u << 4u) /* Pistol R42 black charts 30/31 optical inserts */
#define RT_HANDOFF_CHART_SHARED_CHART_ID   (1u << 5u) /* chart_id reused across parts; key by (part_id, chart_id) */

/* Optional versioned surface-correspondence stream flags (v2, Astra refinement #1) */
#define RT_HANDOFF_CORR_NONE               0u
#define RT_HANDOFF_CORR_PER_CORNER_BARY    (1u << 0u) /* source_tri + 3 corner barycentrics per output triangle */
#define RT_HANDOFF_CORR_FEATURE_LOCAL_UV   (1u << 1u) /* stable feature_id + local coordinates for generated pieces */
#define RT_HANDOFF_CORR_SPANNING_MARKED    (1u << 2u) /* triangles spanning source faces explicitly marked invalid */

/* Per-part retail fingerprint flags (v2) */
#define RT_HANDOFF_RPART_HAS_UV_SHA256     (1u << 0u)
#define RT_HANDOFF_RPART_HAS_SOURCE_SHA256 (1u << 1u)
#define RT_HANDOFF_RPART_HAS_PROTECTED_CRC (1u << 2u)
#define RT_HANDOFF_RPART_HAS_SHADER_TAG    (1u << 3u)

/* Retail fingerprint verification status codes */
enum
{
	RT_HANDOFF_VERIFY_OK                       = 0,
	RT_HANDOFF_VERIFY_INVALID_ARG              = 1,
	RT_HANDOFF_VERIFY_VERTEX_COUNT_MISMATCH    = 2,
	RT_HANDOFF_VERIFY_TRI_COUNT_MISMATCH       = 3,
	RT_HANDOFF_VERIFY_UV_SHA256_MISMATCH       = 4,
	RT_HANDOFF_VERIFY_PROTECTED_COUNT_MISMATCH = 5,
	RT_HANDOFF_VERIFY_PROTECTED_CRC_MISMATCH   = 6
};

/* Rigid batch flags (v2) */
#define RT_HANDOFF_BATCH_RIGID          (1u << 0u) /* 100% single-bone rigid batch */
#define RT_HANDOFF_BATCH_HAS_SCALE      (1u << 1u) /* non-unit node scale hint (e.g. Pistol slide 1.15x) */
#define RT_HANDOFF_BATCH_TIER_COMPACT   (1u << 2u) /* batch describes Compact tier instead of Near tier */
#define RT_HANDOFF_BATCH_OPTIONAL_SPLIT (1u << 3u) /* optional rigid-split candidate (Chief head/spine1 A/B) */

/* Declarative optic / attachment / display-hook kinds & flags (v2) */
enum
{
	RT_HANDOFF_OPTIC_NONE                   = 0u,
	RT_HANDOFF_OPTIC_TWO_INTERFACE_INSERT   = 1u, /* Pistol R42: amber rear + red front inserts */
	RT_HANDOFF_OPTIC_ANALYTICAL_SIDE_WINDOW = 2u, /* Sniper R9: sealed analytical crowned side window */
	RT_HANDOFF_OPTIC_LIVE_GAUGE             = 3u, /* Sniper R9: live ammo/witness gauge behind window */
	RT_HANDOFF_OPTIC_LIVE_WAVEFORM_HOOK     = 4u, /* Sniper R9: separately drawn live rear display */
	RT_HANDOFF_OPTIC_TRANSMISSIVE_VISOR     = 5u  /* Rigid transmissive glass visor pane (Pilot R4) */
};

#define RT_HANDOFF_OPTIC_HOOK_TWO_INTERFACE     (1u << 0u)
#define RT_HANDOFF_OPTIC_HOOK_SEALED_ANALYTICAL (1u << 1u)
#define RT_HANDOFF_OPTIC_HOOK_LIVE_GAME_STATE   (1u << 2u)
#define RT_HANDOFF_OPTIC_HOOK_SEPARATE_DRAW     (1u << 3u)
#define RT_HANDOFF_OPTIC_HOOK_HAS_ABSORPTION    (1u << 4u)
#define RT_HANDOFF_OPTIC_HOOK_EMBEDDED_CHARTS   (1u << 5u)

/* Material override flags */
#define RT_HANDOFF_MAT_HAS_ALBEDO_TINT       (1u << 0u)
#define RT_HANDOFF_MAT_HAS_ROUGHNESS         (1u << 1u)
#define RT_HANDOFF_MAT_HAS_METALNESS         (1u << 2u)
#define RT_HANDOFF_MAT_HAS_F0                (1u << 3u)
#define RT_HANDOFF_MAT_HAS_COAT              (1u << 4u)
#define RT_HANDOFF_MAT_HAS_SHEEN             (1u << 5u)
#define RT_HANDOFF_MAT_HAS_IOR               (1u << 6u)
#define RT_HANDOFF_MAT_HAS_TRANSMISSION      (1u << 7u)
#define RT_HANDOFF_MAT_HAS_SSS               (1u << 8u)
#define RT_HANDOFF_MAT_HAS_EMISSION          (1u << 9u)
#define RT_HANDOFF_MAT_TWO_SIDED             (1u << 10u)
#define RT_HANDOFF_MAT_FOLIAGE               (1u << 11u)
#define RT_HANDOFF_MAT_ALPHA_TESTED          (1u << 12u)
#define RT_HANDOFF_MAT_GLASS_DIELECTRIC      (1u << 13u)
#define RT_HANDOFF_MAT_IS_CONDUCTOR          (1u << 14u)
#define RT_HANDOFF_MAT_DISABLE_LEGACY_RELIEF (1u << 15u)
#define RT_HANDOFF_MAT_CAMPAIGN_ONLY         (1u << 16u)
#define RT_HANDOFF_MAT_ZONE_ONLY             (1u << 17u)
#define RT_HANDOFF_MAT_HAS_GRAZING_RGB       (1u << 18u)
#define RT_HANDOFF_MAT_HAS_UV_GUTTER         (1u << 19u)

/* Emitter shapes (docs/asset-handoff-spec.md Section 5) */
enum
{
	RT_HANDOFF_EMITTER_POINT     = 0u,
	RT_HANDOFF_EMITTER_DISK      = 1u,
	RT_HANDOFF_EMITTER_RECTANGLE = 2u,
	RT_HANDOFF_EMITTER_CAPSULE   = 3u
};

/* Attachment flags */
#define RT_HANDOFF_ATTACH_RIGID        (1u << 0u)
#define RT_HANDOFF_ATTACH_TRANSMISSIVE (1u << 1u)
#define RT_HANDOFF_ATTACH_HAS_XFORM    (1u << 2u)

#define RT_HANDOFF_UNASSIGNED_U32      0xFFFFFFFFu

/* ---------- Fixed-size little-endian binary POD structs ---------- */

/* Exact v1 64-byte header (preserved for 100% v1 .h1h backward compatibility) */
struct rt_handoff_file_header_v1
{
	uint8_t  magic[4];
	uint32_t version;
	uint32_t header_bytes;
	uint32_t total_bytes;
	uint32_t flags;
	uint32_t asset_count;
	uint32_t material_count;
	uint32_t emitter_count;
	uint32_t attachment_count;
	uint32_t uv_rect_count;
	uint32_t asset_offset;
	uint32_t material_offset;
	uint32_t emitter_offset;
	uint32_t attachment_offset;
	uint32_t uv_rect_offset;
	uint32_t content_crc32;
};

/* v2 128-byte header (bytes 0..63 identical to v1 header; bytes 64..127 v2 sections) */
struct rt_handoff_file_header
{
	uint8_t  magic[4];
	uint32_t version;
	uint32_t header_bytes;
	uint32_t total_bytes;
	uint32_t flags;
	uint32_t asset_count;
	uint32_t material_count;
	uint32_t emitter_count;
	uint32_t attachment_count;
	uint32_t uv_rect_count;
	uint32_t asset_offset;
	uint32_t material_offset;
	uint32_t emitter_offset;
	uint32_t attachment_offset;
	uint32_t uv_rect_offset;
	uint32_t content_crc32;
	/* v2 extension fields (offset 64..127) */
	uint32_t atlas_chart_count;
	uint32_t retail_part_count;
	uint32_t rigid_batch_count;
	uint32_t optic_count;
	uint32_t atlas_chart_offset;
	uint32_t retail_part_offset;
	uint32_t rigid_batch_offset;
	uint32_t optic_offset;
	uint32_t asset_record_bytes;
	uint32_t schema_features;
	uint32_t reserved_v2[6];
};

struct rt_handoff_lod_tier
{
	uint32_t flags;
	uint32_t target_tris;
	uint32_t target_verts;
	uint32_t stock_min_tris;
	uint32_t pn_subdiv_mode;
	uint32_t pn_max_tris;
	float    max_error_wu;
	float    min_area_ratio;
	float    crease_angle_deg;
	float    param_waist;
	float    param_collar;
	float    param_joint;
	float    param_crown;
	float    param_intakes;
	uint32_t reserved[2];
	uint8_t  source_uv_sha256[32];
};

struct rt_handoff_bake_spec
{
	uint32_t flags;
	uint32_t target_width;
	uint32_t target_height;
	uint32_t study_width;
	uint32_t study_height;
	uint32_t atlas_width;
	uint32_t atlas_height;
	uint32_t channel_packing;
	float    physical_detail_scale;
	float    retail_uv_scale[2];
	uint32_t gutter_band_count;
	uint32_t reserved[4];
};

/* Exact v1 960-byte asset record layout (used when upcasting v1 .h1h files) */
struct rt_handoff_asset_record_v1
{
	char     asset_id[64];
	char     tag_path[128];
	char     shader_prefix[96];
	char     shader_prefix_alt[96];
	char     env_toggle[48];
	char     revision[16];
	uint32_t category;
	uint32_t recipe_kind;
	uint32_t flags;
	uint32_t gates_mask;
	uint32_t scenery_family;
	uint32_t feature_essential_count;
	uint32_t feature_desirable_count;
	uint32_t feature_optional_count;
	uint32_t material_first;
	uint32_t material_count;
	uint32_t emitter_first;
	uint32_t emitter_count;
	uint32_t attachment_first;
	uint32_t attachment_count;
	uint32_t uv_rect_first;
	uint32_t uv_rect_count;
	struct rt_handoff_bake_spec bake;
	struct rt_handoff_lod_tier  lods[RT_HANDOFF_LOD_TIERS];
};

/* v2 1152-byte asset record (bytes 0..959 identical to v1; bytes 960..1151 v2 contract) */
struct rt_handoff_asset_record
{
	char     asset_id[64];
	char     tag_path[128];
	char     shader_prefix[96];
	char     shader_prefix_alt[96];
	char     env_toggle[48];
	char     revision[16];
	uint32_t category;
	uint32_t recipe_kind;
	uint32_t flags;
	uint32_t gates_mask;
	uint32_t scenery_family;
	uint32_t feature_essential_count;
	uint32_t feature_desirable_count;
	uint32_t feature_optional_count;
	uint32_t material_first;
	uint32_t material_count;
	uint32_t emitter_first;
	uint32_t emitter_count;
	uint32_t attachment_first;
	uint32_t attachment_count;
	uint32_t uv_rect_first;
	uint32_t uv_rect_count;
	struct rt_handoff_bake_spec bake;
	struct rt_handoff_lod_tier  lods[RT_HANDOFF_LOD_TIERS];
	/* v2 identity, quality policy, revisioned provider, atlas & section slices (offset 960..1055) */
	uint32_t variant;
	uint32_t quality_policy;
	uint32_t selected_tier;
	uint32_t recipe_version;
	uint32_t atlas_crc;
	uint32_t atlas_width;
	uint32_t atlas_height;
	uint32_t atlas_gutter_px;
	uint32_t atlas_coord_mode;
	uint32_t correspondence_flags;
	uint32_t correspondence_version;
	uint32_t atlas_chart_first;
	uint32_t atlas_chart_count;
	uint32_t retail_part_first;
	uint32_t retail_part_count;
	uint32_t rigid_batch_first;
	uint32_t rigid_batch_count;
	uint32_t optic_first;
	uint32_t optic_count;
	uint32_t reserved_v2[5];
	/* Explicit fixed Compact quality tier (offset 1056..1151, NEVER stuffed into lods[1]/Mid) */
	struct rt_handoff_lod_tier  compact_tier;
};

struct rt_handoff_material_record
{
	char     shader_tag[128];
	char     zone_name[48];
	uint32_t asset_index;
	uint32_t flags;
	uint32_t profile_id;
	uint32_t study_zone_id;
	float    albedo_tint[3];
	float    raw_diffuse_weight;
	float    roughness_min;
	float    roughness_max;
	float    metalness_min;
	float    metalness_max;
	float    f0_rgb[3];
	float    grazing_rgb[3];
	float    coat;
	float    sheen;
	float    ior;
	float    transmission_share;
	float    sss_blend;
	float    sss_diffusion_mm[3];
	float    emission_rgb[3];
	float    uv_gutter_center[2];
	float    reserved[5];
};

struct rt_handoff_emitter_record
{
	char     bone_name[40];
	uint32_t asset_index;
	uint32_t shape;
	uint32_t flags;
	float    center[3];
	float    long_axis[3];
	float    emission_normal[3];
	float    half_length;
	float    half_width;
	float    radius;
	float    hull_clearance;
	float    reach;
	float    inner_cone_cos;
	float    outer_cone_cos;
	float    power_rgb[3];
};

struct rt_handoff_attachment_record
{
	char     name[32];
	char     bone_name[40];
	uint32_t asset_index;
	uint32_t flags;
	uint32_t tri_budget[RT_HANDOFF_LOD_TIERS];
	float    transform_rows[12];
	float    ior;
	float    roughness;
	float    tint_rgb[3];
	uint32_t reserved[7];
};

struct rt_handoff_uv_rect_record
{
	char     zone_name[32];
	uint32_t asset_index;
	uint32_t priority;
	uint32_t chart_id;
	uint32_t study_zone_id;
	float    u_min;
	float    v_min;
	float    u_max;
	float    v_max;
};

/* v2 external atlas.json chart record keyed by (part_id, chart_id) */
struct rt_handoff_atlas_chart_record
{
	char     zone_name[32];
	char     bone_name[32];
	uint32_t asset_index;
	uint32_t part_id;
	uint32_t chart_id;
	uint32_t material_idx;
	uint32_t coord_mode;
	uint32_t zone_id;
	uint32_t flags;
	uint32_t gutter_px;
	float    u0;
	float    v0;
	float    u1;
	float    v1;
	float    src_min[2];
	float    src_max[2];
	float    origin[2];
	float    scale[2];
	uint32_t reserved[4];
};

/* v2 per-part retail geometry fingerprint record */
struct rt_handoff_retail_part_record
{
	char     shader_tag[128];
	uint32_t asset_index;
	uint32_t part_id;
	uint32_t retail_lod;
	uint32_t vertex_count;
	uint32_t tri_count;
	uint32_t protected_face_count;
	uint32_t protected_face_crc;
	uint32_t flags;
	uint8_t  uv_sha256[32];
	uint8_t  source_sha256[32];
};

/* v2 rigid batch descriptor record */
struct rt_handoff_rigid_batch_record
{
	char     node_name[40];
	uint32_t asset_index;
	uint32_t part_id;
	uint32_t material_idx;
	uint32_t node_index;
	uint32_t node_name_hash;
	uint32_t rigid_flag;
	uint32_t vertex_count;
	uint32_t tri_count;
	float    scale_hint;
	uint32_t reserved[5];
};

/* v2 declarative optic / attachment / display-hook record */
struct rt_handoff_optic_record
{
	char     name[32];
	char     mount_node[40];
	uint32_t asset_index;
	uint32_t optic_kind;
	uint32_t mount_node_index;
	uint32_t part_id;
	uint32_t chart_id;
	uint32_t hook_flags;
	float    ior;
	float    roughness;
	float    f0;
	float    thickness;
	float    tint[3];
	float    absorption_rgb[3];
	uint32_t reserved[6];
};

/* ---------- Compile-time ABI parity assertions ---------- */

_Static_assert(sizeof(struct rt_handoff_file_header_v1) == 64u,
	"rt_handoff_file_header_v1 must be 64 bytes");
_Static_assert(sizeof(struct rt_handoff_file_header) == 128u,
	"rt_handoff_file_header must be 128 bytes");
_Static_assert(sizeof(struct rt_handoff_lod_tier) == 96u,
	"rt_handoff_lod_tier must be 96 bytes");
_Static_assert(sizeof(struct rt_handoff_bake_spec) == 64u,
	"rt_handoff_bake_spec must be 64 bytes");
_Static_assert(sizeof(struct rt_handoff_asset_record_v1) == 960u,
	"rt_handoff_asset_record_v1 must be 960 bytes");
_Static_assert(sizeof(struct rt_handoff_asset_record) == 1152u,
	"rt_handoff_asset_record must be 1152 bytes");
_Static_assert(sizeof(struct rt_handoff_material_record) == 320u,
	"rt_handoff_material_record must be 320 bytes");
_Static_assert(sizeof(struct rt_handoff_emitter_record) == 128u,
	"rt_handoff_emitter_record must be 128 bytes");
_Static_assert(sizeof(struct rt_handoff_attachment_record) == 192u,
	"rt_handoff_attachment_record must be 192 bytes");
_Static_assert(sizeof(struct rt_handoff_uv_rect_record) == 64u,
	"rt_handoff_uv_rect_record must be 64 bytes");
_Static_assert(sizeof(struct rt_handoff_atlas_chart_record) == 160u,
	"rt_handoff_atlas_chart_record must be 160 bytes");
_Static_assert(sizeof(struct rt_handoff_retail_part_record) == 224u,
	"rt_handoff_retail_part_record must be 224 bytes");
_Static_assert(sizeof(struct rt_handoff_rigid_batch_record) == 96u,
	"rt_handoff_rigid_batch_record must be 96 bytes");
_Static_assert(sizeof(struct rt_handoff_optic_record) == 160u,
	"rt_handoff_optic_record must be 160 bytes");

_Static_assert(offsetof(struct rt_handoff_file_header, content_crc32) == 60u,
	"rt_handoff_file_header.content_crc32 offset mismatch");
_Static_assert(offsetof(struct rt_handoff_file_header, atlas_chart_count) == 64u,
	"rt_handoff_file_header.atlas_chart_count offset mismatch");
_Static_assert(offsetof(struct rt_handoff_asset_record, bake) == 512u,
	"rt_handoff_asset_record.bake offset mismatch");
_Static_assert(offsetof(struct rt_handoff_asset_record, lods) == 576u,
	"rt_handoff_asset_record.lods offset mismatch");
_Static_assert(offsetof(struct rt_handoff_asset_record, variant) == 960u,
	"rt_handoff_asset_record.variant offset mismatch");
_Static_assert(offsetof(struct rt_handoff_asset_record, compact_tier) == 1056u,
	"rt_handoff_asset_record.compact_tier offset mismatch");
_Static_assert(offsetof(struct rt_handoff_lod_tier, source_uv_sha256) == 64u,
	"rt_handoff_lod_tier.source_uv_sha256 offset mismatch");
_Static_assert(offsetof(struct rt_handoff_material_record, albedo_tint) == 192u,
	"rt_handoff_material_record.albedo_tint offset mismatch");
_Static_assert(offsetof(struct rt_handoff_emitter_record, center) == 52u,
	"rt_handoff_emitter_record.center offset mismatch");
_Static_assert(offsetof(struct rt_handoff_emitter_record, power_rgb) == 116u,
	"rt_handoff_emitter_record.power_rgb offset mismatch");
_Static_assert(offsetof(struct rt_handoff_atlas_chart_record, u0) == 96u,
	"rt_handoff_atlas_chart_record.u0 offset mismatch");
_Static_assert(offsetof(struct rt_handoff_retail_part_record, uv_sha256) == 160u,
	"rt_handoff_retail_part_record.uv_sha256 offset mismatch");
_Static_assert(offsetof(struct rt_handoff_rigid_batch_record, scale_hint) == 72u,
	"rt_handoff_rigid_batch_record.scale_hint offset mismatch");
_Static_assert(offsetof(struct rt_handoff_optic_record, ior) == 96u,
	"rt_handoff_optic_record.ior offset mismatch");

/* ---------- Runtime manifest API ---------- */

/* Idempotent lazy initialization: registers compiled built-in assets and
 * scans HALO_HANDOFF_DIR (if set) for .h1h hot-override manifests. */
void rt_handoff_init(void);

/* Reset runtime registry, reload built-in table, and re-scan HALO_HANDOFF_DIR. */
void rt_handoff_reload(void);

/* Free all dynamically loaded .h1h manifest buffers and reset state. */
void rt_handoff_shutdown(void);

/* Reset runtime registry to an empty state (without loading built-ins or env dir).
 * Useful for deterministic unit tests exercising registration order. */
void rt_handoff_reset_empty(void);

/* Load and validate a single .h1h binary manifest file (supports both v1 and v2;
 * rejects version 0 or > 2 cleanly). Assets with matching (folded tag_path, variant)
 * override previous entries while distinct variants coexist. Returns number of
 * assets loaded, or -1 on validation/I/O error. */
int rt_handoff_load_file(const char *path);

/* Load and validate a single .h1h binary manifest from an in-memory buffer.
 * Returns number of assets loaded, or -1 on validation error. */
int rt_handoff_load_memory(const void *data, size_t size, const char *label);

/* Load all *.h1h files from dir_path in lexicographical filename order.
 * Returns number of files successfully loaded, or -1 if dir_path cannot open. */
int rt_handoff_load_dir(const char *dir_path);

/* Active asset queries (triggers lazy rt_handoff_init() automatically). */
uint32_t rt_handoff_asset_count(void);
const struct rt_handoff_asset_record *rt_handoff_asset_at(uint32_t index);
const struct rt_handoff_asset_record *rt_handoff_find_by_tag(const char *tag_path);
const struct rt_handoff_asset_record *rt_handoff_find_by_tag_variant(
	const char *tag_path,
	uint32_t variant);
const struct rt_handoff_asset_record *rt_handoff_find_by_id(const char *asset_id);
const struct rt_handoff_asset_record *rt_handoff_find_by_recipe(uint32_t recipe_kind);
const struct rt_handoff_asset_record *rt_handoff_find_by_recipe_variant(
	uint32_t recipe_kind,
	uint32_t variant);

/* Material override lookup by shader tag path (folded case-insensitive '/' match;
 * exact match beats '*' wildcard; skips RT_HANDOFF_MAT_ZONE_ONLY records and
 * respects variant / RT_HANDOFF_MAT_CAMPAIGN_ONLY). */
const struct rt_handoff_material_record *rt_handoff_find_material(
	const char *shader_tag,
	int is_campaign);
const struct rt_handoff_material_record *rt_handoff_find_material_variant(
	const char *shader_tag,
	uint32_t variant);

/* Zone-specific material lookup (e.g. "shell", "waist", "visor", "vest"). */
const struct rt_handoff_material_record *rt_handoff_find_material_zone(
	const char *asset_tag_path,
	const char *zone_name);
const struct rt_handoff_material_record *rt_handoff_find_material_zone_variant(
	const char *asset_tag_path,
	uint32_t variant,
	const char *zone_name);

/* Sub-record slice accessors for an active asset record. */
const struct rt_handoff_material_record *rt_handoff_asset_materials(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count);
const struct rt_handoff_emitter_record *rt_handoff_asset_emitters(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count);
const struct rt_handoff_attachment_record *rt_handoff_asset_attachments(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count);
const struct rt_handoff_uv_rect_record *rt_handoff_asset_uv_rects(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count);
const struct rt_handoff_atlas_chart_record *rt_handoff_asset_atlas_charts(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count);
const struct rt_handoff_atlas_chart_record *rt_handoff_find_atlas_chart(
	const struct rt_handoff_asset_record *asset,
	uint32_t part_id,
	uint32_t chart_id);
const struct rt_handoff_retail_part_record *rt_handoff_asset_retail_parts(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count);
const struct rt_handoff_retail_part_record *rt_handoff_find_retail_part(
	const struct rt_handoff_asset_record *asset,
	uint32_t part_id);
const struct rt_handoff_rigid_batch_record *rt_handoff_asset_rigid_batches(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count);
const struct rt_handoff_optic_record *rt_handoff_asset_optics(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count);

/* Quality policy tier selector: returns &asset->compact_tier for FIXED_COMPACT,
 * &asset->lods[0] for FIXED_NEAR, or &asset->lods[tier] for DISTANCE_TIERED. */
const struct rt_handoff_lod_tier *rt_handoff_select_lod_tier(
	const struct rt_handoff_asset_record *asset,
	uint32_t requested_distance_tier);

/* Provider registry check: returns 1 if (recipe_kind, recipe_version) has a
 * registered native provider, 0 if missing/unsupported (clean retail fallback). */
int rt_handoff_has_provider(uint32_t recipe_kind, uint32_t recipe_version);

/* Lossless atlas coordinate encode/decode helpers (MIN_MAX_P and SIGNED_UV512).
 * Returns 1 on success, 0 if chart/coord_mode is unsupported or degenerate. */
int rt_handoff_atlas_encode(
	const struct rt_handoff_asset_record *asset,
	const struct rt_handoff_atlas_chart_record *chart,
	float src_u,
	float src_v,
	float *out_bake_u,
	float *out_bake_v);
int rt_handoff_atlas_decode(
	const struct rt_handoff_asset_record *asset,
	const struct rt_handoff_atlas_chart_record *chart,
	float bake_u,
	float bake_v,
	float *out_src_u,
	float *out_src_v);

/* Sniper R9 negative-U 4x4 grid local coordinate decode helper:
 * grid = (-U/512, 1 + V/512) * 4, local = (fract(grid) - 0.02) / 0.96. */
int rt_handoff_sniper_decode_zone_local(
	const struct rt_handoff_atlas_chart_record *chart,
	float uv512_u,
	float uv512_v,
	float *out_local_u,
	float *out_local_v);

/* Standard IEEE 802.3 CRC-32 matching Python zlib.crc32(). */
uint32_t rt_handoff_crc32(const void *data, size_t len);

/* Canonical IEEE CRC-32 of a protected face index set (sorted ascending). */
uint32_t rt_handoff_protected_faces_crc32(const uint32_t *face_indices, uint32_t count);

/* Verify a retail part's fingerprint including vertex/tri counts, canonical UV SHA-256,
 * protected face count, and actual protected face selection CRC. Returns 0 on match
 * or an RT_HANDOFF_VERIFY_* error code (writing a human-readable reason if provided). */
int rt_handoff_verify_retail_part(
	const struct rt_handoff_retail_part_record *part,
	uint32_t actual_verts,
	uint32_t actual_tris,
	const uint8_t actual_uv_sha256[32],
	uint32_t actual_protected_count,
	const uint32_t *actual_protected_faces,
	char *out_reason,
	size_t reason_cap);

#ifdef __cplusplus
}
#endif

#endif /* __HALO_VULKAN_RT_HANDOFF_MANIFEST_H */
