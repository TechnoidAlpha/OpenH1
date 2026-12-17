/*
SCENERY_PELICAN.H

Runtime map-load geometry refinement for the D77-TC Pelican Dropship
(Astra pelican-study R6, form.py + build.py):
- Hull (SCENERY_PELICAN_PART_HULL):
  * Conforming welded-edge subdivision along wing leading guard, wing panel
    folds, dorsal service bay, and side panel cuts within a real-time budget
  * Analytical folded-skin relief displacement (leading-edge guard lip,
    recessed bond lines, dorsal spine recess, wing-root vents)
  * Welded hard-edge arc rounding across shared UV/normal creases (keeping
    open boundaries, bone seams, canopy aperture, and decal zones pinned)
- Bench Seats & Cargo Net (SCENERY_PELICAN_PART_BAY_SEAT_NET):
  * Conforming welded-edge subdivision of the 10 troop-bay bench seat pads
  * Exact R6 sculpted 3D piped cushion volume with compressed centers,
    perimeter gathers, axis-aligned pan/backrest extrusion, and 4-pass
    Laplacian smoothing keeping the welded metal seat frame stationary
- Troop Bay Bulkheads (SCENERY_PELICAN_PART_BAY):
  * Gentle welded hard-edge rib rounding preserving floor/seat/hatch seams

All passes preserve multi-bone skinning weights, Halo CE triangle winding,
UV atlas mapping, and guarantee zero inverted or degenerate triangles via
48-step orientation-preserving area backoff + smooth normal delta transfer.
Controlled by HALO_VEHICLE_PELICAN (default ON; "0" disables).
*/

#ifndef __SCENERY_PELICAN_H
#define __SCENERY_PELICAN_H

struct model_vertex_uncompressed;

enum
{
	SCENERY_PELICAN_PART_NONE         = 0,
	SCENERY_PELICAN_PART_HULL         = 1,
	SCENERY_PELICAN_PART_BAY          = 2,
	SCENERY_PELICAN_PART_BAY_FLOOR    = 3,
	SCENERY_PELICAN_PART_BAY_SEAT_NET = 4,
	SCENERY_PELICAN_PART_DECALS       = 5,
	SCENERY_PELICAN_PART_COCKPIT      = 6,
	SCENERY_PELICAN_PART_GLASS        = 7
};

/* Returns 1 if HALO_VEHICLE_PELICAN is enabled (default ON unless set to "0"). */
int scenery_pelican_enabled(void);

/* Returns 1 if model_name is the stock intact or crashed Pelican model
 * ("vehicles/pelican/pelican" or "scenery/vehicles/pelican_crashed/pelican_crashed",
 * case- and slash-insensitive). */
int scenery_pelican_is_model(char const *model_name);

/* Classify a Pelican shader tag path into SCENERY_PELICAN_PART_*. */
int scenery_pelican_classify_shader(char const *shader_name);

/* Refine a Pelican model part from unpacked Halo CE vertices/triangles.
 *
 * Inputs:
 *   in_verts, in_vcount : unpacked model vertices in aircraft model space
 *   in_tris,  in_tcount : triangle index triples (Halo CE winding preserved)
 *   part_role           : SCENERY_PELICAN_PART_* (refines HULL, BAY, BAY_SEAT_NET;
 *                         returns 0 unchanged for DECALS, GLASS, BAY_FLOOR, COCKPIT, NONE)
 *   max_tris            : per-part output triangle cap (<= 0 uses role default:
 *                         18000 for HULL, 6000 for BAY_SEAT_NET, 6000 for BAY)
 *
 * Outputs (allocated via malloc; caller frees *out_verts and *out_tris with free()):
 *   out_verts, out_vcount, out_tris, out_tcount
 *
 * Returns 1 if refined (outputs populated), 0 if disabled/skipped/unchanged or on OOM. */
int scenery_pelican_refine_part(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	unsigned short const *in_tris,
	long in_tcount,
	int part_role,
	long max_tris,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount);

#endif
