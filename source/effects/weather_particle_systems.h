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
