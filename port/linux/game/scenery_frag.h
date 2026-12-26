/*
SCENERY_FRAG.H

Runtime map-load geometry reconstruction for the M9 HE-DP fragmentation
grenade (R2): analytical curved cast-iron sphere with recessed equatorial
lathe seam (Part 0) and crease-preserving modified Loop subdivision with
regularized circular collar skirt for the forged-steel fuze & spoon (Part 1).
*/

#ifndef __SCENERY_FRAG_H
#define __SCENERY_FRAG_H

/* Verify input Part 0 vertices match the stock frag grenade's bounding radius
 * and center (returns 1 if stock-compatible, 0 if a custom modded mesh). */
int scenery_frag_check_body_bounds(
	const float *in_pos, long in_vcount);

/* Generate the analytical curved olive cast-iron body sphere + equatorial
 * lathe seam in Halo model space with CW outward triangle winding and exact
 * Halo UVs. Caller frees *out_pos, *out_nrm, *out_uv, *out_tris with free().
 * Returns 1 on success, 0 on failure. */
int scenery_frag_build_sphere(
	int n_lon, int n_lat_main, int n_lat_seam,
	float **out_pos, float **out_nrm, float **out_uv, long *out_vcount,
	unsigned short **out_tris, long *out_tcount);

/* Reconstruct the forged-steel upper fuze & parkerized spoon lever from the
 * stock Part 1 mesh via modified Loop subdivision (subdiv_levels = 3 for LOD0,
 * 2 for LOD1), regularized circular rim, 7-ring collar skirt, angle-weighted
 * smooth normals, and rigid object-space (side, h) UVs in [0, 1].
 * Caller frees *out_pos, *out_nrm, *out_uv, *out_tris with free().
 * Returns 1 on success, 0 if input topology does not match stock or on OOM. */
int scenery_frag_build_upper(
	const float *in_pos, long in_vcount,
	const unsigned short *in_tris, long in_tcount,
	int subdiv_levels,
	float **out_pos, float **out_nrm, float **out_uv, long *out_vcount,
	unsigned short **out_tris, long *out_tcount);

#endif
