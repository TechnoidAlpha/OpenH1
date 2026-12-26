/*
SCENERY_LAUNCHER.H

Runtime map-load geometry refinement for the SPNKr Rocket Launcher FP model
(Study R5, contour.py): in-place cylindrical shell rounding, turned dark-band
lips, twin barrel arc circle reprojection, fluted rotary drum rib normal
rounding and edge beveling, and rounded display glass inset.

Preserves original vertex count, triangle indices, UVs, and skinning weights
100% intact. Controlled by HALO_FP_LAUNCHER_R5 (default ON; "0" disables).
*/

#ifndef __SCENERY_LAUNCHER_H
#define __SCENERY_LAUNCHER_H

struct model_vertex_uncompressed;

enum
{
	SCENERY_LAUNCHER_PART_NONE = 0,
	SCENERY_LAUNCHER_PART_BODY = 1,
	SCENERY_LAUNCHER_PART_TUBES = 2
};

/* Returns 1 if HALO_FP_LAUNCHER_R5 is enabled (default ON unless set to "0"). */
int scenery_launcher_r5_enabled(void);

/* Returns 1 if model_name is the stock 1P rocket launcher model
 * ("weapons/rocket launcher/fp/fp", case- and slash-insensitive). */
int scenery_launcher_is_fp_model(char const *model_name);

/* Classify a rocket launcher shader tag path into SCENERY_LAUNCHER_PART_*.
 * Returns SCENERY_LAUNCHER_PART_BODY for ".../rocket launcher body",
 * SCENERY_LAUNCHER_PART_TUBES for ".../rocket launcher tubes", and
 * SCENERY_LAUNCHER_PART_NONE for all others (grip, decal, ends, etc.). */
int scenery_launcher_classify_shader(char const *shader_name);

/* Apply R5 contour refinement in-place to unpacked vertices of a stock FP
 * rocket launcher part (either post-bevel sub_verts with tri_orig mapping each
 * sub-triangle to its original stock triangle 0..orig_tcount-1, or stock
 * orig_verts with tri_orig == NULL and orig_tcount == tcount).
 *
 * Keeps vcount, tris, UVs, and skinning weights intact; moves vertices in-place
 * with orientation-preserving area backoff, updates smooth/rolled normals, and
 * Gram-Schmidt re-orthogonalizes tangent and binormal preserving handedness.
 *
 * Returns the number of modified vertices (>= 0), or 0 if disabled/skipped. */
long scenery_launcher_refine_part(
	struct model_vertex_uncompressed *verts,
	long vcount,
	unsigned short const *tris,
	long tcount,
	long const *tri_orig,
	long orig_tcount,
	int part_role);

#endif
