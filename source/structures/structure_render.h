/*
STRUCTURE_RENDER.H
*/

#ifndef __STRUCTURE_RENDER_H
#define __STRUCTURE_RENDER_H
#pragma once

/* ---------- headers */

#include "math/real_math.h"

/* ---------- constants */

/* ---------- macros */

/* ---------- structures */

/* ---------- prototypes/STRUCTURE_RENDER.C */

void structure_render_set_fog_offset(
	real_vector3d *vector_offset);
/* port: the shadows' kept receivers forgotten (a new map's) */
void structure_render_shadow_receivers_new_map(
	void);
void structure_render_preprocess(
	void);
void structure_render_lightmaps(
	void);
/* port: the engine's material pass (~/dev/rt2-material-pass.md, M1b): in
the pre-pass, with the ray-traced lighting, the structure's texture pass
drawn again, each draw with its material (structure_render_material_pass
while it is), which the backend draws as the material's evaluation into
the pass's material targets; nothing without the lighting */
extern boolean structure_render_material_pass;
void structure_render_materials(
	void);
void structure_render_diffuse_texture(
	void);
void structure_render_specular_lightmaps(
	void);
void structure_render_reflection_lightmap_masks(
	void);
void structure_render_reflection_mirrors(
	void);
void structure_render_reflections(
	void);
void structure_render_transparent_geometry(
	void);
void structure_render_fog(
	void);
void structure_render_fog_screen(
	void);
void structure_render_specular_light(
	long rasterizer_light_index,
	real_point3d const *bounding_sphere_center,
	real bounding_sphere_radius,
	short cluster_count,
	short *cluster_indices);
void structure_render_diffuse_light(
	long rasterizer_light_index,
	real_point3d const *bounding_sphere_center,
	real bounding_sphere_radius,
	short cluster_count,
	short *cluster_indices);
void structure_render_shadow(
	real_point3d const *bounding_sphere_center,
	real bounding_sphere_radius,
	real_rectangle3d const *bounding_box,
	short bounding_surface_count,
	real_plane3d const *bounding_surfaces);

/* ---------- globals */

extern long debug_leaf_index;
extern long debug_leaf_portal_index;

/* ---------- public code */

#endif // __STRUCTURE_RENDER_H
