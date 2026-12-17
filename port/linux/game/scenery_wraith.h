/*
SCENERY_WRAITH.H

Runtime map-load geometry refinement for the Type-25 Assault Gun Carriage
Covenant Wraith (faithful port of Astra's Wraith R4 study: wraith/make.py,
r4/shape.py, r4/relief.py, r4/inlays.py, r4/casting.py):
- Base barycentric subdivision (div=3 on LOD4, div=2 on LOD3) with per-bone
  continuous curved-edge cubic Hermite smoothing (clamp 0.088, scale 0.8) and
  hard-edge normal beveling (width 0.0047, blend 0.96) plus area-preserving
  pullback across all 8 animated Wraith bones (hull, mortar gun top/bottom,
  hatch, left/right back wings, left/right front retros).
- Exact R4 broad welded relief displacement (scale 0.012, 25-step area backoff)
  covering all engraved dorsal/forefoot seams, quadratic panel arcs, recessed
  wells, flank vents, and fastener collars while locking open part/bone
  boundaries for 100% watertight Part 0 / Part 1 transitions.
- Conformal 3x3 sub-refinement (zero T-junctions) + sculpted 3D castings with
  3-pass neighborhood smoothing, 100-step dual area backoff, and molded normal
  re-tilting (0.91) on:
  1. Chart 99 arch interior (rolled edge, raised inner rib, 5 recessed openings,
     twin cast rolls and deep shadow return; scale 0.73).
  2. Chart 110 aft pivot brushed alloy collar, recessed dark socket, and aft
     mounting plate pockets with proud fastener pins (scale 0.49).
  3. Chart 99 paired hexagonal jade/emerald inset wells, rolled bezels, and 6
     milled light-point collars (Part 0 carapace).

Controlled by HALO_VEHICLE_WRAITH_R4 (default ON; "0" disables).
*/

#ifndef __SCENERY_WRAITH_H
#define __SCENERY_WRAITH_H

struct model_vertex_uncompressed;

enum
{
	SCENERY_WRAITH_PART_NONE = 0,
	SCENERY_WRAITH_PART_SHINY = 1,
	SCENERY_WRAITH_PART_DIFFUSE = 2
};

/* Returns 1 if HALO_VEHICLE_WRAITH_R4 is enabled (default ON unless "0"). */
int scenery_wraith_r4_enabled(void);

/* Returns 1 if model_name is the stock Covenant Wraith model
 * ("vehicles/wraith/wraith", case- and slash-insensitive). */
int scenery_wraith_is_model(char const *model_name);

/* Classify a Wraith shader tag path into SCENERY_WRAITH_PART_*.
 * Matches undamaged Wraith shaders only ("wraith shiny", "wraith diffuse");
 * burned/destroyed/damaged shaders return SCENERY_WRAITH_PART_NONE. */
int scenery_wraith_classify_shader(char const *shader_name);

/* Refine one Wraith geometry part (LOD4 superhigh or LOD3 high) from unpacked
 * stock vertices and triangle list.
 *
 * Preserves exact Halo front-face winding, raw unscaled UVs, orthogonalized
 * TBN preserving handedness, top-2 bone skinning weights/node indices across
 * all 8 articulated Wraith bones, watertight Part 0/Part 1 seams, collision
 * clearance, and zero T-junctions.
 * Caller frees *out_verts and *out_tris with free().
 * Returns 1 on success, 0 if skipped/disabled/bounds mismatch/OOM. */
int scenery_wraith_refine_part(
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
