/*
SCENERY_BANSHEE.H

Runtime map-load geometry refinement for the Type-26 GSA Covenant Banshee
(faithful port of Astra's Banshee R3 study: covenant-air/make.py, r2/make.py,
r2/etch.py, banshee/r3/form.py, banshee/r3/contour.py):
- Continuous curved-edge cubic Hermite hull smoothing (clamp 0.047, scale 0.93)
  and hard-edge normal beveling (width 0.006, blend 0.96) across UV islands,
  preserving all 4 animated skeleton nodes (frame hull, frame cab, frame left
  rudder, frame right rudder), Halo front-face winding, and watertight seams.
- Conformal 3x3 sub-refinement (zero T-junctions) on the R3 high-detail zones:
  wing pivot barrel/flange, ribbed forward canopy sill, recessed service studs,
  and double-sided stern fins.
- R2 analytic etched cut-line relief (all 17 traced Catmull-Rom/polyline panel
  seams in 512-texel atlas space, scale 0.00172) with chart-boundary conflict
  rejection and 21-step orientation-preserving area backoff.
- R3 sculpted relief (wing pivot flange/bore/collar ridge, corrugated forward
  canopy sill ribs, two recessed service studs) and Catmull-Rom stern fin
  silhouette rounding on both rudders with 40-step orientation-preserving area
  backoff and smoothed displacement normal updates.

Controlled by HALO_VEHICLE_BANSHEE_R3 (default ON; "0" disables).
*/

#ifndef __SCENERY_BANSHEE_H
#define __SCENERY_BANSHEE_H

struct model_vertex_uncompressed;

enum
{
	SCENERY_BANSHEE_PART_NONE = 0,
	SCENERY_BANSHEE_PART_HULL = 1
};

/* Returns 1 if HALO_VEHICLE_BANSHEE_R3 is enabled (default ON unless "0"). */
int scenery_banshee_r3_enabled(void);

/* Returns 1 if model_name is a stock Covenant Banshee model
 * ("vehicles/banshee/banshee" or "vehicles/banshee/banshee_mp",
 * case- and slash-insensitive; excludes crashed debris models). */
int scenery_banshee_is_model(char const *model_name);

/* Classify a Banshee shader tag path into SCENERY_BANSHEE_PART_*.
 * Matches undamaged Banshee hull shader ("vehicles/banshee/shaders/banshee");
 * damaged/burned/destroyed shaders return SCENERY_BANSHEE_PART_NONE. */
int scenery_banshee_classify_shader(char const *shader_name);

/* Refine one Banshee geometry part (LOD4 superhigh or LOD3 high) from unpacked
 * stock vertices and triangle list.
 *
 * Preserves exact Halo front-face winding, raw unscaled UVs, orthogonalized
 * TBN, top-2 bone skinning weights/node indices, watertight UV seams, and zero
 * T-junctions within uint16 vertex limits.
 * Caller frees *out_verts and *out_tris with free().
 * Returns 1 on success, 0 if skipped/disabled/bounds mismatch/OOM. */
int scenery_banshee_refine_part(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	unsigned short const *in_tris,
	long in_tcount,
	float uv_scale_u,
	float uv_scale_v,
	int part_role,
	int lod_slot,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount);

#endif
