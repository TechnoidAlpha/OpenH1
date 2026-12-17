/*
SCENERY_COVENANT.H

Runtime map-load geometry refinement for Halo CE Covenant scenery props
(ports of Astra's covenant-props studies: storage R3, large R3, uplink, and
field generator R2):
- c_storage: uniform subdivision, coincident-vertex UV relief displacement
  (pressed alloy cheeks, curved red enamel pods, panel grooves, lower vent
  recesses, latch clasps), orientation-preserving area backoff, and lofted
  3D R3 metallic bridge inserts across the front arc.
- c_storage_large: uniform subdivision, shared storage UV relief + weighted
  Laplacian edge-radiusing, smooth normal delta blending, and lofted 3D R3
  bridge inserts across all six front panels.
- c_uplink: uniform subdivision and coincident-vertex UV relief for both
  Part 0 (casing panels, tapered 8-slot vent banks, latches) and Part 1
  (recessed curved display bezels, mast collar slots/ribs, conduit bars,
  prismatic tip jewels).
- c_field_generator: uniform subdivision and analytical UV relief for Part 0
  (bellows, emitter nozzle, porthole lens collar, concentric fasteners, front
  dome ridge) and Part 1 (indigo end-cap diagonal slots & lower trim arc);
  Part 2 (translucent energy shield) is preserved untouched.

Controlled by HALO_SCENERY_COVENANT (default ON; "0" disables).
*/

#ifndef __SCENERY_COVENANT_H
#define __SCENERY_COVENANT_H

/* Covenant scenery prop model IDs */
enum
{
	SCENERY_COVENANT_PROP_NONE = -1,
	SCENERY_COVENANT_PROP_STORAGE = 0,
	SCENERY_COVENANT_PROP_STORAGE_LARGE = 1,
	SCENERY_COVENANT_PROP_UPLINK = 2,
	SCENERY_COVENANT_PROP_FIELD_GEN = 3
};

/* Per-part role within a Covenant scenery model */
enum
{
	SCENERY_COVENANT_PART_NONE = 0,
	SCENERY_COVENANT_PART_STORAGE = 1,
	SCENERY_COVENANT_PART_STORAGE_LARGE = 2,
	SCENERY_COVENANT_PART_UPLINK_CASING = 3,
	SCENERY_COVENANT_PART_UPLINK_MAST = 4,
	SCENERY_COVENANT_PART_FIELD_ENGINE = 5,
	SCENERY_COVENANT_PART_FIELD_SHELL = 6
};

/* Runtime env gate: HALO_SCENERY_COVENANT (default ON unless set to "0"). */
int scenery_covenant_enabled(void);

/* Classify a model tag path (case-insensitive, '\\' or '/').
 * Returns SCENERY_COVENANT_PROP_* (0..3) or SCENERY_COVENANT_PROP_NONE (-1). */
int scenery_covenant_classify_model(const char *model_name);

/* Classify a shader tag path belonging to a Covenant scenery model.
 * Returns SCENERY_COVENANT_PART_* (1..6) or SCENERY_COVENANT_PART_NONE (0).
 * Transparent parts (e.g. generator shield) return SCENERY_COVENANT_PART_NONE. */
int scenery_covenant_classify_part(int prop_id, const char *shader_name);

/* Human-readable prop name for map-load logging. */
const char *scenery_covenant_prop_name(int prop_id);

/* Refine a single Covenant scenery part mesh in Halo model space, preserving
 * input CW outward triangle winding, exact UV atlas mapping, watertight UV
 * seams (coincident-vertex welding), and orientation-preserving triangle area
 * backoff.
 * - in_pos:       in_vcount * 3 floats (model space)
 * - in_uv:        in_vcount * 2 floats (raw model UVs before base_map scale)
 * - in_nrm:       in_vcount * 3 floats (authored unit normals)
 * - in_tris:      in_tcount * 3 uint16 indices
 * - prop_id:      SCENERY_COVENANT_PROP_* (0..3)
 * - part_role:    SCENERY_COVENANT_PART_* (1..6)
 * - uv_scale_u/v: model base_map_u_scale / base_map_v_scale (0 treated as 1)
 * - max_tris:     per-part triangle budget (<= 0 uses default 6000)
 *
 * Outputs (allocated via malloc; caller frees non-NULL pointers with free()):
 * - out_pos, out_nrm, out_uv, out_vcount, out_tris, out_tcount
 * - out_src_vert: optional (pass NULL to ignore). Maps each output vertex to
 *   its parent input vertex index in [0, in_vcount-1] so node skinning
 *   weights can be copied cleanly.
 *
 * Returns 1 on success (mesh refined), 0 if skipped/unchanged or on error. */
int scenery_covenant_refine_part(
	const float *in_pos, const float *in_uv, const float *in_nrm, long in_vcount,
	const unsigned short *in_tris, long in_tcount,
	int prop_id, int part_role,
	float uv_scale_u, float uv_scale_v,
	long max_tris,
	float **out_pos, float **out_nrm, float **out_uv, long *out_vcount,
	unsigned short **out_tris, long *out_tcount,
	long **out_src_vert);

#endif
