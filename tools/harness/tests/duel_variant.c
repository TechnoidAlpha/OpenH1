/*
DUEL_VARIANT.C (test)

What a Duel game takes out of the variant it is played with, as a map is
started: the real duel_initialize_for_new_map (port/linux/game/duel.c) with
lives and odd man out set, as a host may leave them in Server Setup or in a
map list's entry. With odd man out on the engine counts a player with no
unit out of the game. test_duel_variant.py takes the code (generated.inc).
*/

#include "harness.h"

#define TICKS_PER_SECOND 30
#define csmemset memset

struct game_variant { struct { long score_to_win, lives; boolean odd_man_out; } universal_variant; };

#include "constants.inc"

struct duel_rules { int dummy; };
struct duel_rules_event { long winner; };
static struct
{
	struct duel_rules rules;
	struct { long countdown_ticks, fight_ticks, spawn_wait_ticks, round_over_ticks; } timing;
	boolean in_game[DUEL_RULES_MAXIMUM_SLOTS];
	long start[2];
	struct duel_rules_event last_end;
	boolean match_over_logged, state_taken, hud_log;
	long clock_bytes;
	unsigned long hud_logged[DUEL_RULES_MAXIMUM_SLOTS];
	long ended_unit[DUEL_RULES_MAXIMUM_SLOTS];
	struct { boolean (*initialize_for_new_map)(void); } slayer;
} duel;

static struct game_variant variant;

static struct game_variant *game_engine_get_variant(void) { return &variant; }
static void duel_rules_reset(struct duel_rules *rules) { }
static long duel_seconds(char const *name, long seconds) { return seconds; }
static char const *royale_test_setting(char const *name) { return NULL; }
static void platform_log(char const *format, ...) { }

#include "generated.inc"

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	variant.universal_variant.score_to_win = 3;
	variant.universal_variant.lives = 2;
	variant.universal_variant.odd_man_out = TRUE;
	CHECK(duel_initialize_for_new_map(), "the map does not start");
	CASE("lives")
		CHECK(variant.universal_variant.lives == 0, "a Duel keeps %ld lives", variant.universal_variant.lives);
	CASE("odd-man-out")
		CHECK(variant.universal_variant.odd_man_out == FALSE, "a Duel keeps odd man out");
	return 0;
}
