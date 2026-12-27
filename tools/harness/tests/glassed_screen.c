/*
GLASSED_SCREEN.C (test)

Glassed's screen, its data (port/linux/game/glassed_screen.c): the map's
world-to-map transform and each marker's rule, the supply pods' call-out
(which tick shows which line: the fall's line on the tick the loot's crate
starts to fall, royale_loot.c's royale_loot_pod_fall_start, on a host's
clock and a client's), who is told, the eight ways, the squad's tags (with
squads of two, the one squadmate royale_rules.c's royale_rules_squadmate
gives), and pings in a game without teams (network_markers.c's
markers_available and markers_sees: a Glassed game's squads, never
Royale's). test_glassed_screen.py takes the code (generated.inc).
*/

#include "harness.h"
#include <math.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define NUMBEROF(array) ((long)(sizeof(array) / sizeof((array)[0])))
#define _pi 3.14159265358979323846f
#define csmemset memset
typedef unsigned short word;
#define SHORT_BITS 16
#define DATUM_INDEX_NEW(absolute_index, salt) ((absolute_index) | ((salt) << SHORT_BITS))

/* the fake world of the pings: the game, its connection and its players */
enum { _game_connection_local = 0, _game_connection_network_client, _game_connection_network_server };
enum { _marker_config_on_bit = 0 };
struct player_datum { short identifier; short team_index; long unit_index; boolean quit_out_of_game; };
static struct { boolean in_game; boolean config_known; unsigned char config_flags; } markers_globals;
static boolean fake_in_progress, fake_engine, fake_teams, fake_royale, fake_glassed;
static short fake_connection;
static short fake_squad[16];
static short fake_state[16];
static struct data_array *player_data;
static boolean game_in_progress(void) { return fake_in_progress; }
static boolean game_engine_running(void) { return fake_engine; }
static boolean game_engine_has_teams(void) { return fake_teams; }
static short game_connection(void) { return fake_connection; }
static short network_standard_agreed_rate(void) { return 30; }
static unsigned char markers_own_config_flags(void) { return (unsigned char)FLAG(_marker_config_on_bit); }
static short local_player_count(void) { return 1; }
static boolean royale_active(void) { return fake_royale; }
static boolean royale_glassed(void) { return fake_glassed; }
static short royale_squad_of(long player_index) { return fake_royale ? fake_squad[DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index)] : NONE; }
static short royale_player_state(long player_index) { return fake_state[DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index)]; }
/* the host's mute (network_chat.c's), in minutes */
static short fake_mute;
static short network_chat_host_mute_minutes(short player_index) { return fake_mute; }

/* the pads (controller_remap.c's): port N plays local player N, whose
player is the slot N's */
static short controller_remap_local_player(short port) { return port; }
static boolean controller_remap_playing(short port) { return TRUE; }
static boolean cinematic_in_progress(void) { return FALSE; }
static long local_player_get_player_index(short local_player_index)
{
	return DATUM_INDEX_NEW(local_player_index, 0x1234 + local_player_index);
}

/* a squad's seats (royale.c's royale_squad_member: NONE where a seat is
empty) */
static long fake_seats[8][4];
static long royale_squad_member(short squad, short seat)
{
	return fake_royale && squad >= 0 && squad < 8 && seat >= 0 && seat < 4 ? fake_seats[squad][seat] : NONE;
}

/* the match clock and the loot's plan (royale.c's, royale_loot.c's) */
static short fake_phase;
static long fake_now, fake_phase_time, fake_play_start;
struct royale_loot_pod_plan { short spot; short drop_second; };
struct royale_loot_plan { short pod_count; struct royale_loot_pod_plan pods[3]; };
static short royale_phase(void) { return fake_phase; }
static long royale_match_time(void) { return fake_now; }
static long royale_phase_time(void) { return fake_phase_time; }
static long royale_play_start_time(void) { return fake_play_start; }
static long royale_seconds_to_ticks(real seconds) { return (long)(seconds * 30.0f + 0.5f); }

/* the objects: units and vehicles, their teams, seats and riders, and the
players driving them (one structure for an object and a unit) */
enum { _object_type_biped = 0, _object_type_vehicle };
#define _object_mask_unit (FLAG(_object_type_biped) | FLAG(_object_type_vehicle))
struct object_datum
{
	struct { short owner_team_index; long first_child_object_index; long next_object_index; } object;
	struct { long driver_object_index; long gunner_object_index; } unit;
	short type;
	boolean used;
	long player_index;
};
#define unit_datum object_datum
static struct object_datum fake_objects[16];
static struct object_datum *object_try_and_get(long object_index)
{
	return object_index >= 0 && object_index < 16 && fake_objects[object_index].used ? &fake_objects[object_index] : NULL;
}
static struct object_datum *unit_try_and_get(long object_index) { return object_try_and_get(object_index); }
static struct object_datum *object_try_and_get_and_verify_type(long object_index, long mask)
{
	struct object_datum *object = object_try_and_get(object_index);

	return object && TEST_FLAG(mask, object->type) ? object : NULL;
}
static long player_index_from_unit_index(long unit_index)
{
	struct object_datum *object = object_try_and_get(unit_index);

	return object ? object->player_index : NONE;
}
static boolean game_team_is_enemy(short team, short other) { return team != other; }

/* the machines (network_distributed.c's): machine N has the player of slot N,
machine 0 the host's own (never sent to), machine 7 an OpenCE build; what the
host sent each, by its kind */
enum { MAXIMUM_MARKER_MACHINES = 8, _distributed_message_marker_down = 140 };
struct distributed_message_header { word size; byte type; byte count; long game_time; unsigned long checkpoint_epoch; };
struct data_iterator { struct data_array *data; short absolute_index; long datum_index; };
static short fake_sent[MAXIMUM_MARKER_MACHINES];
static byte fake_sent_kind[MAXIMUM_MARKER_MACHINES];
static void data_iterator_new(struct data_iterator *iterator, struct data_array *data)
{
	iterator->data = data;
	iterator->absolute_index = 0;
	iterator->datum_index = NONE;
}
static void *data_iterator_next(struct data_iterator *iterator)
{
	short index = iterator->absolute_index++;
	struct datum_header *header = (struct datum_header *)(iterator->data->data + index * iterator->data->size);

	if (index >= iterator->data->maximum_count)
		return NULL;
	iterator->datum_index = DATUM_INDEX_NEW(index, header->identifier);
	return header;
}
static short distributed_client_machines(long *machine_indices, short maximum)
{
	short index;

	for (index = 1; index < MAXIMUM_MARKER_MACHINES; index++)
		machine_indices[index - 1] = index;
	return MAXIMUM_MARKER_MACHINES - 1;
}
static boolean network_standard_machine_is_openh1(long machine_index) { return machine_index != 7; }
static boolean distributed_machine_has_player(long machine_index, short player_index) { return machine_index == player_index; }
static void distributed_send_to_machine_reliably(long machine_index, void *message, byte type, short count, word size);

#include "generated.inc"

static void calls_start(struct glassed_screen_calls *calls)
{
	glassed_screen_calls_reset(calls);
	/* (a tick in PLAY with nothing held) */
	{
		struct glassed_screen_call_due due;

		glassed_screen_call_step(calls, 0, TRUE, 120, NULL, 0, &due);
	}
}

static void distributed_send_to_machine_reliably(long machine_index, void *message, byte type, short count, word size)
{
	CHECK(type == _distributed_message_marker_down && count == 1 && size == sizeof(struct marker_wire),
		"another message than a ping's sent (%d)", type);
	fake_sent[machine_index]++;
	fake_sent_kind[machine_index] = ((struct marker_wire *)message)->marker.kind;
}

/* the host sends a ping of a slot's player (NONE: its settings, no player's);
how many machines but the pinger's own were sent it */
static short fake_send(short slot, byte kind)
{
	struct marker_message body;
	short index, others = 0;

	memset(fake_sent, 0, sizeof(fake_sent));
	memset(&body, 0, sizeof(body));
	body.kind = kind;
	markers_host_send(&body, slot == NONE ? NULL : (struct player_datum *)(player_data->data + slot * player_data->size));
	for (index = 0; index < MAXIMUM_MARKER_MACHINES; index++)
		others += index != slot ? fake_sent[index] : 0;
	return others;
}

#define TICKS 30
/* a pod's fall (royale_loot.h's ROYALE_LOOT_POD_FALL_SECONDS, 6) */
#define FALL_TICKS (6 * TICKS)
static real const land_minimum[2] = { -80.5f, -80.0f };
static real const land_maximum[2] = { 102.5f, 76.5f };

static boolean near(real a, real b)
{
	return fabsf(a - b) < 1.0e-5f;
}

/* the clock a machine's call-out runs on: the match tick, the phase and its
ticks so far */
struct clock_step { long now; short phase; long phase_time; };

/* each pod's lines over a clock, from the game's own step (three pods, as
the game has them): the first tick of each line, how many of each; and the
loot's first falling tick over the same clock (royale_loot.c's
royale_loot_pods_tick: waits while now < fall_start, ENDGAME's start from
its phase ticks) */
struct pod_result { long warning_tick, fall_tick, loot_tick; short warnings, falls; };

static void pod_lines(struct clock_step const *steps, long count, long play_start, short const *drops,
	struct pod_result *results)
{
	struct glassed_screen_callout callout;
	long drop_ticks[3];
	boolean loot_fallen[3] = { FALSE, FALSE, FALSE };
	short pod;
	long step;

	memset(&callout, 0, sizeof(callout));
	for (pod = 0; pod < 3; pod++)
	{
		drop_ticks[pod] = drops[pod] * TICKS;
		results[pod].warning_tick = results[pod].fall_tick = results[pod].loot_tick = NONE;
		results[pod].warnings = results[pod].falls = 0;
	}
	for (step = 0; step < count; step++)
	{
		long now = steps[step].now;
		short phase = steps[step].phase;
		boolean playing = phase == ROYALE_PHASE_PLAY || phase == ROYALE_PHASE_ENDGAME;
		long endgame_start = phase == ROYALE_PHASE_ENDGAME ? now - steps[step].phase_time : NONE;
		long fall_start[3];
		short lines[3];

		glassed_screen_callout_step(&callout, now, phase, steps[step].phase_time, playing ? play_start : NONE,
			drop_ticks, 3, GLASSED_SCREEN_POD_WARNING_SECONDS * TICKS, FALL_TICKS, fall_start, lines);
		for (pod = 0; pod < 3; pod++)
		{
			struct pod_result *result = &results[pod];
			long loot_fall = playing ? royale_loot_pod_fall_start(play_start, endgame_start, drop_ticks[pod]) : NONE;

			if (!loot_fallen[pod] && loot_fall != NONE && now >= loot_fall)
			{
				loot_fallen[pod] = TRUE;
				result->loot_tick = now;
			}
			if (lines[pod] == GLASSED_SCREEN_POD_LINE_WARNING)
			{
				result->warnings++;
				if (result->warning_tick == NONE)
					result->warning_tick = now;
			}
			else if (lines[pod] == GLASSED_SCREEN_POD_LINE_FALL)
			{
				result->falls++;
				if (result->fall_tick == NONE)
					result->fall_tick = now;
			}
		}
	}
}

static struct clock_step steps[20000];

/* a host's clock: INSERTION, then PLAY from play_start, a tick at a time */
static long host_clock(long last, long play_start)
{
	long count = 0;
	long now;

	for (now = 0; now <= last; now++, count++)
	{
		steps[count].now = now;
		steps[count].phase = now < play_start ? ROYALE_PHASE_INSERTION : ROYALE_PHASE_PLAY;
		steps[count].phase_time = now < play_start ? now : now - play_start;
	}
	return count;
}

/* the players of the fake world: slot, squad, state */
static long player(short slot)
{
	return DATUM_INDEX_NEW(slot, 0x1234 + slot);
}

static struct player_datum *player_datum(short slot)
{
	return (struct player_datum *)(player_data->data + slot * player_data->size);
}

static void fake_players(void)
{
	short slot;

	if (!player_data)
		player_data = game_state_data_new("players", 16, sizeof(struct player_datum));
	memset(fake_seats, 0xFF, sizeof(fake_seats));
	memset(fake_objects, 0, sizeof(fake_objects));
	for (slot = 0; slot < 16; slot++)
	{
		player_datum(slot)->identifier = (short)(0x1234 + slot);
		player_datum(slot)->team_index = (short)slot;
		player_datum(slot)->unit_index = NONE;
		player_datum(slot)->quit_out_of_game = FALSE;
		fake_squad[slot] = (short)(slot / 2);
		fake_state[slot] = ROYALE_PLAYER_ALIVE;
		fake_seats[slot / 2][slot % 2] = player(slot);
	}
}

/* an object of the fake world: a player's biped (its team the player's
own, as Glassed's are), or a vehicle with its driver and gunner */
static void fake_object(long object_index, short type, short team, long player_index, long driver, long gunner)
{
	struct object_datum *object = &fake_objects[object_index];

	object->used = TRUE;
	object->type = type;
	object->object.owner_team_index = team;
	object->object.first_child_object_index = NONE;
	object->object.next_object_index = NONE;
	object->unit.driver_object_index = driver;
	object->unit.gunner_object_index = gunner;
	object->player_index = player_index;
}

static void fake_game(boolean glassed, boolean royale, boolean teams)
{
	fake_players();
	markers_globals.in_game = TRUE;
	fake_in_progress = TRUE;
	fake_engine = TRUE;
	fake_teams = teams;
	fake_royale = royale;
	fake_glassed = glassed;
	fake_connection = _game_connection_network_server;
	fake_mute = 0;
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("map")
	{
		real u, v;
		real const zero[2] = { 5.0f, 5.0f };

		/* the north-west corner is 0 0, the south-east 1 1, the middle a half */
		CHECK(glassed_screen_map_point(land_minimum, land_maximum, -80.5f, 76.5f, &u, &v), "a land box refused");
		CHECK(near(u, 0.0f) && near(v, 0.0f), "the north-west corner at %f %f", u, v);
		glassed_screen_map_point(land_minimum, land_maximum, 102.5f, -80.0f, &u, &v);
		CHECK(near(u, 1.0f) && near(v, 1.0f), "the south-east corner at %f %f", u, v);
		glassed_screen_map_point(land_minimum, land_maximum, 11.0f, -1.75f, &u, &v);
		CHECK(near(u, 0.5f) && near(v, 0.5f), "the middle at %f %f", u, v);
		/* a unit east is a unit over the width; a unit north a unit up */
		glassed_screen_map_point(land_minimum, land_maximum, -79.5f, 75.5f, &u, &v);
		CHECK(near(u, 1.0f / 183.0f) && near(v, 1.0f / 156.5f), "one unit in at %f %f", u, v);
		/* the gulag's centre (b30's) */
		glassed_screen_map_point(land_minimum, land_maximum, 8.0f, 20.25f, &u, &v);
		CHECK(near(u, 88.5f / 183.0f) && near(v, 56.25f / 156.5f), "the gulag at %f %f", u, v);
		/* off the land: outside 0 to 1, not clamped */
		glassed_screen_map_point(land_minimum, land_maximum, -95.0f, 80.0f, &u, &v);
		CHECK(u < 0.0f && v < 0.0f, "the play bounds' corner at %f %f", u, v);
		u = v = 7.0f;
		CHECK(!glassed_screen_map_point(zero, zero, 1.0f, 1.0f, &u, &v) && u == 7.0f && v == 7.0f,
			"a land box of no size taken");
		return 0;
	}
	CASE("fire")
	{
		real radius, target;

		CHECK(glassed_screen_fire(FALSE, FALSE, FALSE, 100000.0f, 100000.0f, &radius, &target) ==
			GLASSED_SCREEN_FIRE_NONE && radius == 0.0f && target == 0.0f, "no beam drawn as a fire");
		CHECK(glassed_screen_fire(TRUE, FALSE, FALSE, -10.0f, -20.0f, &radius, &target) == GLASSED_SCREEN_FIRE_NONE,
			"a line's front drawn as a ring");
		CHECK(glassed_screen_fire(TRUE, TRUE, FALSE, -30.0f, -55.0f, &radius, &target) == GLASSED_SCREEN_FIRE_RING,
			"a ring not drawn");
		CHECK(near(radius, 30.0f) && near(target, 55.0f), "the ring's reach %f, at its target %f", radius, target);
		CHECK(glassed_screen_fire(TRUE, TRUE, FALSE, 0.0f, -4.0f, &radius, &target) == GLASSED_SCREEN_FIRE_RING &&
			near(radius, 0.0f) && near(target, 4.0f), "a ring at its start: %f %f", radius, target);
		CHECK(glassed_screen_fire(TRUE, TRUE, TRUE, -300.0f, -300.0f, &radius, &target) == GLASSED_SCREEN_FIRE_ALL,
			"the sweep done not drawn as all");
		return 0;
	}
	CASE("pod-state")
	{
		short seconds;

		CHECK(glassed_screen_pod_state(100, NONE, 180, TICKS, &seconds) == GLASSED_SCREEN_POD_WAITING &&
			seconds == NONE, "before PLAY: %d seconds", seconds);
		CHECK(glassed_screen_pod_state(1000, 1300, 180, TICKS, &seconds) == GLASSED_SCREEN_POD_WAITING &&
			seconds == 10, "ten seconds out: %d", seconds);
		CHECK(glassed_screen_pod_state(1299, 1300, 180, TICKS, &seconds) == GLASSED_SCREEN_POD_WAITING &&
			seconds == 1, "a tick out: %d", seconds);
		CHECK(glassed_screen_pod_state(1300, 1300, 180, TICKS, &seconds) == GLASSED_SCREEN_POD_FALLING &&
			seconds == NONE, "at its fall");
		CHECK(glassed_screen_pod_state(1479, 1300, 180, TICKS, &seconds) == GLASSED_SCREEN_POD_FALLING,
			"the fall's last tick");
		CHECK(glassed_screen_pod_state(1480, 1300, 180, TICKS, &seconds) == GLASSED_SCREEN_POD_LANDED,
			"landed");
		return 0;
	}
	CASE("model")
	{
		static struct glassed_screen_input input;
		static struct glassed_screen_model model;
		short index;
		short kinds[NUMBER_OF_GLASSED_SCREEN_MARKER_KINDS] = { 0 };
		struct glassed_screen_marker const *you = NULL;
		struct glassed_screen_marker const *pods[3] = { NULL, NULL, NULL };
		struct glassed_screen_marker const *beacons[2] = { NULL, NULL };
		struct glassed_screen_marker const *gulag = NULL;
		struct glassed_screen_marker const *hunter = NULL;
		boolean mate_seen[4] = { FALSE, FALSE, FALSE, FALSE };

		memset(&input, 0, sizeof(input));
		memcpy(input.land_minimum, land_minimum, sizeof(input.land_minimum));
		memcpy(input.land_maximum, land_maximum, sizeof(input.land_maximum));
		input.viewer_slot = 5;
		input.viewer_living = TRUE;
		input.viewer_x = 11.0f;
		input.viewer_y = -1.75f;
		input.viewer_facing = 1.25f;
		/* a squad of four: the viewer second, one member dead, one down */
		input.squad_count = 4;
		input.squad_slot[0] = 4; input.squad_living[0] = TRUE; input.squad_x[0] = -79.5f; input.squad_y[0] = 75.5f;
		input.squad_slot[1] = 5; input.squad_living[1] = TRUE; input.squad_x[1] = 11.0f; input.squad_y[1] = -1.75f;
		input.squad_slot[2] = 9; input.squad_living[2] = FALSE;
		input.squad_slot[3] = 12; input.squad_living[3] = TRUE; input.squad_downed[3] = TRUE;
		input.squad_x[3] = 102.5f; input.squad_y[3] = -80.0f;
		input.fire_running = input.fire_ring = TRUE;
		input.ring_x = 11.0f; input.ring_y = 76.5f;
		input.ring_margin = -40.0f; input.ring_target_margin = -70.0f;
		input.beacon_count = 2;
		input.beacon_x[0] = -80.5f; input.beacon_y[0] = -80.0f; input.beacon_taken[0] = TRUE;
		input.beacon_x[1] = 102.5f; input.beacon_y[1] = 76.5f; input.beacon_called[1] = TRUE;
		input.squad_call_spent = TRUE;
		input.have_squadmate = input.have_hunters = TRUE;
		input.have_gulag = TRUE; input.gulag_x = 8.0f; input.gulag_y = 20.25f; input.gulag_closed = TRUE;
		input.now = 3000; input.fall_ticks = 180; input.ticks_per_second = TICKS;
		input.pod_count = 3;
		input.pod_x[0] = 0.0f; input.pod_y[0] = 0.0f; input.pod_fall_start[0] = 3300;
		input.pod_x[1] = 10.0f; input.pod_y[1] = 10.0f; input.pod_fall_start[1] = 2900;
		input.pod_x[2] = 20.0f; input.pod_y[2] = 20.0f; input.pod_fall_start[2] = 2000;
		input.hunter_count = 2;
		input.hunter_x[0] = 23.16f; input.hunter_y[0] = 18.74f; input.hunter_living[0] = FALSE;
		input.hunter_x[1] = 24.61f; input.hunter_y[1] = 26.05f; input.hunter_living[1] = TRUE;
		glassed_screen_model_make(&input, &model);
		for (index = 0; index < model.count; index++)
		{
			struct glassed_screen_marker const *marker = &model.markers[index];

			CHECK(marker->kind >= 0 && marker->kind < NUMBER_OF_GLASSED_SCREEN_MARKER_KINDS, "a marker of kind %d",
				marker->kind);
			kinds[marker->kind]++;
			switch (marker->kind)
			{
			case GLASSED_SCREEN_MARKER_YOU: you = marker; break;
			case GLASSED_SCREEN_MARKER_SQUAD:
				CHECK(marker->index != 5, "the viewer drawn as their own squad member");
				CHECK(marker->index != 9, "a dead member drawn");
				if (marker->index == 4)
				{
					CHECK(near(marker->u, 1.0f / 183.0f) && near(marker->v, 1.0f / 156.5f) && !marker->flags,
						"member 4 at %f %f, flags %d", marker->u, marker->v, marker->flags);
					mate_seen[0] = TRUE;
				}
				if (marker->index == 12)
				{
					CHECK(near(marker->u, 1.0f) && near(marker->v, 1.0f) &&
						marker->flags == FLAG(GLASSED_SCREEN_SQUAD_DOWNED_BIT), "member 12 at %f %f, flags %d",
						marker->u, marker->v, marker->flags);
					mate_seen[3] = TRUE;
				}
				break;
			case GLASSED_SCREEN_MARKER_BEACON: beacons[marker->index] = marker; break;
			case GLASSED_SCREEN_MARKER_GULAG: gulag = marker; break;
			case GLASSED_SCREEN_MARKER_POD: pods[marker->index] = marker; break;
			case GLASSED_SCREEN_MARKER_HUNTERS: hunter = marker; break;
			}
		}
		CHECK(kinds[GLASSED_SCREEN_MARKER_YOU] == 1 && you && near(you->u, 0.5f) && near(you->v, 0.5f) &&
			near(you->facing, 1.25f), "you: %d markers", kinds[GLASSED_SCREEN_MARKER_YOU]);
		CHECK(kinds[GLASSED_SCREEN_MARKER_SQUAD] == 2 && mate_seen[0] && mate_seen[3], "%d squad members drawn",
			kinds[GLASSED_SCREEN_MARKER_SQUAD]);
		CHECK(model.fire == GLASSED_SCREEN_FIRE_RING && near(model.ring_u, 0.5f) && near(model.ring_v, 0.0f) &&
			near(model.radius, 40.0f) && near(model.target_radius, 70.0f), "the fire: %d at %f %f, %f to %f", model.fire,
			model.ring_u, model.ring_v, model.radius, model.target_radius);
		CHECK(kinds[GLASSED_SCREEN_MARKER_BEACON] == 2 && beacons[0] && beacons[1], "%d beacons",
			kinds[GLASSED_SCREEN_MARKER_BEACON]);
		CHECK(near(beacons[0]->u, 0.0f) && near(beacons[0]->v, 1.0f) && near(beacons[1]->u, 1.0f) &&
			near(beacons[1]->v, 0.0f), "the beacons' places");
		CHECK(beacons[0]->flags == (FLAG(GLASSED_SCREEN_BEACON_TAKEN_BIT) | FLAG(GLASSED_SCREEN_BEACON_SPENT_BIT)),
			"a beacon the fire took: flags %d", beacons[0]->flags);
		CHECK(beacons[1]->flags == (FLAG(GLASSED_SCREEN_BEACON_CALLED_BIT) | FLAG(GLASSED_SCREEN_BEACON_SPENT_BIT)),
			"a beacon being called at: flags %d", beacons[1]->flags);
		CHECK(gulag && near(gulag->u, 88.5f / 183.0f) && near(gulag->v, 56.25f / 156.5f) &&
			gulag->flags == FLAG(GLASSED_SCREEN_GULAG_CLOSED_BIT), "the gulag");
		CHECK(model.have_gulag, "the model of a match with a gulag says it has none");
		CHECK(model.have_squadmate && model.have_hunters, "the model says there is no squad-mate, or no Hunters");
		CHECK(pods[0] && pods[1] && pods[2], "the pods");
		CHECK(pods[0]->state == GLASSED_SCREEN_POD_WAITING && pods[0]->seconds == 10, "pod 0: %d in %d", pods[0]->state,
			pods[0]->seconds);
		CHECK(pods[1]->state == GLASSED_SCREEN_POD_FALLING, "pod 1: %d", pods[1]->state);
		CHECK(pods[2]->state == GLASSED_SCREEN_POD_LANDED, "pod 2: %d", pods[2]->state);
		CHECK(near(pods[2]->u, 100.5f / 183.0f) && near(pods[2]->v, 56.5f / 156.5f), "pod 2 at %f %f", pods[2]->u,
			pods[2]->v);
		CHECK(kinds[GLASSED_SCREEN_MARKER_HUNTERS] == 1 && hunter && hunter->index == 1, "a dead Hunter drawn");
		/* the viewer dead: no you; the beam off: no fire; the sweep done: all */
		input.viewer_living = FALSE;
		input.fire_done = TRUE;
		glassed_screen_model_make(&input, &model);
		for (index = 0; index < model.count; index++)
			CHECK(model.markers[index].kind != GLASSED_SCREEN_MARKER_YOU, "a dead viewer drawn");
		CHECK(model.fire == GLASSED_SCREEN_FIRE_ALL, "the sweep done: fire %d", model.fire);
		input.fire_running = FALSE;
		glassed_screen_model_make(&input, &model);
		CHECK(model.fire == GLASSED_SCREEN_FIRE_NONE && model.radius == 0.0f, "no beam: fire %d", model.fire);
		/* a match with no gulag: no marker of one */
		input.have_gulag = FALSE;
		glassed_screen_model_make(&input, &model);
		CHECK(!model.have_gulag, "the model of a match with no gulag says it has one");
		for (index = 0; index < model.count; index++)
			CHECK(model.markers[index].kind != GLASSED_SCREEN_MARKER_GULAG, "a gulag drawn in a match with none");
		/* a viewer with no squad-mate to call back: the called beacon alone,
		and the rest as it was */
		input.have_squadmate = input.have_hunters = FALSE;
		memset(kinds, 0, sizeof(kinds));
		glassed_screen_model_make(&input, &model);
		CHECK(!model.have_squadmate && !model.have_hunters, "the model says there is a squad-mate, or Hunters");
		for (index = 0; index < model.count; index++)
			kinds[model.markers[index].kind]++;
		CHECK(kinds[GLASSED_SCREEN_MARKER_BEACON] == 1, "%d beacons drawn for a viewer with no squad-mate",
			kinds[GLASSED_SCREEN_MARKER_BEACON]);
		for (index = 0; index < model.count; index++)
		{
			if (model.markers[index].kind == GLASSED_SCREEN_MARKER_BEACON)
				CHECK(model.markers[index].index == 1, "a quiet beacon drawn for a viewer with no squad-mate");
		}
		CHECK(kinds[GLASSED_SCREEN_MARKER_POD] == 3, "%d pods with no beacons", kinds[GLASSED_SCREEN_MARKER_POD]);
		return 0;
	}
	CASE("squadmate-had")
	{
		/* a squad-mate for a beacon to bring back: before the squads are
		drawn, for all but solos; after, for one who has a mate */
		CHECK(glassed_screen_has_squadmate(FALSE, FALSE, FALSE), "no beacons before the squads of two are drawn");
		CHECK(!glassed_screen_has_squadmate(FALSE, TRUE, FALSE), "beacons for solos before the drop");
		CHECK(glassed_screen_has_squadmate(TRUE, FALSE, TRUE), "no beacons for a player with a mate");
		CHECK(!glassed_screen_has_squadmate(TRUE, FALSE, FALSE), "beacons for the odd player out in twos");
		CHECK(!glassed_screen_has_squadmate(TRUE, TRUE, FALSE), "beacons in solos");
		return 0;
	}
	CASE("callout-host")
	{
		/* a host's clock, a tick at a time: PLAY at 300, three pods at 35, 80
		and 130 seconds; the warning five seconds before each fall, the
		fall's line on the loot's tick, once each */
		long count = host_clock(8000, 300);
		short const drops[3] = { 35, 80, 130 };
		struct pod_result results[3];
		short pod;

		pod_lines(steps, count, 300, drops, results);
		for (pod = 0; pod < 3; pod++)
		{
			struct pod_result const *result = &results[pod];

			CHECK(result->loot_tick == 300 + drops[pod] * TICKS, "pod %d: the loot's fall at %ld", pod, result->loot_tick);
			CHECK(result->fall_tick == result->loot_tick, "pod %d: the fall's line at tick %ld, the crate's fall at %ld",
				pod, result->fall_tick, result->loot_tick);
			CHECK(result->falls == 1, "pod %d: %d fall lines", pod, result->falls);
			CHECK(result->warnings == 1 &&
				result->warning_tick == result->loot_tick - GLASSED_SCREEN_POD_WARNING_SECONDS * TICKS,
				"pod %d: %d warnings, at %ld", pod, result->warnings, result->warning_tick);
		}
		return 0;
	}
	CASE("callout-client")
	{
		/* a client's clock: corrected now and then (a tick twice, two ticks
		at once), PLAY at 300; ENDGAME at 3000 (seen a tick late: its
		phase time 1 on the first tick the client sees it), which drops pod
		2 (planned at 300 + 130 s = 4200) at once, with no warning */
		long count = 0;
		long now = 0;
		short const drops[3] = { 35, 80, 130 };
		struct pod_result results[3];
		short pod;

		while (now <= 8000)
		{
			steps[count].now = now;
			steps[count].phase = now >= 3001 ? ROYALE_PHASE_ENDGAME : now >= 300 ? ROYALE_PHASE_PLAY :
				ROYALE_PHASE_INSERTION;
			steps[count].phase_time = now >= 3001 ? now - 3000 : now >= 300 ? now - 300 : now;
			count++;
			if (now % 89 == 0)
			{
				/* (the same tick again) */
				steps[count] = steps[count - 1];
				count++;
			}
			/* (a tick passed over) */
			now += now % 97 == 0 ? 2 : 1;
		}
		pod_lines(steps, count, 300, drops, results);
		for (pod = 0; pod < 3; pod++)
		{
			struct pod_result const *result = &results[pod];

			CHECK(result->loot_tick != NONE && result->fall_tick == result->loot_tick,
				"pod %d: the fall's line at tick %ld, the crate's fall at %ld", pod, result->fall_tick, result->loot_tick);
			CHECK(result->falls == 1, "pod %d: %d fall lines", pod, result->falls);
			if (pod < 2)
				CHECK(result->warnings == 1 && result->warning_tick < result->fall_tick, "pod %d: %d warnings", pod,
					result->warnings);
			else
				CHECK(result->warnings == 0 && result->fall_tick <= 3002,
					"pod 2 at ENDGAME: %d warnings, its fall's line at %ld", result->warnings, result->fall_tick);
		}
		/* a game of two or three squads: ENDGAME at PLAY's start, all three
		pods on one tick, the loot's, with no warning */
		count = host_clock(4000, 300);
		for (now = 300; now < count; now++)
			steps[now].phase = ROYALE_PHASE_ENDGAME;
		pod_lines(steps, count, 300, drops, results);
		for (pod = 0; pod < 3; pod++)
		{
			struct pod_result const *result = &results[pod];

			CHECK(result->fall_tick == 300 && result->loot_tick == 300 && result->falls == 1 && result->warnings == 0,
				"ENDGAME at PLAY's start: pod %d's line at %ld (the crate's %ld), %d warnings", pod, result->fall_tick,
				result->loot_tick, result->warnings);
		}
		return 0;
	}
	CASE("callout-early")
	{
		/* ENDGAME at second 40, the first pod warned of and down: the other two
		sent at once, with one warning between them, for the first of the two;
		none for a pod that had its own */
		struct glassed_screen_callout callout;
		long drop_ticks[3] = { 30 * TICKS, 75 * TICKS, 120 * TICKS };
		long fall_start[3], second;
		short lines[3], none = 0, early = 0;

		memset(&callout, 0, sizeof(callout));
		for (second = 0; second <= 130; second++)
		{
			boolean warned[3];
			boolean endgame = second >= 40;
			short unwarned;

			memcpy(warned, callout.warned, sizeof(warned));
			glassed_screen_callout_step(&callout, second * TICKS, endgame ? ROYALE_PHASE_ENDGAME : ROYALE_PHASE_PLAY,
				(endgame ? second - 40 : second) * TICKS, 0, drop_ticks, 3, GLASSED_SCREEN_POD_WARNING_SECONDS * TICKS,
				FALL_TICKS, fall_start, lines);
			unwarned = glassed_screen_pods_unwarned(warned, lines, 3);
			if (second == 40)
			{
				CHECK(lines[1] == GLASSED_SCREEN_POD_LINE_FALL && lines[2] == GLASSED_SCREEN_POD_LINE_FALL,
					"the pods left not sent early");
				CHECK(unwarned != NONE, "no warning for pods sent early, or not the pods left");
				CHECK(unwarned == 1, "pod %d warned of, not the first of the pods left", unwarned);
			}
			else
				CHECK(unwarned == NONE, "second %ld: pod %d warned of again", second, unwarned);
		}
		return 0;
	}
	CASE("callout-late")
	{
		/* this machine's first tick in PLAY or ENDGAME: a pod already landed
		is not called. A client that sees ENDGAME at PLAY's start a tick
		late (its first tick there 301, phase time 1): all three pods
		called on that tick, the loot's */
		long count = 0;
		long now;
		short const drops[3] = { 35, 80, 130 };
		short const late_drops[3] = { 35, 155, 160 };
		struct pod_result results[3];
		short pod;

		for (now = 0; now <= 4000; now++)
		{
			if (now == 300)
				continue;
			steps[count].now = now;
			steps[count].phase = now < 300 ? ROYALE_PHASE_INSERTION : ROYALE_PHASE_ENDGAME;
			steps[count].phase_time = now < 300 ? now : now - 300;
			count++;
		}
		pod_lines(steps, count, 300, drops, results);
		for (pod = 0; pod < 3; pod++)
		{
			struct pod_result const *result = &results[pod];

			CHECK(result->fall_tick == 301 && result->loot_tick == 301 && result->falls == 1 && result->warnings == 0,
				"ENDGAME at PLAY's start, seen a tick late: pod %d's line at %ld (the crate's %ld), %d lines", pod,
				result->fall_tick, result->loot_tick, result->falls);
		}
		/* a machine that joins late: LOBBY's clock (ticks 0 to 60) until the
		host's state comes, then PLAY's from tick 5000 (PLAY began at 300).
		Pod 0 (fell at 1350) landed long before: no line. Pod 1 (fell at
		4950) still falls: its line at once. Pod 2 (falls at 5100): its
		warning at once (inside the five seconds), its fall's line on time */
		count = 0;
		for (now = 0; now <= 60; now++, count++)
		{
			steps[count].now = now;
			steps[count].phase = ROYALE_PHASE_LOBBY;
			steps[count].phase_time = now;
		}
		for (now = 5000; now <= 9000; now++, count++)
		{
			steps[count].now = now;
			steps[count].phase = ROYALE_PHASE_PLAY;
			steps[count].phase_time = now - 300;
		}
		pod_lines(steps, count, 300, late_drops, results);
		CHECK(results[0].falls == 0 && results[0].warnings == 0,
			"a late joiner told of a pod landed before they came: %d fall lines (at %ld), %d warnings", results[0].falls,
			results[0].fall_tick, results[0].warnings);
		CHECK(results[1].falls == 1 && results[1].fall_tick == 5000 && results[1].warnings == 0,
			"a late joiner not told of a pod still falling: %d fall lines at %ld", results[1].falls, results[1].fall_tick);
		CHECK(results[2].warnings == 1 && results[2].warning_tick == 5000 && results[2].falls == 1 &&
			results[2].fall_tick == 5100, "a late joiner's next pod: %d warnings at %ld, %d fall lines at %ld",
			results[2].warnings, results[2].warning_tick, results[2].falls, results[2].fall_tick);
		return 0;
	}
	CASE("pod-falls")
	{
		/* the game's own reading of the clock and the plan
		(glassed_screen_pod_falls): before PLAY nothing; in PLAY each pod's
		drop into it; in ENDGAME its start, from the phase's ticks, for a pod
		still to fall */
		static struct royale_loot_plan plan;
		long fall_start[GLASSED_SCREEN_MAXIMUM_PODS];
		long planned[GLASSED_SCREEN_MAXIMUM_PODS];

		plan.pod_count = 3;
		plan.pods[0].drop_second = 35;
		plan.pods[1].drop_second = 80;
		plan.pods[2].drop_second = 130;
		fake_phase = ROYALE_PHASE_INSERTION;
		fake_now = 200;
		fake_phase_time = 50;
		fake_play_start = NONE;
		glassed_screen_pod_falls(&plan, fall_start, planned);
		CHECK(fall_start[0] == NONE && planned[0] == NONE && fall_start[2] == NONE, "a fall before PLAY: %ld",
			fall_start[0]);
		fake_phase = ROYALE_PHASE_PLAY;
		fake_now = 1000;
		fake_phase_time = 700;
		fake_play_start = 300;
		glassed_screen_pod_falls(&plan, fall_start, planned);
		CHECK(fall_start[0] == 300 + 35 * TICKS && planned[0] == fall_start[0], "pod 0's fall in PLAY at %ld",
			fall_start[0]);
		CHECK(fall_start[1] == 300 + 80 * TICKS && planned[1] == fall_start[1], "pod 1's fall in PLAY at %ld",
			fall_start[1]);
		CHECK(fall_start[2] == 300 + 130 * TICKS && planned[2] == fall_start[2], "pod 2's fall in PLAY at %ld",
			fall_start[2]);
		/* ENDGAME began at 3000: pods 0 and 1 had fallen by then, pod 2 falls
		at its start */
		fake_phase = ROYALE_PHASE_ENDGAME;
		fake_now = 3010;
		fake_phase_time = 10;
		glassed_screen_pod_falls(&plan, fall_start, planned);
		CHECK(fall_start[0] == 300 + 35 * TICKS && fall_start[1] == 300 + 80 * TICKS,
			"pods fallen before ENDGAME moved: %ld %ld", fall_start[0], fall_start[1]);
		CHECK(fall_start[2] == 3000 && planned[2] == 300 + 130 * TICKS,
			"the fall's start in ENDGAME at %ld (planned %ld)", fall_start[2], planned[2]);
		/* a plan of two: the third none */
		plan.pod_count = 2;
		glassed_screen_pod_falls(&plan, fall_start, planned);
		CHECK(fall_start[2] == NONE && planned[2] == NONE, "a pod past the plan's: %ld", fall_start[2]);
		return 0;
	}
	CASE("arrow")
	{
		long const warning = GLASSED_SCREEN_POD_WARNING_SECONDS * TICKS;
		long const after = GLASSED_SCREEN_POD_ARROW_AFTER_SECONDS * TICKS;

		CHECK(!glassed_screen_pod_arrow(100, NONE, NONE, warning, 180, after), "an arrow before PLAY");
		CHECK(!glassed_screen_pod_arrow(1000 - warning - 1, 1000, 1000, warning, 180, after), "an arrow before the warning");
		CHECK(glassed_screen_pod_arrow(1000 - warning, 1000, 1000, warning, 180, after), "no arrow at the warning");
		CHECK(glassed_screen_pod_arrow(1100, 1000, 1000, warning, 180, after), "no arrow as it falls");
		CHECK(glassed_screen_pod_arrow(1000 + 180 + after - 1, 1000, 1000, warning, 180, after), "no arrow after it lands");
		CHECK(!glassed_screen_pod_arrow(1000 + 180 + after, 1000, 1000, warning, 180, after), "the arrow stays on");
		/* ENDGAME's drop, before the warning would have come */
		CHECK(!glassed_screen_pod_arrow(499, 500, 1000, warning, 180, after), "an arrow before ENDGAME's drop");
		CHECK(glassed_screen_pod_arrow(500, 500, 1000, warning, 180, after), "no arrow at ENDGAME's drop");
		return 0;
	}
	CASE("prize")
	{
		/* their prize lying: one marker of it where it lies, never with a
		Hunter's; none when it does not */
		static struct glassed_screen_input input;
		static struct glassed_screen_model model;
		short index, prizes = 0, hunters = 0;

		memset(&input, 0, sizeof(input));
		memcpy(input.land_minimum, land_minimum, sizeof(input.land_minimum));
		memcpy(input.land_maximum, land_maximum, sizeof(input.land_maximum));
		input.have_hunters = TRUE;
		input.hunter_count = 2;
		input.have_prize = TRUE;
		input.prize_x = 11.0f;
		input.prize_y = -1.75f;
		glassed_screen_model_make(&input, &model);
		CHECK(model.have_prize, "the model says there is no prize");
		for (index = 0; index < model.count; index++)
		{
			hunters += model.markers[index].kind == GLASSED_SCREEN_MARKER_HUNTERS;
			if (model.markers[index].kind != GLASSED_SCREEN_MARKER_PRIZE)
				continue;
			prizes++;
			CHECK(near(model.markers[index].u, 0.5f) && near(model.markers[index].v, 0.5f), "the prize at %f %f",
				model.markers[index].u, model.markers[index].v);
		}
		CHECK(prizes == 1 && !hunters, "%d prizes and %d Hunters", prizes, hunters);
		input.have_prize = FALSE;
		glassed_screen_model_make(&input, &model);
		CHECK(!model.have_prize && !model.count, "a prize drawn with none lying");
		return 0;
	}
	CASE("call-once")
	{
		/* a four-second call: one line at tick 15, tones at 0, 36, 72 and 108 */
		static struct glassed_screen_calls calls;
		struct glassed_screen_call call = { 3, 1, 2, 1000 };
		struct glassed_screen_call_due due;
		long t, lines = 0, tones = 0, line_tick = -1;

		calls_start(&calls);
		for (t = 0; t < 120; t++)
		{
			glassed_screen_call_step(&calls, 1000 + t, TRUE, 120, &call, 1, &due);
			if (due.line_count)
				line_tick = t;
			lines += due.line_count;
			if (due.tone_count)
				CHECK(t % 36 == 0 && due.tone_beacon[0] == 1, "a tone at tick %ld", t);
			tones += due.tone_count;
		}
		CHECK(lines == 1 && line_tick == 15, "%ld lines, the last at tick %ld", lines, line_tick);
		CHECK(tones == 4, "%ld tones", tones);
		/* (held when the squad's last line was too near: passed over for
		good, though the gap runs out while it is held) */
		calls_start(&calls);
		calls.squad_line[2] = 1000 - 570;
		for (t = 0, lines = 0; t < 120; t++)
		{
			glassed_screen_call_step(&calls, 1000 + t, TRUE, 120, &call, 1, &due);
			lines += due.line_count;
		}
		CHECK(lines == 0, "a line for a call already passed over");
		return 0;
	}
	CASE("call-broken")
	{
		static struct glassed_screen_calls calls;
		struct glassed_screen_call call = { 3, 1, 2, 1000 };
		struct glassed_screen_call_due due;
		long t, tones = 0;

		calls_start(&calls);
		for (t = 0; t < 200; t++)
		{
			glassed_screen_call_step(&calls, 1000 + t, TRUE, 120, &call, t < 50 ? 1 : 0, &due);
			if (t >= 50)
				tones += due.tone_count;
		}
		CHECK(tones == 0, "%ld tones after the call broke", tones);
		return 0;
	}
	CASE("call-tapped")
	{
		static struct glassed_screen_calls calls;
		struct glassed_screen_call call = { 3, 1, 2, 0 };
		struct glassed_screen_call_due due;
		long t, lines = 0;

		/* (ten taps of ten ticks in ten seconds: no line) */
		calls_start(&calls);
		for (t = 0; t < 300; t++)
		{
			call.start = 1000 + t - t % 30;
			glassed_screen_call_step(&calls, 1000 + t, TRUE, 120, &call, t % 30 < 10 ? 1 : 0, &due);
			lines += due.line_count;
		}
		CHECK(lines == 0, "%ld lines for taps", lines);
		/* (two calls ten seconds apart: one line) */
		calls_start(&calls);
		for (t = 0; t < 420; t++)
		{
			boolean on = t < 60 || (t >= 300 && t < 360);

			call.start = t < 300 ? 1000 : 1300;
			glassed_screen_call_step(&calls, 1000 + t, TRUE, 120, &call, on, &due);
			lines += due.line_count;
		}
		CHECK(lines == 1, "%ld lines for two calls ten seconds apart", lines);
		/* (21 seconds apart: two) */
		calls_start(&calls);
		lines = 0;
		for (t = 0; t < 720; t++)
		{
			boolean on = t < 60 || (t >= 630 && t < 690);

			call.start = t < 630 ? 1000 : 1630;
			glassed_screen_call_step(&calls, 1000 + t, TRUE, 120, &call, on, &due);
			lines += due.line_count;
		}
		CHECK(lines == 2, "%ld lines for two calls 21 seconds apart", lines);
		return 0;
	}
	CASE("call-moved")
	{
		/* two calls, the first ends, the second moves up the list: no second
		line */
		static struct glassed_screen_calls calls;
		struct glassed_screen_call both[2] = { { 3, 1, 2, 1000 }, { 5, 2, 4, 1000 } };
		struct glassed_screen_call_due due;
		long t, lines = 0;

		calls_start(&calls);
		both[0].start = 1030;
		for (t = 0; t < 80; t++)
		{
			/* (the second alone, then the first listed before it for five
			ticks, then the second alone, moved up) */
			boolean first = t >= 30 && t < 35;

			if (t == 29)
				calls.squad_line[4] = NONE;
			glassed_screen_call_step(&calls, 1000 + t, TRUE, 120, first ? both : &both[1], first ? 2 : 1, &due);
			lines += due.line_count;
		}
		CHECK(lines == 1, "%ld lines after the second moved up", lines);
		return 0;
	}
	CASE("call-late")
	{
		static struct glassed_screen_calls calls;
		struct glassed_screen_call call = { 3, 1, 2, 980 };
		struct glassed_screen_call_due due;
		long t, lines = 0, tones = 0;

		glassed_screen_calls_reset(&calls);
		/* (not yet in PLAY, then held at the first tick there) */
		glassed_screen_call_step(&calls, 990, FALSE, 120, &call, 1, &due);
		for (t = 0; t < 60; t++)
		{
			glassed_screen_call_step(&calls, 1000 + t, TRUE, 120, &call, 1, &due);
			lines += due.line_count;
			tones += due.tone_count;
		}
		CHECK(lines == 0 && tones == 0, "a late joiner told: %ld lines, %ld tones", lines, tones);
		/* (the next call has both) */
		call.start = 1100;
		for (t = 0; t < 40; t++)
		{
			glassed_screen_call_step(&calls, 1100 + t, TRUE, 120, &call, 1, &due);
			lines += due.line_count;
			tones += due.tone_count;
		}
		CHECK(lines == 1 && tones == 2, "the next call: %ld lines, %ld tones", lines, tones);
		return 0;
	}
	CASE("call-stale")
	{
		/* the state stops coming: no tone past the slack */
		static struct glassed_screen_calls calls;
		struct glassed_screen_call call = { 3, 1, 2, 1000 };
		struct glassed_screen_call_due due;
		long t, last = -1;

		calls_start(&calls);
		for (t = 0; t < 600; t++)
		{
			glassed_screen_call_step(&calls, 1000 + t, TRUE, 120, &call, 1, &due);
			if (due.tone_count)
				last = t;
		}
		CHECK(last == 144, "the last tone at tick %ld", last);
		return 0;
	}
	CASE("call-two")
	{
		/* two squads at one beacon: one run of tones, two lines */
		static struct glassed_screen_calls calls;
		struct glassed_screen_call both[2] = { { 3, 1, 2, 1000 }, { 5, 1, 4, 1000 } };
		struct glassed_screen_call_due due;
		long t, lines = 0, tones = 0;

		calls_start(&calls);
		for (t = 0; t < 72; t++)
		{
			glassed_screen_call_step(&calls, 1000 + t, TRUE, 120, both, 2, &due);
			lines += due.line_count;
			tones += due.tone_count;
		}
		CHECK(lines == 2 && tones == 2, "%ld lines and %ld tones", lines, tones);
		return 0;
	}
	CASE("call-told")
	{
		short state;

		for (state = ROYALE_PLAYER_NONE; state <= ROYALE_PLAYER_ELIMINATED; state++)
		{
			boolean told = state == ROYALE_PLAYER_ALIVE || state == ROYALE_PLAYER_DOWNED ||
				state == ROYALE_PLAYER_IN_PELICAN || state == ROYALE_PLAYER_FALLING;

			CHECK(glassed_screen_call_told(state, 1, 2) == told, "state %d told %d", state, !told);
			CHECK(!glassed_screen_call_told(state, 2, 2), "the caller's own squad told in state %d", state);
		}
		return 0;
	}
	CASE("told")
	{
		CHECK(glassed_screen_pod_told(ROYALE_PLAYER_ALIVE), "an ALIVE player not told");
		CHECK(glassed_screen_pod_told(ROYALE_PLAYER_DOWNED), "a DOWNED player not told");
		CHECK(glassed_screen_pod_told(ROYALE_PLAYER_IN_PELICAN), "a player riding back not told");
		CHECK(glassed_screen_pod_told(ROYALE_PLAYER_FALLING), "a FALLING player not told");
		CHECK(!glassed_screen_pod_told(ROYALE_PLAYER_GULAG), "a gulag fighter told");
		CHECK(!glassed_screen_pod_told(ROYALE_PLAYER_SPECTATING), "a spectator told");
		CHECK(!glassed_screen_pod_told(ROYALE_PLAYER_ELIMINATED), "an eliminated player told");
		CHECK(!glassed_screen_pod_told(ROYALE_PLAYER_NONE), "one out of the game told");
		return 0;
	}
	CASE("words")
	{
		/* the warning's words whatever the distance; the fall's: overhead
		under 5 m, not rounded (4.7 m is overhead), else the distance */
		CHECK(glassed_screen_pod_word(GLASSED_SCREEN_POD_LINE_WARNING, 2.0f) == 0, "the warning's words");
		CHECK(glassed_screen_pod_word(GLASSED_SCREEN_POD_LINE_WARNING, 300.0f) == 0, "the warning's words far off");
		CHECK(glassed_screen_pod_word(GLASSED_SCREEN_POD_LINE_FALL, 0.0f) == 2, "a pod right over you not overhead");
		CHECK(glassed_screen_pod_word(GLASSED_SCREEN_POD_LINE_FALL, 4.4f) == 2, "4.4 m not overhead");
		CHECK(glassed_screen_pod_word(GLASSED_SCREEN_POD_LINE_FALL, 4.7f) == 2, "4.7 m not overhead");
		CHECK(glassed_screen_pod_word(GLASSED_SCREEN_POD_LINE_FALL, 4.99f) == 2, "4.99 m not overhead");
		CHECK(glassed_screen_pod_word(GLASSED_SCREEN_POD_LINE_FALL, 5.0f) == 1, "5 m overhead");
		CHECK(glassed_screen_pod_word(GLASSED_SCREEN_POD_LINE_FALL, 120.0f) == 1, "120 m overhead");
		return 0;
	}
	CASE("way")
	{
		static struct { real dx, dy; short way; } const ways[] =
		{
			{ 10.0f, 0.0f, 0 }, { 10.0f, 10.0f, 1 }, { 0.0f, 10.0f, 2 }, { -10.0f, 10.0f, 3 }, { -10.0f, 0.0f, 4 },
			{ -10.0f, -10.0f, 5 }, { 0.0f, -10.0f, 6 }, { 10.0f, -10.0f, 7 },
			/* (either side of 22.5 degrees, and of the west's wrap) */
			{ 10.0f, 4.0f, 0 }, { 10.0f, 4.3f, 1 }, { -10.0f, -0.1f, 4 }, { -10.0f, 0.1f, 4 }, { 10.0f, -4.0f, 0 },
			{ 10.0f, -4.3f, 7 }
		};
		short index;

		for (index = 0; index < (short)NUMBEROF(ways); index++)
		{
			short way = glassed_screen_way(ways[index].dx, ways[index].dy);

			CHECK(way == ways[index].way, "%.1f %.1f is way %d, not %d", ways[index].dx, ways[index].dy, way,
				ways[index].way);
		}
		return 0;
	}
	CASE("tags")
	{
		struct royale_rules rules;
		long members[4];
		long others[4];
		short count;
		long slot;
		long other;

		/* squads of two (two players alone, a pair and a single): the tags
		are the one squadmate Royale's rules give */
		memset(&rules, 0xFF, sizeof(rules));
		for (slot = 0; slot < 15; slot++)
			rules.slots[slot].squad = (unsigned char)(slot / 2);
		for (slot = 0; slot < 15; slot++)
		{
			short member_count = 0;

			for (other = 0; other < ROYALE_RULES_MAXIMUM_SLOTS; other++)
			{
				if (rules.slots[other].squad == rules.slots[slot].squad)
					members[member_count++] = other;
			}
			count = glassed_screen_tag_slots(slot, members, member_count, others);
			if (royale_rules_squadmate(&rules, slot) == NONE)
				CHECK(count == 0, "slot %ld (alone) tags %d", slot, count);
			else
				CHECK(count == 1 && others[0] == royale_rules_squadmate(&rules, slot),
					"slot %ld tags %d players, the first %ld; Royale's squadmate %ld", slot, count, count ? others[0] : NONE,
					royale_rules_squadmate(&rules, slot));
		}
		/* a squad of four: the three others, never the viewer */
		members[0] = 4; members[1] = 5; members[2] = 9; members[3] = 12;
		for (slot = 0; slot < 4; slot++)
		{
			short index;

			count = glassed_screen_tag_slots(members[slot], members, 4, others);
			CHECK(count == 3, "a squad of four: %d tags for %ld", count, members[slot]);
			for (index = 0; index < count; index++)
				CHECK(others[index] != members[slot], "the viewer %ld tagged", members[slot]);
		}
		return 0;
	}
	CASE("squad-others")
	{
		/* the HUD's tags in Glassed (glassed_screen_squad_others, from the
		game's seats): every member but the viewer, in seat order */
		long others[4];
		short count;
		short index;

		fake_game(TRUE, TRUE, FALSE);
		count = glassed_screen_squad_others(player(4), others, 4);
		CHECK(count == 1 && others[0] == player(5), "a squad of two: %d tags, the first %lx", count,
			count ? others[0] : NONE);
		count = glassed_screen_squad_others(player(5), others, 4);
		CHECK(count == 1 && others[0] == player(4), "a squad of two (the other way): %d tags", count);
		/* a squad of four: players 6, 7, 10 and 11 */
		fake_seats[3][2] = player(10);
		fake_seats[3][3] = player(11);
		fake_squad[10] = fake_squad[11] = 3;
		count = glassed_screen_squad_others(player(7), others, 4);
		CHECK(count == 3 && others[0] == player(6) && others[1] == player(10) && others[2] == player(11),
			"a squad of four: %d tags", count);
		for (index = 0; index < count; index++)
			CHECK(others[index] != player(7), "the viewer tagged");
		CHECK(glassed_screen_squad_others(player(7), others, 2) == 2, "more tags than there is room for");
		/* a hole at seat 1 (player 7 gone): the seats after it still tagged */
		fake_seats[3][1] = NONE;
		count = glassed_screen_squad_others(player(6), others, 4);
		CHECK(count == 2 && others[0] == player(10) && others[1] == player(11),
			"a squad of four with a hole at seat 1: %d tags", count);
		count = glassed_screen_squad_others(player(11), others, 4);
		CHECK(count == 2 && others[0] == player(6) && others[1] == player(10),
			"a squad of four with a hole at seat 1 (from the last seat): %d tags", count);
		/* Royale's HUD tags royale_squadmate_of's mate, not these */
		fake_game(FALSE, TRUE, FALSE);
		CHECK(glassed_screen_squad_others(player(4), others, 4) == 0, "Royale tagged by Glassed's rule");
		return 0;
	}
	CASE("squad-shown")
	{
		/* the squad's tags and map markers (glassed_screen_squad_shown) for
		a viewer in the fight or watching; never one in the gulag, out or
		not in the game, as a late joiner in a leaver's slot (that squad's,
		out) */
		static struct { short state; boolean shown; char const *name; } const states[] =
		{
			{ ROYALE_PLAYER_IN_PELICAN, TRUE, "riding" }, { ROYALE_PLAYER_FALLING, TRUE, "falling" },
			{ ROYALE_PLAYER_ALIVE, TRUE, "alive" }, { ROYALE_PLAYER_DOWNED, TRUE, "downed" },
			{ ROYALE_PLAYER_SPECTATING, TRUE, "watching" }, { ROYALE_PLAYER_GULAG, FALSE, "in the gulag" },
			{ ROYALE_PLAYER_ELIMINATED, FALSE, "out (a late joiner in a leaver's slot)" },
			{ ROYALE_PLAYER_NONE, FALSE, "not in the game" }
		};
		long others[4];
		short index;

		for (index = 0; index < (short)NUMBEROF(states); index++)
		{
			fake_game(TRUE, TRUE, FALSE);
			fake_state[4] = states[index].state;
			CHECK((glassed_screen_squad_others(player(4), others, 4) == 1) == states[index].shown,
				"a viewer %s %s the squad's tags", states[index].name, states[index].shown ? "not shown" : "shown");
			CHECK(glassed_screen_squad_shown(states[index].state) == states[index].shown,
				"a viewer %s %s the squad on the map", states[index].name, states[index].shown ? "not shown" : "shown");
		}
		return 0;
	}
	CASE("squadmate")
	{
		/* a ping's object is a squadmate's (glassed_screen_ping_squadmate):
		squads of two, players 0 and 1, 2 and 3, each player's team their
		own as Glassed's; units 1, 2, 3 the bipeds of players 0, 1, 2 */
		fake_game(TRUE, TRUE, FALSE);
		fake_object(1, _object_type_biped, 0, player(0), NONE, NONE);
		fake_object(2, _object_type_biped, 1, player(1), NONE, NONE);
		fake_object(3, _object_type_biped, 2, player(2), NONE, NONE);
		/* vehicles: the mate drives 4; on 5 another squad drives, the mate
		guns; on 6 the mate drives, another squad guns; 7 empty */
		fake_object(4, _object_type_vehicle, NONE, NONE, 2, NONE);
		fake_object(5, _object_type_vehicle, NONE, NONE, 3, 2);
		fake_object(6, _object_type_vehicle, NONE, NONE, 2, 3);
		fake_object(7, _object_type_vehicle, NONE, NONE, NONE, NONE);
		CHECK(glassed_screen_ping_squadmate(player(0), 2), "a squadmate's unit not taken for one");
		CHECK(!glassed_screen_ping_squadmate(player(0), 3), "another squad's unit taken for a squadmate's");
		CHECK(glassed_screen_ping_squadmate(player(0), 4), "a vehicle a squadmate drives not a squadmate's");
		CHECK(glassed_screen_ping_squadmate(player(0), 5), "a vehicle a squadmate guns not a squadmate's");
		CHECK(!glassed_screen_ping_squadmate(player(0), 6), "a vehicle another squad guns taken for a squadmate's");
		CHECK(!glassed_screen_ping_squadmate(player(0), 7), "an empty vehicle taken for a squadmate's");
		CHECK(!glassed_screen_ping_squadmate(player(0), NONE), "no object taken for a squadmate's");
		/* Royale: none (its squads are not Glassed's) */
		fake_game(FALSE, TRUE, FALSE);
		fake_object(2, _object_type_biped, 1, player(1), NONE, NONE);
		CHECK(!glassed_screen_ping_squadmate(player(0), 2), "a Royale squadmate taken by Glassed's rule");
		return 0;
	}
	CASE("enemy")
	{
		/* a ping's object an enemy to the viewer (network_markers.c's
		markers_object_enemy): the world of "squadmate", the viewer player 0
		on unit 1 */
		boolean enemy;
		boolean enemy_player;

		fake_game(TRUE, TRUE, FALSE);
		player_datum(0)->unit_index = 1;
		fake_object(1, _object_type_biped, 0, player(0), NONE, NONE);
		fake_object(2, _object_type_biped, 1, player(1), NONE, NONE);
		fake_object(3, _object_type_biped, 2, player(2), NONE, NONE);
		fake_object(4, _object_type_vehicle, NONE, NONE, 2, NONE);
		fake_object(6, _object_type_vehicle, NONE, NONE, 2, 3);
		/* (riding: the mate in 4; the mate and the other squad's player in 6) */
		fake_objects[4].object.first_child_object_index = 2;
		fake_objects[6].object.first_child_object_index = 2;
		fake_objects[2].object.next_object_index = NONE;
		enemy = markers_object_enemy(player_datum(0), 2, &enemy_player);
		CHECK(!enemy && !enemy_player, "a squadmate on foot an enemy (%d, a player %d)", enemy, enemy_player);
		enemy = markers_object_enemy(player_datum(0), 3, &enemy_player);
		CHECK(enemy && enemy_player, "another squad's player not an enemy (%d, a player %d)", enemy, enemy_player);
		enemy = markers_object_enemy(player_datum(0), 4, &enemy_player);
		CHECK(!enemy, "a vehicle a squadmate drives an enemy");
		CHECK(!enemy_player, "a squadmate riding taken for an enemy player");
		fake_objects[2].object.next_object_index = 3;
		enemy = markers_object_enemy(player_datum(0), 6, &enemy_player);
		CHECK(enemy && enemy_player, "a vehicle another squad guns, with them in it, not an enemy's (%d, a player %d)",
			enemy, enemy_player);
		/* Royale's: the teams' rule alone, as before */
		fake_game(FALSE, TRUE, FALSE);
		player_datum(0)->unit_index = 1;
		fake_object(1, _object_type_biped, 0, player(0), NONE, NONE);
		fake_object(2, _object_type_biped, 1, player(1), NONE, NONE);
		enemy = markers_object_enemy(player_datum(0), 2, &enemy_player);
		CHECK(enemy && enemy_player, "Royale's teams' rule changed (%d, a player %d)", enemy, enemy_player);
		return 0;
	}
	CASE("pings-gate")
	{
		/* a game without teams has none, but a Glassed game's */
		fake_game(TRUE, TRUE, FALSE);
		CHECK(markers_available(), "pings refused in a Glassed game");
		fake_game(FALSE, TRUE, FALSE);
		CHECK(!markers_available(), "pings let through in Royale");
		fake_game(FALSE, FALSE, FALSE);
		CHECK(!markers_available(), "pings let through in a game without teams");
		fake_game(TRUE, FALSE, FALSE);
		CHECK(!markers_available(), "pings let through with Glassed set but no Royale game");
		fake_game(FALSE, FALSE, TRUE);
		CHECK(markers_available(), "pings refused in a game with teams");
		fake_game(TRUE, TRUE, FALSE);
		fake_connection = _game_connection_network_client;
		markers_globals.config_known = TRUE;
		markers_globals.config_flags = (unsigned char)FLAG(_marker_config_on_bit);
		CHECK(markers_available(), "a Glassed client refuses pings");
		/* the D-pad's pings (network_markers_pad_open): a Glassed player on
		the island or riding to it pings; a gulag fighter, a spectator, one
		out and one not in the game keep the D-pad's strafe */
		{
			static struct { short state; boolean pings; char const *name; } const states[] =
			{
				{ ROYALE_PLAYER_IN_PELICAN, TRUE, "riding" }, { ROYALE_PLAYER_FALLING, TRUE, "falling" },
				{ ROYALE_PLAYER_ALIVE, TRUE, "alive" }, { ROYALE_PLAYER_DOWNED, TRUE, "downed" },
				{ ROYALE_PLAYER_GULAG, FALSE, "gulag fighter" }, { ROYALE_PLAYER_SPECTATING, FALSE, "spectator" },
				{ ROYALE_PLAYER_ELIMINATED, FALSE, "player out" },
				{ ROYALE_PLAYER_NONE, FALSE, "player not in the game" }
			};
			short index;

			for (index = 0; index < (short)NUMBEROF(states); index++)
			{
				fake_game(TRUE, TRUE, FALSE);
				fake_state[0] = states[index].state;
				CHECK((network_markers_pad_open(0) != 0) == states[index].pings && network_markers_pad_open(1),
					"a Glassed %s's D-pad %s", states[index].name, states[index].pings ? "not pinging" : "taken for pings");
				CHECK(glassed_screen_ping_refused(player(0)) != states[index].pings, "a Glassed %s's pings %s",
					states[index].name, states[index].pings ? "refused" : "let through");
			}
			/* a team game's players are never refused by Glassed's rule */
			fake_game(FALSE, FALSE, TRUE);
			fake_state[0] = ROYALE_PLAYER_GULAG;
			CHECK(network_markers_pad_open(0) && !glassed_screen_ping_refused(player(0)),
				"a team game's player refused by Glassed's rule");
		}
		return 0;
	}
	CASE("pings-host")
	{
		/* the host's refusal (markers_host_refusal), whatever a changed
		build sends: a Glassed player not in the fight is refused; one in
		it is let through; a team game's players never by Glassed's rule */
		static struct { short state; boolean refused; char const *name; } const states[] =
		{
			{ ROYALE_PLAYER_IN_PELICAN, FALSE, "rider" }, { ROYALE_PLAYER_FALLING, FALSE, "faller" },
			{ ROYALE_PLAYER_ALIVE, FALSE, "living player" }, { ROYALE_PLAYER_DOWNED, FALSE, "downed player" },
			{ ROYALE_PLAYER_GULAG, TRUE, "gulag fighter" }, { ROYALE_PLAYER_SPECTATING, TRUE, "spectator" },
			{ ROYALE_PLAYER_ELIMINATED, TRUE, "player out" }, { ROYALE_PLAYER_NONE, TRUE, "player not in the game" }
		};
		real_point3d point = { 1.0f, 2.0f, 3.0f };
		char const *refusal;
		short index;

		for (index = 0; index < (short)NUMBEROF(states); index++)
		{
			fake_game(TRUE, TRUE, FALSE);
			fake_state[0] = states[index].state;
			refusal = markers_host_refusal(0, player_datum(0), _marker_kind_point, &point);
			CHECK(states[index].refused ? refusal && !strcmp(refusal, "not playing on the island") : !refusal,
				"the host %s a Glassed %s's ping", states[index].refused ? "takes" : "refuses", states[index].name);
		}
		fake_game(FALSE, FALSE, TRUE);
		fake_state[0] = ROYALE_PLAYER_ELIMINATED;
		CHECK(!markers_host_refusal(0, player_datum(0), _marker_kind_point, &point),
			"the host refuses a team game's player by Glassed's rule");
		/* the checks around it still hold */
		fake_game(TRUE, TRUE, FALSE);
		fake_mute = 5;
		refusal = markers_host_refusal(0, player_datum(0), _marker_kind_point, &point);
		CHECK(refusal && !strcmp(refusal, "muted by the host"), "a muted player's ping taken");
		fake_game(TRUE, TRUE, FALSE);
		player_datum(0)->quit_out_of_game = TRUE;
		refusal = markers_host_refusal(0, player_datum(0), _marker_kind_point, &point);
		CHECK(refusal && !strcmp(refusal, "not a ping of the game"), "a ping from a player who quit taken");
		return 0;
	}
	CASE("pings-sees")
	{
		/* squads of two: slots 0 and 1, 2 and 3 */
		fake_game(TRUE, TRUE, FALSE);
		CHECK(markers_sees(player_datum(0), player_datum(0)), "a pinger does not see their own");
		CHECK(markers_sees(player_datum(0), player_datum(1)), "a squadmate does not see the ping");
		CHECK(markers_sees(player_datum(1), player_datum(0)), "a squadmate does not see the ping (the other way)");
		CHECK(!markers_sees(player_datum(0), player_datum(2)), "another squad sees the ping");
		CHECK(!markers_sees(player_datum(3), player_datum(1)), "another squad sees the ping (the other way)");
		fake_state[1] = ROYALE_PLAYER_GULAG;
		CHECK(!markers_sees(player_datum(0), player_datum(1)), "a gulag fighter sees their squad's ping");
		CHECK(!markers_sees(player_datum(1), player_datum(0)), "a gulag fighter's ping seen");
		CHECK(markers_sees(player_datum(1), player_datum(1)), "a gulag fighter does not see their own");
		/* (the same through the game's own call) */
		fake_state[1] = ROYALE_PLAYER_ALIVE;
		CHECK(glassed_screen_ping_sees(player(0), player(1)) && !glassed_screen_ping_sees(player(0), player(2)),
			"glassed_screen_ping_sees");
		/* Royale (no teams): nobody else, as before */
		fake_game(FALSE, TRUE, FALSE);
		CHECK(!markers_sees(player_datum(0), player_datum(1)), "a Royale squadmate sees a ping");
		/* a game with teams: the team, as before */
		fake_game(FALSE, FALSE, TRUE);
		player_datum(2)->team_index = 0;
		CHECK(markers_sees(player_datum(0), player_datum(2)) && !markers_sees(player_datum(0), player_datum(1)),
			"a team game's pings not by team");
		return 0;
	}
	CASE("pings-late")
	{
		/* a player who joined late in a leaver's slot (its squad kept, its
		state ELIMINATED): never shown that squad's pings (nor sent them:
		pings-sent); a mate in the fight is, in each of its states. Squads
		of two: 2 and 3 */
		static struct { short state; boolean sees; char const *name; } const states[] =
		{
			{ ROYALE_PLAYER_ELIMINATED, FALSE, "a late joiner in a leaver's slot (out)" },
			{ ROYALE_PLAYER_SPECTATING, FALSE, "a spectating mate" },
			{ ROYALE_PLAYER_GULAG, FALSE, "a mate in the gulag" },
			{ ROYALE_PLAYER_NONE, FALSE, "a mate not in the game" },
			{ ROYALE_PLAYER_IN_PELICAN, TRUE, "a mate riding in" },
			{ ROYALE_PLAYER_FALLING, TRUE, "a falling mate" },
			{ ROYALE_PLAYER_ALIVE, TRUE, "a living mate" },
			{ ROYALE_PLAYER_DOWNED, TRUE, "a downed mate" }
		};
		short index;

		for (index = 0; index < (short)NUMBEROF(states); index++)
		{
			fake_game(TRUE, TRUE, FALSE);
			fake_state[2] = states[index].state;
			CHECK(markers_sees(player_datum(3), player_datum(2)) == states[index].sees, "%s %s the squad's ping",
				states[index].name, states[index].sees ? "does not see" : "sees");
			CHECK(markers_sees(player_datum(3), player_datum(3)), "the pinger does not see their own");
		}
		/* and the pinger out of the fight: their last ping shown to no mate */
		fake_game(TRUE, TRUE, FALSE);
		fake_state[3] = ROYALE_PLAYER_ELIMINATED;
		CHECK(!markers_sees(player_datum(3), player_datum(2)), "an out pinger's ping seen by a mate");
		/* a team game's: by team, whatever the states */
		fake_game(FALSE, FALSE, TRUE);
		fake_state[2] = ROYALE_PLAYER_ELIMINATED;
		player_datum(2)->team_index = 3;
		CHECK(markers_sees(player_datum(3), player_datum(2)), "a team game's pings changed by Glassed's rule");
		return 0;
	}
	CASE("pings-sent")
	{
		/* whose machines the host sends a ping to (markers_host_send): a
		squad-mate's in the fight, and one's who may come back to it while the
		ping is up (watching, for a call at a beacon; in the gulag, for a
		win); never one's out for good, nor another squad's. Squads of two: 2
		and 3, 4 and 5 */
		static struct { short state; boolean sent; char const *name; } const states[] =
		{
			{ ROYALE_PLAYER_IN_PELICAN, TRUE, "riding in" }, { ROYALE_PLAYER_FALLING, TRUE, "falling" },
			{ ROYALE_PLAYER_ALIVE, TRUE, "alive" }, { ROYALE_PLAYER_DOWNED, TRUE, "downed" },
			{ ROYALE_PLAYER_SPECTATING, TRUE, "watching" }, { ROYALE_PLAYER_GULAG, TRUE, "in the gulag" },
			{ ROYALE_PLAYER_ELIMINATED, FALSE, "out (a late joiner in a leaver's slot)" },
			{ ROYALE_PLAYER_NONE, FALSE, "not in the game" }
		};
		short index;
		short others;

		for (index = 0; index < (short)NUMBEROF(states); index++)
		{
			fake_game(TRUE, TRUE, FALSE);
			fake_state[3] = states[index].state;
			others = fake_send(2, _marker_kind_point);
			CHECK(fake_sent[3] == states[index].sent, "a ping %s a mate %s", states[index].sent ? "not sent to" : "sent to",
				states[index].name);
			CHECK(others == states[index].sent, "a ping sent to %d machines, the mate %s", others, states[index].name);
			CHECK(fake_sent[2] == 1, "the pinger not sent their own");
		}
		/* called back while it is up: hidden as they watch, shown as they
		ride in, their machine having it */
		fake_game(TRUE, TRUE, FALSE);
		fake_state[3] = ROYALE_PLAYER_SPECTATING;
		fake_send(2, _marker_kind_point);
		CHECK(fake_sent[3] == 1 && !markers_sees(player_datum(2), player_datum(3)), "a mate watching shown the ping");
		fake_state[3] = ROYALE_PLAYER_IN_PELICAN;
		CHECK(markers_sees(player_datum(2), player_datum(3)), "a mate called back not shown the ping");
		/* its taking away and a claim go the same way */
		fake_state[3] = ROYALE_PLAYER_SPECTATING;
		fake_send(2, _marker_kind_clear);
		CHECK(fake_sent[3] == 1 && fake_sent_kind[3] == _marker_kind_clear, "a ping taken away left with a mate watching");
		fake_send(2, _marker_kind_claim);
		CHECK(fake_sent[3] == 1 && fake_sent_kind[3] == _marker_kind_claim, "a claim not sent to a mate watching");
		/* a mate who quit: none */
		player_datum(3)->quit_out_of_game = TRUE;
		CHECK(!fake_send(2, _marker_kind_point), "a ping sent to a mate who quit");
		/* the host's settings: every OpenH1 machine, and no other */
		fake_game(TRUE, TRUE, FALSE);
		CHECK(fake_send(NONE, _marker_kind_config) == 6 && !fake_sent[7], "the settings not sent to the six OpenH1 machines");
		/* a mate on an OpenCE build: none */
		CHECK(!fake_send(6, _marker_kind_point), "a ping sent to an OpenCE machine");
		/* Royale, and a game without teams: nobody else, as before */
		fake_game(FALSE, TRUE, FALSE);
		fake_state[3] = ROYALE_PLAYER_SPECTATING;
		CHECK(!fake_send(2, _marker_kind_point), "a ping sent to a Royale squad-mate");
		fake_game(FALSE, FALSE, FALSE);
		CHECK(!fake_send(2, _marker_kind_point), "a ping sent in a game without teams");
		/* a game with teams: the team's alone, whatever the states */
		fake_game(FALSE, FALSE, TRUE);
		player_datum(5)->team_index = 2;
		fake_state[5] = ROYALE_PLAYER_ELIMINATED;
		CHECK(fake_send(2, _marker_kind_point) == 1 && fake_sent[5] == 1, "a team game's pings not sent by team");
		fake_game(TRUE, TRUE, TRUE);
		CHECK(!fake_send(2, _marker_kind_point), "a team game's ping sent by Glassed's squads");
		/* co-op: everyone */
		fake_game(FALSE, FALSE, FALSE);
		fake_engine = FALSE;
		CHECK(fake_send(2, _marker_kind_point) == 5, "co-op's pings not sent to everyone");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
