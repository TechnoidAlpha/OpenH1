/*
RASTERIZER_ENVIRONMENT.H

Narrow cross-translation-unit environment interface owned by RASTERIZER.C.
*/

#ifndef __RASTERIZER_ENVIRONMENT_H
#define __RASTERIZER_ENVIRONMENT_H
#pragma once

#include "cseries.h"

/* ---------- constants */

enum rasterizer_lightmap_mode
{
	_rasterizer_lightmap_mode_normal = 0,
	_rasterizer_lightmap_mode_no_lightmap,
	_rasterizer_lightmap_mode_fullbright,
	_rasterizer_lightmap_mode_lightmap_bitmap,
	_rasterizer_lightmap_mode_fullbright_without_bump,
};

/* ---------- prototypes/RASTERIZER.C */

void rasterizer_environment_lightmaps_begin(
	void);
void rasterizer_environment_diffuse_textures_begin(
	void);
void rasterizer_environment_specular_lightmaps_begin(
	void);
void rasterizer_environment_reflection_lightmap_masks_begin(
	void);
void rasterizer_environment_diffuse_lights_begin(
	void);
/* port: (rasterizer_xbox_environment.c: the enhanced flashlight's gel) */
union real_vector3d;
boolean rasterizer_environment_port_gel(
	long light_index,
	union real_vector3d *forward,
	union real_vector3d *up,
	union real_vector3d *left,
	void const **gel,
	void const **attenuation);
void rasterizer_environment_port_gel_textures(
	long gel_bitmap_group_index,
	void const **gel,
	void const **attenuation);
/* port: (rasterizer_xbox_environment.c: a light's gel frame from its submit
parameters, a light not submitted this frame's too; whether a light
definition's gel turns: port/linux/game/lt_lights.c's still lights) */
struct rasterizer_light_submit_parameters;
boolean rasterizer_environment_port_gel_frame(
	struct rasterizer_light_submit_parameters const *light,
	union real_vector3d *forward,
	union real_vector3d *up,
	union real_vector3d *left);
boolean rasterizer_environment_port_gel_turns(
	void const *light_definition);
void rasterizer_environment_specular_lights_begin(
	void);
void rasterizer_environment_fog_begin(
	void);
void rasterizer_environment_fog_end(
	void);
void rasterizer_environment_fog_screen_end(
	void);

#endif // __RASTERIZER_ENVIRONMENT_H
