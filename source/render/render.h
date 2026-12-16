/*
RENDER.H

header included in hcex build.
*/

#ifndef __RENDER_H
#define __RENDER_H
#pragma once

/* ---------- headers */

#include "render_cameras.h"
#include "structures/structures.h"
#include "structures/structure_render.h"

/* ---------- constants */

enum
{
	MAXIMUM_RENDERED_DISTANT_LIGHTS = 2,
	MAXIMUM_RENDERED_POINT_LIGHTS = 2,
	/* port: twice the Xbox's 16384 structure triangles a frame */
	MAXIMUM_RENDERED_ENVIRONMENT_SURFACES = 32768,
	/* port: raised from the Xbox's 128 (halo_port_capacity.h) */
#ifdef HALO_PORT_MAXIMUM_RENDERED_CLUSTERS
	MAXIMUM_RENDERED_CLUSTERS = HALO_PORT_MAXIMUM_RENDERED_CLUSTERS,
#else
	MAXIMUM_RENDERED_CLUSTERS = 128,
#endif
	MAXIMUM_SURFACES_PER_STRUCTURE = 0x20000,
	/* the native builds' (halo_port_capacity.h: the Xbox's 128 on Android
	and the Xbox builds) */
	MAXIMUM_RENDERED_LIGHTS = HALO_PORT_MAXIMUM_RENDERED_LIGHTS,
	/* the native builds' larger light pool (halo_port_capacity.h) */
	MAXIMUM_LIGHTS_PER_MAP = HALO_PORT_MAXIMUM_LIGHTS_PER_MAP,
	MAXIMUM_LENS_FLARES_PER_LIGHT = 8,
	MAXIMUM_QUEUED_LENS_FLARES = 8,
};

/* ---------- macros */

/* port: the rasterizer lights near an object that the game does not light
it with: its own lights whose definition says so (dont light own object: a
Covenant door's light). The game leaves them out of the
object's two point lights; the enhanced dynamic lights (display.dynamic_lights),
which light it by every light near it, leave them out by these. Up to
RENDER_LIGHTING_OWN_LIGHTS of them, each its index + 1 in a byte of the
struct's pads (0: none), written by lights_prepare_for_object_dynamic; the
rasterizer light index of each, NONE for none */
#define RENDER_LIGHTING_OWN_LIGHTS 4
#define RENDER_LIGHTING_OWN_LIGHT(lighting, slot) \
	((long)((((slot) < 2 ? (lighting)->own_lights_low : (lighting)->own_lights_high) >> (((slot) & 1) * 8)) & 0xFF) - 1)

/* ---------- structures */

struct render_distant_light
{
	real_rgb_color color;
	real_vector3d direction;
};

struct render_lighting
{
	real_rgb_color ambient_color;
	short distant_light_count;
	word own_lights_low; /* port: (pad) RENDER_LIGHTING_OWN_LIGHT */
	struct render_distant_light distant_lights[MAXIMUM_RENDERED_DISTANT_LIGHTS];
	short point_light_count;
	word own_lights_high; /* port: (pad1) RENDER_LIGHTING_OWN_LIGHT */
	long point_light_indices[MAXIMUM_RENDERED_POINT_LIGHTS];
	real_argb_color reflection_tint_color;
	real_vector3d shadow_vector;
	real_rgb_color shadow_color;
};

/* HCEX and the PC-demo PDB type node_matrices as a non-const `real_matrix4x3 *`.
   It is declared const here because its users store const node-matrix pointers
   into it (transparent_geometry_group.node_matrices is const in HCEX as well);
   the qualifier changes no emitted byte, and the non-const spelling would add
   eleven C4090 const-qualifier warnings in five translation units. */
struct render_skinning
{
	real_matrix4x3 const *node_matrices;
	short node_matrix_count;
};


struct rendered_cluster
{
	short cluster_index;
	real_rectangle2d clip_bounds;
	struct render_frustum frustum;
};

struct render_globals
{
	long frame_index;
	long scene_index;
	short local_player_index;
	short window_index;
	real time_delta_since_tick_sec;
	struct render_camera camera;
	struct render_frustum frustum;
	struct render_fog fog;
	long leaf_index;
	long cluster_index;
	boolean under_water;
	boolean visible_sky_model;
	short visible_sky_index;

	// Bitvector of all clusters where bit set means the cluster is visible
	unsigned long visible_cluster_flags[MAXIMUM_CLUSTERS_PER_STRUCTURE / LONG_BITS];
	struct rendered_cluster rendered_clusters[MAXIMUM_RENDERED_CLUSTERS];
	short rendered_cluster_count;
	unsigned long environment_surface_flags[MAXIMUM_SURFACES_PER_STRUCTURE];
	/* port: a long, as a short would wrap at the raised count */
	long environment_surface_count;
	long environment_surface_indices[MAXIMUM_RENDERED_ENVIRONMENT_SURFACES];
};

/* ---------- prototypes/RENDER.C */

void render_effects(boolean enable);
void render_initialize(void);
void render_initialize_for_new_map(void);
void render_dispose_from_old_map(void);
void render_dispose(void);

void render_frame(
	struct render_window *windoze,
	short window_count,
	point2d const *screenshot_page_index,
	point2d const *screenshot_index,
	struct bitmap_data *screenshot_bitmap,
	real time_delta_since_tick_sec);
void render_frame_pregame(
	struct render_window const *window,
	struct bitmap_data *bitmap);
void render_frame_present(
	const point2d *screenshot_index,
	struct bitmap_data *bitmap);
boolean render_location_visible(
	struct location *location);
struct rendered_cluster *rendered_cluster_get(
	short rendered_cluster_index);

/* ---------- prototypes/RENDER_CONTRAILS.C */

void render_contrails_ground_mapped(
	void);
void render_contrails_media_mapped(
	void);
void render_contrails_normal(
	void);

/* ---------- prototypes/RENDER_OBJECTS.C */

void render_objects_initialize(
	void);
void render_objects_initialize_for_new_map(
	void);
void render_objects_dispose_from_old_map(
	void);
void render_objects_dispose(
	void);
struct render_lighting *object_get_cached_render_lighting(
	long object_index,
	real level_of_detail_pixels);
void render_objects(
	void);
void render_object_shadows(
	void);
/* port: an object and what it carries drawn alone, lit as given, in the
rasterizer's view now (render_objects.c) */
void render_object_alone(
	long object_index,
	struct render_lighting *lighting);

/* ---------- globals */

extern struct render_globals render;
extern boolean render_particle_systems_enabled;
/* port: display.ambient_occlusion "world"'s pre-pass of the window's
opaque surfaces is being drawn (port/linux/game/world_ao.c): their draws
alone, not what they queue for later (the transparent parts, the widgets,
the fog screen's models), nor a second search for the objects (render.c) */
extern boolean render_world_ao_prepass;
/* port: ... and the window's own walk, played twice by the renderer (as the
pre-pass's and as the surfaces'), was drawn as the pre-pass's alone: the
surfaces walked again as the pre-pass is (nothing queued again, the
objects found once), their motion drawn (render.c) */
extern boolean render_world_ao_again;

/* ---------- public code */

#endif // __RENDER_H
