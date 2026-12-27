/*
ROYALE_WATCHING.C (test)

One who joins a Royale or Glassed round in progress has no death to their
name and no unit, and the dead camera, which shows a player with no unit
someone in the fight, was only for one who died: their view hung where it was
made. The real royale_player_watching (port/linux/game/royale.c), the
director's own statement (source/camera/director.c) and the view over the
island (port/linux/game/royale_cinema.c's cinema_camera_mode).
test_royale_watching.py takes the enums (enums.inc) and the code
(under_test.inc).
*/

#include "harness.h"

#include "enums.inc"

enum { UNIT = 7, PLAYER = 0 };

/* (only what the code reads) */
struct player_datum
{
	long unit_index;
	struct
	{
		short deaths;
	} statistics;
};

static struct player_datum player_0;
static enum royale_phase phase;
static enum royale_player_state state;
/* someone in the fight to watch */
static boolean someone;

static enum royale_phase royale_phase(void) { return phase; }
static boolean royale_active(void) { return phase != ROYALE_PHASE_NONE; }
static enum royale_player_state royale_player_state(long player_index)
{
	/* (royale.c's: no state outside Royale) */
	(void)player_index;
	return royale_active() ? state : ROYALE_PLAYER_NONE;
}
static struct player_datum *player_get(long player_index) { (void)player_index; return &player_0; }
static struct player_datum *player_try_and_get(long player_index) { return player_get(player_index); }
static long local_player_get_player_index(short local_player_index) { (void)local_player_index; return PLAYER; }

/* (co-op's wait and Duel's line: not in these games) */
static boolean players_coop_waiting_to_start(long player_index) { (void)player_index; return FALSE; }
static boolean duel_player_waiting(long player_index) { (void)player_index; return FALSE; }

/* (no flyover or orbit now, the island's bounds known) */
static enum cinema_mode cinema_mode_of(short local_player_index) { (void)local_player_index; return CINEMA_NONE; }
static boolean cinematic_in_progress(void) { return FALSE; }
static boolean cinema_bounds_valid(void) { return TRUE; }
static boolean cinema_anyone_to_watch(long self) { (void)self; return someone; }

#include "under_test.inc"

static boolean dead_camera(enum royale_phase now, enum royale_player_state is, long unit_index, short deaths)
{
	phase = now;
	state = is;
	player_0.unit_index = unit_index;
	player_0.statistics.deaths = deaths;
	return dead_camera_used(PLAYER);
}

/* watching from the drop to the results, with no death; with a unit, never */
static void watches(enum royale_player_state is, char const *who)
{
	int now;

	for (now = ROYALE_PHASE_INSERTION; now <= ROYALE_PHASE_RESULTS; now++)
	{
		CHECK(dead_camera(now, is, NONE, 0), "%s, phase %d: the view hangs where it was made", who, now);
		CHECK(!dead_camera(now, is, UNIT, 0), "%s, phase %d: a player with a unit lost their view", who, now);
	}
}

static void case_in_the_fight(void)
{
	int now;
	int is;

	for (now = ROYALE_PHASE_INSERTION; now <= ROYALE_PHASE_RESULTS; now++)
	{
		for (is = ROYALE_PLAYER_IN_PELICAN; is <= ROYALE_PLAYER_GULAG; is++)
		{
			CHECK(!dead_camera(now, is, NONE, 0), "state %d, phase %d: a unit a moment late, watching", is, now);
			CHECK(!dead_camera(now, is, UNIT, 3), "state %d, phase %d: a player with a unit lost their view", is, now);
			/* (one who died, as in any game) */
			CHECK(dead_camera(now, is, NONE, 1), "state %d, phase %d: one who died has no camera", is, now);
		}
	}
}

static void case_lobby(void)
{
	CHECK(!dead_camera(ROYALE_PHASE_LOBBY, ROYALE_PLAYER_NONE, NONE, 0), "%s", "a player about to spawn in the lobby");
	CHECK(!dead_camera(ROYALE_PHASE_LOBBY, ROYALE_PLAYER_IN_PELICAN, NONE, 0), "%s", "one in the lobby watches");
}

static void case_other_games(void)
{
	CHECK(!dead_camera(ROYALE_PHASE_NONE, ROYALE_PLAYER_NONE, NONE, 0), "%s", "a player before their first spawn watches");
	CHECK(dead_camera(ROYALE_PHASE_NONE, ROYALE_PLAYER_NONE, NONE, 1), "%s", "a dead player has no camera");
	CHECK(!dead_camera(ROYALE_PHASE_NONE, ROYALE_PLAYER_NONE, UNIT, 1), "%s", "a living player watches");
}

static enum cinema_mode view(enum royale_phase now, enum royale_player_state is, boolean to_watch)
{
	phase = now;
	state = is;
	someone = to_watch;
	player_0.unit_index = NONE;
	return cinema_camera_mode(0);
}

static void case_drop_overview(void)
{
	/* (the drop: everyone still aboard) */
	CHECK(view(ROYALE_PHASE_INSERTION, ROYALE_PLAYER_NONE, FALSE) == CINEMA_OVERVIEW, "%s",
		"one who joined in the drop has nothing to see");
	CHECK(view(ROYALE_PHASE_INSERTION, ROYALE_PLAYER_NONE, TRUE) == CINEMA_NONE, "%s",
		"the island's view over someone to watch");
	CHECK(view(ROYALE_PHASE_INSERTION, ROYALE_PLAYER_ELIMINATED, FALSE) == CINEMA_NONE, "%s",
		"the island's view in the drop for one of the round");
	CHECK(view(ROYALE_PHASE_INSERTION, ROYALE_PLAYER_IN_PELICAN, FALSE) == CINEMA_NONE, "%s",
		"the island's view for a rider");
	CHECK(view(ROYALE_PHASE_LOBBY, ROYALE_PLAYER_NONE, FALSE) == CINEMA_NONE, "%s", "the island's view in the lobby");
	/* (from PLAY on, as before) */
	CHECK(view(ROYALE_PHASE_PLAY, ROYALE_PLAYER_ELIMINATED, FALSE) == CINEMA_OVERVIEW, "%s", "no view of the island in play");
	CHECK(view(ROYALE_PHASE_PLAY, ROYALE_PLAYER_NONE, FALSE) == CINEMA_OVERVIEW, "%s", "no view of the island in play");
	CHECK(view(ROYALE_PHASE_PLAY, ROYALE_PLAYER_NONE, TRUE) == CINEMA_NONE, "%s", "the island's view over someone to watch");
}

int main(int argc, char **argv)
{
	const char *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "late-joiner")) watches(ROYALE_PLAYER_NONE, "a late joiner");
	else if (!strcmp(name, "leavers-slot")) watches(ROYALE_PLAYER_ELIMINATED, "one out");
	else if (!strcmp(name, "never-had-a-unit")) watches(ROYALE_PLAYER_SPECTATING, "one out before a unit came");
	else if (!strcmp(name, "in-the-fight")) case_in_the_fight();
	else if (!strcmp(name, "lobby")) case_lobby();
	else if (!strcmp(name, "other-games")) case_other_games();
	else if (!strcmp(name, "drop-overview")) case_drop_overview();
	else
	{
		fprintf(stderr, "no case %s\n", name);
		return 2;
	}
	return 0;
}
