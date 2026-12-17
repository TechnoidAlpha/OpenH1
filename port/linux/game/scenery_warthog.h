/*
SCENERY_WARTHOG.H

Runtime map-load geometry refinement for the M12 LRV Warthog hull
(Astra's study08/r8/shape.py + study08/cabin.py):
- Feature-adaptive, conforming Red-Green / edge-bisection tessellation of the
  two door-step / side-molding charts (real-time LOD 4 / LOD 3 triangle budget,
  zero T-junctions, strict 16-bit vertex/index safety).
- Exact double-precision R8 signed relief displacement (side molding, rounded
  tread pocket, individual anti-slip ribs, six narrow drain depressions,
  paired fastener sockets, and side panel stamps) with chart-boundary conflict
  rejection, 32-step orientation-preserving area backoff, and area-weighted
  normal-delta smoothing.
- Circular torus reprojection for the 12-gon steering wheel grip preserving
  node-6 steering animation weights.

Preserves original UVs, skinning weights, collision geometry, and vehicle
nodes 100% intact. Warthog 3D tires remain owned by warthog_tires_3d.c.
Controlled by HALO_WARTHOG_R8_GEO (default ON; "0" disables).
*/

#ifndef __SCENERY_WARTHOG_H
#define __SCENERY_WARTHOG_H

struct model_vertex_uncompressed;

/* Returns 1 if HALO_WARTHOG_R8_GEO is enabled (default ON unless set to "0"). */
int scenery_warthog_r8_geo_enabled(void);

/* Returns 1 if model_name is a Warthog vehicle model
 * ("vehicles/warthog/..." or "vehicles/rwarthog/...", case- and slash-insensitive). */
int scenery_warthog_is_model(char const *model_name);

/* Returns 1 if shader_name is the Warthog hull shader
 * ("vehicles/warthog/shaders/warthog hull" or ".../warthog hull"). */
int scenery_warthog_is_hull_shader(char const *shader_name);

/* Refine an unpacked Warthog hull part (either stock or post-PN-triangle
 * sub_verts/sub_tris) in-place with feature-adaptive R8 door-step relief
 * geometry and smooth steering wheel torus rounding.
 *
 * - io_verts / io_vcount : pointer to malloc'd vertex array (may be reallocated)
 * - io_tris  / io_tcount : pointer to malloc'd uint16 triangle index array (3 * tcount)
 * - lod_slot             : Halo LOD slot (4 = super-high, 3 = high; controls detail cap)
 *
 * On success, replaces *io_verts and *io_tris (freeing old buffers on swap) and
 * returns 1. On skip/disabled/OOM, leaves inputs untouched and returns 0. */
int scenery_warthog_refine_hull(
	struct model_vertex_uncompressed **io_verts,
	long *io_vcount,
	unsigned short **io_tris,
	long *io_tcount,
	long lod_slot);

#endif
