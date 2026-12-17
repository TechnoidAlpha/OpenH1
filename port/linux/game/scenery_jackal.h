/*
SCENERY_JACKAL.H

Runtime map-load geometry refinement for the Covenant Jackal (Kig-Yar) actor
and carried energy shield ("characters/jackal/jackal", Astra Study R4:
build.py + smooth.py):
- Head & helmet: welded manifold Laplacian smoothing over crown and eye socket
  (keeping open mouth, spikes, and armor cuts pinned) with 18-step area backoff
- Eyes: exact bind-pose spherical eyeball projection (radius 0.02127 wu) and
  outward spherical normals for crisp wet-cornea specular highlights
- Arms: welded manifold Laplacian smoothing over upper arms and shoulders
- Carried energy shield: uniform barycentric subdivision (76 -> 1,216 tris at
  div=4) with cubic outer-ring tangent rounding (smooth.py::round_outline),
  preserving all four sharp firing-notch corners and the central projector opening

Preserves all vertex skinning bone indices and weights 100% intact.
Controlled by HALO_ACTOR_JACKAL_R4 (default ON; "0" disables).
*/

#ifndef __SCENERY_JACKAL_H
#define __SCENERY_JACKAL_H

struct model_vertex_uncompressed;

enum
{
	SCENERY_JACKAL_PART_NONE   = -1,
	SCENERY_JACKAL_PART_TEETH  = 0,
	SCENERY_JACKAL_PART_HEAD   = 1,
	SCENERY_JACKAL_PART_EYES   = 2,
	SCENERY_JACKAL_PART_ARMS   = 3,
	SCENERY_JACKAL_PART_TORSO  = 4,
	SCENERY_JACKAL_PART_LEGS   = 5,
	SCENERY_JACKAL_PART_SHIELD = 6
};

/* Returns 1 if HALO_ACTOR_JACKAL_R4 is enabled (default ON unless set to "0"). */
int scenery_jackal_r4_enabled(void);

/* Returns 1 if model_name is the stock Jackal actor model
 * ("characters/jackal/jackal", case- and slash-insensitive). */
int scenery_jackal_is_model(char const *model_name);

/* Classify a Jackal shader tag path into SCENERY_JACKAL_PART_*.
 * Returns SCENERY_JACKAL_PART_NONE (-1) for unrecognized shaders. */
int scenery_jackal_classify_shader(char const *shader_name);

/* Apply R4 bind-pose refinement in-place to unpacked vertices of an opaque
 * Jackal part (HEAD, EYES, ARMS, TORSO, or LEGS — either post-subdivision or
 * stock).
 *
 * uv_scale_u, uv_scale_v: model->base_map_scale (used to map stored texcoords
 * into nominal [0, 1] chart space; pass 1.0f if already scaled).
 *
 * Preserves vcount, tris, UVs, and skinning nodes/weights 100% intact.
 * Returns the number of modified vertices (>= 0), or 0 if disabled/skipped. */
long scenery_jackal_refine_part(
	struct model_vertex_uncompressed *verts,
	long vcount,
	unsigned short const *tris,
	long tcount,
	float uv_scale_u,
	float uv_scale_v,
	int part_role);

/* Subdivide the stock 76-triangle Jackal carried energy shield mesh and smooth
 * its open outer outline with cubic edge tangents (smooth.py::round_outline),
 * preserving all four sharp notch corners, the central projector opening, UVs,
 * and rigid wrist-bone skinning weights.
 *
 * div: edge subdivision factor (clamped to [2, 5]; 4 produces 76 -> 1,216 tris).
 * On success, allocates *out_verts and *out_tris with malloc() (caller must
 * free() both) and returns 1; returns 0 on failure or if disabled. */
int scenery_jackal_subdivide_shield(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	unsigned short const *in_tris,
	long in_tcount,
	float uv_scale_u,
	float uv_scale_v,
	int div,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount);

#endif
