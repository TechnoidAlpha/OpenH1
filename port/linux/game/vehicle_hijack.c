/*
VEHICLE_HIJACK.C

Halo 2's boarding, in OpenH1's games (game.vehicle_hijack, off by default; a
Legacy game's machines never play it: network_standard_vehicle_hijack). A
player on foot beside a seat of an enemy's vehicle they could get into were
it empty (the reach of players.c's examination of a nearby vehicle and
units.c's unit_find_nearby_seat) is offered it: the action prompt reads
"Hold <action> to hijack" (hud.c), and the hold that swaps a weapon
(player_control.c's minimum_weapon_swap_ticks, so that a tap never does it)
begins it. The seats: a Ghost's or a Warthog's driver, a Warthog's gunner, a
Banshee's pilot low or hovering, the Scorpion's driver (boarded, below);
never a turret's or a passenger's, as in Halo 2. The reach is about Halo 2's
(VEHICLE_HIJACK_REACH, farther out than the game's own entry), from either
side of a seat entered from a side, and a vehicle moving past is boarded,
as long as it is not too fast or coming at the jacker (vehicle_hijack.h's
VEHICLE_HIJACK_MAXIMUM_SPEED, VEHICLE_HIJACK_WALK_SPEED). An enemy is
another team's (free for all: anyone else's, but never a squad-mate's in a
Glassed game; the campaign: the Covenant's, never a marine or another player).

The vault lands where the seat is when it comes down: its landing is kept
in the vehicle's frame, and the jacker holds on there, moving with it, until
the throw. The Scorpion's driver is not thrown out: the jacker lands on its
top over the hatch and rides it, the first blow as they come down and then
one for each melee pressed (VEHICLE_HIJACK_BEAT_TICKS apart), each the
melee's real damage to the driver alone (vehicle_hijack_beat: dealt by the
jacker's own machine, a client's reported to its host); the driver drives
and fights on meanwhile. Once the driver dies, the jacker takes the seat; a
jump takes them off.

What follows is the game's own, in about a second (30 ticks a second at any
rate, VEHICLE_HIJACK_*_TICKS), and nothing new is drawn:

1. The vault: a low, quick arc (a quarter of a world unit over the line,
   VEHICLE_HIJACK_VAULT_TICKS) from where the jacker stood to beside the
   seat: its entrance (unit_get_seat_entrance_point, where its enter
   animation begins), moved out along the seat's way in until a body
   standing there is clear of the vehicle (its physics, which keeps a
   biped out, and its model), on the floor; over the vehicle's side, low,
   where the line crosses it. Where no body fits there (another vehicle
   parked against that side, a wall), no hijack is offered: the jacker set
   inside a vehicle is crushed by it (physics.c's vehicle collision damage),
   so it is never begun. The jacker is set on the arc at each tick's end,
   moving along it between, airborne (the biped's own airborne pose), with
   its controls held, and lands there. The arc is placed, quicker than the
   level's gravity (its last steps down as fast as a fall of some twenty
   units, from over a Ghost to beside it), so while the sequence carries
   the jacker it takes no falling damage (bipeds.c) and the vehicle it
   boards neither pushes nor runs it over (physics.c):
   vehicle_hijack_unit_carried.
2. The blow, as they come down: the melee's action (the third person's
   overlay, the first person's melee of the weapon in hand), which deals
   no damage: no melee's timer is started.
3. The throw: the rider's seat passes no controls from the leap on
   (unit_update's, vehicles.c's sub-steps), then the rider is put out as the
   vehicle's own ejection puts a rider out when it flips (unit_exit_seat_end),
   stood clear of the vehicle at a spot the level has room for on the
   entrance's side (else where the ejection left them), drawn moving there
   from the seat, and flung up and away, airborne: the biped's flying pose,
   its landing. An AI is told it left the vehicle and fights on foot; a
   player's controls are held until they land, and their view jolts as a
   melee's hit jolts it (the jacker's weapon's melee damage's effect, only
   seen: player_effect_start).
4. The seat taken: unit_enter_seat, whose enter animation glides the jacker
   from where they are into it; another enemy aboard (a Warthog's gunner)
   stays. Their action button then does nothing until let go, so that the
   held button does not take them straight out.

It is the simulation, and deterministic: the units' states, the times, no
random number but those the game's own code draws (an airborne biped's
spin). It is called off before the throw (both on foot, the jacker landing
where the leap took them) if the vehicle dies, flips or goes, or the rider
or the jacker dies or leaves.

Where this machine decides the game (a local game, a host, a demo's
playback) it plays all of it; the host tells its OpenH1 clients
(network_hijack.c), each of which plays it for its own units, which are its
to move (its own player's leap and seat; its own player thrown), and the
blow for the others: the seats and the units' places reach it from the host
as every seat's does. The sequences are kept here, not in the game state:
one that a checkpoint's revert leaves behind finds its units elsewhere and is
let go.
*/

#include "cseries.h"
#include "cseries/errors.h"
#include "math/real_math.h"
#include "game/game.h"
#include "game/game_allegiance.h"
#include "game/game_globals.h"
#include "game/players.h"
#include "ai/ai.h"
#include "effects/material_effect_definitions.h"
#include "effects/player_effects.h"
#include "interface/first_person_weapons.h"
#include "items/weapons.h"
#include "items/weapon_definitions.h"
#include "objects/objects.h"
#include "objects/object_definitions.h"
#include "objects/damage.h"
#include "objects/damage_effect_definitions.h"
#include "physics/collisions.h"
#include "physics/collision_model_definitions.h"
#include "physics/collision_bsp_definitions.h"
#include "physics/physics.h"
#include "scenario/scenario.h"
#include "sound/game_sound.h"
#include "units/units.h"
#include "units/unit_definitions.h"
#include "units/bipeds.h"
#include "units/biped_definitions.h"
#include "units/vehicle_definitions.h"
#include "bots_vehicles.h"
#include "infection.h"
#include "network_hijack.h"
#include "network_standard.h"
#include "royale.h"
#include "vehicle_hijack.h"

/* network_game_globals.c's */
boolean network_game_distributed_client(void);
/* network_objects.c's */
void network_objects_set_seat(long unit_index, long vehicle_index, short seat_index);
/* bipeds.c's action (its enum) */
enum
{
	VEHICLE_HIJACK_MELEE_ACTION = 7,
};

/* ---------- constants */

enum
{
	MAXIMUM_VEHICLE_HIJACKS = 16,
	MAXIMUM_THROWN_RIDERS = 16,
	MAXIMUM_AWAITING_RELEASE = 16,
	MAXIMUM_TEST_HOLDS = 4,
	/* the thrown rider drawn moving from the seat to where they stand, as
	unit_enter_seat draws a unit moving into one */
	VEHICLE_HIJACK_INTERPOLATION_TICKS = 6,
	/* a thrown rider's landing seen no sooner than this */
	VEHICLE_HIJACK_THROWN_MINIMUM_TICKS = 3,
	/* the throw's ways tried: out on the entrance's side, swung back
	along the vehicle, then the other side */
	VEHICLE_HIJACK_THROW_WAYS = 7,
};

/* the leap's height over the straight line to the entrance (world units):
a hop that reads, as Halo 2's leap does (CE has no boarding animation: the
biped's own airborne pose is what is seen) */
#define VEHICLE_HIJACK_VAULT_HEIGHT 0.35f
/* ... and over a vehicle in the way (its side, from its front round), or
up onto the Scorpion's top */
#define VEHICLE_HIJACK_VAULT_CLEARING_HEIGHT 0.6f
/* a body (its half width and height, tested at that many levels) kept clear
of the vehicle at the landing, looked for out from the seat's entrance a
step at a time, so far at most; how far down a floor is looked for (world
units) */
#define VEHICLE_HIJACK_BODY_RADIUS 0.25f
#define VEHICLE_HIJACK_BODY_HEIGHT 0.7f
#define VEHICLE_HIJACK_CROUCH_HEIGHT 0.5f
enum { VEHICLE_HIJACK_BODY_LEVELS = 4 };
#define VEHICLE_HIJACK_LANDING_STEP 0.1f
#define VEHICLE_HIJACK_LANDING_FARTHEST 1.2f
#define VEHICLE_HIJACK_FLOOR_PROBE 3.0f
/* a normal foot-origin biped's origin sits on the floor it stands on (centered
pills use their collision_radius) */
#define VEHICLE_HIJACK_STANDING 0.0f
/* a seat's entrance this far to its side (world units, in the vehicle's
frame) is a side's, boarded from the other side too */
#define VEHICLE_HIJACK_SIDE_ENTRANCE 0.2f
/* the Scorpion's front hull / driver hatch deck: looked for down from this far
over its driver's seat, stepping past turret/gun nodes; the jacker riding it
got off once they are this far from where they ride (another machine's, which
this one does not hold there) */
#define VEHICLE_HIJACK_TANK_PROBE 1.0f
#define VEHICLE_HIJACK_TANK_SLIP 1.0f
/* ... and the hop off it, the jump: up and out (world units a tick) */
#define VEHICLE_HIJACK_HOP_UP 0.06f
#define VEHICLE_HIJACK_HOP_OUT 0.05f
/* the throw: out and up (world units a tick: 2.4 and 1.35 a second), a
shove that reads, as Halo 2's: with the level's gravity (global_gravity,
0.0036 a tick) up about 0.28 of a unit, down again some 0.8 of a second
on, about two units out; and how far past the vehicle's sphere the rider
stands */
#define VEHICLE_HIJACK_THROW_OUT 0.08f
#define VEHICLE_HIJACK_THROW_UP 0.045f
#define VEHICLE_HIJACK_THROW_MARGIN 0.15f
/* a biped's size when its definition has none */
#define VEHICLE_HIJACK_RIDER_RADIUS 0.3f
/* the jolt's scale of a melee's hit: all of it, a punch */
#define VEHICLE_HIJACK_JOLT_SCALE 1.0f
/* how far down a flyer looks for the level */
#define VEHICLE_HIJACK_GROUND_PROBE 4.0f

/* what the throw's room is tested against: the level, and the objects that
block the way */
#define VEHICLE_HIJACK_ROOM_FLAGS (FLAG(_collision_test_structure_bit) | FLAG(_collision_test_objects_bit) | \
	_collision_test_objects_sight_blocking_flags | FLAG(_collision_test_front_facing_surfaces_bit) | \
	FLAG(_collision_test_back_facing_surfaces_bit))

/* ---------- structures */

struct vehicle_hijack_sequence
{
	long jacker_unit_index;
	long rider_unit_index;
	long vehicle_index;
	short seat_index;
	/* this machine decides it (else the host's word) */
	boolean authority;
	boolean struck;
	long start_time;
	/* the vault (where the jacker is this machine's to move): from where they
	stood to beside the seat (in the vehicle's frame, so that the vault
	lands where the seat is when it comes down, a moving one's too, and the
	jacker holds on there until the throw), and its arc's height */
	boolean vaulting;
	real_point3d vault_start;
	real_point3d vault_landing;
	real vault_height;
	/* (a vault worked out on this machine: the landing known) */
	boolean landed;
	/* the Scorpion: boarded, not thrown (the jacker rides its top and
	beats on the hatch); the last beat, a beat asked for (the melee
	pressed), the melee and the jump held last tick; the driver dead,
	since when the seat is looked to */
	boolean boarding;
	long last_beat_time;
	boolean beat_asked;
	boolean melee_held;
	boolean jump_held;
	boolean jumped;
	long taking_time;
	short hatch_material_type;
};

struct vehicle_hijack_thrown
{
	long unit_index;
	long start_time;
};

struct vehicle_hijack_test_hold
{
	long vehicle_index;
	long until;
	/* (a drive on at this speed, world units a tick: 0 none) */
	real speed;
};

/* a vault's landing (vehicle_hijack_vault_landing) */
struct vehicle_hijack_vault
{
	real_point3d entrance;
	real_point3d landing;
	real_vector3d out;
	real reach;
	real standing;
	boolean mirrored;
	boolean on_top;
	short hatch_material_type;
};

/* ---------- globals */

static struct
{
	struct vehicle_hijack_sequence sequences[MAXIMUM_VEHICLE_HIJACKS];
	struct vehicle_hijack_thrown thrown[MAXIMUM_THROWN_RIDERS];
	/* the players whose action button waits to be let go (datum indices) */
	long awaiting_release[MAXIMUM_AWAITING_RELEASE];
	struct vehicle_hijack_test_hold test_holds[MAXIMUM_TEST_HOLDS];
	boolean enemies_aboard_allowed;
	/* (its NONEs set: vehicle_hijack_reset) */
	boolean ready;
} vehicle_hijack_globals;

/* ---------- prototypes */

static void vehicle_hijack_ready(void);
static boolean vehicle_hijack_vault_landing(long jacker_unit_index, long vehicle_index, short seat_index,
	boolean boarding, struct vehicle_hijack_vault *vault);

/* ---------- the decision */

boolean vehicle_hijack_seat_allowed(
	struct vehicle_hijack_seat_facts const *facts)
{
	if (!facts->rule || facts->opence || !facts->enemy || !facts->rider_alive || !facts->upright)
		return FALSE;
	/* (passing close at speed, as Halo 2's; never one coming at the jacker
	faster than a walk, which runs them down) */
	if (facts->speed > VEHICLE_HIJACK_MAXIMUM_SPEED ||
		(facts->oncoming && facts->speed > VEHICLE_HIJACK_WALK_SPEED))
	{
		return FALSE;
	}
	switch (facts->kind)
	{
	case _vehicle_hijack_kind_jeep:
		return facts->part == _vehicle_hijack_seat_driver || facts->part == _vehicle_hijack_seat_gunner;
	case _vehicle_hijack_kind_scout:
	case _vehicle_hijack_kind_tank:
		/* (the Scorpion's driver, who aims its gun too: boarded) */
		return facts->part == _vehicle_hijack_seat_driver;
	case _vehicle_hijack_kind_flyer:
		return facts->part == _vehicle_hijack_seat_driver &&
			(facts->ground_clearance <= VEHICLE_HIJACK_FLYER_GROUND_CLEARANCE ||
				facts->speed <= VEHICLE_HIJACK_FLYER_HOVER_SPEED);
	default:
		/* (a turret, a boat, a plane) */
		return FALSE;
	}
}

short vehicle_hijack_vehicle_kind(
	long vehicle_index)
{
	switch (bots_vehicle_kind(vehicle_index))
	{
	case _bots_vehicle_jeep: return _vehicle_hijack_kind_jeep;
	case _bots_vehicle_scout: return _vehicle_hijack_kind_scout;
	case _bots_vehicle_tank: return _vehicle_hijack_kind_tank;
	case _bots_vehicle_flyer: return _vehicle_hijack_kind_flyer;
	case _bots_vehicle_none: return _vehicle_hijack_kind_none;
	default: return _vehicle_hijack_kind_other;
	}
}

/* ---------- private code */

static short vehicle_hijack_seat_part(
	long vehicle_index,
	short seat_index)
{
	if (unit_seat_is_driver(vehicle_index, seat_index))
		return _vehicle_hijack_seat_driver;
	if (unit_seat_is_gunner(vehicle_index, seat_index))
		return _vehicle_hijack_seat_gunner;
	return _vehicle_hijack_seat_passenger;
}

/* upright, as players.c's examination of a vehicle has it (not one to
flip) */
static boolean vehicle_hijack_upright(
	long vehicle_index)
{
	struct game_globals_player_control *player_control = TAG_BLOCK_GET_ELEMENT(
		&scenario_get_game_globals()->player_control, 0, struct game_globals_player_control);
	real flipping_angle = (_pi * 0.5f) - player_control->minimum_vehicle_flipping_angle;

	return object_get(vehicle_index)->object.up.k > (real)cos(flipping_angle);
}

/* a flyer's way down from its origin to the level (REAL_MAX: none in reach) */
static real vehicle_hijack_ground_clearance(
	long vehicle_index)
{
	struct collision_result collision;
	real_point3d from = object_get(vehicle_index)->object.position;
	real_vector3d down = { 0.0f, 0.0f, -VEHICLE_HIJACK_GROUND_PROBE };

	if (!collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit) |
		FLAG(_collision_test_objects_bit) | FLAG(_collision_test_objects_scenery_bit), &from, &down, vehicle_index,
		&collision))
	{
		return REAL_MAX;
	}
	return from.z - collision.point.z;
}

static struct vehicle_hijack_sequence *vehicle_hijack_sequence_of_jacker(
	long unit_index)
{
	short index;

	for (index = 0; index < MAXIMUM_VEHICLE_HIJACKS; index++)
	{
		if (vehicle_hijack_globals.sequences[index].jacker_unit_index == unit_index && unit_index != NONE)
			return &vehicle_hijack_globals.sequences[index];
	}
	return NULL;
}

static struct vehicle_hijack_sequence *vehicle_hijack_sequence_of_rider(
	long unit_index)
{
	short index;

	for (index = 0; index < MAXIMUM_VEHICLE_HIJACKS; index++)
	{
		if (vehicle_hijack_globals.sequences[index].jacker_unit_index != NONE &&
			vehicle_hijack_globals.sequences[index].rider_unit_index == unit_index && unit_index != NONE)
		{
			return &vehicle_hijack_globals.sequences[index];
		}
	}
	return NULL;
}

/* whether a vehicle, or a unit as jacker or rider, is in a hijack now */
static boolean vehicle_hijack_involved(
	long object_index)
{
	short index;

	for (index = 0; index < MAXIMUM_VEHICLE_HIJACKS; index++)
	{
		struct vehicle_hijack_sequence const *sequence = &vehicle_hijack_globals.sequences[index];

		if (sequence->jacker_unit_index != NONE && (sequence->jacker_unit_index == object_index ||
			sequence->rider_unit_index == object_index || sequence->vehicle_index == object_index))
		{
			return TRUE;
		}
	}
	return FALSE;
}

static boolean vehicle_hijack_player_is_opence(
	long player_index)
{
	return player_index != NONE && network_standard_player_is_opence(player_index);
}

/* the unit, on foot or in a seat, if it is one and alive */
static struct unit_datum *vehicle_hijack_living_unit(
	long unit_index)
{
	struct unit_datum *unit = unit_index != NONE ?
		(struct unit_datum *)object_try_and_get_and_verify_type(unit_index, _object_mask_unit) : NULL;

	if (!unit || TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
		return NULL;
	return unit;
}

/* where a unit reaches a seat from, and how far it is (as
unit_find_nearby_seat measures it); FALSE if it cannot get into it */
static boolean vehicle_hijack_reach(
	long unit_index,
	long vehicle_index,
	short seat_index,
	real_point3d *entrance,
	real *distance)
{
	struct unit_datum *unit = unit_get(unit_index);
	struct unit_seat *seat = TAG_BLOCK_GET_ELEMENT(
		&unit_definition_get(object_get(vehicle_index)->definition_index)->unit.seats, seat_index, struct unit_seat);
	real_point3d seat_position;
	real entrance_distance, seat_distance;

	if (!seat->label[0] || !unit_has_animation_to_enter_seat(unit_index, vehicle_index, seat_index) ||
		!unit_get_seat_entrance_point(unit_index, vehicle_index, seat_index, entrance, &seat_position, NULL))
	{
		return FALSE;
	}
	entrance_distance = distance3d(entrance, &unit->object.bounding_sphere_center);
	seat_distance = distance3d(&seat_position, &unit->object.bounding_sphere_center);
	*distance = MIN(entrance_distance, seat_distance);
	return TRUE;
}

/* the rider in a seat, NONE for none */
static long vehicle_hijack_rider(
	long vehicle_index,
	short seat_index)
{
	long child_index = object_get(vehicle_index)->object.first_child_object_index;

	while (child_index != NONE)
	{
		struct object_datum *child = object_get(child_index);

		if (TEST_FLAG(_object_mask_unit, child->object.type) &&
			unit_get(child_index)->unit.parent_seat_index == seat_index)
		{
			return child_index;
		}
		child_index = child->object.next_object_index;
	}
	return NONE;
}

static boolean vehicle_hijack_seat_offered_to_unit(
	long unit_index,
	long vehicle_index,
	short seat_index,
	long rider_index)
{
	struct unit_datum *unit = unit_get(unit_index);
	struct unit_datum *rider = unit_get(rider_index);
	struct vehicle_hijack_seat_facts facts;

	facts.rule = network_standard_vehicle_hijack();
	/* (a Glassed game's squad-mates are on teams of their own, and no enemies) */
	facts.enemy = game_team_is_enemy(unit->object.owner_team_index, rider->object.owner_team_index) &&
		!royale_glassed_mates(unit->unit.player_index, rider->unit.player_index);
	facts.rider_alive = !TEST_FLAG(rider->object.damage_flags, _object_dead_bit) &&
		rider->object.type == _object_type_biped;
	facts.opence = vehicle_hijack_player_is_opence(unit->unit.player_index) ||
		vehicle_hijack_player_is_opence(rider->unit.player_index);
	facts.kind = vehicle_hijack_vehicle_kind(vehicle_index);
	facts.part = vehicle_hijack_seat_part(vehicle_index, seat_index);
	facts.upright = vehicle_hijack_upright(vehicle_index);
	/* (how fast it passes the jacker, and whether it comes at them: they
	stand ahead of it, within 45 degrees of its way, level) */
	{
		struct object_datum *vehicle = object_get(vehicle_index);
		real_vector3d passing, toward;

		passing.i = vehicle->object.translational_velocity.i - unit->object.translational_velocity.i;
		passing.j = vehicle->object.translational_velocity.j - unit->object.translational_velocity.j;
		passing.k = vehicle->object.translational_velocity.k - unit->object.translational_velocity.k;
		facts.speed = magnitude3d(&passing);
		vector_from_points3d(&vehicle->object.bounding_sphere_center, &unit->object.bounding_sphere_center, &toward);
		passing.k = 0.0f;
		toward.k = 0.0f;
		facts.oncoming = normalize3d(&passing) > 0.0f && normalize3d(&toward) > 0.0f &&
			dot_product3d(&passing, &toward) > 0.7071068f;
	}
	facts.ground_clearance = facts.kind == _vehicle_hijack_kind_flyer ?
		vehicle_hijack_ground_clearance(vehicle_index) : 0.0f;
	return vehicle_hijack_seat_allowed(&facts);
}

/* ---------- the offer */

short vehicle_hijack_seat_offered(
	long player_index,
	long vehicle_index)
{
	struct player_datum *player = player_get(player_index);
	struct unit_datum *unit;
	struct unit_datum *vehicle;
	struct unit_definition *vehicle_definition;
	short best_seat_index = NONE;
	real best_distance = REAL_MAX;
	long child_index;

	/* (cheap first: the rule, then the jacker, then the vehicle) */
	vehicle_hijack_ready();
	if (!network_standard_vehicle_hijack() || player->unit_index == NONE)
		return NONE;
	unit = vehicle_hijack_living_unit(player->unit_index);
	vehicle = vehicle_hijack_living_unit(vehicle_index);
	if (!unit || !vehicle || unit->object.type != _object_type_biped || unit->object.parent_object_index != NONE ||
		vehicle->object.type != _object_type_vehicle ||
		TEST_FLAG(vehicle->unit.flags, _unit_not_enterable_by_player_bit) ||
		infection_unit_is_zombie(player->unit_index) || vehicle_hijack_involved(player->unit_index) ||
		vehicle_hijack_involved(vehicle_index))
	{
		return NONE;
	}
	vehicle_definition = unit_definition_get(vehicle->definition_index);
	for (child_index = vehicle->object.first_child_object_index; child_index != NONE;
		child_index = object_get(child_index)->object.next_object_index)
	{
		struct unit_datum *rider;
		short seat_index;
		real_point3d entrance;
		real distance;
		struct vehicle_hijack_vault vault;

		if (!TEST_FLAG(_object_mask_unit, object_get(child_index)->object.type))
			continue;
		rider = unit_get(child_index);
		seat_index = rider->unit.parent_seat_index;
		if (seat_index < 0 || seat_index >= vehicle_definition->unit.seats.count)
			continue;
		if (!vehicle_hijack_seat_offered_to_unit(player->unit_index, vehicle_index, seat_index, child_index) ||
			!vehicle_hijack_reach(player->unit_index, vehicle_index, seat_index, &entrance, &distance) ||
			distance >= VEHICLE_HIJACK_REACH)
		{
			continue;
		}
		/* (room for the jacker's body where the leap would land them, as the
		leap finds it; the dearest test, last) */
		if (distance < best_distance && vehicle_hijack_vault_landing(player->unit_index, vehicle_index, seat_index,
			vehicle_hijack_vehicle_kind(vehicle_index) == _vehicle_hijack_kind_tank, &vault))
		{
			best_distance = distance;
			best_seat_index = seat_index;
		}
	}
	return best_seat_index;
}

boolean vehicle_hijack_nearby_seat(
	long player_index,
	long *vehicle_index,
	short *seat_index)
{
	struct player_datum *player = player_get(player_index);
	struct unit_datum *unit;
	long object_indices[16];
	short object_count;
	short index;
	real best_distance = REAL_MAX;

	*vehicle_index = NONE;
	*seat_index = NONE;
	/* (nothing, not even a look about, while the rule is off) */
	if (!network_standard_vehicle_hijack() || player->unit_index == NONE)
		return FALSE;
	unit = vehicle_hijack_living_unit(player->unit_index);
	if (!unit || unit->object.parent_object_index != NONE)
		return FALSE;
	/* (the vehicles whose spheres come within the reach of the jacker's
	middle) */
	object_count = objects_in_sphere(0, _object_mask_vehicle, &unit->object.location,
		&unit->object.bounding_sphere_center, VEHICLE_HIJACK_REACH, object_indices, NUMBEROF(object_indices));
	for (index = 0; index < object_count; index++)
	{
		short seat = vehicle_hijack_seat_offered(player_index, object_indices[index]);
		real_point3d entrance;
		real distance;

		if (seat == NONE ||
			!vehicle_hijack_reach(player->unit_index, object_indices[index], seat, &entrance, &distance))
		{
			continue;
		}
		if (distance < best_distance)
		{
			best_distance = distance;
			*vehicle_index = object_indices[index];
			*seat_index = seat;
		}
	}
	return *vehicle_index != NONE;
}

/* ---------- the sequence */

/* the floor under a point, looked for from a little above it to
VEHICLE_HIJACK_FLOOR_PROBE below, the vehicle's own surfaces passed through:
FALSE if there is none in reach */
static boolean vehicle_hijack_floor(
	real_point3d const *point,
	long vehicle_index,
	real *floor)
{
	struct collision_result collision;
	real_point3d from = *point;
	real_vector3d down = { 0.0f, 0.0f, -VEHICLE_HIJACK_FLOOR_PROBE };

	from.z += 0.5f;
	if (!collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit) |
		FLAG(_collision_test_objects_bit) | FLAG(_collision_test_objects_scenery_bit), &from, &down, vehicle_index,
		&collision))
	{
		return FALSE;
	}
	*floor = collision.point.z;
	return TRUE;
}

/* whether a body standing at a point (its origin), on a floor, has room:
points round it at a body's half width and in it, from the floor to a
body's height, none inside what the game keeps a living biped out of
(biped_fix_position's test: the level, its scenery, units and vehicles'
models) nor inside a vehicle's physics (which physics.c keeps a biped out
of) */
static boolean vehicle_hijack_body_clear(
	real_point3d const *origin,
	real floor,
	long vehicle_index,
	long ignore_index)
{
	/* (the compass's eight ways and the middle: cosines and sines) */
	static real const ways[9][2] =
	{
		{ 0.0f, 0.0f }, { 1.0f, 0.0f }, { 0.7071068f, 0.7071068f }, { 0.0f, 1.0f }, { -0.7071068f, 0.7071068f },
		{ -1.0f, 0.0f }, { -0.7071068f, -0.7071068f }, { 0.0f, -1.0f }, { 0.7071068f, -0.7071068f },
	};
	unsigned long const flags = _collision_test_for_bipeds_living_flags;
	real bottom = MIN(floor, origin->z) + 0.1f;
	short way, level;

	for (level = 0; level < VEHICLE_HIJACK_BODY_LEVELS; level++)
	{
		for (way = 0; way < 9; way++)
		{
			real_point3d point;

			point.x = origin->x + ways[way][0] * VEHICLE_HIJACK_BODY_RADIUS;
			point.y = origin->y + ways[way][1] * VEHICLE_HIJACK_BODY_RADIUS;
			point.z = bottom + VEHICLE_HIJACK_BODY_HEIGHT * (real)level / (real)(VEHICLE_HIJACK_BODY_LEVELS - 1);
			if (collision_test_point(flags | FLAG(_collision_test_use_vehicle_physics_bit), &point, ignore_index) ||
				collision_test_point(flags, &point, ignore_index))
			{
				return FALSE;
			}
		}
	}
	(void)vehicle_index;
	return TRUE;
}

/* whether a crouched body riding a tank's front hull hatch has clearance from
world geometry and other vehicles (ignoring the boarded tank itself and bipeds,
so the tank's own tall physics box does not reject or push the boarder skyward) */
static boolean vehicle_hijack_top_clear(
	real_point3d const *origin,
	real floor,
	long vehicle_index)
{
	static real const ways[9][2] =
	{
		{ 0.0f, 0.0f }, { 1.0f, 0.0f }, { 0.7071068f, 0.7071068f }, { 0.0f, 1.0f }, { -0.7071068f, 0.7071068f },
		{ -1.0f, 0.0f }, { -0.7071068f, -0.7071068f }, { 0.0f, -1.0f }, { 0.7071068f, -0.7071068f },
	};
	unsigned long const flags = _collision_test_for_bipeds_living_flags & ~FLAG(_collision_test_objects_bipeds_bit);
	real bottom = MIN(floor, origin->z) + 0.1f;
	short way, level;

	for (level = 0; level < VEHICLE_HIJACK_BODY_LEVELS; level++)
	{
		for (way = 0; way < 9; way++)
		{
			real_point3d point;

			point.x = origin->x + ways[way][0] * VEHICLE_HIJACK_BODY_RADIUS;
			point.y = origin->y + ways[way][1] * VEHICLE_HIJACK_BODY_RADIUS;
			point.z = bottom + VEHICLE_HIJACK_CROUCH_HEIGHT * (real)level / (real)(VEHICLE_HIJACK_BODY_LEVELS - 1);
			if (collision_test_point(flags | FLAG(_collision_test_use_vehicle_physics_bit), &point, vehicle_index) ||
				collision_test_point(flags, &point, vehicle_index))
			{
				return FALSE;
			}
		}
	}
	return TRUE;
}

static boolean vehicle_hijack_name_has(
	char const *name,
	char const *word)
{
	short i, j;

	if (!name || !word || !word[0])
		return FALSE;
	for (i = 0; name[i]; i++)
	{
		for (j = 0; word[j]; j++)
		{
			char a = name[i + j];
			char b = word[j];

			if (a >= 'A' && a <= 'Z')
				a = (char)(a - 'A' + 'a');
			if (b >= 'A' && b <= 'Z')
				b = (char)(b - 'A' + 'a');
			if (a != b)
				break;
		}
		if (!word[j])
			return TRUE;
	}
	return FALSE;
}

/* whether a vehicle collision node belongs to its turret or gun barrel */
static boolean vehicle_hijack_node_is_turret(
	long vehicle_index,
	short node_index)
{
	struct object_datum *vehicle;
	struct object_definition *definition;
	struct collision_model *collision;
	char const *name;

	if (node_index == NONE)
		return FALSE;
	vehicle = object_get(vehicle_index);
	definition = object_definition_get(vehicle->definition_index);
	if (!definition || definition->object.collision_model.index == NONE)
		return FALSE;
	collision = collision_model_definition_get(definition->object.collision_model.index);
	if (!collision || !VALID_INDEX(node_index, collision->nodes.count))
		return FALSE;
	name = TAG_BLOCK_GET_ELEMENT(&collision->nodes, node_index, struct collision_node)->name;
	return vehicle_hijack_name_has(name, "turret") || vehicle_hijack_name_has(name, "gun") ||
		vehicle_hijack_name_has(name, "cannon");
}

/* probe straight down onto a tank's hull deck, stepping past any overhanging
turret or cannon barrel nodes */
static boolean vehicle_hijack_tank_probe(
	long jacker_unit_index,
	long vehicle_index,
	real_point3d const *anchor,
	real min_z,
	struct collision_result *out)
{
	real_point3d from = *anchor;
	short attempt;

	from.z += VEHICLE_HIJACK_TANK_PROBE;
	for (attempt = 0; attempt < 6; attempt++)
	{
		real_vector3d down;
		struct collision_result collision;

		down.i = 0.0f;
		down.j = 0.0f;
		down.k = min_z - from.z;
		if (down.k >= -0.02f)
			return FALSE;
		if (!collision_test_vector(FLAG(_collision_test_objects_bit) | FLAG(_collision_test_objects_vehicles_bit) |
			FLAG(_collision_test_front_facing_surfaces_bit), &from, &down, jacker_unit_index, &collision) ||
			collision.object_index != vehicle_index)
		{
			return FALSE;
		}
		if (!vehicle_hijack_node_is_turret(vehicle_index, collision.node_index))
		{
			*out = collision;
			return TRUE;
		}
		from.z = collision.point.z - 0.05f;
	}
	return FALSE;
}

/* the vault's arc at a tick of it (0 its start, VEHICLE_HIJACK_VAULT_TICKS
its landing): along the line from where the jacker stood to the landing,
raised by a parabola of the arc's height */
static void vehicle_hijack_vault_point(
	struct vehicle_hijack_sequence const *sequence,
	long tick,
	real_point3d const *landing,
	real_point3d *point)
{
	real u = (real)PIN(tick, 0, VEHICLE_HIJACK_VAULT_TICKS) / (real)VEHICLE_HIJACK_VAULT_TICKS;
	real smooth = u * u * (3.0f - 2.0f * u);

	/* (across eased, so the take-off and the landing are soft; up as a
	thrown body's arc) */
	point->x = sequence->vault_start.x + (landing->x - sequence->vault_start.x) * smooth;
	point->y = sequence->vault_start.y + (landing->y - sequence->vault_start.y) * smooth;
	point->z = sequence->vault_start.z + (landing->z - sequence->vault_start.z) * u +
		4.0f * sequence->vault_height * u * (1.0f - u);
}

/* the landing in the world, where the vehicle is now (its frame's) */
static void vehicle_hijack_landing(
	struct vehicle_hijack_sequence const *sequence,
	real_point3d *landing)
{
	real_matrix4x3 matrix;

	object_get_world_matrix(sequence->vehicle_index, &matrix);
	matrix4x3_transform_point(&matrix, &sequence->vault_landing, landing);
}

/* the jacker where the vault has them at a tick of it, moving on to the
next: an airborne biped, its velocity the arc's, so that the steps between
the ticks draw it along the arc; from its end on, held at the landing as
the vehicle moves, its velocity the vehicle's (hanging on, airborne, where
it moves faster than a walk) */
static void vehicle_hijack_vault_place(
	struct vehicle_hijack_sequence const *sequence,
	long tick)
{
	struct biped_datum *biped = biped_try_and_get(sequence->jacker_unit_index);
	struct object_datum *vehicle = object_get(sequence->vehicle_index);
	real_point3d landing, next_landing, point, next;
	boolean airborne;

	if (!biped)
		return;
	/* (where the seat will be the next tick: the vehicle's way on) */
	vehicle_hijack_landing(sequence, &landing);
	next_landing.x = landing.x + vehicle->object.translational_velocity.i;
	next_landing.y = landing.y + vehicle->object.translational_velocity.j;
	next_landing.z = landing.z + vehicle->object.translational_velocity.k;
	vehicle_hijack_vault_point(sequence, tick, &landing, &point);
	vehicle_hijack_vault_point(sequence, tick + 1, &next_landing, &next);
	if (tick > 0)
		object_set_position(sequence->jacker_unit_index, &point, NULL, NULL);
	biped = biped_get(sequence->jacker_unit_index);
	vector_from_points3d(&point, &next, &biped->object.translational_velocity);
	airborne = tick < VEHICLE_HIJACK_VAULT_TICKS || (!sequence->boarding &&
		magnitude3d(&vehicle->object.translational_velocity) > VEHICLE_HIJACK_WALK_SPEED);
	/* (the level's gravity a tick, which the steps between take off) */
	if (airborne)
		biped->object.translational_velocity.k += 0.5f * global_gravity;
	SET_FLAG(biped->biped.flags, _biped_airborne_bit, airborne);
	biped->biped.jump_recovery_timer = 0;
	biped->biped.support_surface_index = NONE;
	SET_FLAG(biped->object.flags, _object_at_rest_bit, FALSE);
}

/* the Scorpion's front hull / driver hatch deck over its driver's seat, where
a crouched boarder sits flush below turret height (ignoring turret/gun nodes
and testing clearance only against world geometry and other vehicles, never
pushing skyward against the tank's own physics box) */
static boolean vehicle_hijack_tank_top(
	long jacker_unit_index,
	long vehicle_index,
	real_point3d const *seat,
	real standing,
	real_point3d *top,
	short *material_type)
{
	struct collision_result collision;
	real min_z = seat->z - 0.5f;
	boolean hit;

	hit = vehicle_hijack_tank_probe(jacker_unit_index, vehicle_index, seat, min_z, &collision);
	if (!hit)
	{
		struct object_datum *vehicle = object_get(vehicle_index);
		real_point3d forward_seat;

		forward_seat.x = seat->x + vehicle->object.forward.i * 0.25f;
		forward_seat.y = seat->y + vehicle->object.forward.j * 0.25f;
		forward_seat.z = seat->z + vehicle->object.forward.k * 0.25f;
		hit = vehicle_hijack_tank_probe(jacker_unit_index, vehicle_index, &forward_seat, min_z, &collision);
	}
	if (!hit)
		return FALSE;
	*top = collision.point;
	top->z += standing;
	if (!vehicle_hijack_top_clear(top, collision.point.z, vehicle_index))
		return FALSE;
	if (material_type)
		*material_type = collision.material_type;
	return TRUE;
}

/* where a vault lands: beside the seat, or on the Scorpion's top (boarding),
where the jacker's body fits; FALSE where nothing does (another vehicle
parked against the seat's side, a wall), as the vault sets the jacker on its
arc whatever is in the way, and a vehicle that finds a body inside it crushes
it (physics.c's physics_compute_biped_collision) */
static boolean vehicle_hijack_vault_landing(
	long jacker_unit_index,
	long vehicle_index,
	short seat_index,
	boolean boarding,
	struct vehicle_hijack_vault *vault)
{
	struct biped_datum *biped = biped_try_and_get(jacker_unit_index);
	struct object_datum *vehicle = object_get(vehicle_index);
	real_point3d seat;
	real_matrix4x3 matrix;
	real distance;
	real floor;
	short step;
	short steps = (short)(VEHICLE_HIJACK_LANDING_FARTHEST / VEHICLE_HIJACK_LANDING_STEP + 0.5f);

	csmemset(vault, 0, sizeof(*vault));
	if (!biped || !vehicle_hijack_reach(jacker_unit_index, vehicle_index, seat_index, &vault->entrance, &distance))
		return FALSE;
	/* (how high the jacker's origin sits over the surface it stands on:
	normal foot-origin bipeds such as Spartans/Marines are at 0.0; pills
	centered at origin sit at collision_radius above their feet) */
	{
		struct biped_definition *definition = biped_definition_get(biped->definition_index);

		if (TEST_FLAG(definition->biped.flags, _biped_pill_centered_at_origin_bit))
			vault->standing = definition->biped.collision_radius > 0.0f ? definition->biped.collision_radius : VEHICLE_HIJACK_RIDER_RADIUS;
		else
			vault->standing = VEHICLE_HIJACK_STANDING;
	}
	vault->hatch_material_type = NONE;
	/* (the seat (its marker)) */
	{
		struct unit_seat *seat_definition = TAG_BLOCK_GET_ELEMENT(
			&unit_definition_get(vehicle->definition_index)->unit.seats, seat_index, struct unit_seat);
		struct object_marker marker;

		seat = vehicle->object.bounding_sphere_center;
		if (object_get_marker_by_name(vehicle_index, seat_definition->marker_name, &marker, 1))
			seat = marker.matrix.position;
	}
	object_get_world_matrix(vehicle_index, &matrix);
	/* (the side the jacker comes from, as Halo 2's: a seat entered from a
	side (a Ghost's, a Warthog driver's) boarded from the other side too,
	its entrance mirrored across the seat in the vehicle's frame) */
	{
		real_point3d seat_local, entrance_local, jacker_local;

		matrix4x3_inverse_transform_point(&matrix, &seat, &seat_local);
		matrix4x3_inverse_transform_point(&matrix, &vault->entrance, &entrance_local);
		matrix4x3_inverse_transform_point(&matrix, &biped->object.bounding_sphere_center, &jacker_local);
		if (fabsf(entrance_local.y - seat_local.y) > VEHICLE_HIJACK_SIDE_ENTRANCE &&
			(entrance_local.y - seat_local.y) * (jacker_local.y - seat_local.y) < 0.0f)
		{
			entrance_local.y = 2.0f * seat_local.y - entrance_local.y;
			matrix4x3_transform_point(&matrix, &entrance_local, &vault->entrance);
			vault->mirrored = TRUE;
		}
	}
	/* the Scorpion: its front hull / driver hatch deck */
	if (boarding)
	{
		vault->on_top = vehicle_hijack_tank_top(jacker_unit_index, vehicle_index, &seat, vault->standing,
			&vault->landing, &vault->hatch_material_type);
	}
	if (vault->on_top)
	{
		vector_from_points3d(&seat, &vault->landing, &vault->out);
		return TRUE;
	}
	/* the landing: the seat's entrance (where its enter animation
	begins), moved out along the seat's way in until a body there is
	clear of the vehicle, on the floor */
	/* (the way out: from the seat (its marker) to its entrance, the way
	the enter animation comes in: a Ghost's or a Warthog driver's side,
	a Warthog gunner's back) */
	vector_from_points3d(&seat, &vault->entrance, &vault->out);
	vault->out.k = 0.0f;
	if (normalize3d(&vault->out) == 0.0f)
	{
		vector_from_points3d(&vehicle->object.bounding_sphere_center, &vault->entrance, &vault->out);
		vault->out.k = 0.0f;
		if (normalize3d(&vault->out) == 0.0f)
			vault->out = *global_forward3d;
	}
	/* (out along the way in, a step at a time (counted, so that the
	farthest is tried too), to where the jacker's body (points about it,
	from the feet to the head) is clear of the vehicle and anything else in
	the way: their physics, which physics.c keeps a biped out of, and their
	models) */
	for (step = 0; step <= steps; step++)
	{
		vault->reach = VEHICLE_HIJACK_LANDING_STEP * (real)step;
		vault->landing.x = vault->entrance.x + vault->out.i * vault->reach;
		vault->landing.y = vault->entrance.y + vault->out.j * vault->reach;
		vault->landing.z = vault->entrance.z;
		floor = vault->entrance.z;
		if (vehicle_hijack_floor(&vault->landing, vehicle_index, &floor) && fabsf(floor - vault->entrance.z) < 2.0f)
			vault->landing.z = floor + vault->standing;
		if (vehicle_hijack_body_clear(&vault->landing, floor, vehicle_index, jacker_unit_index))
			return TRUE;
	}
	return FALSE;
}

static void vehicle_hijack_launch(
	struct vehicle_hijack_sequence *sequence)
{
	struct biped_datum *biped = biped_try_and_get(sequence->jacker_unit_index);
	struct object_datum *vehicle = object_get(sequence->vehicle_index);
	struct vehicle_hijack_vault vault;
	real_matrix4x3 matrix;

	sequence->vaulting = FALSE;
	if (!biped)
		return;
	/* (no room to land: no leap, the jacker left where they stand, which
	the offer already makes sure of: vehicle_hijack_seat_offered) */
	if (!vehicle_hijack_vault_landing(sequence->jacker_unit_index, sequence->vehicle_index, sequence->seat_index,
		sequence->boarding, &vault))
	{
		error(_error_log, "hijack: no room for unit %lx to land by seat %d of vehicle %lx: no leap",
			sequence->jacker_unit_index, sequence->seat_index, sequence->vehicle_index);
		return;
	}
	sequence->vault_start = biped->object.position;
	object_get_world_matrix(sequence->vehicle_index, &matrix);
	/* (kept in the vehicle's frame: where the seat is as the vault comes
	down, a moving vehicle's) */
	matrix4x3_inverse_transform_point(&matrix, &vault.landing, &sequence->vault_landing);
	/* (low: a hop over the line; where the line at the waist crosses the
	vehicle (its physics, which a biped is kept out of: from its front round
	to the side), or the landing is on its top, raised to clear it at the
	arc's top) */
	sequence->vault_height = VEHICLE_HIJACK_VAULT_HEIGHT;
	{
		struct collision_result collision;
		real_vector3d across;

		vector_from_points3d(&sequence->vault_start, &vault.landing, &across);
		if (vault.on_top || (collision_test_vector(FLAG(_collision_test_objects_bit) |
			FLAG(_collision_test_objects_vehicles_bit) | FLAG(_collision_test_front_facing_surfaces_bit) |
			FLAG(_collision_test_back_facing_surfaces_bit) | FLAG(_collision_test_use_vehicle_physics_bit),
			&sequence->vault_start, &across, sequence->jacker_unit_index, &collision) &&
			collision.object_index == sequence->vehicle_index))
		{
			sequence->vault_height = VEHICLE_HIJACK_VAULT_CLEARING_HEIGHT;
		}
	}
	sequence->vaulting = TRUE;
	sequence->landed = TRUE;
	sequence->hatch_material_type = vault.on_top ? vault.hatch_material_type : NONE;
	vehicle_hijack_vault_place(sequence, 0);
	error(_error_log, "hijack: vault of unit %lx from %.2f %.2f %.2f to %.2f %.2f %.2f (entrance %.2f %.2f %.2f%s, "
		"out %.2f %.2f, the vehicle's side %.2f out, standing %.2f; the vehicle at %.3f a tick%s)",
		sequence->jacker_unit_index, sequence->vault_start.x, sequence->vault_start.y, sequence->vault_start.z,
		vault.landing.x, vault.landing.y, vault.landing.z, vault.entrance.x, vault.entrance.y, vault.entrance.z,
		vault.mirrored ? ", the other side" : "", vault.out.i, vault.out.j, vault.reach, vault.standing,
		magnitude3d(&vehicle->object.translational_velocity),
		vault.on_top ? ", onto its top" : sequence->boarding ? ", no top found: beside it" : "");
}

static void vehicle_hijack_strike(
	struct vehicle_hijack_sequence *sequence)
{
	sequence->struck = TRUE;
	/* (the third person's melee and the first person's, with its sound: no
	damage, which only a melee's timer deals: bipeds.c) */
	unit_animation_start_action(sequence->jacker_unit_index, VEHICLE_HIJACK_MELEE_ACTION);
	if (unit_inventory_get_weapon(sequence->jacker_unit_index, unit_get(sequence->jacker_unit_index)->unit.current_weapon_index) !=
		NONE)
	{
		first_person_weapon_message_from_unit(sequence->jacker_unit_index, _first_person_weapon_message_melee);
	}
}

static long vehicle_hijack_jolt_definition(long jacker_unit_index);
static boolean vehicle_hijack_unit_is_local(long unit_index);

/* a beat on the Scorpion's hatch: the blow, and its damage to the driver
under it, as a running melee's (unit_cause_player_melee_damage's: area
damage to them alone, from the jacker's middle, all of it), dealt where the
jacker is this machine's player (a client's reported to its host, which
deals it: network_damage.c) */
static void vehicle_hijack_beat(
	struct vehicle_hijack_sequence *sequence)
{
	struct unit_datum *jacker = vehicle_hijack_living_unit(sequence->jacker_unit_index);
	struct unit_datum *rider = vehicle_hijack_living_unit(sequence->rider_unit_index);
	long definition_index;

	vehicle_hijack_strike(sequence);
	sequence->last_beat_time = game_time_get();
	if (!jacker)
		return;
	definition_index = vehicle_hijack_jolt_definition(sequence->jacker_unit_index);
	/* (hatch impact audio on the tank itself so boarder, driver and bystanders
	hear the metallic bash on the armor) */
	if (sequence->hatch_material_type != NONE)
	{
		struct material_definition *material = scenario_material_definition_get(sequence->hatch_material_type);

		if (material && material->melee_hit_sound.index != NONE)
		{
			object_impulse_sound_new(sequence->vehicle_index, material->melee_hit_sound.index, NONE,
				global_origin3d, global_forward3d, 1.0f);
		}
	}
	if (definition_index != NONE)
	{
		struct damage_effect_definition *effect = damage_effect_definition_get(definition_index);

		if (effect && effect->sound.index != NONE)
		{
			object_impulse_sound_new(sequence->vehicle_index, effect->sound.index, NONE,
				global_origin3d, global_forward3d, 1.0f);
		}
	}
	/* (tactile camera jolt and rumble on the boarding player, matching
	unit_cause_player_melee_damage's melee_attack_response) */
	if (jacker->unit.player_index != NONE && player_get(jacker->unit.player_index)->local_player_index != NONE)
	{
		long weapon_index = unit_inventory_get_weapon(sequence->jacker_unit_index, jacker->unit.current_weapon_index);
		long response_index = weapon_index != NONE ?
			weapon_definition_get(object_get(weapon_index)->definition_index)->weapon.melee_attack_response.index : NONE;

		if (response_index != NONE)
		{
			struct damage_data response;
			real_vector3d down = *global_down3d;

			damage_data_new(&response, response_index);
			response.owner_object_index = sequence->jacker_unit_index;
			player_effect_start(jacker->unit.player_index, &response, &down, 1.0f, 0.0f);
		}
	}
	if (!rider || !vehicle_hijack_unit_is_local(sequence->jacker_unit_index) || definition_index == NONE)
		return;
	{
		struct damage_data damage;

		damage_data_new(&damage, definition_index);
		SET_FLAG(damage.flags, _damage_area_of_effect_bit, TRUE);
		damage.location = jacker->object.location;
		damage.owner_object_index = sequence->jacker_unit_index;
		damage.owner_team_index = jacker->object.owner_team_index;
		damage.owner_player_index = jacker->unit.player_index;
		damage.origin = jacker->object.bounding_sphere_center;
		damage.epicenter = jacker->object.bounding_sphere_center;
		vector_from_points3d(&jacker->object.bounding_sphere_center, &rider->object.bounding_sphere_center,
			&damage.direction);
		if (normalize3d(&damage.direction) == 0.0f)
			damage.direction = *global_down3d;
		damage.scale = 1.0f;
		object_cause_damage(&damage, sequence->rider_unit_index, NONE, NONE, NONE, NULL);
	}
	rider = vehicle_hijack_living_unit(sequence->rider_unit_index);
	error(_error_log, "hijack: unit %lx beats on the hatch of vehicle %lx: its driver %lx %s (body %.2f, shield %.2f)",
		sequence->jacker_unit_index, sequence->vehicle_index, sequence->rider_unit_index, rider ? "lives" : "is dead",
		rider ? rider->object.body_vitality : 0.0f, rider ? rider->object.shield_vitality : 0.0f);
}

boolean vehicle_hijack_hatch_blow(
	long object_index,
	struct damage_data const *damage,
	real *total_damage)
{
	short index;

	if (!network_standard_vehicle_hijack() || object_index == NONE || damage->owner_object_index == NONE)
		return FALSE;
	vehicle_hijack_ready();
	for (index = 0; index < MAXIMUM_VEHICLE_HIJACKS; index++)
	{
		struct vehicle_hijack_sequence const *sequence = &vehicle_hijack_globals.sequences[index];
		struct object_datum *rider;
		struct damage_effect_definition *definition;
		real mean;

		if (sequence->jacker_unit_index == NONE || !sequence->boarding ||
			sequence->rider_unit_index != object_index || sequence->jacker_unit_index != damage->owner_object_index ||
			damage->definition_index != vehicle_hijack_jolt_definition(sequence->jacker_unit_index))
		{
			continue;
		}
		/* (the blow's roll, as the melee's own damage gives it, scaled so
		that its middle is a VEHICLE_HIJACK_HATCH_BLOWS'th of the driver's
		shield and body together) */
		rider = object_get(object_index);
		definition = damage_effect_definition_get(damage->definition_index);
		mean = 0.5f * (definition->damage.damage_lower_bound + definition->damage.damage_upper_bound);
		if (mean > 0.0f)
		{
			*total_damage *= (rider->object.maximum_body_vitality + rider->object.maximum_shield_vitality) /
				((real)VEHICLE_HIJACK_HATCH_BLOWS * mean);
		}
		return TRUE;
	}
	return FALSE;
}

/* the melee's damage of the jacker's hand (its weapon's, or its unarmed
one), for the thrown player's jolt and the beats on a hatch */
static long vehicle_hijack_jolt_definition(
	long jacker_unit_index)
{
	struct unit_datum *jacker = vehicle_hijack_living_unit(jacker_unit_index);
	long weapon_index;

	if (!jacker)
		return NONE;
	weapon_index = unit_inventory_get_weapon(jacker_unit_index, jacker->unit.current_weapon_index);
	if (weapon_index != NONE)
		return weapon_definition_get(object_get(weapon_index)->definition_index)->weapon.melee_attack_damage.index;
	return unit_unarmed_melee_damage(jacker_unit_index);
}

/* whether a rider of that radius has room standing at the spot, reached
from the seat */
static boolean vehicle_hijack_room(
	long rider_index,
	long vehicle_index,
	real_point3d const *from,
	real_point3d const *spot,
	real radius)
{
	struct collision_result collision;
	struct location location;
	real_vector3d way;
	long object_indices[16];
	short object_count;
	short index;

	scenario_location_from_point(&location, spot);
	if (location.cluster_index == NONE)
		return FALSE;
	/* (nothing of the level or another object between the seat and it) */
	vector_from_points3d(from, spot, &way);
	if (collision_test_vector(VEHICLE_HIJACK_ROOM_FLAGS, from, &way, vehicle_index, &collision) &&
		collision.object_index != rider_index)
	{
		return FALSE;
	}
	/* (no biped or other vehicle there) */
	object_count = objects_in_sphere(0, _object_mask_biped | _object_mask_vehicle, &location, spot, radius + 1.0f,
		object_indices, NUMBEROF(object_indices));
	for (index = 0; index < object_count; index++)
	{
		struct object_datum *object = object_get(object_indices[index]);

		if (object_indices[index] == rider_index || object_indices[index] == vehicle_index)
			continue;
		if (object->object.type == _object_type_vehicle)
		{
			if (distance3d(spot, &object->object.bounding_sphere_center) < object->object.bounding_sphere_radius + radius)
				return FALSE;
		}
		else if (distance3d(spot, &object->object.bounding_sphere_center) < 2.0f * radius)
		{
			return FALSE;
		}
	}
	return TRUE;
}

/* the rider thrown out of the seat, clear of the vehicle, alive and unhurt */
static void vehicle_hijack_throw(
	struct vehicle_hijack_sequence *sequence)
{
	/* (the ways tried: the cosine and sine of each turn from out of the
	entrance's side, toward the vehicle's back first) */
	static real const turns[VEHICLE_HIJACK_THROW_WAYS][2] =
	{
		{ 1.0f, 0.0f }, { 0.8191520f, -0.5735764f }, { 0.8191520f, 0.5735764f }, { 0.3420201f, -0.9396926f },
		{ 0.3420201f, 0.9396926f }, { -0.5f, -0.8660254f }, { -1.0f, 0.0f },
	};
	long rider_index = sequence->rider_unit_index;
	long vehicle_index = sequence->vehicle_index;
	struct unit_datum *rider = unit_get(rider_index);
	struct object_datum *vehicle = object_get(vehicle_index);
	struct biped_datum *biped;
	real_point3d seated, entrance, spot;
	real_vector3d out, back, way, velocity, offset;
	real radius = VEHICLE_HIJACK_RIDER_RADIUS;
	real reach;
	real distance;
	boolean placed = FALSE;
	short index;

	if (rider->object.type == _object_type_biped)
	{
		struct biped_definition *definition = biped_definition_get(rider->definition_index);

		if (definition->biped.collision_radius > 0.0f)
			radius = definition->biped.collision_radius;
	}
	seated = rider->object.bounding_sphere_center;
	/* (an AI told it leaves, as unit_try_and_exit_seat tells it) */
	if (rider->unit.actor_index != NONE)
		ai_handle_exit_vehicle(rider_index, vehicle_index);
	unit_exit_seat_end(rider_index);
	rider = unit_get(rider_index);
	if (rider->object.parent_object_index != NONE)
		return;

	/* out of the jacker's side (where they landed, else the entrance's),
	level */
	if (sequence->landed)
		vehicle_hijack_landing(sequence, &entrance);
	else if (!vehicle_hijack_reach(sequence->jacker_unit_index, vehicle_index, sequence->seat_index, &entrance,
		&distance))
	{
		entrance = object_get(sequence->jacker_unit_index)->object.position;
	}
	vector_from_points3d(&vehicle->object.bounding_sphere_center, &entrance, &out);
	out.k = 0.0f;
	if (normalize3d(&out) == 0.0f)
	{
		out = vehicle->object.forward;
		out.k = 0.0f;
		if (normalize3d(&out) == 0.0f)
			out = *global_forward3d;
	}
	/* (and the vehicle's back, level, at a right angle to it) */
	back.i = out.j;
	back.j = -out.i;
	back.k = 0.0f;
	if (dot_product3d(&back, &vehicle->object.forward) > 0.0f)
		scale_vector3d(&back, -1.0f, &back);
	reach = vehicle->object.bounding_sphere_radius + radius + VEHICLE_HIJACK_THROW_MARGIN;
	for (index = 0; index < VEHICLE_HIJACK_THROW_WAYS && !placed; index++)
	{
		way.i = out.i * turns[index][0] - back.i * turns[index][1];
		way.j = out.j * turns[index][0] - back.j * turns[index][1];
		way.k = 0.0f;
		spot.x = vehicle->object.bounding_sphere_center.x + way.i * reach;
		spot.y = vehicle->object.bounding_sphere_center.y + way.j * reach;
		spot.z = MAX(seated.z, entrance.z + radius);
		if (vehicle_hijack_room(rider_index, vehicle_index, &seated, &spot, radius))
		{
			real_point3d origin;

			placed = TRUE;
			/* (the unit's origin, which the sphere's centre is above) */
			origin.x = spot.x;
			origin.y = spot.y;
			origin.z = spot.z - (rider->object.bounding_sphere_center.z - rider->object.position.z);
			/* (drawn moving from the seat to it: the offset to the nodes'
			first pose, in the unit's own frame, added to the blend the exit
			began from the seated pose (unit_exit_seat_end's change of
			animation state); one begun here would take the pose that has
			already left the seat for the first, a pop) */
			if (!rider->object.animation.interpolation_frame_count)
				object_start_interpolation(rider_index, VEHICLE_HIJACK_INTERPOLATION_TICKS);
			vector_from_points3d(&origin, &rider->object.position, &offset);
			object_set_position(rider_index, &origin, NULL, NULL);
			{
				real_matrix4x3 matrix;

				object_get_world_matrix(rider_index, &matrix);
				matrix4x3_inverse_transform_vector(&matrix, &offset, &offset);
			}
			object_offset_interpolation(rider_index, &offset);
			out = way;
		}
	}
	rider = unit_get(rider_index);
	/* flung up and away (with the vehicle's own way), airborne */
	velocity = vehicle->object.translational_velocity;
	velocity.i += out.i * VEHICLE_HIJACK_THROW_OUT;
	velocity.j += out.j * VEHICLE_HIJACK_THROW_OUT;
	velocity.k += VEHICLE_HIJACK_THROW_UP;
	rider->object.translational_velocity = velocity;
	SET_FLAG(rider->object.flags, _object_at_rest_bit, FALSE);
	biped = biped_try_and_get(rider_index);
	if (biped)
	{
		SET_FLAG(biped->biped.flags, _biped_airborne_bit, TRUE);
		biped->biped.jump_recovery_timer = 0;
		biped->biped.support_surface_index = NONE;
	}
	/* (held until they land) */
	for (index = 0; index < MAXIMUM_THROWN_RIDERS; index++)
	{
		if (vehicle_hijack_globals.thrown[index].unit_index == NONE ||
			vehicle_hijack_globals.thrown[index].unit_index == rider_index)
		{
			vehicle_hijack_globals.thrown[index].unit_index = rider_index;
			vehicle_hijack_globals.thrown[index].start_time = game_time_get();
			break;
		}
	}
	/* (a player's view jolted, only seen) */
	if (rider->unit.player_index != NONE && player_get(rider->unit.player_index)->local_player_index != NONE)
	{
		long definition_index = vehicle_hijack_jolt_definition(sequence->jacker_unit_index);

		if (definition_index != NONE)
		{
			struct damage_data damage;
			real_vector3d direction = out;

			damage_data_new(&damage, definition_index);
			damage.owner_object_index = sequence->jacker_unit_index;
			player_effect_start(rider->unit.player_index, &damage, &direction, VEHICLE_HIJACK_JOLT_SCALE, 0.0f);
		}
	}
	error(_error_log, "hijack: unit %lx thrown out of vehicle %lx to %.2f %.2f %.2f%s", rider_index, vehicle_index,
		rider->object.position.x, rider->object.position.y, rider->object.position.z,
		placed ? "" : " (no room clear of it: where the ejection left them)");
}

static void vehicle_hijack_await_release(
	long unit_index)
{
	struct unit_datum *unit = vehicle_hijack_living_unit(unit_index);
	short index;

	if (!unit || unit->unit.player_index == NONE)
		return;
	for (index = 0; index < MAXIMUM_AWAITING_RELEASE; index++)
	{
		if (vehicle_hijack_globals.awaiting_release[index] == NONE ||
			vehicle_hijack_globals.awaiting_release[index] == unit->unit.player_index)
		{
			vehicle_hijack_globals.awaiting_release[index] = unit->unit.player_index;
			return;
		}
	}
}

/* the seat taken (the jacker beside an enemy who stays, a Warthog's gunner) */
static boolean vehicle_hijack_enter(
	struct vehicle_hijack_sequence *sequence)
{
	boolean entered;

	vehicle_hijack_globals.enemies_aboard_allowed = TRUE;
	if (sequence->authority)
	{
		entered = unit_enter_seat(sequence->jacker_unit_index, sequence->vehicle_index, sequence->seat_index);
	}
	else
	{
		/* (a client's own player, as its host's word will have it) */
		network_objects_set_seat(sequence->jacker_unit_index, sequence->vehicle_index, sequence->seat_index);
		entered = unit_get(sequence->jacker_unit_index)->object.parent_object_index == sequence->vehicle_index;
	}
	vehicle_hijack_globals.enemies_aboard_allowed = FALSE;
	vehicle_hijack_await_release(sequence->jacker_unit_index);
	return entered;
}

static boolean vehicle_hijack_unit_is_local(
	long unit_index)
{
	struct unit_datum *unit = vehicle_hijack_living_unit(unit_index);

	return unit && unit->unit.player_index != NONE &&
		player_get(unit->unit.player_index)->local_player_index != NONE;
}

static void vehicle_hijack_yank(
	struct vehicle_hijack_sequence *sequence)
{
	if (!sequence->struck)
		vehicle_hijack_strike(sequence);
	if (sequence->authority || vehicle_hijack_unit_is_local(sequence->rider_unit_index))
		vehicle_hijack_throw(sequence);
	/* (the seat taken where the jacker is this machine's to move; a
	client's other units' seats are the host's word, as any seat's) */
	if (sequence->authority || vehicle_hijack_unit_is_local(sequence->jacker_unit_index))
	{
		boolean entered = vehicle_hijack_enter(sequence);

		error(_error_log, "hijack: unit %lx %s seat %d of vehicle %lx%s", sequence->jacker_unit_index,
			entered ? "takes" : "did not take", sequence->seat_index, sequence->vehicle_index,
			sequence->authority ? "" : " (as the host's word will have it)");
	}
}

/* whether a sequence's rider is still in the seat, alive */
static boolean vehicle_hijack_rider_seated(
	struct vehicle_hijack_sequence const *sequence)
{
	struct unit_datum *rider = vehicle_hijack_living_unit(sequence->rider_unit_index);

	return rider && rider->object.parent_object_index == sequence->vehicle_index &&
		rider->unit.parent_seat_index == sequence->seat_index;
}

/* whether a sequence holds on: its units where it left them (the jacker on
foot, the rider in the seat, but for the Scorpion's, whose death is the
end the jacker rides for), alive, the vehicle upright */
static boolean vehicle_hijack_holds(
	struct vehicle_hijack_sequence const *sequence,
	char const **reason)
{
	struct unit_datum *jacker = vehicle_hijack_living_unit(sequence->jacker_unit_index);
	struct unit_datum *vehicle = vehicle_hijack_living_unit(sequence->vehicle_index);

	*reason = NULL;
	if (!vehicle || vehicle->object.type != _object_type_vehicle)
		*reason = "the vehicle is gone";
	else if (!vehicle_hijack_upright(sequence->vehicle_index))
		*reason = "the vehicle flipped";
	else if (!jacker || jacker->object.parent_object_index != NONE)
		*reason = "the jacker died or left";
	else if (!sequence->boarding && !vehicle_hijack_rider_seated(sequence))
		*reason = "the rider died or left";
	return *reason == NULL;
}

static void vehicle_hijack_end(
	struct vehicle_hijack_sequence *sequence)
{
	csmemset(sequence, 0, sizeof(*sequence));
	sequence->jacker_unit_index = NONE;
	sequence->rider_unit_index = NONE;
	sequence->vehicle_index = NONE;
	sequence->seat_index = NONE;
	sequence->last_beat_time = NONE;
	sequence->taking_time = NONE;
	sequence->hatch_material_type = NONE;
}

/* the jacker off the Scorpion (the jump, the ride's end), where they are
this machine's to move: a hop up and out, airborne */
static void vehicle_hijack_hop_off(
	struct vehicle_hijack_sequence const *sequence)
{
	struct biped_datum *biped = biped_try_and_get(sequence->jacker_unit_index);
	struct object_datum *vehicle = object_try_and_get_and_verify_type(sequence->vehicle_index, _object_mask_vehicle);
	real_vector3d out;

	if (!biped || !vehicle || biped->object.parent_object_index != NONE ||
		!vehicle_hijack_unit_is_local(sequence->jacker_unit_index))
	{
		return;
	}
	vector_from_points3d(&vehicle->object.bounding_sphere_center, &biped->object.bounding_sphere_center, &out);
	out.k = 0.0f;
	if (normalize3d(&out) == 0.0f)
		out = *global_forward3d;
	biped->object.translational_velocity.i = vehicle->object.translational_velocity.i + out.i * VEHICLE_HIJACK_HOP_OUT;
	biped->object.translational_velocity.j = vehicle->object.translational_velocity.j + out.j * VEHICLE_HIJACK_HOP_OUT;
	biped->object.translational_velocity.k = vehicle->object.translational_velocity.k + VEHICLE_HIJACK_HOP_UP;
	SET_FLAG(biped->biped.flags, _biped_airborne_bit, TRUE);
	biped->biped.jump_recovery_timer = 0;
	biped->biped.support_surface_index = NONE;
	SET_FLAG(biped->object.flags, _object_at_rest_bit, FALSE);
}

static struct vehicle_hijack_sequence *vehicle_hijack_begin(
	long jacker_unit_index,
	long rider_unit_index,
	long vehicle_index,
	short seat_index,
	boolean authority)
{
	struct vehicle_hijack_sequence *sequence = vehicle_hijack_sequence_of_jacker(jacker_unit_index);
	short index;

	for (index = 0; !sequence && index < MAXIMUM_VEHICLE_HIJACKS; index++)
	{
		if (vehicle_hijack_globals.sequences[index].jacker_unit_index == NONE)
			sequence = &vehicle_hijack_globals.sequences[index];
	}
	if (!sequence)
		return NULL;
	vehicle_hijack_end(sequence);
	sequence->jacker_unit_index = jacker_unit_index;
	sequence->rider_unit_index = rider_unit_index;
	sequence->vehicle_index = vehicle_index;
	sequence->seat_index = seat_index;
	sequence->authority = authority;
	sequence->struck = FALSE;
	sequence->start_time = game_time_get();
	sequence->vaulting = FALSE;
	sequence->landed = FALSE;
	/* (the Scorpion boarded; the melee and the jump taken as pressed only
	once let go of first) */
	sequence->boarding = vehicle_hijack_vehicle_kind(vehicle_index) == _vehicle_hijack_kind_tank;
	sequence->melee_held = TRUE;
	sequence->jump_held = TRUE;
	/* (a test's hold on the vehicle let go: the jacker drives it) */
	for (index = 0; index < MAXIMUM_TEST_HOLDS; index++)
	{
		if (vehicle_hijack_globals.test_holds[index].vehicle_index == vehicle_index)
			vehicle_hijack_globals.test_holds[index].vehicle_index = NONE;
	}
	/* (a leap of the jacker where they are this machine's to move) */
	if (authority || vehicle_hijack_unit_is_local(jacker_unit_index))
		vehicle_hijack_launch(sequence);
	return sequence;
}

/* a tick of the Scorpion's boarding: the jacker on its top (held there
where they are this machine's to move), the beats on the hatch as their
melee asks (the first as they come down), off it at their jump or the
ride's end; the driver dead (or gone), the seat taken (the jacker's own
machine and the host's, as for any hijack's seat) */
static void vehicle_hijack_ride(
	struct vehicle_hijack_sequence *sequence,
	long age)
{
	long now = game_time_get();
	boolean local = vehicle_hijack_unit_is_local(sequence->jacker_unit_index);
	char const *reason = NULL;

	if (sequence->taking_time == NONE && !vehicle_hijack_rider_seated(sequence))
	{
		sequence->taking_time = now;
		error(_error_log, "hijack: the driver of vehicle %lx is dead or gone: unit %lx takes the seat",
			sequence->vehicle_index, sequence->jacker_unit_index);
	}
	if (sequence->taking_time != NONE)
	{
		boolean entered = FALSE;

		/* (once the seat is free: the dead driver's body leaves it) */
		if ((sequence->authority || local) && unit_get(sequence->vehicle_index)->unit.driver_object_index == NONE &&
			vehicle_hijack_rider(sequence->vehicle_index, sequence->seat_index) == NONE)
		{
			entered = vehicle_hijack_enter(sequence);
		}
		if (entered || !(sequence->authority || local) || now - sequence->taking_time >= VEHICLE_HIJACK_TAKING_TICKS)
		{
			error(_error_log, "hijack: unit %lx %s seat %d of vehicle %lx", sequence->jacker_unit_index,
				entered ? "takes" : "did not take", sequence->seat_index, sequence->vehicle_index);
			vehicle_hijack_end(sequence);
			return;
		}
		/* (on its top meanwhile) */
		if (sequence->landed && local)
			vehicle_hijack_vault_place(sequence, MAX(age, VEHICLE_HIJACK_VAULT_TICKS));
		return;
	}
	if (sequence->jumped)
		reason = "the jacker jumped off";
	else if (age >= VEHICLE_HIJACK_RIDE_TICKS)
		reason = "the ride ran out";
	else if (!local && age > VEHICLE_HIJACK_VAULT_TICKS + VEHICLE_HIJACK_BEAT_TICKS && sequence->landed)
	{
		real_point3d landing;

		/* (another machine's jacker, which this one does not hold there:
		off once they are away from it) */
		vehicle_hijack_landing(sequence, &landing);
		if (distance3d(&landing, &object_get(sequence->jacker_unit_index)->object.position) > VEHICLE_HIJACK_TANK_SLIP)
			reason = "the jacker got off";
	}
	if (reason)
	{
		error(_error_log, "hijack: unit %lx's ride on vehicle %lx is over: %s", sequence->jacker_unit_index,
			sequence->vehicle_index, reason);
		vehicle_hijack_hop_off(sequence);
		if (sequence->authority)
			network_hijack_send_cancel(sequence->jacker_unit_index);
		vehicle_hijack_end(sequence);
		return;
	}
	/* (suppress the boarded tank's main cannon for both AI and player drivers
	so a point-blank shell does not detonate on the boarder and kill the driver) */
	{
		struct unit_datum *rider = vehicle_hijack_living_unit(sequence->rider_unit_index);
		struct unit_datum *vehicle = vehicle_hijack_living_unit(sequence->vehicle_index);

		if (rider)
		{
			rider->unit.primary_trigger = 0.0f;
			SET_FLAG(rider->unit.control_flags, _unit_control_weapon_primary_trigger_bit, FALSE);
		}
		if (vehicle)
		{
			vehicle->unit.primary_trigger = 0.0f;
			SET_FLAG(vehicle->unit.control_flags, _unit_control_weapon_primary_trigger_bit, FALSE);
		}
	}
	/* (on the arc, then on its top: the jacker's own machine, and during
	the vault the host as for any) */
	if (sequence->landed && (local || age <= VEHICLE_HIJACK_VAULT_TICKS))
		vehicle_hijack_vault_place(sequence, age);
	if (age >= VEHICLE_HIJACK_STRIKE_TICKS && !sequence->struck)
		sequence->struck = TRUE;
	if (sequence->beat_asked && sequence->struck &&
		(sequence->last_beat_time == NONE || now - sequence->last_beat_time >= VEHICLE_HIJACK_BEAT_TICKS))
	{
		/* (a press too soon after the last beat waits for its turn) */
		vehicle_hijack_beat(sequence);
		sequence->beat_asked = FALSE;
	}
}

/* ---------- public code */

boolean vehicle_hijack_held(
	long player_index,
	long vehicle_index,
	short seat_index)
{
	struct player_datum *player = player_get(player_index);
	long rider_index;

	vehicle_hijack_ready();
	/* (a client waits for its host's word: network_hijack.c) */
	if (network_game_distributed_client())
		return TRUE;
	if (vehicle_index == NONE || seat_index == NONE ||
		vehicle_hijack_seat_offered(player_index, vehicle_index) != seat_index)
	{
		return FALSE;
	}
	rider_index = vehicle_hijack_rider(vehicle_index, seat_index);
	if (rider_index == NONE ||
		!vehicle_hijack_begin(player->unit_index, rider_index, vehicle_index, seat_index, TRUE))
	{
		return FALSE;
	}
	network_hijack_send_start(player->unit_index, rider_index, vehicle_index, seat_index);
	error(_error_log, "hijack: player %lx's unit %lx leaps at seat %d of vehicle %lx, ridden by unit %lx%s",
		player_index, player->unit_index, seat_index, vehicle_index, rider_index,
		unit_get(rider_index)->unit.player_index != NONE ? " (a player's)" : " (an AI's)");
	return TRUE;
}

void vehicle_hijack_heard(
	long jacker_unit_index,
	long rider_unit_index,
	long vehicle_index,
	short seat_index)
{
	struct unit_datum *vehicle = vehicle_hijack_living_unit(vehicle_index);

	vehicle_hijack_ready();
	if (!vehicle_hijack_living_unit(jacker_unit_index) || !vehicle_hijack_living_unit(rider_unit_index) || !vehicle ||
		vehicle->object.type != _object_type_vehicle || seat_index < 0 ||
		seat_index >= unit_definition_get(vehicle->definition_index)->unit.seats.count)
	{
		return;
	}
	if (vehicle_hijack_begin(jacker_unit_index, rider_unit_index, vehicle_index, seat_index, FALSE))
	{
		error(_error_log, "hijack: the host's unit %lx leaps at seat %d of vehicle %lx, ridden by unit %lx",
			jacker_unit_index, seat_index, vehicle_index, rider_unit_index);
	}
}

void vehicle_hijack_heard_cancel(
	long jacker_unit_index)
{
	struct vehicle_hijack_sequence *sequence;

	vehicle_hijack_ready();
	sequence = vehicle_hijack_sequence_of_jacker(jacker_unit_index);
	if (sequence && !sequence->authority)
	{
		error(_error_log, "hijack: the host called off unit %lx's", jacker_unit_index);
		vehicle_hijack_end(sequence);
	}
}

void vehicle_hijack_tick(
	void)
{
	long now = game_time_get();
	short index;

	vehicle_hijack_ready();
	for (index = 0; index < MAXIMUM_VEHICLE_HIJACKS; index++)
	{
		struct vehicle_hijack_sequence *sequence = &vehicle_hijack_globals.sequences[index];
		long age = now - sequence->start_time;
		char const *reason;

		if (sequence->jacker_unit_index == NONE)
			continue;
		/* (a revert to before it began) */
		if (age < 0)
		{
			vehicle_hijack_end(sequence);
			continue;
		}
		if (!vehicle_hijack_holds(sequence, &reason))
		{
			error(_error_log, "hijack: unit %lx's called off: %s", sequence->jacker_unit_index, reason);
			if (sequence->authority)
				network_hijack_send_cancel(sequence->jacker_unit_index);
			vehicle_hijack_end(sequence);
			continue;
		}
		if (sequence->boarding)
		{
			vehicle_hijack_ride(sequence, age);
			continue;
		}
		/* (the vault's arc, where the jacker is this machine's: on it at each
		tick's end, landed at its last, held there beside the seat, a moving
		one's, until the throw) */
		if (sequence->vaulting)
			vehicle_hijack_vault_place(sequence, age);
		if (age >= VEHICLE_HIJACK_STRIKE_TICKS && !sequence->struck)
			vehicle_hijack_strike(sequence);
		if (age >= VEHICLE_HIJACK_YANK_TICKS)
		{
			vehicle_hijack_yank(sequence);
			vehicle_hijack_end(sequence);
		}
	}
	/* the thrown, held until they land */
	for (index = 0; index < MAXIMUM_THROWN_RIDERS; index++)
	{
		struct vehicle_hijack_thrown *thrown = &vehicle_hijack_globals.thrown[index];
		struct biped_datum *biped;
		long age = now - thrown->start_time;

		if (thrown->unit_index == NONE)
			continue;
		biped = biped_try_and_get(thrown->unit_index);
		if (!biped || age < 0 || age >= VEHICLE_HIJACK_THROWN_TICKS ||
			(age >= VEHICLE_HIJACK_THROWN_MINIMUM_TICKS && !TEST_FLAG(biped->biped.flags, _biped_airborne_bit)))
		{
			thrown->unit_index = NONE;
		}
	}
	for (index = 0; index < MAXIMUM_TEST_HOLDS; index++)
	{
		if (vehicle_hijack_globals.test_holds[index].vehicle_index != NONE &&
			now >= vehicle_hijack_globals.test_holds[index].until)
		{
			vehicle_hijack_globals.test_holds[index].vehicle_index = NONE;
		}
		/* (a test's drive: on along the vehicle's level forward at its
		speed) */
		else if (vehicle_hijack_globals.test_holds[index].vehicle_index != NONE &&
			vehicle_hijack_globals.test_holds[index].speed > 0.0f)
		{
			struct object_datum *vehicle = object_try_and_get_and_verify_type(
				vehicle_hijack_globals.test_holds[index].vehicle_index, _object_mask_vehicle);
			real_vector3d forward;

			if (vehicle)
			{
				forward = vehicle->object.forward;
				forward.k = 0.0f;
				if (normalize3d(&forward) > 0.0f)
				{
					vehicle->object.translational_velocity.i = forward.i * vehicle_hijack_globals.test_holds[index].speed;
					vehicle->object.translational_velocity.j = forward.j * vehicle_hijack_globals.test_holds[index].speed;
					vehicle->object.angular_velocity = *global_zero_vector3d;
					SET_FLAG(vehicle->object.flags, _object_at_rest_bit, FALSE);
				}
			}
		}
	}
}

void vehicle_hijack_reset(
	void)
{
	short index;

	for (index = 0; index < MAXIMUM_VEHICLE_HIJACKS; index++)
		vehicle_hijack_end(&vehicle_hijack_globals.sequences[index]);
	for (index = 0; index < MAXIMUM_THROWN_RIDERS; index++)
		vehicle_hijack_globals.thrown[index].unit_index = NONE;
	for (index = 0; index < MAXIMUM_AWAITING_RELEASE; index++)
		vehicle_hijack_globals.awaiting_release[index] = NONE;
	for (index = 0; index < MAXIMUM_TEST_HOLDS; index++)
		vehicle_hijack_globals.test_holds[index].vehicle_index = NONE;
	vehicle_hijack_globals.enemies_aboard_allowed = FALSE;
	vehicle_hijack_globals.ready = TRUE;
}

static void vehicle_hijack_ready(
	void)
{
	if (!vehicle_hijack_globals.ready)
		vehicle_hijack_reset();
}

boolean vehicle_hijack_unit_held(
	long unit_index)
{
	short index;

	vehicle_hijack_ready();
	if (unit_index == NONE)
		return FALSE;
	for (index = 0; index < MAXIMUM_VEHICLE_HIJACKS; index++)
	{
		if (vehicle_hijack_globals.sequences[index].jacker_unit_index == unit_index)
			return TRUE;
	}
	for (index = 0; index < MAXIMUM_THROWN_RIDERS; index++)
	{
		if (vehicle_hijack_globals.thrown[index].unit_index == unit_index)
			return TRUE;
	}
	return FALSE;
}

boolean vehicle_hijack_unit_carried(
	long unit_index,
	long vehicle_index)
{
	short index;

	vehicle_hijack_ready();
	if (unit_index == NONE)
		return FALSE;
	for (index = 0; index < MAXIMUM_VEHICLE_HIJACKS; index++)
	{
		struct vehicle_hijack_sequence const *sequence = &vehicle_hijack_globals.sequences[index];

		if (sequence->jacker_unit_index == unit_index &&
			(vehicle_index == NONE || sequence->vehicle_index == vehicle_index))
		{
			return TRUE;
		}
	}
	return FALSE;
}

void vehicle_hijack_filter_action(
	long player_index,
	struct player_action *action)
{
	struct player_datum *player = player_get(player_index);
	short index;

	vehicle_hijack_ready();
	/* (riding the Scorpion: the melee pressed beats on the hatch, the jump
	pressed takes them off) */
	{
		struct vehicle_hijack_sequence *sequence = vehicle_hijack_sequence_of_jacker(player->unit_index);

		if (sequence && sequence->boarding)
		{
			boolean melee = TEST_FLAG(action->control_flags, _unit_control_use_equipment_bit);
			boolean jump = TEST_FLAG(action->control_flags, _unit_control_jump_bit);

			if (melee && !sequence->melee_held)
				sequence->beat_asked = TRUE;
			if (jump && !sequence->jump_held && game_time_get() - sequence->start_time > VEHICLE_HIJACK_VAULT_TICKS)
				sequence->jumped = TRUE;
			sequence->melee_held = melee;
			sequence->jump_held = jump;
		}
	}
	/* (a Scorpion being boarded: suppress its driver's main cannon so a
	point-blank shell does not detonate on the boarder and kill the driver) */
	{
		struct vehicle_hijack_sequence *rider_sequence = vehicle_hijack_sequence_of_rider(player->unit_index);

		if (rider_sequence && rider_sequence->boarding)
		{
			action->primary_trigger = 0.0f;
			SET_FLAG(action->control_flags, _unit_control_weapon_primary_trigger_bit, FALSE);
		}
	}
	if (vehicle_hijack_unit_held(player->unit_index))
	{
		struct vehicle_hijack_sequence *sequence = vehicle_hijack_sequence_of_jacker(player->unit_index);

		/* (the facing kept: the view is theirs; crouch once landed on a
		Scorpion's hatch so the body and camera hug the deck below the barrel) */
		action->control_flags = 0;
		if (sequence && sequence->boarding && game_time_get() - sequence->start_time >= VEHICLE_HIJACK_VAULT_TICKS)
			SET_FLAG(action->control_flags, _unit_control_crouch_modifier_bit, TRUE);
		action->throttle.i = 0.0f;
		action->throttle.j = 0.0f;
		action->primary_trigger = 0.0f;
	}
	for (index = 0; index < MAXIMUM_AWAITING_RELEASE; index++)
	{
		if (vehicle_hijack_globals.awaiting_release[index] != player_index)
			continue;
		if (TEST_FLAG(action->control_flags, _unit_control_action_bit))
		{
			SET_FLAG(action->control_flags, _unit_control_action_bit, FALSE);
			SET_FLAG(action->control_flags, _unit_control_swap_weapons_bit, FALSE);
		}
		else
		{
			vehicle_hijack_globals.awaiting_release[index] = NONE;
		}
	}
}

boolean vehicle_hijack_seat_held(
	long vehicle_index,
	long rider_index)
{
	short index;

	vehicle_hijack_ready();
	for (index = 0; index < MAXIMUM_VEHICLE_HIJACKS; index++)
	{
		struct vehicle_hijack_sequence const *sequence = &vehicle_hijack_globals.sequences[index];

		/* (not the Scorpion's driver, who drives on and fights while the
		jacker beats on the hatch, as Halo 2's) */
		if (sequence->jacker_unit_index != NONE && sequence->vehicle_index == vehicle_index &&
			sequence->rider_unit_index == rider_index && !sequence->boarding)
		{
			return TRUE;
		}
	}
	for (index = 0; index < MAXIMUM_TEST_HOLDS; index++)
	{
		if (vehicle_hijack_globals.test_holds[index].vehicle_index == vehicle_index && vehicle_index != NONE)
			return TRUE;
	}
	return FALSE;
}

boolean vehicle_hijack_enemies_aboard_allowed(
	void)
{
	return vehicle_hijack_globals.enemies_aboard_allowed;
}

void vehicle_hijack_set_enemies_aboard_allowed(
	boolean allowed)
{
	vehicle_hijack_globals.enemies_aboard_allowed = allowed;
}

void vehicle_hijack_test_hold(
	long vehicle_index,
	long ticks)
{
	short index;

	vehicle_hijack_ready();
	for (index = 0; index < MAXIMUM_TEST_HOLDS; index++)
	{
		if (vehicle_hijack_globals.test_holds[index].vehicle_index == NONE ||
			vehicle_hijack_globals.test_holds[index].vehicle_index == vehicle_index)
		{
			vehicle_hijack_globals.test_holds[index].vehicle_index = vehicle_index;
			vehicle_hijack_globals.test_holds[index].until = game_time_get() + ticks;
			vehicle_hijack_globals.test_holds[index].speed = 0.0f;
			return;
		}
	}
}

void vehicle_hijack_test_drive(
	long vehicle_index,
	real speed)
{
	short index;

	vehicle_hijack_ready();
	for (index = 0; index < MAXIMUM_TEST_HOLDS; index++)
	{
		if (vehicle_hijack_globals.test_holds[index].vehicle_index == vehicle_index && vehicle_index != NONE)
			vehicle_hijack_globals.test_holds[index].speed = speed;
	}
}
