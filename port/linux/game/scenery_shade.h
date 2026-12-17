/*
SCENERY_SHADE.H

Runtime map-load geometry refinement for the Type-26 ASG Covenant Shade Turret
(faithful port of Astra's Shade Turret R5 study: shade-study/make.py,
r3/shape.py, r4/r5/shape.py):
- Base barycentric subdivision (div=4 on LOD4, div=3 on LOD3) on Part 0
  (gun turret base: legs, feet, belt panel) and Part 1 (gun turret weapon:
  turret hood, seat, controls, emitter housing, gun barrels). Part 2 (beam
  tendril energy field) is kept unsubdivided (div=1).
- Continuous curved-edge cubic Hermite hull smoothing (clamp 0.009, scale 0.56)
  and hard-edge normal beveling (width 0.0028, blend 0.86) across UV islands
  with area-preserving pullback, strictly respecting rigid bone boundaries so
  turret yaw/pitch/recoil and leg animation remain 100% intact.
- R3 analytic engraved panel groove and recessed button displacement (scale
  0.0045) for both Part 0 (6 arcs, 6 polylines, 7 buttons) and Part 1 (6 arcs,
  4 polylines, 4 buttons) with 25-step area-preserving backoff.
- R5 conformal KxK sub-refinement (K=5 on LOD4, K=3 on LOD3, zero T-junctions)
  and welded 3D sculpted seat backrest padding relief (3 stitched arcs, upper
  contour, spokes, center split, directional lift along (0.859, 0.0, 0.512),
  pinned perimeter edges, 40-step area-preserving backoff, and area-weighted
  normal-delta transfer).

Controlled by HALO_VEHICLE_SHADE_R5 (default ON; "0" disables).
*/

#ifndef __SCENERY_SHADE_H
#define __SCENERY_SHADE_H

struct model_vertex_uncompressed;

enum
{
	SCENERY_SHADE_PART_NONE   = 0,
	SCENERY_SHADE_PART_BASE   = 1, /* vehicles/c gun turret/shaders/gun turret base */
	SCENERY_SHADE_PART_WEAPON = 2, /* vehicles/c gun turret/shaders/gun turret weapon */
	SCENERY_SHADE_PART_BEAM   = 3  /* vehicles/c gun turret/shaders/beam tendril (unsubdivided) */
};

/* Returns 1 if HALO_VEHICLE_SHADE_R5 is enabled (default ON unless set to "0"). */
int scenery_shade_r5_enabled(void);

/* Returns 1 if model_name is the stock Covenant Shade Turret model
 * ("vehicles/c gun turret/c gun turret" or "vehicles/c_gun_turret/c_gun_turret",
 * case- and slash-insensitive). */
int scenery_shade_is_model(char const *model_name);

/* Classify a Shade Turret shader tag path into SCENERY_SHADE_PART_*.
 * Matches undamaged Shade shaders (space and underscore variants). */
int scenery_shade_classify_shader(char const *shader_name);

/* Refine one Shade Turret geometry part (LOD4 superhigh or LOD3 high) from
 * unpacked stock vertices and triangle list.
 *
 * Preserves exact Halo front-face winding, raw unscaled UVs, top-2 bone
 * skinning weights/node indices, watertight UV seams, and zero T-junctions.
 * Returns 0 (untouched) for SCENERY_SHADE_PART_NONE and SCENERY_SHADE_PART_BEAM.
 * Caller frees *out_verts and *out_tris with free().
 * Returns 1 on success, 0 if skipped/disabled/bounds mismatch/OOM. */
int scenery_shade_refine_part(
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
