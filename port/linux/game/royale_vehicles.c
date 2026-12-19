/*
ROYALE_VEHICLES.C

Glassed's vehicles, a lane of their own (royale.h): in every Glassed game
whose gametype has them (its option glassed_left_out without its vehicles'
flag, the default and the byte older gametypes hold), never in any other
game.
The island file's [[vehicle]] tables are the spots they may stand on, each
with the kinds it may hold (royale_config.c).

Who does what:
- The host (or a game of one machine) draws the match's vehicles' spots at
  INSERTION's first tick (royale_vehicles_draw: its Warthogs, then its
  Ghosts, each on a spot not yet drawn that may hold it) from the match's
  seed on a seed of the lane's own, so the game's shared random numbers are
  not drawn from, and makes each once a match (as the Pelicans are made), as
  the game's own respawn makes a vehicle: nothing about it changed (it takes
  damage, can be entered, and deactivates as any vehicle). The vehicle set
  "none" of Royale's modes would refuse it: royale_insertion_creating, which
  the game engine's remap asks, says TRUE while it is made. The network
  carries the vehicles to the clients, as it carries the Pelicans; a client
  knows the lane is on from the gametype's option, which the host sends.
- The host seats a slot in one at a match second (a test's switch's second
  form).
- The fire takes them (the host's): a made vehicle the fire's front has
  passed is ended once no living player has ridden it for a second, and
  tried again each second, a few times, if it does not die
  (royale_vehicles_fire).
- The host logs each made vehicle each match second, and at once when its
  dead bit, its riders or its side of the fire's front changes; every machine
  logs its count of vehicles by kind at match second 60 and at RESULTS' first
  tick, and a client its own view of the vehicles each second.
- Every machine draws a dead Warthog of its list burnt: the light it is drawn
  with darkened to soot's (royale_vehicles_object_lighting, through the
  objects' lighting hook royale_cinema.c has). Drawing alone: nothing the
  ticks read, no random number, nothing sent. Nothing but the fire ends a
  Warthog (its body has no vitality), so a dead one is the fire's on every
  machine; a Ghost, which a player can also shoot apart, keeps its own wreck.

Tests: HALO_ROYALE_VEHICLES=off makes none whatever the gametype says, and
logs nothing (a seeded match plays as before the lane); make, or
make:<second>:<slot>, makes them whatever it says, the second form seating
that slot (read strictly, royale_vehicles_switch_parse; anything else is
refused with one line and the gametype decides).
*/

#include "cseries.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "game/players.h"
#include "math/real_math.h"
#include "networking/network_game_globals.h"
#include "objects/damage.h"
#include "objects/damage_resistances.h"
#include "objects/object_definitions.h"
#include "objects/objects.h"
#include "physics/collision_model_definitions.h"
#include "render/render.h"
#include "tag_files/tag_groups.h"
#include "units/unit_definitions.h"
#include "units/units.h"
#include "units/vehicle_definitions.h"

#include "royale.h"
#include "royale_beam.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* (network_test.c) the run is a network test's */
boolean network_test_hooks(void);

void platform_log(char const *format, ...);

/* (a test's) the latest match second the switch may name: an hour */
#define ROYALE_VEHICLES_MAXIMUM_SECOND 3600
/* the match second every machine counts its vehicles at */
#define ROYALE_VEHICLES_COUNT_SECOND 60
/* a vehicle's riders as the log writes them */
#define ROYALE_VEHICLES_RIDERS_TEXT 96
/* (the host's) the fire's grace: the seconds a vehicle behind the front
goes with no living rider, in a row, before the fire takes it */
#define ROYALE_VEHICLES_FIRE_GRACE_SECONDS 1.0f
/* (the host's) a taken vehicle not dead: tried again each this many
seconds, at most this many tries in all, then left alive (told once) */
#define ROYALE_VEHICLES_FIRE_RETRY_SECONDS 1.0f
#define ROYALE_VEHICLES_FIRE_TRIES 5
/* (every machine's, drawing alone) the share of its light a burnt Warthog
is drawn with, by channel: soot's, a little warm */
#define ROYALE_VEHICLES_BURNT_RED 0.24f
#define ROYALE_VEHICLES_BURNT_GREEN 0.2f
#define ROYALE_VEHICLES_BURNT_BLUE 0.17f

/* (damage.c's struct damage_resistance flags) */
enum
{
	_vehicles_takes_body_damage_for_children_bit = 1
};

/* the vehicles a match has, by kind (enum royale_glassed_vehicle_kind) */
static short const royale_vehicles_wanted[NUMBER_OF_ROYALE_GLASSED_VEHICLE_KINDS] = { 3, 3 };

/* the tags of enum royale_glassed_vehicle_kind, and their names */
static char const *const royale_vehicles_tags[NUMBER_OF_ROYALE_GLASSED_VEHICLE_KINDS] = { "vehicles\\warthog\\warthog",
	"vehicles\\ghost\\ghost" };
static char const *const royale_vehicles_names[NUMBER_OF_ROYALE_GLASSED_VEHICLE_KINDS] = { "warthog", "ghost" };

/* (the host's) the fire's count of a vehicle: the ticks in a row it has
gone behind the front with no living rider, whether the fire has taken it,
its tries to end it (past ROYALE_VEHICLES_FIRE_TRIES: left alive) and the
ticks since the last */
struct royale_vehicles_fire_clock
{
	short riderless_ticks;
	boolean taken;
	short tries;
	short since_try;
};

/* what a test's switch asks (royale_vehicles_switch_parse) */
enum
{
	/* nothing, or a value refused: the gametype decides */
	_vehicles_switch_refused = 0,
	_vehicles_switch_make,
	_vehicles_switch_off
};

/* what the fire does to a vehicle on a tick (royale_vehicles_fire_step) */
enum
{
	_vehicles_fire_wait,
	_vehicles_fire_take,
	/* a taken vehicle still not dead: tried again */
	_vehicles_fire_again,
	/* the last try gone by and the vehicle still not dead: left alive */
	_vehicles_fire_left,
	/* a living rider found in a vehicle taken but not yet dead: the taking
	called off */
	_vehicles_fire_call_off
};

/* a vehicle the lane watches: the host's, one it made (its number the
draw's); a client's, one it found */
struct royale_vehicles_watched
{
	long object_index; /* NONE: not made */
	short kind;
	/* (the host's) the fire's count */
	struct royale_vehicles_fire_clock fire;
	/* what the last line said: gone (logged once), its dead bit, behind the
	front, its riders */
	boolean gone;
	boolean dead;
	boolean behind;
	char riders[ROYALE_VEHICLES_RIDERS_TEXT];
};

static struct
{
	/* read at the lane's start: on (a Glassed game whose gametype has
	vehicles, or a test's make), the match second a slot is seated at and the
	slot (NONE: none asked) */
	boolean on;
	long seat_second;
	long seat_slot;
	/* the host's: made (once a match), the seat asked (once), and TRUE while
	object_new makes one (royale_vehicles_creating) */
	boolean made;
	boolean seat_done;
	boolean creating;
	/* the vehicles watched, and the match second last logged (NONE none) */
	short count;
	struct royale_vehicles_watched vehicles[ROYALE_GLASSED_MAXIMUM_VEHICLES];
	long last_second;
	/* every machine's count lines: at match second 60, at RESULTS */
	boolean counted;
	boolean counted_results;
} royale_vehicles;

static boolean royale_vehicles_authority(
	void)
{
	return !network_game_distributed_client();
}

/* (a test's: HALO_ROYALE_VEHICLES) "off"; or "make", or
"make:<second>:<slot>", read strictly: the second whole digits from 1 to
ROYALE_VEHICLES_MAXIMUM_SECOND, the slot whole digits below
ROYALE_MAXIMUM_PLAYERS (both NONE for "make" or "off" alone).
_vehicles_switch_refused, nothing written, for anything else ("make:",
"make:40", "make:40:", "make:abc:0", "make:40:-1", "make:0:0", "drive",
"off:1", trailing text) */
static short royale_vehicles_switch_parse(
	char const *value,
	long *second,
	long *slot)
{
	long const limits[2] = { ROYALE_VEHICLES_MAXIMUM_SECOND, ROYALE_MAXIMUM_PLAYERS - 1 };
	long numbers[2] = { 0, 0 };
	char const *cursor;
	short index;

	if (!strcmp(value, "off"))
	{
		*second = NONE;
		*slot = NONE;
		return _vehicles_switch_off;
	}
	if (strncmp(value, "make", 4) != 0)
		return _vehicles_switch_refused;
	cursor = value + 4;
	if (*cursor == 0)
	{
		*second = NONE;
		*slot = NONE;
		return _vehicles_switch_make;
	}
	for (index = 0; index < 2; index++)
	{
		short digits = 0;

		if (*cursor != ':')
			return _vehicles_switch_refused;
		cursor++;
		while (*cursor >= '0' && *cursor <= '9' && digits < 9)
		{
			numbers[index] = numbers[index] * 10 + (*cursor - '0');
			cursor++;
			digits++;
		}
		if (digits == 0 || numbers[index] > limits[index])
			return _vehicles_switch_refused;
	}
	if (*cursor != 0)
		return _vehicles_switch_refused;
	if (numbers[0] < 1)
		return _vehicles_switch_refused;
	*second = numbers[0];
	*slot = numbers[1];
	return _vehicles_switch_make;
}

/* the match's whole seconds */
static long royale_vehicles_second(
	void)
{
	return royale_match_time() / MAX(royale_seconds_to_ticks(1.0f), 1);
}

/* ---- making them (the host's) */

/* (the host's, at the drop) the match's vehicles' spots, drawn from the
island file's: for each kind in turn (the Warthogs, then the Ghosts), its
wanted count of spots, each from those not yet drawn that may hold it, all
as likely; fewer when they run out. From the match's seed on a seed of the
lane's own (seed_random_range, as the loot's plan draws), which takes
nothing of the game's shared random numbers: every machine would draw the
same, and no other event of the match moves by it. Each vehicle's spot and
kind written in the order drawn; returns how many. Plain data, so the
harness takes it (tools/harness/tests/test_royale_vehicles.py) */
static short royale_vehicles_draw(
	unsigned long seed,
	struct royale_glassed_vehicle const *spots,
	short spot_count,
	short const *wanted,
	short *drawn_spots,
	short *drawn_kinds)
{
	/* (the vehicles' own seed, from the match's: "vehi") */
	unsigned long vehicles_seed = seed ^ 0x76656869UL;
	boolean drawn[ROYALE_GLASSED_MAXIMUM_VEHICLES];
	short count = 0;
	short kind;
	short index;

	spot_count = (short)PIN(spot_count, 0, ROYALE_GLASSED_MAXIMUM_VEHICLES);
	for (index = 0; index < spot_count; index++)
		drawn[index] = FALSE;
	for (kind = 0; kind < NUMBER_OF_ROYALE_GLASSED_VEHICLE_KINDS; kind++)
	{
		short made;

		for (made = 0; made < wanted[kind] && count < ROYALE_GLASSED_MAXIMUM_VEHICLES; made++)
		{
			short open[ROYALE_GLASSED_MAXIMUM_VEHICLES];
			short open_count = 0;

			for (index = 0; index < spot_count; index++)
			{
				if (!drawn[index] && TEST_FLAG(spots[index].kinds, kind))
					open[open_count++] = index;
			}
			if (open_count == 0)
				break;
			index = open[seed_random_range(&vehicles_seed, 0, open_count)];
			drawn[index] = TRUE;
			drawn_spots[count] = index;
			drawn_kinds[count] = kind;
			count++;
		}
	}
	return count;
}

/* the match's vehicles made at the spots drawn (royale_vehicles_draw), as
the game's respawn makes one (game_engine.c's vehicle respawn): placed,
facing its spot's yaw, upright */
static void royale_vehicles_make(
	void)
{
	struct royale_glassed_config const *glassed = royale_glassed_config_get();
	short spots[ROYALE_GLASSED_MAXIMUM_VEHICLES];
	short kinds[ROYALE_GLASSED_MAXIMUM_VEHICLES];
	char text[ROYALE_GLASSED_MAXIMUM_VEHICLES * 12];
	short length = 0;
	short count;
	short index;

	royale_vehicles.made = TRUE;
	if (!glassed || glassed->vehicle_count == 0)
	{
		platform_log("royale vehicles: the island file lists none");
		return;
	}
	count = royale_vehicles_draw(royale_match_seed(), glassed->vehicles, glassed->vehicle_count,
		royale_vehicles_wanted, spots, kinds);
	text[0] = 0;
	for (index = 0; index < count; index++)
	{
		snprintf(text + length, sizeof(text) - (size_t)length, " %s:%d", royale_vehicles_names[kinds[index]],
			spots[index]);
		length = (short)strlen(text);
	}
	platform_log("royale vehicles: drew %d of %d spots by the match's seed %08lx:%s", count, glassed->vehicle_count,
		royale_match_seed(), text);
	for (index = 0; index < count; index++)
	{
		struct royale_glassed_vehicle const *listed = &glassed->vehicles[spots[index]];
		struct royale_vehicles_watched *vehicle = &royale_vehicles.vehicles[index];
		short kind = kinds[index];
		struct object_placement_data placement;
		long tag_index;

		vehicle->object_index = NONE;
		vehicle->kind = kind;
		royale_vehicles.count = index + 1;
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
				platform_log("royale vehicles: made %d %s at spot %d (%.2f, %.2f, %.2f) yaw %.3f, object %lx, body "
					"vitality %.1f, takes body damage for children %s, destroyed below %.3f", index,
					royale_vehicles_names[kind], spots[index], listed->position.x, listed->position.y,
					listed->position.z, listed->yaw, vehicle->object_index,
					object_get_maximum_body_vitality(vehicle->object_index, TRUE),
					TEST_FLAG(collision_model->resistance.flags, _vehicles_takes_body_damage_for_children_bit) ? "yes" :
					"no", collision_model->resistance.body_destroyed_threshold);
			}
			else
			{
				platform_log("royale vehicles: made %d %s at spot %d (%.2f, %.2f, %.2f) yaw %.3f, object %lx, body "
					"vitality %.1f, no collision model", index, royale_vehicles_names[kind], spots[index],
					listed->position.x, listed->position.y, listed->position.z, listed->yaw, vehicle->object_index,
					object_get_maximum_body_vitality(vehicle->object_index, TRUE));
			}
		}
	}
}

/* ---- seating a slot (the host's) */

/* the player of a slot, NONE if none */
static long royale_vehicles_player_of_slot(
	long slot)
{
	struct data_iterator iterator;

	data_iterator_new(&iterator, player_data);
	while (data_iterator_next(&iterator))
	{
		if (DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index) == slot)
			return iterator.datum_index;
	}
	return NONE;
}

/* a vehicle's driver's seat while it is free, NONE if none */
static short royale_vehicles_free_driver_seat(
	long vehicle_index)
{
	short seat_count = unit_definition_get(object_get(vehicle_index)->definition_index)->unit.seats.count;
	short seat_index;

	for (seat_index = 0; seat_index < seat_count; seat_index++)
	{
		if (unit_seat_is_driver(vehicle_index, seat_index) && !unit_seat_filled(vehicle_index, seat_index))
			return seat_index;
	}
	return NONE;
}

/* (a test's: the switch's make:<second>:<slot>) at that match second, the
slot's player, on foot and alive whatever their Royale state, into the
driver's seat of the nearest made vehicle not dead with that seat free */
static void royale_vehicles_seat(
	void)
{
	long slot = royale_vehicles.seat_slot;
	long player_index = royale_vehicles_player_of_slot(slot);
	struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;
	struct object_datum *unit;
	long nearest_index = NONE;
	short nearest_number = NONE;
	short nearest_seat = NONE;
	real nearest_distance = 0.0f;
	short index;

	royale_vehicles.seat_done = TRUE;
	if (!player)
	{
		platform_log("royale vehicles: slot %ld cannot sit: not in the game", slot);
		return;
	}
	unit = player->unit_index != NONE ? object_try_and_get(player->unit_index) : NULL;
	if (!unit)
	{
		platform_log("royale vehicles: slot %ld (state %d) cannot sit: no unit", slot, royale_player_state(player_index));
		return;
	}
	if (TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
	{
		platform_log("royale vehicles: slot %ld (state %d) cannot sit: dead", slot, royale_player_state(player_index));
		return;
	}
	if (unit->object.parent_object_index != NONE)
	{
		platform_log("royale vehicles: slot %ld (state %d) cannot sit: seated", slot, royale_player_state(player_index));
		return;
	}
	for (index = 0; index < royale_vehicles.count; index++)
	{
		struct royale_vehicles_watched const *vehicle = &royale_vehicles.vehicles[index];
		struct object_datum *object = vehicle->object_index != NONE ? object_try_and_get(vehicle->object_index) : NULL;
		short seat_index;
		real distance;

		if (!object || TEST_FLAG(object->object.damage_flags, _object_dead_bit))
			continue;
		seat_index = royale_vehicles_free_driver_seat(vehicle->object_index);
		if (seat_index == NONE)
			continue;
		distance = distance_squared3d(&unit->object.position, &object->object.position);
		if (nearest_index == NONE || distance < nearest_distance)
		{
			nearest_index = vehicle->object_index;
			nearest_number = index;
			nearest_seat = seat_index;
			nearest_distance = distance;
		}
	}
	if (nearest_index == NONE)
	{
		platform_log("royale vehicles: slot %ld (state %d) cannot sit: no free vehicle", slot,
			royale_player_state(player_index));
		return;
	}
	if (!unit_enter_seat(player->unit_index, nearest_index, nearest_seat))
	{
		platform_log("royale vehicles: slot %ld (state %d) cannot sit: unit_enter_seat refused %d's seat %d", slot,
			royale_player_state(player_index), nearest_number, nearest_seat);
		return;
	}
	platform_log("royale vehicles: slot %ld (state %d) takes the driver's seat of %d (seat %d, %.1f away)", slot,
		royale_player_state(player_index), nearest_number, nearest_seat, sqrtf(nearest_distance));
}

/* ---- watching them */

/* (a client's) the vehicles of the kinds the island file may list that it
has not found yet, in the order its objects are held */
static void royale_vehicles_find(
	void)
{
	struct object_iterator iterator;

	object_iterator_new(&iterator, _object_mask_vehicle, 0);
	while (object_iterator_next(&iterator) && royale_vehicles.count < ROYALE_GLASSED_MAXIMUM_VEHICLES)
	{
		char const *name = tag_get_name(object_get(iterator.index)->definition_index);
		short kind;
		short index;

		for (kind = 0; kind < NUMBER_OF_ROYALE_GLASSED_VEHICLE_KINDS; kind++)
		{
			if (name && !strcmp(name, royale_vehicles_tags[kind]))
				break;
		}
		if (kind == NUMBER_OF_ROYALE_GLASSED_VEHICLE_KINDS)
			continue;
		for (index = 0; index < royale_vehicles.count; index++)
		{
			if (royale_vehicles.vehicles[index].object_index == iterator.index)
				break;
		}
		if (index < royale_vehicles.count)
			continue;
		royale_vehicles.vehicles[royale_vehicles.count].object_index = iterator.index;
		royale_vehicles.vehicles[royale_vehicles.count].kind = kind;
		royale_vehicles.count++;
	}
}

/* a vehicle's player riders: "<slot>:<state>:<seat>" each */
static void royale_vehicles_riders(
	long vehicle_index,
	char *text,
	short size)
{
	long child_index;
	short length = 0;

	text[0] = 0;
	for (child_index = object_get(vehicle_index)->object.first_child_object_index; child_index != NONE;
		child_index = object_get(child_index)->object.next_object_index)
	{
		struct object_datum *child = object_get(child_index);
		struct unit_datum *unit = (struct unit_datum *)child;

		if (!TEST_FLAG(_object_mask_unit, child->object.type) || unit->unit.player_index == NONE)
			continue;
		snprintf(text + length, (size_t)(size - length), "%s%ld:%d:%d", length ? " " : "",
			(long)DATUM_INDEX_TO_ABSOLUTE_INDEX(unit->unit.player_index), royale_player_state(unit->unit.player_index),
			unit->unit.parent_seat_index);
		length = (short)strlen(text);
	}
}

/* ---- the fire (the host's) */

/* whether a player rides the vehicle alive */
static boolean royale_vehicles_living_rider(
	long vehicle_index)
{
	long child_index;

	for (child_index = object_get(vehicle_index)->object.first_child_object_index; child_index != NONE;
		child_index = object_get(child_index)->object.next_object_index)
	{
		struct object_datum *child = object_get(child_index);

		if (TEST_FLAG(_object_mask_unit, child->object.type) &&
			((struct unit_datum *)child)->unit.player_index != NONE &&
			!TEST_FLAG(child->object.damage_flags, _object_dead_bit))
		{
			return TRUE;
		}
	}
	return FALSE;
}

/* (the host's) the fire's choice for a made vehicle not yet dead, each tick,
from whether its origin is behind the front and whether a player rides it
alive. Taken once it has gone more than grace_ticks ticks in a row behind
the front with no living rider: so a client hears that the rider got out
before it hears that the vehicle died, and never kills the rider on its own.
A taking not yet done (the kill lands in the vehicle's damage update) is
called off if a living rider is in it: a player who got in after the take
is not killed with it. A taken vehicle that does not die (a kind whose
damage update cannot end it) is tried again each retry_ticks, at most
ROYALE_VEHICLES_FIRE_TRIES tries in all, then left alive. Plain data, so
the harness takes it (tools/harness/tests/test_royale_vehicles.py) */
static short royale_vehicles_fire_step(
	struct royale_vehicles_fire_clock *clock,
	boolean behind,
	boolean living_rider,
	short grace_ticks,
	short retry_ticks)
{
	if (clock->taken)
	{
		if (living_rider)
		{
			clock->taken = FALSE;
			clock->riderless_ticks = 0;
			return _vehicles_fire_call_off;
		}
		if (clock->tries > ROYALE_VEHICLES_FIRE_TRIES || ++clock->since_try < retry_ticks)
			return _vehicles_fire_wait;
		clock->since_try = 0;
		clock->tries++;
		return clock->tries > ROYALE_VEHICLES_FIRE_TRIES ? _vehicles_fire_left : _vehicles_fire_again;
	}
	if (!behind || living_rider)
	{
		clock->riderless_ticks = 0;
		return _vehicles_fire_wait;
	}
	if (++clock->riderless_ticks <= grace_ticks)
		return _vehicles_fire_wait;
	clock->taken = TRUE;
	clock->tries = 1;
	clock->since_try = 0;
	return _vehicles_fire_take;
}

/* each made vehicle whose origin the fire's front has passed, once no player
has ridden it alive for the fire's grace (royale_vehicles_fire_step; the
fire's own damage takes a rider first, royale_beam.c, so their death is the
fire's in the bots' tally): ended as a script's act of god ends a unit, out
of the scores (unit_kill_no_statistics, as Duel's ends). object_damage_update
turns it into a kill outright, which depletes even a body of no vitality (the
Warthog's): the dead bit set, a rider left killed by the game's own rule
(damage.c's object_deplete_body), the wreck left where it is. The network
carries the death to the clients. Woken each tick until it is dead or left: an
inactive object is not updated. A player gets in during game.c's
players_update_before_game, before this (the game engine's update) and before
the objects' update that lands the kill, so one who got in is seen here first */
static void royale_vehicles_fire(
	void)
{
	short grace_ticks = (short)royale_seconds_to_ticks(ROYALE_VEHICLES_FIRE_GRACE_SECONDS);
	short retry_ticks = (short)royale_seconds_to_ticks(ROYALE_VEHICLES_FIRE_RETRY_SECONDS);
	short index;

	for (index = 0; index < royale_vehicles.count; index++)
	{
		struct royale_vehicles_watched *vehicle = &royale_vehicles.vehicles[index];
		struct object_datum *object;
		char riders[ROYALE_VEHICLES_RIDERS_TEXT];
		real_point3d origin;
		real depth;

		if (vehicle->object_index == NONE || vehicle->gone)
			continue;
		object = object_try_and_get(vehicle->object_index);
		if (!object || !TEST_FLAG(_object_mask_vehicle, object->object.type) ||
			TEST_FLAG(object->object.damage_flags, _object_dead_bit))
		{
			continue;
		}
		depth = royale_beam_depth(object_get_origin(vehicle->object_index, &origin));
		switch (royale_vehicles_fire_step(&vehicle->fire, depth > 0.0f,
			royale_vehicles_living_rider(vehicle->object_index), grace_ticks, retry_ticks))
		{
		case _vehicles_fire_take:
			royale_vehicles_riders(vehicle->object_index, riders, (short)sizeof(riders));
			platform_log("royale vehicles: %d taken by the fire at second %ld depth %.1f (act of god), riders [%s]",
				index, royale_vehicles_second(), depth, riders);
			unit_kill_no_statistics(vehicle->object_index);
			object_activate(vehicle->object_index);
			break;
		case _vehicles_fire_again:
			platform_log("royale vehicles: %d not dead after the fire took it: tried again at second %ld (try %d of %d)",
				index, royale_vehicles_second(), (int)vehicle->fire.tries, ROYALE_VEHICLES_FIRE_TRIES);
			unit_kill_no_statistics(vehicle->object_index);
			object_activate(vehicle->object_index);
			break;
		case _vehicles_fire_left:
			platform_log("royale vehicles: %d still not dead after %d tries at second %ld: the fire leaves it", index,
				ROYALE_VEHICLES_FIRE_TRIES, royale_vehicles_second());
			break;
		case _vehicles_fire_call_off:
			SET_FLAG(object->object.damage_flags, _object_die_act_of_god_no_statistics_bit, FALSE);
			royale_vehicles_riders(vehicle->object_index, riders, (short)sizeof(riders));
			platform_log("royale vehicles: %d's taking called off at second %ld: a rider got in, riders [%s]", index,
				royale_vehicles_second(), riders);
			break;
		default:
			if (vehicle->fire.taken && vehicle->fire.tries <= ROYALE_VEHICLES_FIRE_TRIES)
				object_activate(vehicle->object_index);
			break;
		}
	}
}

/* ---- drawn burnt (every machine's) */

/* whether an object is drawn burnt: a Warthog of this machine's list (the
same handle, salt and all), dead. Plain data, so the harness takes it
(tools/harness/tests/test_royale_vehicles.py) */
static boolean royale_vehicles_drawn_burnt(
	struct royale_vehicles_watched const *vehicles,
	short count,
	long object_index,
	boolean dead)
{
	short index;

	if (!dead || object_index == NONE)
		return FALSE;
	for (index = 0; index < count; index++)
	{
		if (vehicles[index].object_index == object_index)
			return vehicles[index].kind == ROYALE_GLASSED_VEHICLE_WARTHOG;
	}
	return FALSE;
}

/* a light's color on a burnt Warthog: soot's share of it */
static void royale_vehicles_burnt_color(
	real_rgb_color *color)
{
	color->red *= ROYALE_VEHICLES_BURNT_RED;
	color->green *= ROYALE_VEHICLES_BURNT_GREEN;
	color->blue *= ROYALE_VEHICLES_BURNT_BLUE;
}

/* each vehicle watched: its line each match second in a network test, and at once when its
dead bit, its riders or its side of the front changes; gone once */
static void royale_vehicles_watch(
	boolean second_line)
{
	long second = royale_vehicles_second();
	short index;

	for (index = 0; index < royale_vehicles.count; index++)
	{
		struct royale_vehicles_watched *vehicle = &royale_vehicles.vehicles[index];
		struct object_datum *object;
		struct object_header_datum *header;
		char riders[ROYALE_VEHICLES_RIDERS_TEXT];
		boolean dead;
		boolean behind;
		real depth;

		if (vehicle->object_index == NONE || vehicle->gone)
			continue;
		/* (the same object, never a stale index: the engine may delete a
		vehicle itself, its riders with it) */
		object = object_try_and_get(vehicle->object_index);
		if (!object || !TEST_FLAG(_object_mask_vehicle, object->object.type))
		{
			vehicle->gone = TRUE;
			platform_log("royale vehicles: %d gone at second %ld", index, second);
			continue;
		}
		header = object_header_get(vehicle->object_index);
		dead = TEST_FLAG(object->object.damage_flags, _object_dead_bit) != 0;
		depth = royale_beam_depth(&object->object.position);
		behind = depth > 0.0f;
		royale_vehicles_riders(vehicle->object_index, riders, (short)sizeof(riders));
		if (second_line || dead != vehicle->dead || behind != vehicle->behind || strcmp(riders, vehicle->riders))
		{
			platform_log("royale vehicles: %d second %ld at (%.2f, %.2f, %.2f) depth %.1f vitality %.3f dead %d active %d "
				"riders [%s] object %lx%s", index, second, object->object.position.x, object->object.position.y,
				object->object.position.z, depth, object->object.body_vitality, dead,
				TEST_FLAG(header->flags, _object_header_active_bit) != 0, riders, vehicle->object_index,
				second_line ? "" : " (change)");
		}
		if (dead && !vehicle->dead &&
			royale_vehicles_drawn_burnt(royale_vehicles.vehicles, royale_vehicles.count, vehicle->object_index, dead))
		{
			platform_log("royale vehicles: %d drawn burnt from second %ld", index, second);
		}
		vehicle->dead = dead;
		vehicle->behind = behind;
		strcpy(vehicle->riders, riders);
	}
}

/* every machine's count of its vehicles, by kind */
static void royale_vehicles_count_line(
	void)
{
	struct object_iterator iterator;
	short counts[4] = { 0, 0, 0, 0 };

	object_iterator_new(&iterator, _object_mask_vehicle, 0);
	while (object_iterator_next(&iterator))
	{
		char const *name = tag_get_name(object_get(iterator.index)->definition_index);

		if (name && strstr(name, "warthog"))
			counts[0]++;
		else if (name && strstr(name, "ghost"))
			counts[1]++;
		else if (name && strstr(name, "pelican"))
			counts[2]++;
		else
			counts[3]++;
	}
	platform_log("royale vehicles: this machine has %d vehicles: warthog %d, ghost %d, pelican %d, other %d",
		counts[0] + counts[1] + counts[2] + counts[3], counts[0], counts[1], counts[2], counts[3]);
}

/* ---- the lane */

void royale_vehicles_start(
	struct royale_map_config const *config)
{
	char const *value = royale_test_setting("HALO_ROYALE_VEHICLES");
	short asked = _vehicles_switch_refused;

	(void)config;
	if (!royale_glassed())
	{
		if (value)
			platform_log("royale vehicles: HALO_ROYALE_VEHICLES=%s ignored: a Glassed game's alone", value);
		return;
	}
	if (value)
	{
		asked = royale_vehicles_switch_parse(value, &royale_vehicles.seat_second, &royale_vehicles.seat_slot);
		if (asked == _vehicles_switch_refused)
		{
			platform_log("royale vehicles: HALO_ROYALE_VEHICLES=%s refused: not off, make or make:<second>:<slot> in "
				"whole numbers (a second from 1 to %d, a slot below %d); the gametype decides", value,
				ROYALE_VEHICLES_MAXIMUM_SECOND, ROYALE_MAXIMUM_PLAYERS);
		}
	}
	/* (a test's off: nothing, not even a line) */
	if (asked == _vehicles_switch_off)
		return;
	if (asked != _vehicles_switch_make &&
		TEST_FLAG(game_variant_options_get()->glassed_left_out, _glassed_left_out_vehicles_bit))
	{
		platform_log("royale vehicles: none: the gametype's VEHICLES is off");
		return;
	}
	royale_vehicles.on = TRUE;
}

void royale_vehicles_tick(
	void)
{
	enum royale_phase phase = royale_phase();
	long second;

	if (!royale_vehicles.on || !royale_glassed())
		return;
	second = royale_vehicles_second();
	if (royale_vehicles_authority())
	{
		if (!royale_vehicles.made && phase == ROYALE_PHASE_INSERTION)
			royale_vehicles_make();
		if (royale_vehicles.made && !royale_vehicles.seat_done && royale_vehicles.seat_second != NONE &&
			second >= royale_vehicles.seat_second)
		{
			royale_vehicles_seat();
		}
		if (royale_vehicles.made)
			royale_vehicles_fire();
	}
	else if (phase != ROYALE_PHASE_LOBBY && second != royale_vehicles.last_second)
	{
		royale_vehicles_find();
	}
	if (phase != ROYALE_PHASE_LOBBY)
	{
		royale_vehicles_watch(second != royale_vehicles.last_second && network_test_hooks());
		royale_vehicles.last_second = second;
	}
	if (!royale_vehicles.counted && second >= ROYALE_VEHICLES_COUNT_SECOND)
	{
		royale_vehicles.counted = TRUE;
		royale_vehicles_count_line();
	}
	if (!royale_vehicles.counted_results && phase == ROYALE_PHASE_RESULTS)
	{
		royale_vehicles.counted_results = TRUE;
		royale_vehicles_count_line();
	}
}

/* (royale_cinema.c's royale_cinema_object_lighting, from the objects'
lighting: render_objects.c) a dead Warthog of this machine's list drawn
burnt (royale_vehicles_drawn_burnt): its ambient light, its sun's and its
reflections' cut to soot's share, the dynamic lights left to light it as
they find it. The renderer's own copy of its lighting alone: the ticks never
read it (a machine with no renderer plays the same) */
void royale_vehicles_object_lighting(
	long object_index,
	struct render_lighting *lighting)
{
	struct object_datum *object;
	short index;

	if (!royale_vehicles.on || !royale_glassed() || !lighting)
		return;
	object = object_try_and_get(object_index);
	if (!object || !royale_vehicles_drawn_burnt(royale_vehicles.vehicles, royale_vehicles.count, object_index,
		TEST_FLAG(object->object.damage_flags, _object_dead_bit) != 0))
	{
		return;
	}
	royale_vehicles_burnt_color(&lighting->ambient_color);
	for (index = 0; index < MAXIMUM_RENDERED_DISTANT_LIGHTS; index++)
		royale_vehicles_burnt_color(&lighting->distant_lights[index].color);
	royale_vehicles_burnt_color(&lighting->reflection_tint_color.rgb);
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

	royale_vehicles.on = FALSE;
	royale_vehicles.seat_second = NONE;
	royale_vehicles.seat_slot = NONE;
	royale_vehicles.made = FALSE;
	royale_vehicles.seat_done = FALSE;
	royale_vehicles.creating = FALSE;
	royale_vehicles.count = 0;
	for (index = 0; index < ROYALE_GLASSED_MAXIMUM_VEHICLES; index++)
	{
		struct royale_vehicles_watched *vehicle = &royale_vehicles.vehicles[index];

		vehicle->object_index = NONE;
		vehicle->kind = NONE;
		vehicle->fire.riderless_ticks = 0;
		vehicle->fire.taken = FALSE;
		vehicle->fire.tries = 0;
		vehicle->fire.since_try = 0;
		vehicle->gone = FALSE;
		vehicle->dead = FALSE;
		vehicle->behind = FALSE;
		vehicle->riders[0] = 0;
	}
	royale_vehicles.last_second = NONE;
	royale_vehicles.counted = FALSE;
	royale_vehicles.counted_results = FALSE;
}
