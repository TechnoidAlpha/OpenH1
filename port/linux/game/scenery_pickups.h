/*
SCENERY_PICKUPS.H

Runtime map-load geometry refinement for Halo CE pickup equipment models
(faithful C89 port of Astra's Pickups Study: health-study/stage.py,
molded/power.py, and emissive/shell.py):

1. Health Pack R3 (powerups\healthpack\healthpack):
   - Watertight, zero-T-junction sculpted octagonal body derived directly from
     the retail Health Pack bounds ([-0.08, 0.08] x [-0.10, 0.10] x [0, 0.08]):
     beveled lid shoulders, corner softening, perimeter lip roll, twin finger
     relief cups with thumb notches, recessed trough + raised resin medical
     cross, front/rear lid pressings, flush elastomer latch channel, S-curved
     side gasket seam, triple horizontal end-face grip ribs, and watertight
     octagonal bottom tray.
   - Real-time LOD-scaled grid resolution (<= 16,000 tris at LOD 4, <= 8,000
     tris at LOD 3; well inside uint16 vertex limits).

2. Active Camouflage (Blue Pyramid) & Overshield (Red/Coral Cube):
   NOTE ON RETAIL HALO CE TAG NAMING:
   In every retail Xbox/PC Halo 1 .map file, Bungie swapped the model/shader
   paths of Active Camouflage and Overshield (and omitted the 'u' in
   "camoflage"):
     - eqip "powerups\active camouflage" -> mode "powerups\over shield\over shield"
       (5-plane blue pyramid)
     - eqip "powerups\over shield"       -> mode "powerups\active camoflage\active camoflage"
       (6-plane red/coral cube)
   scenery_pickups_is_model() and scenery_pickups_part_kind() handle this exact
   retail mapping transparently.
   - Emissive energy core (sotr): 1-to-4 midpoint subdivision with UV-seam-safe
     edge welding and exact spherical reprojection onto the original core
     ellipsoid (3 passes -> 11,520 tris at LOD 4; 2 passes -> 2,880 tris at
     LOD <= 3).
   - Outer glass shell (sgla): runtime convex support-plane extraction from the
     stock 5-plane pyramid or 6-plane cube, generating a closed double-walled
     glass shell with 3.35 mm rolled outer bevels (outer face outward) and a
     2.72 mm inset inner cavity with 0.89 mm bevels (inner face inward), plus
     stock-projected raw UVs (172 tris for Camo pyramid, 216 tris for Overshield
     cube).
   - Metallic corner frame (soso, powerup edge): position-welded normal easing
     (0.69 * authored + 0.31 * welded) across UV-split hard corners while
     preserving exact silhouette, UVs, and vertex/triangle counts.

Preserves Halo CE CW outward front-face winding, raw unscaled UVs,
Gram-Schmidt orthogonalized TBN frames, top-2 bone skinning weights, and
uint16 index limits.

Controlled by HALO_SCENERY_PICKUPS (default ON; "0" disables).
*/

#ifndef __SCENERY_PICKUPS_H
#define __SCENERY_PICKUPS_H

struct model_vertex_uncompressed;

/* Pickup part classification IDs */
enum
{
	SCENERY_PICKUP_PART_NONE = 0,
	SCENERY_PICKUP_PART_HEALTH_PACK = 1,
	SCENERY_PICKUP_PART_CAMO_CORE = 2,
	SCENERY_PICKUP_PART_CAMO_GLASS = 3,
	SCENERY_PICKUP_PART_CAMO_EDGE = 4,
	SCENERY_PICKUP_PART_SHIELD_CORE = 5,
	SCENERY_PICKUP_PART_SHIELD_GLASS = 6,
	SCENERY_PICKUP_PART_SHIELD_EDGE = 7
};

/* Returns 1 if HALO_SCENERY_PICKUPS is enabled (default ON unless set to "0"). */
int scenery_pickups_enabled(void);

/* Returns 1 if model_name is one of the 3 retail pickup models
 * (case- and slash-insensitive):
 *   - "powerups/healthpack/healthpack" (also "powerups/health pack/...")
 *   - "powerups/over shield/over shield"         (Active Camouflage pyramid)
 *   - "powerups/active camoflage/active camoflage" (Overshield cube; also
 *     "active camouflage") */
int scenery_pickups_is_model(char const *model_name);

/* Classify a pickup (model_name, shader_name) pair into SCENERY_PICKUP_PART_*.
 * model_name may be NULL when classifying from shader_name alone (in which case
 * the shared "powerup edge" shader returns SCENERY_PICKUP_PART_SHIELD_EDGE). */
int scenery_pickups_part_kind(char const *model_name, char const *shader_name);

/* Human-readable part kind name for map-load logging. */
char const *scenery_pickups_part_name(int part_kind);

/* Refine one pickup geometry part from unpacked stock vertices and triangle
 * list.
 * - in_verts / in_vcount : stock unpacked vertices
 * - in_tris  / in_tcount : stock CW outward uint16 triangle indices (3 * in_tcount)
 * - uv_scale_u/v         : model base_map_u_scale / base_map_v_scale (0 -> 1)
 * - part_kind            : SCENERY_PICKUP_PART_* (1..7)
 * - lod_slot             : Halo LOD slot (4 = superhigh, 3 = high, <=2 = low)
 *
 * Outputs (allocated via malloc; caller frees *out_verts and *out_tris):
 * - out_verts / out_vcount
 * - out_tris  / out_tcount
 *
 * Returns 1 on success (mesh refined), 0 if skipped/disabled/bounds-mismatch/OOM. */
int scenery_pickups_refine_mesh(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	unsigned short const *in_tris,
	long in_tcount,
	float uv_scale_u,
	float uv_scale_v,
	int part_kind,
	int lod_slot,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount);

#endif
