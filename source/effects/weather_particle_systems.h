/*
WEATHER_PARTICLE_SYSTEMS.H

header included in hcex build.
*/

#ifndef __WEATHER_PARTICLE_SYSTEMS_H
#define __WEATHER_PARTICLE_SYSTEMS_H
#pragma once

/* ---------- headers */

#include "cseries/cseries.h"
#include "memory/data.h"

/* ---------- constants */

/* ---------- macros */

/* ---------- structures */

/* ---------- prototypes/WEATHER_PARTICLE_SYSTEMS.C */

void weather_particle_system_new(
	short local_player_index,
	long definition_index,
	real scale);
/* port: (render_enumerate.c) */
struct shader_effect_definition;
void weather_particle_systems_port_enumerate(
	void (*draw)(long bitmap_group_index, struct shader_effect_definition const *shader));
/* port: (acoustic_game.c, survey #21) */
real weather_particle_system_port_streaks(
	short weather_palette_index);
/* port: (world_rt_game.c) unified RT weather state (0=none, 1=rain, 2=snow) */
struct weather_particle_port_state
{
	unsigned int kind;
	real precip_intensity;
	real surface_intensity;
	real fall_speed;
	real wind[3];
	real flake_size;
	real tint[3];
	real ripple_rate;
	unsigned int flags;
};
enum
{
	_weather_particle_port_none = 0,
	_weather_particle_port_rain = 1,
	_weather_particle_port_snow = 2,
	_weather_particle_port_flag_visor = 1
};
int weather_particle_systems_port_state(
	struct weather_particle_port_state *out);
void weather_particle_systems_render(
	void);

/* ---------- globals */

/* ---------- public code */

void weather_particle_systems_initialize(
	void);
void weather_particle_systems_initialize_for_new_map(
	void);
void weather_particle_systems_dispose_from_old_map(
	void);
void weather_particle_systems_dispose(
	void);
void weather_particle_system_delete(
	short local_player_index);

extern struct data_array *weather_particle_data;
extern boolean weather;

#endif // __WEATHER_PARTICLE_SYSTEMS_H
