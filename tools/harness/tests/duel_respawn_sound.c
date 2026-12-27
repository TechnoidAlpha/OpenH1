/*
DUEL_RESPAWN_SOUND.C (test)

The respawn count of a client's own player with no unit, ticked down from 90
as players.c ticks it: the real game_engine_client_respawn_countdown
(source/game/game_engine.c), its sounds counted. Three beeps and the respawn
sound, but none in a Duel, where that player waits in line or for the
round's own countdown. test_duel_respawn_sound.py takes the code
(generated.inc).
*/

#include "harness.h"

enum { _multiplayer_sound_countdown_for_respawn = 0x1D, _multiplayer_sound_respawn = 0x1F };
enum { game_engine_mode_active, game_engine_mode_postgame_rasterize_delay, game_engine_mode_postgame_rasterize };

struct player_datum
{
	boolean quit_out_of_game;
	struct { long deaths; } statistics;
	long respawn_timer;
	short local_player_index;
};

static struct player_datum player;
static int engine_running, *game_engine = &engine_running;
static struct { long postgame_state; } game_engine_globals;
static boolean fake_duel;
static int beeps, respawns;

static struct player_datum *player_get(long index) { return &player; }
static boolean duel_active(void) { return fake_duel; }
static boolean game_engine_player_is_out_of_lives(long player_index) { return FALSE; }
static boolean game_engine_player_is_odd_man_out(long player_index) { return FALSE; }
static void game_engine_play_multiplayer_sound(long sound)
{
	if (sound == _multiplayer_sound_countdown_for_respawn)
		beeps++;
	else if (sound == _multiplayer_sound_respawn)
		respawns++;
}

#include "generated.inc"

static void count_down(void)
{
	int tick;

	memset(&player, 0, sizeof(player));
	player.statistics.deaths = 1;
	player.respawn_timer = 90;
	beeps = 0;
	respawns = 0;
	for (tick = 0; tick < 120; tick++)
		game_engine_client_respawn_countdown(0);
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("duel")
	{
		long timer;
		long const timers[] = { 90, 60, 30, 2, 1 };
		int index;

		fake_duel = TRUE;
		count_down();
		CHECK(beeps == 0 && respawns == 0, "a Duel plays %d beeps and %d respawn sounds", beeps, respawns);
		for (index = 0; index < (int)(sizeof(timers) / sizeof(timers[0])); index++)
		{
			timer = timers[index];
			player.respawn_timer = timer;
			game_engine_client_respawn_countdown(0);
			CHECK(beeps == 0 && respawns == 0, "a Duel plays a sound at %ld", timer);
		}
	}
	CASE("other-modes")
	{
		fake_duel = FALSE;
		count_down();
		CHECK(beeps == 3 && respawns == 1, "%d beeps and %d respawn sounds", beeps, respawns);
		CHECK(player.respawn_timer == 1, "the count stops at %ld", player.respawn_timer);
	}
	return 0;
}
