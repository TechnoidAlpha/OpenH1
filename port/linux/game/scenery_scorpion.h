/*
SCENERY_SCORPION.H

Runtime map-load geometry refinement for the M808B Scorpion Main Battle Tank
(Astra Study R4: pads.py + r4/panel.py):
- Sculpted 3D mounted spare track pads on the upper front glacis (24 pads)
  and rear hull side racks (18 pads), projected onto the exact parent hull
  triangles in atlas UV space with curved superellipse profiles and inherited
  skinning weights.
- Locally subdivided and adaptively refined front fender side strips (14 stock
  triangles -> recessed channel, 3 upper bores, 6 side sockets, and raised
  rounded end clasp latch), displaced along the exact R4 profile axis with
  orientation-preserving area verification.

Note: Scorpion tank treads (tread_left / tread_right) are NOT modified here
because warthog_tires_3d.c already provides live UV-scroll-compatible 3D
displaced track cleats, while lt/vehicle_scorpion.glsl provides Astra's R4
repeating 6-pad + rubber belt PBR finish.

Controlled by HALO_VEHICLE_SCORPION_R4 (default ON; "0" disables).
*/

#ifndef __SCENERY_SCORPION_H
#define __SCENERY_SCORPION_H

struct model_vertex_uncompressed;

enum
{
	SCENERY_SCORPION_PART_NONE = 0,
	SCENERY_SCORPION_PART_HULL_REFLECTIVE = 1,
	SCENERY_SCORPION_PART_HULL_OTHER = 2
};

/* Returns 1 if HALO_VEHICLE_SCORPION_R4 is enabled (default ON unless "0"). */
int scenery_scorpion_r4_enabled(void);

/* Returns 1 if model_name is a stock Scorpion model
 * ("vehicles/scorpion/scorpion" or "vehicles/scorpion/scorpion_mp/scorpion_mp",
 * case- and slash-insensitive). */
int scenery_scorpion_is_model(char const *model_name);

/* Classify a Scorpion shader tag path into SCENERY_SCORPION_PART_*.
 * Returns SCENERY_SCORPION_PART_HULL_REFLECTIVE for ".../hull_reflective",
 * SCENERY_SCORPION_PART_HULL_OTHER for other hull/headlight shaders, and
 * SCENERY_SCORPION_PART_NONE for treads or non-Scorpion shaders. */
int scenery_scorpion_classify_shader(char const *shader_name);

/* Build the R4 Scorpion geometry refinement for a hull part from unpacked stock
 * vertices and triangle list. Currently upgrades SCENERY_SCORPION_PART_HULL_REFLECTIVE
 * (side-strip adaptive relief + 42 sculpted 3D spare track pads); returns 0 for
 * parts that need no geometry rebuild so the caller can fall back cleanly.
 *
 * Preserves exact Halo front-face winding, raw unscaled UVs, and per-vertex
 * skinning weights/node indices. Caller frees *out_verts and *out_tris with
 * free(). Returns 1 on success, 0 if skipped/disabled/bounds mismatch/OOM. */
int scenery_scorpion_build_hull_part(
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
