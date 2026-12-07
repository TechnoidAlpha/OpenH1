/*
RASTERIZER_LIGHTS.H
*/

#ifndef __RASTERIZER_LIGHTS_H
#define __RASTERIZER_LIGHTS_H
#pragma once

/* ---------- structures */

struct rasterizer_lens_flare_submit_parameters;

struct rasterizer_light_submit_parameters
{
	struct point_light_definition *definition;
	real_point3d position;
	real_vector3d forward;
	real_vector3d up;
	real_rgb_color color;
	real radius;
};

struct rasterizer_lights
{
	long light_count;
	struct rasterizer_light_submit_parameters lights[MAXIMUM_LIGHTS_PER_WINDOW];
};

/* ---------- prototypes/RASTERIZER_LIGHTS.C */

void rasterizer_lights_begin_for_new_frame(
	void);
/* port: the window's room for lights (rasterizer_lights.c: HALO_LIGHTS_WINDOW) */
long rasterizer_lights_port_window(void);
long rasterizer_light_submit(
	struct rasterizer_light_submit_parameters const *parameters);
void rasterizer_lens_flare_submit(
	struct rasterizer_lens_flare_submit_parameters const *parameters);
void rasterizer_lens_flare_submit_for_cluster(
	short cluster_index);
void rasterizer_lens_flares_submit_occlusion_tests(
	void);
void rasterizer_lens_flares_draw(
	void);
/* port: the lens flares' parts, in the view and over its tone map
(rasterizer_lights.c, source/render/render.c) */
enum
{
	RASTERIZER_LENS_FLARES_PORT_ALL = 0,
	RASTERIZER_LENS_FLARES_PORT_VIEW,
	RASTERIZER_LENS_FLARES_PORT_OVER_VIEW
};
void rasterizer_lens_flares_port_draw(
	short part);
/* port: (render_enumerate.c) */
long rasterizer_lens_flares_port_count(
	void);
void rasterizer_lens_flares_port_truncate(
	long count);
void rasterizer_lens_flares_port_enumerate(
	boolean submit);
/* port: (object_lights.c, the enhanced dynamic lights) */
real rasterizer_lens_flare_port_brightness(
	long lens_flare_index,
	real light_scale);
void rasterizer_lens_flare_port_color(
	long lens_flare_index,
	real light_scale,
	real_rgb_color *color);
/* port: (rasterizer_xbox_lights.c, the sun's glow) */
real rasterizer_lens_flare_port_visibility(
	struct rasterizer_lens_flare_submit_parameters const *flare);
void rasterizer_sun_glow_draw(
	struct rasterizer_lens_flare_submit_parameters const *flare);

/* ---------- globals */

extern struct rasterizer_lights rasterizer_lights;

#endif // __RASTERIZER_LIGHTS_H
