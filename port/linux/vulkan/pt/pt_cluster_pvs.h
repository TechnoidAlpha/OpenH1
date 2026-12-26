/*
PT_CLUSTER_PVS.H

Host-side BSP cluster PVS and world-tree query library for Path Tracing
(ReGIR cell-PVS culling and static lamp cluster tagging).

Maps up to 512 clusters (Halo CE's MAXIMUM_CLUSTERS_PER_STRUCTURE) are
represented with exact, non-aliased 512-bit (16 x uint32_t = 64 bytes/cell)
visibility masks, keeping every PVS query 100% conservative and unbiased
with zero cluster-ID folding on large campaign BSPs.
*/

#ifndef __PT_CLUSTER_PVS_H
#define __PT_CLUSTER_PVS_H

#include <stdint.h>

#define PT_PVS_MAX_CLUSTERS 512u
#define PT_PVS_MASK_WORDS 16u

/* ReGIR 2-cascade camera clipmap dimensions (lt/lt2_pt_regir_build.comp) */
#define PT_PVS_REGIR_CASCADES 2u
#define PT_PVS_REGIR_SIDE_X 16u
#define PT_PVS_REGIR_SIDE_Y 16u
#define PT_PVS_REGIR_SIDE_Z 8u
#define PT_PVS_REGIR_CELLS_PER_CASCADE \
	(PT_PVS_REGIR_SIDE_X * PT_PVS_REGIR_SIDE_Y * PT_PVS_REGIR_SIDE_Z)
#define PT_PVS_REGIR_TOTAL_CELLS \
	(PT_PVS_REGIR_CASCADES * PT_PVS_REGIR_CELLS_PER_CASCADE)

/* Clears all PVS and world-tree state and advances the PVS generation. */
void pt_cluster_pvs_reset(void);

/* Parses an XGPU_WORLD_AO_MESH_CLUSTER_PVS payload:
     uint32_t header[4] = { bsp_id, cluster_count, row_words, flags };
     uint32_t bits[cluster_count * row_words];
   Stores exact non-aliased 512-bit PVS rows with self-bits forced on, and
   increments the PVS generation. Passing NULL or size 0 clears the PVS
   (conservative all-visible fallback) and increments the generation. */
void pt_cluster_pvs_receive(const void *data, uint32_t size);

/* Monotonically increasing counter bumped whenever PVS data is received or reset. */
uint32_t pt_cluster_pvs_generation(void);

/* Active BSP cluster count (0 when PVS is not ready). */
uint32_t pt_cluster_pvs_count(void);

/* Nonzero when a valid BSP cluster PVS table is loaded. */
int pt_cluster_pvs_ready(void);

/* Copies the converted dynamic-lights 3D BSP tree (lights_world.texels, each
   texel 4 uint32_t/float words = 16 bytes) and/or per-cluster AABBs
   [minx, miny, minz, maxx, maxy, maxz] into module-owned storage so callers
   have no lifetime races with async box grouping.
   - texels != NULL && texel_count > 0: replaces the stored BSP tree (and
     clears stale boxes if cluster_boxes == NULL).
   - texels == NULL && cluster_boxes != NULL: keeps the existing BSP tree and
     updates only the cluster AABBs (e.g. once async box building finishes).
   - texels == NULL && cluster_boxes == NULL: clears both tree and boxes. */
void pt_cluster_pvs_set_world_tree(const float *texels, uint32_t texel_count, uint32_t cluster_count,
	const float (*cluster_boxes)[6]);

/* Walks the stored 3D BSP tree to find the cluster containing p[3].
   Returns 0 .. cluster_count - 1, or -1 if solid/outside/tree unavailable. */
int pt_cluster_at_point(const float p[3]);

/* Finds the cluster of a surface/emissive lamp by probing along its normal
   at +0.05, +0.15, +0.30, -0.05, and 0.0 world units. Returns -1 if all
   probes land in solid/outside. */
int pt_cluster_at_lamp(const float centroid[3], const float normal[3]);

/* Writes the exact 512-bit PVS mask for cluster into out_mask[PT_PVS_MASK_WORDS].
   Writes all-0xFFFFFFFFu (conservative fallback) when cluster < 0 or PVS
   is not ready. */
void pt_cluster_pvs_mask_for_cluster(int cluster, uint32_t out_mask[PT_PVS_MASK_WORDS]);

/* Populates out_cells (4096 * 16 uint32_t words = 256 KB) with per-cell
   exact 512-bit PVS masks for Cascade 0 (cells 0..2047, 16x16x8 @ c0_cell)
   and Cascade 1 (cells 2048..4095, 16x16x8 @ c1_cell), matching ReGIR cell
   index (cascade << 11) | x | (y << 4) | (z << 8).
   Any cell with no overlapping/probed cluster (or when PVS is not ready)
   receives all-0xFFFFFFFFu so lighting never goes spuriously black. */
void pt_cluster_pvs_build_regir_cells(const float c0_origin[3], float c0_cell, const float c1_origin[3],
	float c1_cell, uint32_t *out_cells);

#endif
