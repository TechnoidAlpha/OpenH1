/*
DUEL.C

Duel, GOAT H1's round-based fight on the normal multiplayer maps (duel.h),
a mode of free for all Slayer (game_modes.c): one life a round, winner
stays on, the rest wait in a line and watch. Hidden behind game.duel.

The rounds and the line are duel_rules.c's, run by the host each tick (the
game engine's update): it takes the players who join and leave, records a
fighter's death (player_killed_player, which gives no point by itself), and
steps the rules once with whether each fighter has a unit and their health.
What the step says, the host does:
- a round's countdown: the pair of the map's Slayer starts nearest
  DUEL_START_BAND_LOW to DUEL_START_BAND_HIGH apart, drawn from the game's
  seed and the round, one for each fighter (starting_location_rating);
- the fight: only the two fighters spawn (duel_should_spawn, from
  game_engine_should_spawn_player), once each;
- the round over: a point of Slayer's score to its winner, if it has one
  (game_engine_slayer_adjust_score), so Slayer's own end at the score to
  win ends the match; at time up the other fighter's unit is ended outside
  the statistics as the round's survivor's is (below), so it counts as no
  death, but not silently: it falls with its death's animation and sound;
- a fighter gone mid-fight (a quit, a time-out, a kick, a bot taken out): the
  round and its point to the one left, who waits if nobody is in line. The
  game stays open for the next to join (duel_waits_for_opponent, from
  game_engine_should_end_game), where Slayer's ends with one player left;
- while a countdown or the wait for players is on, any unit left (the last
  round's survivor) is ended silently and outside the statistics, so every
  round starts fresh.
Players who wait have no unit: they watch a fighter (dead_spectate.c,
director.c's dead camera). A client runs none of it: the host sends it the
rounds and the line after Slayer's state (duel_write_network_state), for
its players' HUDs, and it counts their clocks itself between.

Each event is one log line starting "duel: " (a match's start, joins and
leaves, a round's start with its fighters and starts, the fight, time up, a
round's end with its cause and the score, the match's end), so two runs of
the same seed compare line by line.

Tests (a network test's run alone, royale_test_setting): HALO_DUEL_FIGHT_SECONDS
shortens the fight's clock (time up sooner; the same on every machine, as it
is not sent); HALO_DUEL_HUD_LOG=true logs
each multiplayer message the game prints on a local player's HUD, by its
number, and each player's Duel lines as they change, on every machine
(lines starting "duel hud: ", so the "duel: " lines stay as they are).
*/

#include "cseries.h"
#include "camera/dead_camera.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "game/game_engine_slayer.h"
#include "game/players.h"
#include "game/players_runtime.h"
#include "interface/hud_messaging.h"
#include "memory/data.h"
#include "networking/network_game_globals.h"
#include "objects/objects.h"
#include "rasterizer/rasterizer.h"
#include "render/render.h"
#include "scenario/scenario_definitions.h"
#include "text/draw_string.h"
#include "text/unicode.h"
#include "units/units.h"
#include "bots.h"
#include "duel.h"
#include "duel_rules.h"
#include "game_modes.h"
#include "network_standard.h"
#include "royale.h"
#include "royale_hud.h"

#include <stdlib.h>
#include <string.h>

/* port/linux/src/port_config.c */
int config_boolean(char const *name);
void platform_log(char const *format, ...);
unsigned long game_options_random_seed(void);
long game_time_get(void);
/* network_damage.c */
boolean network_damage_replaying_no_statistics(void);
/* source/game/game_engine_slayer.c */
long game_engine_slayer_write_network_state(byte *buffer, long size);
boolean game_engine_slayer_read_network_state(byte const *buffer, long size, boolean first);
/* network_distributed.c */
real distributed_own_round_trip_ticks(void);

#define DUEL_COUNTDOWN_SECONDS 3
#define DUEL_FIGHT_SECONDS 60
/* the longest the fight waits for both fighters to have a unit */
#define DUEL_SPAWN_WAIT_SECONDS 5
#define DUEL_ROUND_OVER_SECONDS 3
/* the distance a round's two starts are drawn for (world units) */
#define DUEL_START_BAND_LOW 18.0f
#define DUEL_START_BAND_HIGH 40.0f
/* every start but a fighter's own: never 0, so a fighter whose start is
blocked still spawns somewhere */
#define DUEL_OTHER_START_RATING 0.001f
/* the most starts a map's round is drawn from */
#define DUEL_MAXIMUM_STARTS 256
/* how far above a start a standing body's middle is: half a Spartan's
height (0.7 world units), for the waiting camera's aim */
#define DUEL_BODY_MIDDLE_HEIGHT 0.35f
/* a client's count this near the host's is kept (its seconds run steadily) */
#define DUEL_CLOCK_SLACK_TICKS (TICKS_PER_SECOND / 4)
/* a line of Duel's HUD */
#define DUEL_LINE_SIZE 96

static struct
{
	struct game_engine engine;
	struct game_engine slayer;
	struct duel_rules rules;
	struct duel_rules_timing timing;
	/* the slots the rules have (the host's) */
	boolean in_game[DUEL_RULES_MAXIMUM_SLOTS];
	/* each fighter's start this round (a starting location's index), NONE */
	short start[2];
	/* the last round's end, for the HUD */
	struct duel_rules_event last_end;
	boolean match_over_logged;
	/* (a client) the host's rounds had */
	boolean state_taken;
	/* the bytes at the end of the state last written that are its clock */
	long clock_bytes;
	/* HALO_DUEL_HUD_LOG, and the lines last logged of each player, summed */
	boolean hud_log;
	unsigned long hud_logged[DUEL_RULES_MAXIMUM_SLOTS];
	/* each slot's unit duel_end_units ended, NONE: its death says nothing
	(duel_death_message) */
	long ended_unit[DUEL_RULES_MAXIMUM_SLOTS];
} duel;

static char const *const duel_cause_names[] =
{
	"none",
	"kill",
	"time up",
	"both died",
	"a fighter left",
	"no spawn in time"
};

/* ---- the interface (duel.h) */

boolean duel_enabled(
	void)
{
	return config_boolean("game.duel") != 0;
}

boolean duel_allowed(
	void)
{
	/* (as Royale's, by game.duel: a Standard game's host or client, or a
	game of this machine alone) */
	return network_standard_simulation_fixes() &&
		(duel_enabled() || network_game_distributed_client() ||
			game_connection() == _game_connection_film_playback);
}

boolean duel_active(
	void)
{
	return game_modes_mode() == _game_mode_duel;
}

static boolean duel_host(
	void)
{
	return duel_active() && !network_game_distributed_client();
}

static long duel_slot(
	long player_index)
{
	return player_index != NONE ? DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index) : NONE;
}

/* the player of a slot, NONE for none */
static long duel_player_of_slot(
	long slot)
{
	struct data_iterator iterator;
	struct player_datum *player;

	if (slot == NONE)
		return NONE;
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		if (DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index) == slot)
			return iterator.datum_index;
	}
	return NONE;
}

/* a player's living unit, NONE for none */
static long duel_living_unit(
	long player_index)
{
	struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;
	struct unit_datum *unit;

	if (!player || player->unit_index == NONE)
		return NONE;
	unit = unit_try_and_get(player->unit_index);
	if (!unit || TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
		return NONE;
	return player->unit_index;
}

static long duel_score(
	long slot)
{
	long player_index = duel_player_of_slot(slot);

	return player_index != NONE && duel.slayer.get_player_score ?
		duel.slayer.get_player_score(player_index, _get_score_individual) : 0;
}

boolean duel_player_waiting(
	long player_index)
{
	struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;

	/* (every player of a Duel game with no unit waits or is out of the
	round, the same on every machine) */
	return duel_active() && player && player->unit_index == NONE && !player->quit_out_of_game;
}

boolean duel_player_in_round(
	long player_index)
{
	return duel_active() && duel_rules_fighter_side(&duel.rules, duel_slot(player_index)) != NONE &&
		(duel.rules.phase == DUEL_RULES_PHASE_COUNTDOWN || duel.rules.phase == DUEL_RULES_PHASE_FIGHT);
}

void duel_dead_camera(
	struct dead_camera *camera)
{
	struct player_starting_location const *location = NULL;
	short total;
	short index;

	if (!camera || !duel_active())
		return;
	/* (a body to look at, the player's own or the last fighter watched) */
	if (camera->unit_index != NONE && object_try_and_get(camera->unit_index))
		return;
	if (duel_host() && duel.start[0] != NONE)
		location = player_get_starting_location(duel.start[0]);
	total = player_get_starting_location_count();
	for (index = 0; !location && index < total; index++)
	{
		struct player_starting_location const *candidate = player_get_starting_location(index);

		if (candidate && match_game_type(game_engine_slayer, 4, candidate->game_types))
			location = candidate;
	}
	/* (the start is a point on the floor: the camera aims where a body
	standing there would have its middle, as it aims at a fighter's) */
	if (location)
	{
		camera->position = location->position;
		camera->position.z += DUEL_BODY_MIDDLE_HEIGHT;
	}
}

boolean duel_should_spawn(
	long player_index)
{
	if (!duel_host() || !game_engine_in_play())
		return FALSE;
	return duel_rules_fighter_may_spawn(&duel.rules, duel_slot(player_index));
}

boolean duel_waits_for_opponent(
	void)
{
	/* (the rules as this tick's update left them: a player still in the game
	is a fighter or in the line) */
	return duel_host() && (duel.rules.fighter[0] != NONE || duel.rules.line_count > 0);
}

/* ---- the host's rounds */

static long duel_seconds(
	char const *variable,
	long fallback)
{
	char const *value = royale_test_setting(variable);

	return value ? MAX(atol(value), 1L) : fallback;
}

/* the players gone and the players new, in slot order */
static void duel_take_players(
	void)
{
	boolean present[DUEL_RULES_MAXIMUM_SLOTS];
	struct data_iterator iterator;
	struct player_datum *player;
	long slot;

	csmemset(present, 0, sizeof(present));
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		slot = duel_slot(iterator.datum_index);
		if (slot >= 0 && slot < DUEL_RULES_MAXIMUM_SLOTS && !player->quit_out_of_game)
			present[slot] = TRUE;
	}
	for (slot = 0; slot < DUEL_RULES_MAXIMUM_SLOTS; slot++)
	{
		if (present[slot] && !duel.in_game[slot])
		{
			duel.in_game[slot] = TRUE;
			duel_rules_join(&duel.rules, slot);
			platform_log("duel: player %ld joins (place %d in line)", slot, duel_rules_waiting_place(&duel.rules, slot));
		}
		else if (!present[slot] && duel.in_game[slot])
		{
			short side = duel_rules_fighter_side(&duel.rules, slot);

			duel.in_game[slot] = FALSE;
			duel_rules_leave(&duel.rules, slot);
			platform_log("duel: player %ld leaves (%s)", slot, side != NONE ? "a fighter" : "waiting");
		}
	}
}

/* the round's two starts: the map's Slayer starts (those Slayer's own test,
match_game_type, takes, or a start drawn could never be picked), the pair
nearest the band */
static void duel_pick_starts(
	long round)
{
	real points[DUEL_MAXIMUM_STARTS * 3];
	short indices[DUEL_MAXIMUM_STARTS];
	short count = 0;
	short total = player_get_starting_location_count();
	short index;
	short a;
	short b;

	duel.start[0] = NONE;
	duel.start[1] = NONE;
	for (index = 0; index < total && count < DUEL_MAXIMUM_STARTS; index++)
	{
		struct player_starting_location const *location = player_get_starting_location(index);

		if (location && match_game_type(game_engine_slayer, 4, location->game_types))
		{
			points[count * 3] = location->position.x;
			points[count * 3 + 1] = location->position.y;
			points[count * 3 + 2] = location->position.z;
			indices[count++] = index;
		}
	}
	if (duel_rules_pick_starts(points, count, DUEL_START_BAND_LOW, DUEL_START_BAND_HIGH, game_options_random_seed(),
		round, &a, &b))
	{
		real dx = points[a * 3] - points[b * 3];
		real dy = points[a * 3 + 1] - points[b * 3 + 1];
		real dz = points[a * 3 + 2] - points[b * 3 + 2];

		duel.start[0] = indices[a];
		duel.start[1] = indices[b];
		platform_log("duel: round %ld: player %ld vs player %ld, starts %d (%.2f %.2f %.2f) and %d (%.2f %.2f %.2f), "
			"distance squared %.1f, of %d Slayer starts", round, duel.rules.fighter[0], duel.rules.fighter[1],
			(int)duel.start[0], points[a * 3], points[a * 3 + 1], points[a * 3 + 2],
			(int)duel.start[1], points[b * 3], points[b * 3 + 1], points[b * 3 + 2],
			dx * dx + dy * dy + dz * dz, (int)count);
	}
	else
	{
		platform_log("duel: round %ld: player %ld vs player %ld, no starts drawn (%d Slayer starts)", round,
			duel.rules.fighter[0], duel.rules.fighter[1], (int)count);
	}
}

/* a player's unit ended outside the statistics (the last round's survivor
in a countdown or the wait, silent; the loser at a time up, with the death's
animation and sound, as the line watches it fall). The no-statistics death
still runs game_engine_player_killed as the player's
suicide, whose line the HUD would print: the unit is noted, and
duel_death_message drops that line (as mcc_ui_teams.c's team change makes
its own death no one's). A client, which notes nothing, knows the death by
the host's killing blow, dealt with no statistics */
static void duel_end_unit(
	long player_index,
	long unit_index,
	boolean silent)
{
	struct unit_datum *unit = unit_get(unit_index);
	long slot = duel_slot(player_index);

	/* (the unit dies by the same act of god as unit_kill's, in the same
	object update (damage.c), with the no-statistics flag, and for a
	survivor the silent one, added to that damage. Silent skips the death's
	animation and sound (units.c)) */
	if (silent)
		SET_FLAG(unit->object.damage_flags, _object_die_act_of_god_silent_bit, TRUE);
	SET_FLAG(unit->object.damage_flags, _object_die_act_of_god_no_statistics_bit, TRUE);
	if (slot >= 0 && slot < DUEL_RULES_MAXIMUM_SLOTS)
		duel.ended_unit[slot] = unit_index;
}

/* every unit left in the game ended so (a countdown's or the wait's) */
static void duel_end_units(
	void)
{
	struct data_iterator iterator;

	data_iterator_new(&iterator, player_data);
	while (data_iterator_next(&iterator) != NULL)
	{
		long unit_index = duel_living_unit(iterator.datum_index);

		if (unit_index != NONE)
			duel_end_unit(iterator.datum_index, unit_index, TRUE);
	}
}

long duel_death_message(
	long dead_player_index,
	long killing_player_index,
	long killing_object_index,
	long message)
{
	long slot = duel_slot(dead_player_index);
	long unit_index;

	if (!duel_active() || slot < 0 || slot >= DUEL_RULES_MAXIMUM_SLOTS)
		return message;
	/* (a client, which has no ended_unit: the host's killing blow of the
	player's unit, as their own suicide, dealt with no statistics. In a Duel
	game that is Duel's own end: a player who quits dies so too, but their
	line is the quit's, and a team move's death needs teams, which a Duel
	game has none of) */
	if (!duel_host())
	{
		if (killing_player_index != dead_player_index || !network_damage_replaying_no_statistics())
			return message;
		if (duel.hud_log)
			platform_log("duel hud: player %ld's unit ended by the host, as its killing blow says (a client), "
				"message %ld dropped", slot, message);
		return NONE;
	}
	if (duel.ended_unit[slot] == NONE)
		return message;
	unit_index = duel.ended_unit[slot];
	duel.ended_unit[slot] = NONE;
	/* (only the death of the unit ended, as its own suicide: another's
	kill, come first, keeps its line) */
	if (killing_player_index != dead_player_index || killing_object_index != unit_index)
		return message;
	if (duel.hud_log)
		platform_log("duel hud: player %ld's unit ended by the host (a survivor between rounds, or a time up's loser), "
			"message %ld dropped", slot, message);
	return NONE;
}

static void duel_act(
	struct duel_rules_event const *event,
	real const health[2])
{
	long score_to_win = game_engine_get_variant()->universal_variant.score_to_win;

	switch (event->type)
	{
	case DUEL_RULES_EVENT_COUNTDOWN:
		duel_pick_starts(event->round);
		break;
	case DUEL_RULES_EVENT_FIGHT:
		platform_log("duel: round %ld: the fight starts, both fighters spawned", event->round);
		break;
	case DUEL_RULES_EVENT_WAITING:
		platform_log("duel: waiting for an opponent (player %ld alone)", event->fighter[0]);
		break;
	case DUEL_RULES_EVENT_ROUND_OVER:
		duel.last_end = *event;
		if (event->cause == DUEL_RULES_CAUSE_TIME_UP)
		{
			long loser = duel_player_of_slot(event->loser);
			long loser_unit = duel_living_unit(loser);

			if (event->tie)
			{
				platform_log("duel: round %ld: time up: a tie (%.3f each), the champion player %ld stays", event->round,
					health[0], event->winner);
			}
			else
			{
				platform_log("duel: round %ld: time up: player %ld healthier (%.3f against %.3f)", event->round,
					event->winner, event->winner == event->fighter[0] ? health[0] : health[1],
					event->winner == event->fighter[0] ? health[1] : health[0]);
			}
			/* (the other's unit is ended outside the statistics, as the
			round's survivor is but not silent: a time up is no death in the
			carnage report, and its suicide line is dropped, but it falls as
			a death does. Its end comes in the round over, and scores
			nothing) */
			if (loser_unit != NONE)
				duel_end_unit(loser, loser_unit, FALSE);
		}
		if (event->winner != NONE)
			game_engine_slayer_adjust_score(duel_player_of_slot(event->winner), 1);
		if (event->winner != NONE)
		{
			platform_log("duel: round %ld over (%s): player %ld beat player %ld, score %ld-%ld", event->round,
				duel_cause_names[event->cause], event->winner, event->loser, duel_score(event->winner),
				duel_score(event->loser));
		}
		else
		{
			platform_log("duel: round %ld over (%s): void, no point; player %ld vs player %ld", event->round,
				duel_cause_names[event->cause], event->fighter[0], event->fighter[1]);
		}
		if (event->winner != NONE && score_to_win > 0 && duel_score(event->winner) >= score_to_win &&
			!duel.match_over_logged)
		{
			duel.match_over_logged = TRUE;
			platform_log("duel: match over: player %ld wins %ld-%ld after %ld rounds", event->winner,
				duel_score(event->winner), duel_score(event->loser), event->round);
		}
		break;
	}
}

static void duel_host_update(
	void)
{
	struct duel_rules_event event;
	boolean alive[2];
	real health[2];
	short side;
	short phase = duel.rules.phase;

	duel_take_players();
	for (side = 0; side < 2; side++)
	{
		long unit_index = duel_living_unit(duel_player_of_slot(duel.rules.fighter[side]));

		alive[side] = unit_index != NONE;
		health[side] = -1.0f;
		if (unit_index != NONE)
		{
			struct unit_datum *unit = unit_get(unit_index);

			health[side] = unit->object.body_vitality + unit->object.shield_vitality;
		}
	}
	duel_rules_step(&duel.rules, &duel.timing, alive, health, &event);
	duel_act(&event, health);
	/* (once a second of the fight, from its first tick, each bot fighter
	told where its opponent is: bots_duel_tell) */
	if (duel.rules.phase == DUEL_RULES_PHASE_FIGHT && duel.rules.clock_started &&
		duel.rules.clock_ticks % TICKS_PER_SECOND == 0)
	{
		for (side = 0; side < 2; side++)
		{
			long fighter = duel_player_of_slot(duel.rules.fighter[side]);
			long other = duel_player_of_slot(duel.rules.fighter[1 - side]);

			if (duel_living_unit(fighter) != NONE && duel_living_unit(other) != NONE)
				bots_duel_tell(fighter, other);
		}
	}
	/* (a unit left as the fight begins would start its clock early) */
	if (phase == DUEL_RULES_PHASE_COUNTDOWN && duel.rules.phase == DUEL_RULES_PHASE_FIGHT)
	{
		for (side = 0; side < 2; side++)
		{
			if (duel_living_unit(duel_player_of_slot(duel.rules.fighter[side])) != NONE)
			{
				platform_log("duel: round %ld: player %ld still has a unit as the fight begins", duel.rules.round,
					duel.rules.fighter[side]);
			}
		}
	}
	if (duel.rules.phase == DUEL_RULES_PHASE_COUNTDOWN || duel.rules.phase == DUEL_RULES_PHASE_WAITING)
		duel_end_units();
}

/* ---- Slayer's engine with Duel's entries */

static boolean duel_initialize_for_new_map(
	void)
{
	struct game_variant *variant = game_engine_get_variant();
	long slot;

	duel_rules_reset(&duel.rules);
	csmemset(duel.in_game, 0, sizeof(duel.in_game));
	duel.start[0] = NONE;
	duel.start[1] = NONE;
	csmemset(&duel.last_end, 0, sizeof(duel.last_end));
	duel.last_end.winner = NONE;
	duel.match_over_logged = FALSE;
	duel.state_taken = FALSE;
	duel.clock_bytes = 0;
	csmemset(duel.hud_logged, 0, sizeof(duel.hud_logged));
	for (slot = 0; slot < DUEL_RULES_MAXIMUM_SLOTS; slot++)
		duel.ended_unit[slot] = NONE;
	duel.timing.countdown_ticks = DUEL_COUNTDOWN_SECONDS * TICKS_PER_SECOND;
	duel.timing.fight_ticks = duel_seconds("HALO_DUEL_FIGHT_SECONDS", DUEL_FIGHT_SECONDS) * TICKS_PER_SECOND;
	duel.timing.spawn_wait_ticks = DUEL_SPAWN_WAIT_SECONDS * TICKS_PER_SECOND;
	duel.timing.round_over_ticks = DUEL_ROUND_OVER_SECONDS * TICKS_PER_SECOND;
	{
		char const *value = royale_test_setting("HALO_DUEL_HUD_LOG");

		duel.hud_log = value && strcmp(value, "false") != 0 && strcmp(value, "0") != 0;
	}
	/* (no lives: a player waiting in line is never out of them, so the game
	ends at Slayer's score to win alone, which Duel keeps as the variant's.
	No odd man out: the engine would call a player with no unit, as one in
	line is, the odd man out, and count them out of the game) */
	variant->universal_variant.lives = 0;
	variant->universal_variant.odd_man_out = FALSE;
	platform_log("duel: match starts, score to win %ld, fight %ld s", variant->universal_variant.score_to_win,
		duel.timing.fight_ticks / TICKS_PER_SECOND);
	return duel.slayer.initialize_for_new_map ? duel.slayer.initialize_for_new_map() : TRUE;
}

static void duel_log_lines(void);

static void duel_update(
	void)
{
	if (duel_host() && game_engine_in_play())
		duel_host_update();
	else if (duel.state_taken && game_engine_in_play())
		duel_rules_advance(&duel.rules);
	if (duel.hud_log && game_engine_in_play())
		duel_log_lines();
	if (duel.slayer.update)
		duel.slayer.update();
}

/* a death: recorded by the rules for a fighter in the fight, nothing else
(Slayer's own hook is not called: a kill alone scores nothing) */
static void duel_player_killed_player(
	long killing_player_index,
	long killing_object_index,
	long dead_player_index,
	boolean friendly_fire)
{
	long slot = duel_slot(dead_player_index);

	(void)killing_object_index;
	(void)friendly_fire;
	if (!duel_host())
		return;
	if (duel.rules.phase == DUEL_RULES_PHASE_FIGHT && duel_rules_fighter_side(&duel.rules, slot) != NONE)
	{
		platform_log("duel: round %ld: player %ld died (killer %ld)", duel.rules.round, slot,
			duel_slot(killing_player_index));
	}
	duel_rules_died(&duel.rules, slot);
}

/* a fighter's own start rates 1, every other very low (above 0) */
static real duel_starting_location_rating(
	long player_index,
	struct player_starting_location const *starting_location)
{
	short side = duel_host() ? duel_rules_fighter_side(&duel.rules, duel_slot(player_index)) : NONE;

	if (side == NONE || duel.start[side] == NONE)
		return 1.0f;
	return starting_location == player_get_starting_location(duel.start[side]) ? 1.0f : DUEL_OTHER_START_RATING;
}

/* a multiplayer message about to be printed on a local player's HUD: with
HALO_DUEL_HUD_LOG, its number to the log (game_engine.c's enum
game_engine_message: 1 a death by no one, 6 a suicide); the text is
Slayer's, as before */
static boolean duel_format_message(
	long player_index,
	long message,
	long message_data,
	wchar_t *buffer,
	long buffer_size)
{
	if (duel.hud_log)
	{
		platform_log("duel hud: message %ld to player %ld (data %ld), round %ld, phase %d", message,
			duel_slot(player_index), message_data, duel.rules.round, (int)duel.rules.phase);
	}
	return duel.slayer.format_message ?
		duel.slayer.format_message(player_index, message, message_data, buffer, buffer_size) : FALSE;
}

static wchar_t *duel_format_score_name(
	wchar_t *text)
{
	usprintf(text, L"Rounds");
	return text;
}

static wchar_t *duel_format_player_score(
	long player_index,
	wchar_t *text)
{
	long score = duel.slayer.get_player_score ? duel.slayer.get_player_score(player_index, _get_score_individual) : 0;

	usprintf(text, L"%ld", score);
	return text;
}

/* ---- the HUD */

/* a player's name, for the HUD */
static void duel_name(
	long slot,
	wchar_t *name,
	short count)
{
	long player_index = duel_player_of_slot(slot);
	struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;
	short index;

	for (index = 0; player && index < (short)NUMBEROF(player->name) && index < count - 1 && player->name[index]; index++)
		name[index] = player->name[index];
	name[index] = 0;
}

/* a line of the HUD's top rows (royale.c's rows, the gulag's look): centred,
in the HUD's font, smaller where the view is too narrow for it */
static void duel_text(
	short row,
	wchar_t *text,
	short count,
	real_argb_color const *color)
{
	rectangle2d bounds = render.camera.window_bounds;

	text[count - 1] = 0;
	if (hud_get_font_index() == NONE)
		return;
	offset_rectangle2d(&bounds, (short)-render.camera.viewport_bounds.x0, (short)-render.camera.viewport_bounds.y0);
	royale_hud_row(row, &bounds.y0, &bounds.y1);
	royale_hud_fitted_text(&bounds, text, color);
}

static wchar_t const *duel_ordinal(
	long number)
{
	if (number % 100 >= 11 && number % 100 <= 13)
		return L"TH";
	switch (number % 10)
	{
	case 1:
		return L"ST";
	case 2:
		return L"ND";
	case 3:
		return L"RD";
	}
	return L"TH";
}

/* a player's two lines: what is on, then the detail (empty for none); FALSE
when there is nothing to say */
static boolean duel_lines(
	long slot,
	wchar_t first[DUEL_LINE_SIZE],
	wchar_t second[DUEL_LINE_SIZE])
{
	struct duel_rules const *rules = &duel.rules;
	short side = duel_rules_fighter_side(rules, slot);
	short place = duel_rules_waiting_place(rules, slot);
	wchar_t name[16];
	wchar_t other[16];

	first[0] = 0;
	second[0] = 0;
	first[DUEL_LINE_SIZE - 1] = 0;
	second[DUEL_LINE_SIZE - 1] = 0;
	/* (a client before the host's first word of the rounds) */
	if (!duel_host() && !duel.state_taken)
		return FALSE;
	if (rules->phase == DUEL_RULES_PHASE_ROUND_OVER)
	{
		struct duel_rules_event const *end = &duel.last_end;

		duel_name(end->winner, name, NUMBEROF(name));
		if (end->cause == DUEL_RULES_CAUSE_TIME_UP)
		{
			usnprintf(first, DUEL_LINE_SIZE - 1, L"TIME UP");
			if (end->tie)
				usnprintf(second, DUEL_LINE_SIZE - 1, L"A TIE: %s STAYS ON AND TAKES THE POINT", name);
			else
				usnprintf(second, DUEL_LINE_SIZE - 1, L"%s WINS ON HEALTH", name);
		}
		else if (end->winner != NONE)
		{
			usnprintf(first, DUEL_LINE_SIZE - 1, L"%s WINS THE ROUND", name);
			/* (a fighter who left: why it is over, not the score, which a
			player who takes the slot of the one gone starts again at 0) */
			if (end->cause == DUEL_RULES_CAUSE_LEFT)
				usnprintf(second, DUEL_LINE_SIZE - 1, L"THE OTHER FIGHTER LEFT");
			else
				usnprintf(second, DUEL_LINE_SIZE - 1, L"%ld - %ld", duel_score(end->winner), duel_score(end->loser));
		}
		else
		{
			usnprintf(first, DUEL_LINE_SIZE - 1, L"NO POINT");
			usnprintf(second, DUEL_LINE_SIZE - 1, L"%s", end->cause == DUEL_RULES_CAUSE_BOTH_DIED ?
				L"BOTH FIGHTERS DIED" : end->cause == DUEL_RULES_CAUSE_LEFT ? L"A FIGHTER LEFT" :
				L"A FIGHTER NEVER SPAWNED");
		}
		return TRUE;
	}
	if (rules->phase == DUEL_RULES_PHASE_WAITING)
	{
		usnprintf(first, DUEL_LINE_SIZE - 1, L"WAITING FOR AN OPPONENT");
		return TRUE;
	}
	if (side != NONE)
	{
		long seconds;

		if (rules->phase == DUEL_RULES_PHASE_COUNTDOWN)
		{
			seconds = (duel.timing.countdown_ticks - rules->phase_ticks + TICKS_PER_SECOND - 1) / TICKS_PER_SECOND;
			usnprintf(first, DUEL_LINE_SIZE - 1, L"DUEL  ROUND %ld  -  FIGHT IN %ld", rules->round, MAX(seconds, 1L));
		}
		else
		{
			seconds = (duel.timing.fight_ticks - (rules->clock_started ? rules->clock_ticks : 0)) / TICKS_PER_SECOND;
			seconds = MAX(seconds, 0L);
			usnprintf(first, DUEL_LINE_SIZE - 1, L"DUEL  ROUND %ld   %ld:%02ld", rules->round, seconds / 60, seconds % 60);
		}
		duel_name(rules->fighter[1 - side], name, NUMBEROF(name));
		usnprintf(second, DUEL_LINE_SIZE - 1, L"VS %s", name);
		return TRUE;
	}
	if (place == 0)
		usnprintf(first, DUEL_LINE_SIZE - 1, L"YOU FIGHT NEXT");
	else if (place != NONE)
		usnprintf(first, DUEL_LINE_SIZE - 1, L"%ld%s IN LINE", (long)place + 1, duel_ordinal((long)place + 1));
	else
		return FALSE;
	duel_name(rules->fighter[0], name, NUMBEROF(name));
	duel_name(rules->fighter[1], other, NUMBEROF(other));
	/* (the game's own bottom line says WATCHING, dead_spectate.c) */
	usnprintf(second, DUEL_LINE_SIZE - 1, L"%s VS %s", name, other);
	return TRUE;
}

/* (HALO_DUEL_HUD_LOG) every player's lines, as they change: the same words on
every machine once it has the host's state, a few ticks apart at most */
static void duel_log_lines(
	void)
{
	struct data_iterator iterator;

	data_iterator_new(&iterator, player_data);
	while (data_iterator_next(&iterator) != NULL)
	{
		long slot = duel_slot(iterator.datum_index);
		wchar_t lines[2][DUEL_LINE_SIZE];
		char text[2][DUEL_LINE_SIZE];
		unsigned long sum = 5381;
		short line;
		short index;

		if (slot < 0 || slot >= DUEL_RULES_MAXIMUM_SLOTS)
			continue;
		duel_lines(slot, lines[0], lines[1]);
		for (line = 0; line < 2; line++)
		{
			for (index = 0; index < DUEL_LINE_SIZE - 1 && lines[line][index]; index++)
			{
				text[line][index] = lines[line][index] < 127 ? (char)lines[line][index] : '?';
				sum = (sum * 33 + (unsigned long)lines[line][index]) & 0xFFFFFFFFUL;
			}
			text[line][index] = 0;
			sum = (sum * 33 + 1) & 0xFFFFFFFFUL;
		}
		if (sum == duel.hud_logged[slot])
			continue;
		duel.hud_logged[slot] = sum;
		platform_log("duel hud: tick %ld player %ld reads \"%s\" / \"%s\"", game_time_get(), slot, text[0], text[1]);
	}
}

void duel_draw(
	short local_player_index)
{
	long player_index = local_player_get_player_index(local_player_index);
	wchar_t first[DUEL_LINE_SIZE];
	wchar_t second[DUEL_LINE_SIZE];
	real_argb_color gold;
	real_argb_color white;

	/* (the gulag's: gold, then white) */
	gold.alpha = 1.0f;
	gold.red = 1.0f;
	gold.green = 0.85f;
	gold.blue = 0.4f;
	white.alpha = 1.0f;
	white.red = 1.0f;
	white.green = 1.0f;
	white.blue = 1.0f;
	if (!duel_active() || player_index == NONE || !game_engine_in_play() ||
		!duel_lines(duel_slot(player_index), first, second))
	{
		return;
	}
	duel_text(0, first, NUMBEROF(first), &gold);
	if (second[0])
		duel_text(1, second, NUMBEROF(second), &white);
}

/* ---- the network state: Slayer's (its size first), then the rounds and the
line, then their clock (last: duel_network_state_clock_size) */

long duel_write_network_state(
	byte *buffer,
	long size)
{
	long slayer_size;
	long rules_size;
	long clock_size;

	duel.clock_bytes = 0;
	if (size < (long)sizeof(long))
		return 0;
	slayer_size = game_engine_slayer_write_network_state(buffer + sizeof(long), size - (long)sizeof(long));
	if (slayer_size <= 0)
		return 0;
	csmemcpy(buffer, &slayer_size, sizeof(slayer_size));
	buffer += sizeof(long) + slayer_size;
	size -= (long)sizeof(long) + slayer_size;
	rules_size = duel_rules_write(&duel.rules, &duel.last_end, buffer, size);
	if (!rules_size)
		return 0;
	clock_size = duel_rules_write_clock(&duel.rules, buffer + rules_size, size - rules_size);
	if (!clock_size)
		return 0;
	duel.clock_bytes = clock_size;
	return (long)sizeof(long) + slayer_size + rules_size + clock_size;
}

long duel_network_state_clock_size(
	void)
{
	return duel_active() ? duel.clock_bytes : 0;
}

boolean duel_read_network_state(
	byte const *buffer,
	long size,
	boolean first)
{
	struct duel_rules rules;
	struct duel_rules_event end;
	long slayer_size;
	long read;
	byte const *cursor;
	byte const *last = buffer + size;
	boolean news;

	if (!network_game_distributed_client() || size < (long)sizeof(long))
		return FALSE;
	csmemcpy(&slayer_size, buffer, sizeof(slayer_size));
	if (slayer_size < 0 || slayer_size > size - (long)sizeof(long))
		return FALSE;
	cursor = buffer + sizeof(long) + slayer_size;
	read = duel_rules_read(cursor, (long)(last - cursor), &rules, &end);
	if (read == NONE)
		return FALSE;
	cursor += read;
	read = duel_rules_read_clock(cursor, (long)(last - cursor), &rules);
	if (read == NONE || cursor + read != last)
		return FALSE;
	if (!game_engine_slayer_read_network_state(buffer + sizeof(long), slayer_size, first))
		return FALSE;
	news = !duel.state_taken || duel.rules.phase != rules.phase || duel.rules.round != rules.round;
	/* (the host's counts were its own when it sent this, half a round trip
	ago) */
	duel_rules_take(&duel.rules, &rules, (long)(distributed_own_round_trip_ticks() / 2.0f + 0.5f),
		DUEL_CLOCK_SLACK_TICKS);
	duel.last_end = end;
	duel.state_taken = TRUE;
	if (news)
	{
		platform_log("duel: the host's round %ld, phase %d: player %ld vs player %ld, %d in line", rules.round,
			(int)rules.phase, rules.fighter[0], rules.fighter[1], (int)rules.line_count);
	}
	return TRUE;
}

struct game_engine *duel_engine_get(
	struct game_engine const *slayer)
{
	duel.slayer = *slayer;
	duel.engine = *slayer;
	duel.engine.initialize_for_new_map = duel_initialize_for_new_map;
	duel.engine.update = duel_update;
	duel.engine.player_killed_player = duel_player_killed_player;
	duel.engine.format_message = duel_format_message;
	duel.engine.starting_location_rating = duel_starting_location_rating;
	duel.engine.format_score_name = duel_format_score_name;
	duel.engine.format_player_score = duel_format_player_score;
	return &duel.engine;
}
