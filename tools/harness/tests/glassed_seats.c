/*
GLASSED_SEATS.C (test)

A Warthog of three seats and the players about it, in a Glassed game whose
every player has a team of their own (10 + slot): who may sit where, and who
is offered the hijack of whom, by the game's real rules (units.c's
unit_can_enter_seat, vehicle_hijack.c's vehicle_hijack_seat_offered_to_unit,
royale.c's royale_glassed_mates). test_glassed_seats.py takes the code
(under_test.inc) and the hijack's facts (config.inc).
*/

#include "harness.h"
#include <math.h>

enum { _object_type_biped = 0, _object_type_vehicle = 1 };
enum { _object_dead_bit = 2 };
#define _object_mask_unit (FLAG(_object_type_biped) | FLAG(_object_type_vehicle))

/* the game's objects and units, one structure here, as far as the seats read
them */
struct object_part
{
	short type;
	short owner_team_index;
	unsigned long damage_flags;
	long first_child_object_index;
	long next_object_index;
	long parent_object_index;
	real_point3d bounding_sphere_center;
	real_vector3d translational_velocity;
};
struct unit_part { long player_index; short parent_seat_index; };
#define object_datum unit_datum
struct unit_datum { struct object_part object; struct unit_part unit; };

#include "config.inc"

enum { WARTHOG = 0, UNIT_A, UNIT_B, UNIT_C, UNIT_D, NUMBER_OF_UNITS };
enum { DRIVER = 0, GUNNER, PASSENGER, NUMBER_OF_SEATS };
/* (each player's unit is one past their slot) */
#define PLAYER(unit_index) ((unit_index) - 1)

static struct unit_datum units[NUMBER_OF_UNITS];
static short squads[NUMBER_OF_UNITS];
static boolean glassed;

static struct unit_datum *unit_get(long index) { return &units[index]; }
#define object_get(index) unit_get(index)
static boolean royale_glassed(void) { return glassed; }
static short royale_squad_of(long player_index) { return player_index == NONE ? NONE : squads[player_index]; }
static boolean vehicle_hijack_enemies_aboard_allowed(void) { return FALSE; }
static boolean game_team_is_enemy(short a, short b) { return a != b; }
static boolean network_standard_vehicle_hijack(void) { return TRUE; }
static boolean vehicle_hijack_player_is_opence(long player_index) { return FALSE; }
static short vehicle_hijack_vehicle_kind(long vehicle_index) { return _vehicle_hijack_kind_jeep; }
static boolean vehicle_hijack_upright(long vehicle_index) { return TRUE; }
static real vehicle_hijack_ground_clearance(long vehicle_index) { return 0.0f; }
static short vehicle_hijack_seat_part(long vehicle_index, short seat_index)
{
	return seat_index == DRIVER ? _vehicle_hijack_seat_driver : seat_index == GUNNER ? _vehicle_hijack_seat_gunner :
		_vehicle_hijack_seat_passenger;
}
static real magnitude3d(real_vector3d const *v) { return sqrtf(v->i * v->i + v->j * v->j + v->k * v->k); }
static real dot_product3d(real_vector3d const *a, real_vector3d const *b)
{
	return a->i * b->i + a->j * b->j + a->k * b->k;
}
static void vector_from_points3d(real_point3d const *a, real_point3d const *b, real_vector3d *v)
{
	v->i = b->x - a->x;
	v->j = b->y - a->y;
	v->k = b->z - a->z;
}
static real normalize3d(real_vector3d *v)
{
	real length = magnitude3d(v);

	if (length > 0.0f)
	{
		v->i /= length;
		v->j /= length;
		v->k /= length;
	}
	return length;
}

#include "under_test.inc"

/* a still, empty Warthog; A and B a squad, C and D another, on foot */
static void set_up(void)
{
	long index;

	memset(units, 0, sizeof(units));
	glassed = TRUE;
	for (index = 0; index < NUMBER_OF_UNITS; index++)
	{
		units[index].object.type = index == WARTHOG ? _object_type_vehicle : _object_type_biped;
		units[index].object.owner_team_index = (short)(index == WARTHOG ? NONE : 10 + PLAYER(index));
		units[index].object.first_child_object_index = NONE;
		units[index].object.next_object_index = NONE;
		units[index].object.parent_object_index = NONE;
		units[index].object.bounding_sphere_center.x = (real)index;
		units[index].unit.player_index = index == WARTHOG ? NONE : PLAYER(index);
		units[index].unit.parent_seat_index = NONE;
	}
	squads[PLAYER(UNIT_A)] = squads[PLAYER(UNIT_B)] = 0;
	squads[PLAYER(UNIT_C)] = squads[PLAYER(UNIT_D)] = 1;
}

static void sit(long unit_index, short seat_index)
{
	units[unit_index].object.next_object_index = units[WARTHOG].object.first_child_object_index;
	units[WARTHOG].object.first_child_object_index = unit_index;
	units[unit_index].object.parent_object_index = WARTHOG;
	units[unit_index].unit.parent_seat_index = seat_index;
}

static boolean may_sit(long unit_index, short seat_index)
{
	return unit_can_enter_seat(unit_index, WARTHOG, seat_index, NULL);
}

static boolean may_hijack(long unit_index, long rider_index)
{
	return vehicle_hijack_seat_offered_to_unit(unit_index, WARTHOG, units[rider_index].unit.parent_seat_index,
		rider_index);
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	set_up();
	CASE("mate-seat")
	{
		long occupant = NONE;

		sit(UNIT_A, DRIVER);
		CHECK(may_sit(UNIT_B, GUNNER), "the gun of a mate's Warthog refused");
		CHECK(may_sit(UNIT_B, PASSENGER), "the seat beside a mate refused");
		CHECK(!unit_can_enter_seat(UNIT_B, WARTHOG, DRIVER, &occupant) && occupant == UNIT_A,
			"the mate's own seat given (occupant %ld)", occupant);
		/* (and the wheel, with the mate at the gun) */
		set_up();
		sit(UNIT_A, GUNNER);
		CHECK(may_sit(UNIT_B, DRIVER), "the wheel refused with a mate at the gun");
		return 0;
	}
	CASE("mate-hijack")
	{
		sit(UNIT_A, DRIVER);
		CHECK(!may_hijack(UNIT_B, UNIT_A), "a mate offered the hijack of their driver");
		set_up();
		sit(UNIT_A, GUNNER);
		CHECK(!may_hijack(UNIT_B, UNIT_A), "a mate offered the hijack of their gunner");
		return 0;
	}
	CASE("enemy")
	{
		sit(UNIT_A, DRIVER);
		CHECK(!may_sit(UNIT_C, GUNNER) && !may_sit(UNIT_C, PASSENGER), "an enemy let sit beside the driver");
		CHECK(may_hijack(UNIT_C, UNIT_A), "an enemy not offered the driver's seat");
		sit(UNIT_B, GUNNER);
		CHECK(may_hijack(UNIT_C, UNIT_A) && may_hijack(UNIT_C, UNIT_B), "an enemy not offered a squad's seats");
		CHECK(!may_sit(UNIT_C, PASSENGER), "an enemy let sit beside a squad");
		return 0;
	}
	CASE("mixed")
	{
		/* (an enemy aboard with the mate: the game's own rule still) */
		sit(UNIT_A, DRIVER);
		sit(UNIT_C, GUNNER);
		CHECK(!may_sit(UNIT_B, PASSENGER), "a seat given beside an enemy");
		CHECK(may_hijack(UNIT_B, UNIT_C), "the enemy at the mate's gun not offered");
		CHECK(!may_hijack(UNIT_B, UNIT_A), "the mate offered beside an enemy");
		return 0;
	}
	CASE("no-squad")
	{
		squads[PLAYER(UNIT_A)] = squads[PLAYER(UNIT_B)] = NONE;
		sit(UNIT_A, DRIVER);
		CHECK(!may_sit(UNIT_B, GUNNER) && may_hijack(UNIT_B, UNIT_A), "two players with no squad taken for mates");
		/* (solos: each a squad of their own) */
		squads[PLAYER(UNIT_A)] = 4;
		squads[PLAYER(UNIT_B)] = 5;
		CHECK(!may_sit(UNIT_B, GUNNER) && may_hijack(UNIT_B, UNIT_A), "two solos taken for mates");
		CHECK(!royale_glassed_mates(PLAYER(UNIT_A), PLAYER(UNIT_A)), "a player their own mate");
		/* (a unit no player has) */
		units[UNIT_A].unit.player_index = NONE;
		CHECK(!may_sit(UNIT_B, GUNNER) && may_hijack(UNIT_B, UNIT_A), "a unit no player has taken for a mate");
		return 0;
	}
	CASE("other-modes")
	{
		/* (Royale, or any other game: the teams alone, whatever the squads) */
		glassed = FALSE;
		sit(UNIT_A, DRIVER);
		CHECK(!may_sit(UNIT_B, GUNNER) && may_hijack(UNIT_B, UNIT_A), "the squads asked outside Glassed");
		units[UNIT_B].object.owner_team_index = units[UNIT_A].object.owner_team_index;
		CHECK(may_sit(UNIT_B, GUNNER) && !may_hijack(UNIT_B, UNIT_A), "a team-mate refused");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
