/*
SCENERY_FLORA.H

Runtime map-load geometry refinement for Halo CE flora (trees, pines, stumps,
fallen trunks, ferns, snow bushes, broadleaf and swamp plants, volcanic plants).
Ports Astra's tools/scenery/{tree_form.py,shrub_form.py,pine.py} algorithms to
strict C89 with vendored musl math, CW outward winding, exact UV preservation,
and real-time triangle budgets.
*/

#ifndef __SCENERY_FLORA_H
#define __SCENERY_FLORA_H

/* Species IDs matching tools/scenery/foliage.glsl & preview.py */
enum
{
	SCENERY_FLORA_SPECIES_NONE = -1,
	SCENERY_FLORA_SPECIES_LEAFY_TREE = 0,
	SCENERY_FLORA_SPECIES_PINE = 1,
	SCENERY_FLORA_SPECIES_SNOW_PINE = 2,
	SCENERY_FLORA_SPECIES_DESERT_TREE = 3,
	SCENERY_FLORA_SPECIES_STUMP = 4,
	SCENERY_FLORA_SPECIES_WALL_TREE = 5,
	SCENERY_FLORA_SPECIES_FERN = 6,
	SCENERY_FLORA_SPECIES_SNOW_BUSH = 7,
	SCENERY_FLORA_SPECIES_SWAMP_PLANT = 8,
	SCENERY_FLORA_SPECIES_YELLOW_PLANT = 9,
	SCENERY_FLORA_SPECIES_BROADLEAF = 10,
	SCENERY_FLORA_SPECIES_FALLEN_TRUNK = 11
};

/* Per-part role within a flora model */
enum
{
	SCENERY_FLORA_PART_NONE = 0,
	SCENERY_FLORA_PART_BARK = 1,
	SCENERY_FLORA_PART_LEAF = 2,
	SCENERY_FLORA_PART_STUMP_BODY = 3,
	SCENERY_FLORA_PART_STUMP_RIM = 4,
	SCENERY_FLORA_PART_BROADLEAF_TOP = 5,
	SCENERY_FLORA_PART_BROADLEAF_BOTTOM = 6,
	SCENERY_FLORA_PART_BROADLEAF_STEM = 7
};

/* Runtime env gate: HALO_SCENERY_FLORA (default ON; "0" disables). */
int scenery_flora_enabled(void);

/* Classify a model tag path (case-insensitive, '\\' or '/').
 * Returns SCENERY_FLORA_SPECIES_* (0..11) or SCENERY_FLORA_SPECIES_NONE (-1). */
int scenery_flora_classify_model(const char *model_name);

/* Classify a shader tag path belonging to a flora model.
 * Returns SCENERY_FLORA_PART_* (1..7) or SCENERY_FLORA_PART_NONE (0). */
int scenery_flora_classify_part(int species, const char *shader_name);

/* Human-readable species name for map-load logging. */
const char *scenery_flora_species_name(int species);

/* Refine a single flora part mesh in Halo model space with CW outward winding.
 * - in_pos:      in_vcount * 3 floats (model space)
 * - in_uv:       in_vcount * 2 floats (raw model UVs before base_map scale)
 * - in_nrm:      in_vcount * 3 floats (authored unit normals)
 * - in_tris:     in_tcount * 3 uint16 indices (CW outward)
 * - species:     SCENERY_FLORA_SPECIES_* (0..11)
 * - part_role:   SCENERY_FLORA_PART_* (1..7)
 * - uv_scale_u/v: model base_map_u_scale / base_map_v_scale (0 treated as 1)
 * - max_tris:    per-part triangle cap (<= 0 uses default 4500)
 *
 * Outputs (allocated via malloc; caller frees non-NULL pointers with free()):
 * - out_pos, out_nrm, out_uv, out_vcount, out_tris, out_tcount
 * - out_src_vert: optional (pass NULL to ignore). When non-NULL, receives an
 *   array of *out_vcount indices in [0, in_vcount-1] mapping each output vertex
 *   to its parent/nearest input vertex so multi-bone wind-sway skinning weights
 *   are preserved accurately.
 *
 * Returns 1 on success (mesh refined), 0 if skipped/unchanged or on error. */
int scenery_flora_refine_part(
	const float *in_pos, const float *in_uv, const float *in_nrm, long in_vcount,
	const unsigned short *in_tris, long in_tcount,
	int species, int part_role,
	float uv_scale_u, float uv_scale_v,
	long max_tris,
	float **out_pos, float **out_nrm, float **out_uv, long *out_vcount,
	unsigned short **out_tris, long *out_tcount,
	long **out_src_vert);

#endif
