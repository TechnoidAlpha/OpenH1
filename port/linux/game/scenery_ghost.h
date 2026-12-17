/*
SCENERY_GHOST.H

Runtime map-load geometry refinement for the Type-32 RAV Covenant Ghost
(faithful port of Astra's Ghost R7 study: ghost/make.py, r3/shape.py,
r6/seat.py, r7/metal.py):
- Continuous curved-edge cubic Hermite hull smoothing and hard-edge normal
  beveling across UV islands (preserving exact silhouette and Halo front-face
  winding).
- Folded-contour chamfering and analytic recessed seam/cheek/collar relief on
  the main chassis shell.
- Conformal 3x3 sub-refinement (zero T-junctions) + sculpted 3D cockpit saddle
  bolsters, lumbar spine, hip wings, rolled rails, and 9 traced seam grooves
  (chart 297, 16 stock triangles).
- Conformal 3x3 sub-refinement (zero T-junctions) + sculpted 3D circular side
  cover hub with raised dome, stepped collar shoulders, 3 machined retaining
  clamps, recessed sockets, center studs, diagonal slots, and rolled lip
  (chart 978, 22 stock triangles).

Controlled by HALO_VEHICLE_GHOST_R7 (default ON; "0" disables).
*/

#ifndef __SCENERY_GHOST_H
#define __SCENERY_GHOST_H

struct model_vertex_uncompressed;

enum
{
	SCENERY_GHOST_PART_NONE = 0,
	SCENERY_GHOST_PART_HULL_METAL = 1,
	SCENERY_GHOST_PART_SELF_ILLUM = 2,
	SCENERY_GHOST_PART_DIFFUSE_SHINE = 3
};

/* Returns 1 if HALO_VEHICLE_GHOST_R7 is enabled (default ON unless "0"). */
int scenery_ghost_r7_enabled(void);

/* Returns 1 if model_name is the stock Covenant Ghost model
 * ("vehicles/ghost/ghost", case- and slash-insensitive). */
int scenery_ghost_is_model(char const *model_name);

/* Classify a Ghost shader tag path into SCENERY_GHOST_PART_*.
 * Matches undamaged Ghost shaders only; damaged/destroyed shaders return NONE. */
int scenery_ghost_classify_shader(char const *shader_name);

/* Refine one Ghost geometry part (LOD4 superhigh or LOD3 high) from unpacked
 * stock vertices and triangle list.
 *
 * Preserves exact Halo front-face winding, raw unscaled UVs, top-2 bone
 * skinning weights/node indices, watertight UV seams, and zero T-junctions.
 * Caller frees *out_verts and *out_tris with free().
 * Returns 1 on success, 0 if skipped/disabled/bounds mismatch/OOM. */
int scenery_ghost_refine_part(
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
