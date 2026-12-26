/*
DUEL_QUIT.C (test)

A player quits a Duel game, from the engine's word that they are gone
(quit_out_of_game, which a quit, a time-out, a kick and a bot taken out all
come to) to the point, the line and whether the game goes on: the real
duel_take_players, duel_host_update and duel_act (port/linux/game/duel.c)
over the real rules, the real game_engine_should_end_game with
multiple_teams_alive (source/game/game_engine.c), and Slayer's own end of
the game at its score (source/game/game_engine_slayer.c). The one left has
the round, and waits: the game ends at its score, at its time or with nobody
in it. test_duel_quit.py takes the code (rules.inc, generated.inc).
*/

#include "harness.h"

#define TICKS_PER_SECOND 30
#define csmemset memset
#define SLOTS 4

struct player_datum { long unit_index; boolean quit_out_of_game; long team_index; boolean here, bot; };
struct unit_datum { struct { real body_vitality, shield_vitality; } object; };
struct data_iterator { long datum_index; };
struct game_variant_options { long time_limit; };
struct game_variant { struct { long score_to_win; } universal_variant; };

#include "rules.inc"

static struct player_datum players[SLOTS];
static struct unit_datum unit = { { 1.0f, 1.0f } };
static long scores[SLOTS], fake_time, units_ended;
static boolean ended, fake_duel = TRUE;
static struct game_variant_options options;
static struct game_variant variant;
static void *player_data;
static int engine_running, *game_engine = &engine_running;
static struct
{
	struct duel_rules rules;
	struct duel_rules_timing timing;
	boolean in_game[DUEL_RULES_MAXIMUM_SLOTS];
	struct duel_rules_event last_end;
	boolean match_over_logged;
} duel;

/* (a player who quit keeps their datum, as in the game: players_in_game counts it) */
static void data_iterator_new(struct data_iterator *iterator, void *data) { iterator->datum_index = NONE; }
static void *data_iterator_next(struct data_iterator *iterator)
{
	while (++iterator->datum_index < SLOTS)
	{
		if (players[iterator->datum_index].here)
			return &players[iterator->datum_index];
	}
	return NULL;
}
static struct player_datum *player_try_and_get(long index) { return &players[index]; }
static struct unit_datum *unit_get(long index) { return &unit; }
static long duel_slot(long player_index) { return player_index; }
static long duel_living_unit(long player_index) { return player_index == NONE ? NONE : players[player_index].unit_index; }
static long duel_score(long slot) { return slot == NONE ? 0 : scores[slot]; }
static boolean duel_host(void) { return fake_duel; }
static void duel_pick_starts(long round) { }
static void duel_end_unit(long player_index, long unit_index, boolean silent) { players[player_index].unit_index = NONE; }
static void duel_end_units(void)
{
	long slot;

	for (slot = 0; slot < SLOTS; slot++)
		players[slot].unit_index = NONE;
	units_ended++;
}
static void bots_duel_tell(long player_index, long other) { }
static void platform_log(char const *format, ...) { }
static struct game_variant *game_engine_get_variant(void) { return &variant; }
static void game_engine_slayer_adjust_score(long player_index, long delta)
{
	CHECK(player_index >= 0 && player_index < SLOTS && !players[player_index].quit_out_of_game,
		"a point to player %ld, who is not in the game", player_index);
	scores[player_index] += delta;
}
/* (each their own team, whose score is theirs) */
enum { _get_score_team };
static long slayer_get_score(long player_index, int score_type) { return scores[player_index]; }
static boolean network_game_distributed_client(void) { return FALSE; }
static void game_engine_end_game(void) { ended = TRUE; }
static boolean infection_enabled(void) { return FALSE; }
static boolean royale_active(void) { return FALSE; }
static boolean royale_game_over(void) { return FALSE; }
static boolean bots_player_is_bot(long player_index) { return players[player_index].bot; }
static boolean game_engine_player_is_odd_man_out(long player_index) { return FALSE; }
static boolean game_engine_player_is_out_of_lives(long player_index) { return FALSE; }
static struct game_variant_options *game_variant_options_get(void) { return &options; }
static long game_time_get(void) { return fake_time; }

#include "generated.inc"

static void join(long slot)
{
	memset(&players[slot], 0, sizeof(players[slot]));
	players[slot].here = TRUE;
	players[slot].unit_index = NONE;
	/* (free for all: each their own team) */
	players[slot].team_index = slot;
	scores[slot] = 0;
}

/* the engine's tick: each player's score looked at (Slayer's update of a
player, which a Duel game keeps), Duel's update, then whether the game ends
(game_engine_update); then the objects, where one who quit dies */
static void tick(void)
{
	long slot;

	fake_time++;
	for (slot = 0; slot < SLOTS; slot++)
	{
		if (players[slot].here)
			slayer_score_ends_game(slot);
	}
	if (ended)
		return;
	if (fake_duel)
		duel_host_update();
	if (game_engine_should_end_game())
		ended = TRUE;
	for (slot = 0; slot < SLOTS; slot++)
	{
		if (players[slot].quit_out_of_game)
			players[slot].unit_index = NONE;
		else if (fake_duel && players[slot].here && duel_rules_fighter_may_spawn(&duel.rules, slot))
			players[slot].unit_index = slot;
	}
}

static void ticks(int count)
{
	while (count--)
		tick();
}

/* the first count players in, to the fight of their first round */
static void begin(long count)
{
	long slot;

	memset(&duel, 0, sizeof(duel));
	memset(players, 0, sizeof(players));
	duel_rules_reset(&duel.rules);
	duel.timing.countdown_ticks = 3;
	duel.timing.fight_ticks = 1000;
	duel.timing.spawn_wait_ticks = 5;
	duel.timing.round_over_ticks = 4;
	variant.universal_variant.score_to_win = 3;
	options.time_limit = 0;
	ended = FALSE;
	fake_time = 0;
	for (slot = 0; slot < count; slot++)
		join(slot);
	for (slot = 0; slot < 20 && !duel.rules.clock_started; slot++)
		tick();
	CHECK(duel.rules.clock_started && !ended, "no fight (phase %d)", duel.rules.phase);
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";

	CASE("only-opponent")
	{
		begin(2);
		players[1].quit_out_of_game = TRUE;
		tick();
		CHECK(duel.last_end.cause == DUEL_RULES_CAUSE_LEFT && duel.last_end.winner == 0, "the one left wins (cause %d winner %ld)",
			duel.last_end.cause, duel.last_end.winner);
		CHECK(scores[0] == 1 && scores[1] == 0, "the point to the one left (%ld-%ld)", scores[0], scores[1]);
		CHECK(!ended, "the game goes on as the only opponent quits");
		ticks(200);
		CHECK(!ended && duel.rules.phase == DUEL_RULES_PHASE_WAITING && scores[0] == 1, "still waiting (ended %d phase %d)",
			ended, duel.rules.phase);
		/* (a new player in the slot of the one gone) */
		join(1);
		ticks(6);
		CHECK(duel.rules.fighter[0] == 0 && duel.rules.fighter[1] == 1 && duel.rules.round == 2, "the next opponent: %ld vs %ld",
			duel.rules.fighter[0], duel.rules.fighter[1]);
		return 0;
	}
	CASE("winner-between-rounds")
	{
		begin(2);
		duel_rules_died(&duel.rules, 1);
		players[1].unit_index = NONE;
		tick();
		CHECK(scores[0] == 1, "a kill's point");
		players[0].quit_out_of_game = TRUE;
		ticks(100);
		CHECK(!ended && duel.rules.phase == DUEL_RULES_PHASE_WAITING && duel.rules.fighter[0] == 1, "the loser waits "
			"(ended %d phase %d champion %ld)", ended, duel.rules.phase, duel.rules.fighter[0]);
		CHECK(scores[1] == 0, "no point for it");
		return 0;
	}
	CASE("last-point")
	{
		begin(3);
		scores[0] = 2;
		players[1].quit_out_of_game = TRUE;
		tick();
		CHECK(scores[0] == 3 && duel.match_over_logged, "the point that wins the match (%ld)", scores[0]);
		tick();
		CHECK(ended, "the match ends on a quit's point");
		return 0;
	}
	CASE("nobody-left")
	{
		/* (a dedicated server's: both quit in one tick, no point, and nothing to wait for) */
		begin(2);
		players[0].quit_out_of_game = TRUE;
		players[1].quit_out_of_game = TRUE;
		tick();
		CHECK(scores[0] == 0 && scores[1] == 0, "no point with both gone");
		CHECK(ended, "a game nobody is in ends");
		return 0;
	}
	CASE("time-limit")
	{
		begin(2);
		players[1].quit_out_of_game = TRUE;
		options.time_limit = 1;
		ticks(60 * TICKS_PER_SECOND);
		CHECK(ended, "the time limit ends a wait");
		return 0;
	}
	CASE("other-modes")
	{
		/* (Slayer: the last one left ends the game, as before) */
		begin(2);
		fake_duel = FALSE;
		tick();
		CHECK(!ended, "two in the game");
		players[1].quit_out_of_game = TRUE;
		tick();
		CHECK(ended, "another mode's game ends with one player left");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
