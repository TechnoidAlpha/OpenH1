/*
EFFECTS.H

header included in hcex build.
*/

#ifndef __EFFECTS_H
#define __EFFECTS_H
#pragma once

/* ---------- headers */

#include "cseries/cseries.h"
#include "math/real_math.h"

/* ---------- constants */

/* ---------- macros */

/* ---------- structures */

struct effect_vector_field;
struct effects_information
{
	short effect_count;
	short location_count;
	short active_effect_count;
};

/* ---------- prototypes/EFFECTS.C */

void effects_initialize(
	void);
void effects_initialize_for_new_map(
	void);
void effects_dispose_from_old_map(
	void);
void effects_dispose(
	void);
/* port: the game state written over as a whole: the first-person slots,
outside it, put right (game_state.c) */
void effects_port_game_state_rewritten(
	void);
/* port: an effect, its definition, object and first location, read
(port/linux/game/light_sources.c) */
long effects_port_next(
	long effect_index,
	long *definition_index,
	long *object_index,
	boolean *going,
	real_point3d *position);
/* port: whether an effect plays once (an impact, an explosion), not a
looping one an object carries (port/linux/game/lt_lights.c) */
boolean effects_port_get(
	long effect_index,
	long *definition_index,
	real_point3d *position,
	boolean *one_time);
boolean effects_port_one_time(
	long effect_index);
void effect_delete(
	long effect_index);
/* port: discard delayed gameplay producers at a client checkpoint boundary. */
void effects_discard_gameplay(void);
void effects_stop_on_first_person_weapon(
	short local_player_index);
void effects_information_get(
	struct effects_information *information);
void effects_disconnect_from_structure_bsp(
	void);
void effects_reconnect_to_structure_bsp(
	void);
void effect_stop(
	long effect_index,
	boolean and_delete);
boolean dangerous_effects_near_player(
	void);
long effect_new_looping(
	long definition_index,
	long object_index,
	short scale_a_function_index,
	short scale_b_function_index,
	short change_color_index);
long effect_new_from_object(
	long definition_index,
	long owner_object_index,
	long object_index,
	short force_local_player_index,
	real scale_a,
	real scale_b,
	real_rgb_color const *color,
	struct effect_vector_field const *impulse_field);
long effect_new_attached_from_markers(
	long definition_index,
	long owner_object_index,
	long object_index,
	short node_index,
	short marker_count,
	char const **marker_names,
	real_point3d const *marker_points,
	real_vector3d const *marker_forwards,
	real scale_a,
	real scale_b,
	real_rgb_color const *color,
	struct effect_vector_field const *impulse_field);
long effect_new_unattached_from_markers(
	long definition_index,
	long owner_object_index,
	real_vector3d const *translational_velocity,
	short marker_count,
	char const **marker_names,
	real_point3d const *marker_points,
	real_vector3d const *marker_forwards,
	real scale_a,
	real scale_b,
	real_rgb_color const *color,
	struct effect_vector_field const *impulse_field,
	boolean can_be_deterministic);
void effects_update(
	real dt);
/* port: the particles' effects (an effect a particle makes as it dies or
strikes), the frames': made in an array of their own, outside the game
state, between particles_effects_begin and _end (particles.c), and moved by
the frames (game_frame) */
boolean effects_port_particles_begin(
	void);
void effects_port_particles_end(
	boolean began);
void effects_port_particles_update(
	real dt);
void effects_start_on_first_person_weapon(
	short local_player_index,
	long object_index);

/* ---------- globals */

extern boolean effects_corpse_nonviolent;
extern boolean debug_effects_nonviolent;

/* ---------- public code */

#endif // __EFFECTS_H
