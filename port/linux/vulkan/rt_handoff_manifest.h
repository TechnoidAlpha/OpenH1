/*
RT_HANDOFF_MANIFEST.H

Data-driven runtime manifest ABI & loader for compiled Astra asset handoffs
(.h1h binary format, magic "H1HM", emitted by tools/compile_handoff.py).

Provides a single declarative source of truth shared between:
  - tools/compile_handoff.py                  (build-time JSON validator & compiler)
  - port/linux/vulkan/rt_handoff_builtin.inc  (compiled default table for approved assets)
  - port/linux/vulkan/rt_handoff_manifest.c   (runtime loader + HALO_HANDOFF_DIR hot overrides)
  - port/linux/vulkan/rt_mesh_refine.c        (LOD triangle budgets, thresholds, recipe metadata)
  - port/linux/vulkan/xgpu_vulkan_lt2_materials.c (canonical PbrMaterial optical/bake/SSS/foliage overrides)

All binary .h1h structs are little-endian fixed-size PODs with explicit padding
and compile-time _Static_assert checks guaranteeing byte-for-byte ABI parity
between Python struct.pack and C11 across Linux, Android, and Windows hosts.
*/

#ifndef __HALO_VULKAN_RT_HANDOFF_MANIFEST_H
#define __HALO_VULKAN_RT_HANDOFF_MANIFEST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- Binary format magic, version & fixed limits ---------- */

#define RT_HANDOFF_MAGIC_0            'H'
#define RT_HANDOFF_MAGIC_1            '1'
#define RT_HANDOFF_MAGIC_2            'H'
#define RT_HANDOFF_MAGIC_3            'M'
#define RT_HANDOFF_FORMAT_VERSION     1u
#define RT_HANDOFF_LOD_TIERS          4u /* 0=Near, 1=Mid, 2=Crowd, 3=Far */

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

/* Asset flags */
#define RT_HANDOFF_ASSET_CAMPAIGN_ONLY    (1u << 0u)
#define RT_HANDOFF_ASSET_REQUIRES_SKINNED (1u << 1u)
#define RT_HANDOFF_ASSET_FAR_ENABLED      (1u << 2u)
#define RT_HANDOFF_ASSET_FALLBACK_CROWD   (1u << 3u)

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

/* ---------- Compile-time ABI parity assertions ---------- */

_Static_assert(sizeof(struct rt_handoff_file_header) == 64u,
	"rt_handoff_file_header must be 64 bytes");
_Static_assert(sizeof(struct rt_handoff_lod_tier) == 96u,
	"rt_handoff_lod_tier must be 96 bytes");
_Static_assert(sizeof(struct rt_handoff_bake_spec) == 64u,
	"rt_handoff_bake_spec must be 64 bytes");
_Static_assert(sizeof(struct rt_handoff_asset_record) == 960u,
	"rt_handoff_asset_record must be 960 bytes");
_Static_assert(sizeof(struct rt_handoff_material_record) == 320u,
	"rt_handoff_material_record must be 320 bytes");
_Static_assert(sizeof(struct rt_handoff_emitter_record) == 128u,
	"rt_handoff_emitter_record must be 128 bytes");
_Static_assert(sizeof(struct rt_handoff_attachment_record) == 192u,
	"rt_handoff_attachment_record must be 192 bytes");
_Static_assert(sizeof(struct rt_handoff_uv_rect_record) == 64u,
	"rt_handoff_uv_rect_record must be 64 bytes");

_Static_assert(offsetof(struct rt_handoff_asset_record, bake) == 512u,
	"rt_handoff_asset_record.bake offset mismatch");
_Static_assert(offsetof(struct rt_handoff_asset_record, lods) == 576u,
	"rt_handoff_asset_record.lods offset mismatch");
_Static_assert(offsetof(struct rt_handoff_lod_tier, source_uv_sha256) == 64u,
	"rt_handoff_lod_tier.source_uv_sha256 offset mismatch");
_Static_assert(offsetof(struct rt_handoff_material_record, albedo_tint) == 192u,
	"rt_handoff_material_record.albedo_tint offset mismatch");
_Static_assert(offsetof(struct rt_handoff_emitter_record, center) == 52u,
	"rt_handoff_emitter_record.center offset mismatch");
_Static_assert(offsetof(struct rt_handoff_emitter_record, power_rgb) == 116u,
	"rt_handoff_emitter_record.power_rgb offset mismatch");

/* ---------- Runtime manifest API ---------- */

/* Idempotent lazy initialization: registers compiled built-in assets and
 * scans HALO_HANDOFF_DIR (if set) for .h1h hot-override manifests. */
void rt_handoff_init(void);

/* Reset runtime registry, reload built-in table, and re-scan HALO_HANDOFF_DIR. */
void rt_handoff_reload(void);

/* Free all dynamically loaded .h1h manifest buffers and reset state. */
void rt_handoff_shutdown(void);

/* Load and validate a single .h1h binary manifest file; assets with matching
 * folded tag_path override previous entries. Returns number of assets loaded,
 * or -1 on validation/I/O error. */
int rt_handoff_load_file(const char *path);

/* Load all *.h1h files from dir_path in lexicographical filename order.
 * Returns number of files successfully loaded, or -1 if dir_path cannot open. */
int rt_handoff_load_dir(const char *dir_path);

/* Active asset queries (triggers lazy rt_handoff_init() automatically). */
uint32_t rt_handoff_asset_count(void);
const struct rt_handoff_asset_record *rt_handoff_asset_at(uint32_t index);
const struct rt_handoff_asset_record *rt_handoff_find_by_tag(const char *tag_path);
const struct rt_handoff_asset_record *rt_handoff_find_by_id(const char *asset_id);
const struct rt_handoff_asset_record *rt_handoff_find_by_recipe(uint32_t recipe_kind);

/* Material override lookup by shader tag path (folded case-insensitive '/' match;
 * exact match beats '*' wildcard; skips RT_HANDOFF_MAT_ZONE_ONLY records and
 * respects RT_HANDOFF_MAT_CAMPAIGN_ONLY when is_campaign == 0). */
const struct rt_handoff_material_record *rt_handoff_find_material(
	const char *shader_tag,
	int is_campaign);

/* Zone-specific material lookup (e.g. "shell", "waist", "visor", "vest"). */
const struct rt_handoff_material_record *rt_handoff_find_material_zone(
	const char *asset_tag_path,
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

/* Standard IEEE 802.3 CRC-32 matching Python zlib.crc32(). */
uint32_t rt_handoff_crc32(const void *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* __HALO_VULKAN_RT_HANDOFF_MANIFEST_H */
