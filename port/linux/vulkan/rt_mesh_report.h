/*
RT_MESH_REPORT.H

F8 Active Refined Meshes diagnostics registry, unique-BLAS accounting, and
Markdown formatter for report.md (Part 3 Proposal D).

Design invariants:
- Pure C11, zero external dependencies, zero Vulkan header dependency.
- Exact Astra F8 columns:
    model, permutation, node, tier, expected provider, actual provider,
    source, revision, input -> output triangles, instance count, BLAS bytes,
    cache status, degradation reason.
- Counts BLAS bytes ONCE per unique non-zero blas_id across instances and
  across multiple rows sharing a static BLAS.
- Separates resident-but-unused tiers from active scene geometry so unused
  resident tiers remain visible without inflating active scene BLAS totals.
- Identifies the F8 cursor hit's row clearly when available (callout + [cursor]
  marker in the table).
- Keeps degraded and declined assets visible even when no refinement succeeded
  (output_tris == 0, blas_bytes == 0, or instance_count == 0).
- Publishes an atomic per-PID Markdown snapshot under the engine cache root
  (or HALO_RT_MESH_REPORT_PATH) which port/linux/src/report.c reads cleanly
  across the 32-bit guest / 64-bit host boundary without requiring any new
  host import ABI entry.
  (Wiring hook in xgpu_vulkan_rt_mesh.c once Wave 44A lands: call
   rt_mesh_report_global_upsert() on upload/decline and
   rt_mesh_report_global_publish(NULL) on scene/F8 snapshot.)
*/

#ifndef __HALO_VULKAN_RT_MESH_REPORT_H
#define __HALO_VULKAN_RT_MESH_REPORT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum
{
	RT_MESH_REPORT_TIER_UNKNOWN   = -1,
	RT_MESH_REPORT_TIER_NEAR      = 0,
	RT_MESH_REPORT_TIER_MID       = 1,
	RT_MESH_REPORT_TIER_CROWD     = 2,
	RT_MESH_REPORT_TIER_FAR       = 3,
	RT_MESH_REPORT_TIER_SUPERLOW  = 4
};

struct rt_mesh_report_entry
{
	char     model[128];
	char     permutation[64];
	int32_t  node;               /* >= 0 rigid node index, -1 whole-model/skinned */
	int32_t  tier;               /* RT_MESH_REPORT_TIER_* (-1 unknown) */
	char     expected_provider[64];
	char     actual_provider[64];
	char     source[32];         /* e.g. host_recipe, cache_disk, cache_mem, retail_stock, declined */
	uint32_t revision;           /* recipe revision (0 -> "-") */
	uint32_t input_tris;
	uint32_t output_tris;
	uint32_t instance_count;     /* > 0 for active scene instances; 0 for resident-unused or declined */
	uint64_t blas_id;            /* unique BLAS identifier (0 if no BLAS / unshared) */
	uint64_t blas_bytes;         /* bytes for this BLAS (counted once per unique blas_id) */
	char     cache_status[32];   /* e.g. mem_hit, disk_hit, miss, stored, corrupt_fallback, unwritable, n/a */
	int      degraded;           /* 1 if unexpected fallback / degraded */
	int      declined;           /* 1 if refinement declined / failed */
	char     degradation_reason[128];
	int      cursor_hit;         /* 1 if F8 cursor ray hit this row */
	int      resident;           /* 1 if tier/mesh is resident in memory/BLAS */
};

struct rt_mesh_report_snapshot
{
	struct rt_mesh_report_entry *entries;
	uint32_t                     count;
	uint32_t                     capacity;
};

struct rt_mesh_report_summary
{
	uint32_t active_entries;
	uint32_t active_instances;
	uint32_t active_unique_blas_count;
	uint64_t active_unique_blas_bytes;

	uint32_t unused_entries;
	uint32_t unused_unique_blas_count;
	uint64_t unused_unique_blas_bytes;

	uint32_t total_unique_blas_count;
	uint64_t total_unique_blas_bytes;

	uint32_t degraded_count;
	uint32_t declined_count;
	int32_t  cursor_hit_index;   /* index into snapshot->entries, or -1 if none */
};

const char *rt_mesh_report_tier_name(int32_t tier);

void rt_mesh_report_snapshot_init(struct rt_mesh_report_snapshot *snap);
void rt_mesh_report_snapshot_free(struct rt_mesh_report_snapshot *snap);
void rt_mesh_report_snapshot_clear(struct rt_mesh_report_snapshot *snap);
int  rt_mesh_report_snapshot_add(
	struct rt_mesh_report_snapshot *snap,
	const struct rt_mesh_report_entry *entry);
int  rt_mesh_report_snapshot_upsert(
	struct rt_mesh_report_snapshot *snap,
	const struct rt_mesh_report_entry *entry);

/* Classify whether an entry belongs in the Active/Scene table (1) vs the
 * Resident-but-unused tiers section (0).
 * Active includes: instance_count > 0, cursor_hit != 0, degraded != 0, or declined != 0. */
int rt_mesh_report_entry_is_active(const struct rt_mesh_report_entry *e);

/* Compute deduplicated BLAS byte accounting and counts over snap. */
void rt_mesh_report_summarize(
	const struct rt_mesh_report_snapshot *snap,
	struct rt_mesh_report_summary *out);

/* Format snap as a Markdown "## Active refined meshes" section for F8 report.md.
 * Behaves like snprintf: writes at most buf_size bytes (NUL-terminated when
 * buf_size > 0) and returns the full formatted length (excluding NUL).
 * Returns 0 and writes "" when snap has no entries. */
size_t rt_mesh_report_format_markdown(
	const struct rt_mesh_report_snapshot *snap,
	char *buf,
	size_t buf_size);

/* Resolve the default per-PID snapshot file path shared with guest report.c:
 * $HALO_RT_MESH_REPORT_PATH, else $XDG_CACHE_HOME/openh1/rt_active_meshes_<pid>.md,
 * else $HOME/.cache/openh1/rt_active_meshes_<pid>.md (%LOCALAPPDATA%\OpenH1\... on Win32).
 * Returns 1 on success, 0 if no directory could be determined. */
int rt_mesh_report_default_snapshot_path(char *out, size_t out_size);

/* Atomically write the formatted Markdown of snap to path_override (or default
 * per-PID path when path_override == NULL). Removes the file if snap is empty.
 * Returns 1 on success, 0 on I/O failure (never crashes). */
int rt_mesh_report_write_snapshot_file(
	const struct rt_mesh_report_snapshot *snap,
	const char *path_override);

void rt_mesh_report_remove_snapshot_file(const char *path_override);

/* ---------- thread-safe process-wide registry for host RT renderer ---------- */

void rt_mesh_report_global_reset(void);
int  rt_mesh_report_global_upsert(const struct rt_mesh_report_entry *entry);
void rt_mesh_report_global_clear_cursor_hit(void);
int  rt_mesh_report_global_set_cursor_hit(
	const char *model,
	const char *permutation,
	int32_t node,
	int32_t tier);
int  rt_mesh_report_global_snapshot(struct rt_mesh_report_snapshot *out);
int  rt_mesh_report_global_publish(const char *path_override);

#ifdef __cplusplus
}
#endif

#endif
