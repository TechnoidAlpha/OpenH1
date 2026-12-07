/*
ROYALE_VEHICLES.C

Glassed's vehicles, a lane of their own (royale.h): in a test's run alone
(royale_test_setting), a Glassed game's island file's [[vehicle]] tables
(royale_config.c). Nothing here acts without the test's switch, and nothing
in a Royale game.

Who does what:
- The host (or a game of one machine) makes each listed vehicle once a match,
  at INSERTION's first tick (as the Pelicans are made), as the game's own
  respawn makes a vehicle: nothing about it changed (it takes damage, can be
  entered, and deactivates as any vehicle). The vehicle set "none" of Royale's
  modes would refuse it: royale_insertion_creating, which the game engine's
  remap asks, says TRUE while it is made. The network carries the vehicles to
  the clients, as it carries the Pelicans.

Tests: HALO_ROYALE_VEHICLES=make, or make:<second>:<slot> (read strictly,
royale_vehicles_switch_parse; anything else is refused with one line and the
switch stays off).
*/

#include "cseries.h"
#include "game/players.h"
#include "math/real_math.h"
#include "networking/network_game_globals.h"
#include "objects/damage.h"
#include "objects/damage_resistances.h"
#include "objects/object_definitions.h"
#include "objects/objects.h"
#include "physics/collision_model_definitions.h"
#include "tag_files/tag_groups.h"
#include "units/unit_definitions.h"
#include "units/units.h"
#include "units/vehicle_definitions.h"

#include "royale.h"
#include "royale_beam.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

void platform_log(char const *format, ...);

/* (a test's) the latest match second the switch may name: an hour */
#define ROYALE_VEHICLES_MAXIMUM_SECOND 3600

/* (damage.c's struct damage_resistance flags) */
enum
{
	_vehicles_takes_body_damage_for_children_bit = 1
};

/* the tags of enum royale_glassed_vehicle_kind, and their names */
static char const *const royale_vehicles_tags[NUMBER_OF_ROYALE_GLASSED_VEHICLE_KINDS] = { "vehicles\\warthog\\warthog",
	"vehicles\\ghost\\ghost" };
static char const *const royale_vehicles_names[NUMBER_OF_ROYALE_GLASSED_VEHICLE_KINDS] = { "warthog", "ghost" };

/* a vehicle the host made (its number the island file's) */
struct royale_vehicles_watched
{
	long object_index; /* NONE: not made */
	short kind;
};

static struct
{
	/* the test's switch, read at the lane's start: on (a good value in a
	Glassed game), the match second a slot is seated at and the slot (NONE:
	none asked) */
	boolean switch_on;
	long seat_second;
	long seat_slot;
	/* the host's: made (once a match), and TRUE while object_new makes one
	(royale_vehicles_creating) */
	boolean made;
	boolean creating;
	/* the vehicles made */
	short count;
	struct royale_vehicles_watched vehicles[ROYALE_GLASSED_MAXIMUM_VEHICLES];
} royale_vehicles;

static boolean royale_vehicles_authority(
	void)
{
	return !network_game_distributed_client();
}

/* (a test's: HALO_ROYALE_VEHICLES) "make", or "make:<second>:<slot>", read
strictly: the second whole digits from 1 to ROYALE_VEHICLES_MAXIMUM_SECOND,
the slot whole digits below ROYALE_MAXIMUM_PLAYERS (both NONE for "make"
alone). FALSE, nothing written, for anything else ("make:", "make:40",
"make:40:", "make:abc:0", "make:40:-1", "make:0:0", "drive", trailing text) */
static boolean royale_vehicles_switch_parse(
	char const *value,
	long *second,
	long *slot)
{
	long const limits[2] = { ROYALE_VEHICLES_MAXIMUM_SECOND, ROYALE_MAXIMUM_PLAYERS - 1 };
	long numbers[2] = { 0, 0 };
	char const *cursor;
	short index;

	if (strncmp(value, "make", 4) != 0)
		return FALSE;
	cursor = value + 4;
	if (*cursor == 0)
	{
		*second = NONE;
		*slot = NONE;
		return TRUE;
	}
	for (index = 0; index < 2; index++)
	{
		short digits = 0;

		if (*cursor != ':')
			return FALSE;
		cursor++;
		while (*cursor >= '0' && *cursor <= '9' && digits < 9)
		{
			numbers[index] = numbers[index] * 10 + (*cursor - '0');
			cursor++;
			digits++;
		}
		if (digits == 0 || numbers[index] > limits[index])
			return FALSE;
	}
	if (*cursor != 0)
		return FALSE;
	if (numbers[0] < 1)
		return FALSE;
	*second = numbers[0];
	*slot = numbers[1];
	return TRUE;
}

/* ---- making them (the host's) */

/* the island file's vehicles made, as the game's respawn makes one
(game_engine.c's vehicle respawn): placed, facing its yaw, upright */
static void royale_vehicles_make(
	void)
{
	struct royale_glassed_config const *glassed = royale_glassed_config_get();
	short index;

	royale_vehicles.made = TRUE;
	if (!glassed || glassed->vehicle_count == 0)
	{
		platform_log("royale vehicles: the island file lists none");
		return;
	}
	for (index = 0; index < glassed->vehicle_count && index < ROYALE_GLASSED_MAXIMUM_VEHICLES; index++)
	{
		struct royale_glassed_vehicle const *listed = &glassed->vehicles[index];
		struct royale_vehicles_watched *vehicle = &royale_vehicles.vehicles[index];
		short kind = listed->kind;
		struct object_placement_data placement;
		long tag_index;

		vehicle->object_index = NONE;
		vehicle->kind = kind;
		royale_vehicles.count = index + 1;
		if (kind < 0 || kind >= NUMBER_OF_ROYALE_GLASSED_VEHICLE_KINDS)
			continue;
		tag_index = tag_loaded(VEHICLE_DEFINITION_TAG, royale_vehicles_tags[kind]);
		if (tag_index == NONE)
		{
			platform_log("royale vehicles: %d %s not made: no tag %s", index, royale_vehicles_names[kind],
				royale_vehicles_tags[kind]);
			continue;
		}
		object_placement_data_new(&placement, tag_index, NONE);
		placement.position = listed->position;
		placement.forward.i = cosf(listed->yaw);
		placement.forward.j = sinf(listed->yaw);
		placement.forward.k = 0.0f;
		placement.up = *global_up3d;
		royale_vehicles.creating = TRUE;
		vehicle->object_index = object_new(&placement);
		royale_vehicles.creating = FALSE;
		if (vehicle->object_index == NONE)
		{
			platform_log("royale vehicles: %d %s not made: object_new gave none", index, royale_vehicles_names[kind]);
			continue;
		}
		{
			struct object_datum *object = object_get(vehicle->object_index);
			long collision_model_index = object_definition_get(object->definition_index)->object.collision_model.index;
			struct collision_model const *collision_model = collision_model_index != NONE ?
				collision_model_definition_get(collision_model_index) : NULL;

			/* (the tag's facts damage.c reads: object_damage_body's
			destroyed threshold, object_cause_damage's flag) */
			if (collision_model)
			{
				platform_log("royale vehicles: made %d %s at (%.2f, %.2f, %.2f) yaw %.3f, object %lx, body vitality %.1f, "
					"takes body damage for children %s, destroyed below %.3f", index, royale_vehicles_names[kind],
					listed->position.x, listed->position.y, listed->position.z, listed->yaw, vehicle->object_index,
					object_get_maximum_body_vitality(vehicle->object_index, TRUE),
					TEST_FLAG(collision_model->resistance.flags, _vehicles_takes_body_damage_for_children_bit) ? "yes" :
					"no", collision_model->resistance.body_destroyed_threshold);
			}
			else
			{
				platform_log("royale vehicles: made %d %s at (%.2f, %.2f, %.2f) yaw %.3f, object %lx, body vitality %.1f, "
					"no collision model", index, royale_vehicles_names[kind], listed->position.x, listed->position.y,
					listed->position.z, listed->yaw, vehicle->object_index,
					object_get_maximum_body_vitality(vehicle->object_index, TRUE));
			}
		}
	}
}

/* ---- the lane */

void royale_vehicles_start(
	struct royale_map_config const *config)
{
	char const *value = royale_test_setting("HALO_ROYALE_VEHICLES");

	(void)config;
	if (!value)
		return;
	if (!royale_glassed())
	{
		platform_log("royale vehicles: HALO_ROYALE_VEHICLES=%s ignored: a Glassed game's alone", value);
		return;
	}
	if (!royale_vehicles_switch_parse(value, &royale_vehicles.seat_second, &royale_vehicles.seat_slot))
	{
		platform_log("royale vehicles: HALO_ROYALE_VEHICLES=%s refused: not make or make:<second>:<slot> in whole "
			"numbers (a second from 1 to %d, a slot below %d); nothing is made", value, ROYALE_VEHICLES_MAXIMUM_SECOND,
			ROYALE_MAXIMUM_PLAYERS);
		return;
	}
	royale_vehicles.switch_on = TRUE;
}

void royale_vehicles_tick(
	void)
{
	if (!royale_vehicles.switch_on || !royale_glassed())
		return;
	if (royale_vehicles_authority() && !royale_vehicles.made && royale_phase() == ROYALE_PHASE_INSERTION)
		royale_vehicles_make();
}

/* (core: game_engine.c's remap, through royale_insertion_creating) */
boolean royale_vehicles_creating(
	void)
{
	return royale_vehicles.creating;
}

void royale_vehicles_reset(
	void)
{
	short index;

	royale_vehicles.switch_on = FALSE;
	royale_vehicles.seat_second = NONE;
	royale_vehicles.seat_slot = NONE;
	royale_vehicles.made = FALSE;
	royale_vehicles.creating = FALSE;
	royale_vehicles.count = 0;
	for (index = 0; index < ROYALE_GLASSED_MAXIMUM_VEHICLES; index++)
	{
		struct royale_vehicles_watched *vehicle = &royale_vehicles.vehicles[index];

		vehicle->object_index = NONE;
		vehicle->kind = NONE;
	}
}
