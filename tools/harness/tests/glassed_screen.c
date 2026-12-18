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
#define SHORT_BITS 16
#define DATUM_INDEX_NEW(absolute_index, salt) ((absolute_index) | ((salt) << SHORT_BITS))

/* the fake world of the pings: the game, its connection and its players */
enum { _game_connection_local = 0, _game_connection_network_client, _game_connection_network_server };
enum { _marker_config_on_bit = 0 };
struct player_datum { short identifier; short team_index; };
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

#include "generated.inc"

#define TICKS 30
static real const land_minimum[2] = { -80.5f, -80.0f };
static real const land_maximum[2] = { 102.5f, 76.5f };

static boolean near(real a, real b)
{
	return fabsf(a - b) < 1.0e-5f;
}

/* the loot's crate: the first tick its fall starts (royale_loot.c's
royale_loot_pods_tick: waits while now < fall_start) */
struct clock_step { long now; short phase_endgame; long phase_time; };

/* a pod's lines over a clock: the first tick of each, how many of each;
and the loot's first falling tick over the same clock */
static void pod_lines(struct clock_step const *steps, long count, long play_start, long drop_ticks, long *warning_tick,
	long *fall_tick, short *warnings, short *falls, long *loot_tick)
{
	boolean warned = FALSE, called = FALSE, loot_fallen = FALSE;
	long step;

	*warning_tick = *fall_tick = *loot_tick = NONE;
	*warnings = *falls = 0;
	for (step = 0; step < count; step++)
	{
		long now = steps[step].now;
		boolean playing = now >= play_start;
		long endgame_start = steps[step].phase_endgame ? now - steps[step].phase_time : NONE;
		long fall_start = playing ? royale_loot_pod_fall_start(play_start, endgame_start, drop_ticks) : NONE;
		long planned = playing ? play_start + drop_ticks : NONE;
		short line = glassed_screen_pod_line(now, fall_start, planned, GLASSED_SCREEN_POD_WARNING_SECONDS * TICKS,
			warned, called);

		if (!loot_fallen && fall_start != NONE && now >= fall_start)
		{
			loot_fallen = TRUE;
			*loot_tick = now;
		}
		if (line == GLASSED_SCREEN_POD_LINE_WARNING)
		{
			warned = TRUE;
			(*warnings)++;
			if (*warning_tick == NONE)
				*warning_tick = now;
		}
		else if (line == GLASSED_SCREEN_POD_LINE_FALL)
		{
			warned = called = TRUE;
			(*falls)++;
			if (*fall_tick == NONE)
				*fall_tick = now;
		}
	}
}

static struct clock_step steps[20000];

static long host_clock(long last)
{
	long count = 0;
	long now;

	for (now = 0; now <= last; now++, count++)
	{
		steps[count].now = now;
		steps[count].phase_endgame = 0;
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
	for (slot = 0; slot < 16; slot++)
	{
		player_datum(slot)->identifier = (short)(0x1234 + slot);
		player_datum(slot)->team_index = (short)slot;
		fake_squad[slot] = (short)(slot / 2);
		fake_state[slot] = ROYALE_PLAYER_ALIVE;
	}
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
		return 0;
	}
	CASE("callout-host")
	{
		/* a host's clock, a tick at a time: PLAY at 300, three pods at 35, 80
		and 130 seconds; the warning five seconds before each fall, the
		fall's line on the loot's tick, once each */
		long count = host_clock(8000);
		short const drops[3] = { 35, 80, 130 };
		short pod;

		for (pod = 0; pod < 3; pod++)
		{
			long warning_tick, fall_tick, loot_tick;
			short warnings, falls;

			pod_lines(steps, count, 300, drops[pod] * TICKS, &warning_tick, &fall_tick, &warnings, &falls, &loot_tick);
			CHECK(loot_tick == 300 + drops[pod] * TICKS, "pod %d: the loot's fall at %ld", pod, loot_tick);
			CHECK(fall_tick == loot_tick, "pod %d: the fall's line at tick %ld, the crate's fall at %ld", pod, fall_tick,
				loot_tick);
			CHECK(falls == 1, "pod %d: %d fall lines", pod, falls);
			CHECK(warnings == 1 && warning_tick == loot_tick - GLASSED_SCREEN_POD_WARNING_SECONDS * TICKS,
				"pod %d: %d warnings, at %ld", pod, warnings, warning_tick);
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
		short pod;

		while (now <= 8000)
		{
			steps[count].now = now;
			steps[count].phase_endgame = now >= 3001;
			steps[count].phase_time = now - 3000;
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
		for (pod = 0; pod < 3; pod++)
		{
			long warning_tick, fall_tick, loot_tick;
			short warnings, falls;

			pod_lines(steps, count, 300, drops[pod] * TICKS, &warning_tick, &fall_tick, &warnings, &falls, &loot_tick);
			CHECK(loot_tick != NONE && fall_tick == loot_tick, "pod %d: the fall's line at tick %ld, the crate's fall at %ld",
				pod, fall_tick, loot_tick);
			CHECK(falls == 1, "pod %d: %d fall lines", pod, falls);
			if (pod < 2)
				CHECK(warnings == 1 && warning_tick < fall_tick, "pod %d: %d warnings", pod, warnings);
			else
				CHECK(warnings == 0 && fall_tick <= 3002, "pod 2 at ENDGAME: %d warnings, its fall's line at %ld",
					warnings, fall_tick);
		}
		/* a game of two or three squads: ENDGAME at PLAY's start, all three
		pods on one tick, the loot's, with no warning */
		count = host_clock(4000);
		for (now = 0; now < count; now++)
		{
			steps[now].phase_endgame = steps[now].now >= 300;
			steps[now].phase_time = steps[now].now - 300;
		}
		for (pod = 0; pod < 3; pod++)
		{
			long warning_tick, fall_tick, loot_tick;
			short warnings, falls;

			pod_lines(steps, count, 300, drops[pod] * TICKS, &warning_tick, &fall_tick, &warnings, &falls, &loot_tick);
			CHECK(fall_tick == 300 && loot_tick == 300 && falls == 1 && warnings == 0,
				"ENDGAME at PLAY's start: pod %d's line at %ld (the crate's %ld), %d warnings", pod, fall_tick, loot_tick,
				warnings);
		}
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
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
