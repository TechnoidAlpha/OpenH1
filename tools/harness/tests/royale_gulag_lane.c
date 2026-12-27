/*
ROYALE_GULAG_LANE.C (test)

The game's side of Royale's gulag (port/linux/game/royale_gulag.c): what the
host does each tick and at a death, and what a client takes of the host's
line. The line itself and its bytes are the real ones too; the players, the
units, the squads and the clock are stand-ins. test_royale_gulag_lane.py
takes the code (rules.inc, generated.inc).
*/

#include "harness.h"
#include <math.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define VALID_INDEX(index, count) ((index) >= 0 && (index) < (count))
#define csmemset memset
#define TICKS_PER_SECOND 30
#define MAXIMUM_NUMBER_OF_LOCAL_PLAYERS 4

enum { _object_dead_bit = 2, _error_silent = 0 };
struct player_datum { long unit_index; boolean quit_out_of_game; };
struct unit_datum { struct { unsigned long damage_flags; real body_vitality, shield_vitality; } object; };
struct data_iterator { long datum_index, next; };

#include "rules.inc"

struct royale_map_config { struct royale_gulag_arena gulag; };
struct royale_glassed_config
{
	short beam_shape, surge_stages;
	short gulag_wait_count;
	real gulag_wait_seconds[8];
	short gulag_alone_count;
	real gulag_alone_seconds[8];
	real gulag_closed_wait_seconds;
};
struct game_variant_options { boolean royale_gulag; };

/* ---------- the match */
#define PLAYERS 8
static struct player_datum fake_players[PLAYERS];
static boolean fake_client, fake_glassed;
static enum royale_phase fake_phase;
static long fake_time;
static short fake_squads[PLAYERS];
static long fake_spawns[PLAYERS];
static struct royale_glassed_config fake_ring = { ROYALE_BEAM_RING, 3 };

/* a player's datum index: an identifier over their slot */
static long player(long slot) { return (long)((0x101 + slot) << 16 | slot); }
static long slot_of(long player_index) { return DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index); }

static boolean royale_active(void) { return TRUE; }
static boolean royale_glassed(void) { return fake_glassed; }
static boolean network_game_distributed_client(void) { return fake_client; }
static enum royale_phase royale_phase(void) { return fake_phase; }
static long royale_match_time(void) { return fake_time; }
static long royale_seconds_to_ticks(real seconds) { return (long)(seconds * TICKS_PER_SECOND); }
static struct royale_glassed_config const *royale_glassed_config_get(void) { return fake_glassed ? &fake_ring : NULL; }
static boolean fake_closed;
static boolean royale_beam_gulag_closed(void) { return fake_closed; }
static short fake_surges;
static short royale_beam_surges_started(void) { return fake_surges; }
static char const *royale_test_setting(char const *name) { return NULL; }
static short royale_squad_of(long player_index) { return fake_squads[slot_of(player_index)]; }
static enum royale_player_state royale_player_state(long player_index) { return ROYALE_PLAYER_GULAG; }
static void royale_set_player_state(long player_index, enum royale_player_state state) { }
static void royale_insertion_ride(long player_index, short reason, long at) { }
static void royale_insertion_redeploy(long player_index) { }
static void royale_loot_owe_kit(long player_index) { }
static void royale_request_spawn(long player_index) { fake_spawns[slot_of(player_index)]++; }
static void error(short priority, char const *format, ...) { }
static void platform_log(char const *format, ...) { }
static struct player_datum *player_try_and_get(long player_index)
{
	return player_index == NONE ? NULL : &fake_players[slot_of(player_index)];
}
static long local_player_get_player_index(short local_player_index) { return NONE; }
static struct data_array *player_data;
static void data_iterator_new(struct data_iterator *iterator, struct data_array *data) { iterator->next = 0; }
static void *data_iterator_next(struct data_iterator *iterator)
{
	if (iterator->next >= PLAYERS)
		return NULL;
	iterator->datum_index = player(iterator->next);
	return &fake_players[iterator->next++];
}
/* (no one has a unit: the line's players, and a default win's until it comes) */
static struct unit_datum *unit_try_and_get(long unit_index) { return NULL; }
static struct unit_datum *unit_get(long unit_index) { return NULL; }
static void unit_kill(long unit_index) { }
static void object_get_origin(long object_index, real_point3d *origin) { }
static void player_teleport(long player_index, long other, real_point3d const *point) { }
/* (the screens' question, whether the match has a gulag: no one asks it here) */
static struct game_variant_options const fake_options = { TRUE };
static struct royale_map_config const *royale_map_config_get(void) { return NULL; }
static struct game_variant_options const *game_variant_options_get(void) { return &fake_options; }

/* (the match log's calls, kept as words in the order made) */
static char told[4096];
static void tell(char const *format, ...)
{
	size_t used = strlen(told);
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(told + used, sizeof(told) - used, format, arguments);
	va_end(arguments);
}
static struct royale_rules const *royale_rules_now(void) { return NULL; }
static void glassed_events_gulag_fight(struct royale_rules const *rules, long a, long b) { tell("fight %ld %ld;", a, b); }
static void glassed_events_gulag_how(long slot, short how, long versus)
{
	static char const *const names[] = { "kill", "time", "alone", "quit" };

	tell("how %ld %s %ld;", slot, names[how], versus);
}
static void glassed_events_gulag_odd(long slot, boolean odd) { tell("odd %ld %d;", slot, odd != 0); }
static void glassed_events_gulag_limit(long slot, char const *limit) { tell("limit %ld %s;", slot, limit); }

#include "generated.inc"

static void royale_gulag_arm_fighters(void) { }
static void royale_gulag_face_fighters(void) { }

/* a match begun: this machine's gulag as every map start leaves it */
static void match(boolean client, boolean glassed)
{
	static struct royale_map_config config;
	long slot;

	config.gulag.bounds.maximum.x = config.gulag.bounds.maximum.y = config.gulag.bounds.maximum.z = 10.0f;
	for (slot = 0; slot < PLAYERS; slot++)
	{
		fake_players[slot].unit_index = NONE;
		fake_players[slot].quit_out_of_game = FALSE;
		fake_spawns[slot] = 0;
	}
	fake_client = client;
	fake_glassed = glassed;
	fake_closed = FALSE;
	told[0] = 0;
	fake_phase = ROYALE_PHASE_PLAY;
	fake_time = 1000;
	royale_gulag_start(&config);
}

/* the host's line of the players in slots 0 to count - 1, who died in that
order, as it is sent: the bytes */
static long host_line(boolean glassed, long count, byte *buffer, long size)
{
	long slot;

	match(FALSE, glassed);
	for (slot = 0; slot < count; slot++)
		CHECK(royale_gulag_player_died(player(slot), NONE), "slot %ld not in the gulag's line", slot);
	return royale_gulag_write_network_state(buffer, size);
}

/* the host's line as a client has it */
static void client_line(boolean glassed, byte const *buffer, long size)
{
	match(TRUE, glassed);
	CHECK(royale_gulag_read_network_state(buffer, size) == size, "the host's line not read");
	royale_gulag_take_network_state();
}

static void ticks(long count)
{
	for (; count > 0; count--)
	{
		fake_time++;
		royale_gulag_tick();
	}
}

#define ALONE_TICKS ((long)(ROYALE_GULAG_ALONE_SECONDS * TICKS_PER_SECOND))

/* the host's: one waits alone, a tick short of the win by default, as a
phase comes */
static void alone_until(boolean glassed, enum royale_phase phase)
{
	match(FALSE, glassed);
	royale_gulag_player_died(player(0), NONE);
	ticks(ALONE_TICKS - 1);
	CHECK(!fake_spawns[0], "a win by default before its time");
	fake_phase = phase;
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	byte two[64], three[64];
	long two_size, three_size;

	/* (slots 0 and 1 one squad, 2 another) */
	memset(fake_squads, 0xFF, sizeof(fake_squads));
	fake_squads[0] = fake_squads[1] = 0;
	fake_squads[2] = 1;
	CASE("client-squads")
	{
		/* a client knows, as the host does, that squadmates in line do not
		fight, and who the first one's opponent is */
		two_size = host_line(TRUE, 2, two, sizeof(two));
		three_size = host_line(TRUE, 3, three, sizeof(three));
		client_line(TRUE, two, two_size);
		CHECK(royale_gulag_queue_place(&royale_gulag.queue, player(1)) == 1, "the second not second in a client's line");
		CHECK(royale_gulag_queue_opponent_place(&royale_gulag.queue) == NONE,
			"a client has a squadmate as the first one's opponent, place %d",
			royale_gulag_queue_opponent_place(&royale_gulag.queue));
		client_line(TRUE, three, three_size);
		CHECK(royale_gulag_queue_opponent_place(&royale_gulag.queue) == 2, "the opponent's place on a client is %d",
			royale_gulag_queue_opponent_place(&royale_gulag.queue));
		/* Royale's line has no squads: anyone fights anyone */
		two_size = host_line(FALSE, 2, two, sizeof(two));
		client_line(FALSE, two, two_size);
		CHECK(royale_gulag.queue.squad[0] == 0xFF && royale_gulag.queue.squad[1] == 0xFF, "Royale's line given squads");
		CHECK(royale_gulag_queue_opponent_place(&royale_gulag.queue) == 1, "Royale's opponent's place on a client is %d",
			royale_gulag_queue_opponent_place(&royale_gulag.queue));
		return 0;
	}
	CASE("died-squads")
	{
		/* the host's own note of them, as each dies */
		match(FALSE, TRUE);
		royale_gulag_player_died(player(2), NONE);
		royale_gulag_player_died(player(3), NONE);
		CHECK(royale_gulag.queue.squad[2] == 1, "a squad noted as %d", royale_gulag.queue.squad[2]);
		CHECK(royale_gulag.queue.squad[3] == 0xFF, "a player with no squad noted as %d", royale_gulag.queue.squad[3]);
		CHECK(royale_gulag.queue.squad[0] == 0xFF, "a player who has not died noted");
		match(FALSE, FALSE);
		royale_gulag_player_died(player(2), NONE);
		CHECK(royale_gulag.queue.squad[2] == 0xFF, "Royale's line given a squad");
		return 0;
	}
	CASE("results-still")
	{
		/* the round decided: they wait on in the line, and are not spawned */
		alone_until(TRUE, ROYALE_PHASE_RESULTS);
		ticks(30 * TICKS_PER_SECOND);
		CHECK(!fake_spawns[0], "a unit asked for behind the results");
		CHECK(royale_gulag_queue_place(&royale_gulag.queue, player(0)) == 0, "out of the line in the results");
		return 0;
	}
	CASE("results-royale")
	{
		/* (Royale's line runs on, as it did) */
		alone_until(FALSE, ROYALE_PHASE_RESULTS);
		ticks(1);
		CHECK(fake_spawns[0] == 1, "Royale's win by default in the results: %ld units asked for", fake_spawns[0]);
		return 0;
	}
	CASE("play-default")
	{
		alone_until(TRUE, ROYALE_PHASE_PLAY);
		ticks(1);
		CHECK(fake_spawns[0] == 1, "a win by default in play: %ld units asked for", fake_spawns[0]);
		alone_until(TRUE, ROYALE_PHASE_ENDGAME);
		ticks(1);
		CHECK(fake_spawns[0] == 1, "a win by default in the endgame: %ld units asked for", fake_spawns[0]);
		return 0;
	}
	CASE("results-leave")
	{
		/* (one who quits in the results still leaves the line) */
		alone_until(TRUE, ROYALE_PHASE_RESULTS);
		ticks(5);
		fake_players[0].quit_out_of_game = TRUE;
		ticks(1);
		CHECK(!royale_gulag.queue.waiting_count, "a player who quit still in the line");
		return 0;
	}
	CASE("client-next")
	{
		short host[ROYALE_MAXIMUM_PLAYERS], client[ROYALE_MAXIMUM_PLAYERS];

		/* two squadmates and an enemy: one odd, the others next, on a client
		as on the host */
		three_size = host_line(TRUE, 3, three, sizeof(three));
		royale_gulag_queue_plan(&royale_gulag.queue, host);
		client_line(TRUE, three, three_size);
		royale_gulag_queue_plan(&royale_gulag.queue, client);
		CHECK(host[0] == 0 && host[1] == NONE && host[2] == 0, "the host's plan: %d %d %d", host[0], host[1], host[2]);
		CHECK(!memcmp(host, client, sizeof(host)), "a client's plan is not the host's: %d %d %d", client[0], client[1],
			client[2]);
		return 0;
	}
	CASE("royale-no-waits")
	{
		long slot;

		match(FALSE, FALSE);
		for (slot = 0; slot < 3; slot++)
			royale_gulag_player_died(player(slot), NONE);
		/* (the third waits out the fight: Royale lets no one out during one) */
		ticks(55 * TICKS_PER_SECOND);
		CHECK(!fake_spawns[2] && royale_gulag.queue.wait_end[2] == ROYALE_GULAG_NO_END, "Royale's line clocked");
		CHECK(!royale_gulag.waits.count, "Royale's line has waits");
		return 0;
	}
	CASE("told")
	{
		long slot;

		/* 0 and 2 fight, 1 has nobody: odd as it comes, and let out while the
		fight goes on */
		match(FALSE, TRUE);
		royale_gulag_player_died(player(0), NONE);
		ticks(1);
		royale_gulag_player_died(player(1), NONE);
		royale_gulag_player_died(player(2), NONE);
		CHECK(strstr(told, "odd 0 1;") && strstr(told, "odd 1 1;") && strstr(told, "odd 2 0;"), "odd: %s", told);
		ticks(1);
		CHECK(strstr(told, "fight 0 2;"), "the fight: %s", told);
		told[0] = 0;
		ticks(46 * TICKS_PER_SECOND);
		CHECK(!strcmp(told, "how 1 alone -1;limit 1 long;"), "a default win during a fight: %s", told);
		/* the fight runs out its time */
		told[0] = 0;
		ticks((long)(ROYALE_GULAG_FIGHT_SECONDS * TICKS_PER_SECOND));
		CHECK(strstr(told, "how 0 time 2;how 2 time 0;"), "time up: %s", told);
		/* a kill, then a quit */
		for (slot = 0; slot < 2; slot++)
		{
			match(FALSE, TRUE);
			royale_gulag_player_died(player(0), NONE);
			royale_gulag_player_died(player(2), NONE);
			ticks(1);
			told[0] = 0;
			if (!slot)
			{
				royale_gulag_player_died(player(2), player(0));
				CHECK(!strcmp(told, "how 0 kill 2;how 2 kill 0;"), "a kill: %s", told);
			}
			else
			{
				fake_players[2].quit_out_of_game = TRUE;
				ticks(1);
				CHECK(!strcmp(told, "how 0 quit 2;"), "a quit: %s", told);
			}
		}
		/* alone in an empty gulag, and in a closed one */
		for (slot = 0; slot < 2; slot++)
		{
			match(FALSE, TRUE);
			royale_gulag_player_died(player(0), NONE);
			fake_closed = slot == 1;
			ticks(21 * TICKS_PER_SECOND);
			CHECK(strstr(told, slot ? "limit 0 closed;" : "limit 0 empty;"), "%s: %s", slot ? "closed" : "empty", told);
		}
		return 0;
	}
	CASE("tick-hands")
	{
		/* one alone with two surges started is held that far down the island
		file's list, and once the gulag closes by its closed wait */
		fake_ring.gulag_alone_count = 3;
		fake_ring.gulag_alone_seconds[0] = 20.0f;
		fake_ring.gulag_alone_seconds[1] = 15.0f;
		fake_ring.gulag_alone_seconds[2] = 10.0f;
		fake_ring.gulag_closed_wait_seconds = 4.0f;
		fake_surges = 2;
		match(FALSE, TRUE);
		royale_gulag_player_died(player(0), NONE);
		ticks(1);
		CHECK(royale_gulag.queue.wait_end[0] == fake_time - 1 + 10 * TICKS_PER_SECOND,
			"with two surges started the wait ends %ld ticks on", royale_gulag.queue.wait_end[0] - fake_time);
		fake_closed = TRUE;
		ticks(1);
		CHECK(royale_gulag.queue.wait_end[0] == fake_time - 1 + 4 * TICKS_PER_SECOND,
			"with the gulag closed the wait ends %ld ticks on", royale_gulag.queue.wait_end[0] - fake_time);
		return 0;
	}
	CASE("client-wait")
	{
		byte line[64], waits[16];
		long line_size, waits_size, host, at;

		/* one alone for three seconds, as the host sends it */
		match(FALSE, TRUE);
		royale_gulag_player_died(player(0), NONE);
		ticks(3 * TICKS_PER_SECOND);
		host = royale_gulag_wait_seconds(player(0));
		CHECK(host == 17, "the host shows %ld", host);
		CHECK(royale_gulag_wait_seconds(player(1)) == NONE, "a wait for one not in line");
		line_size = royale_gulag_write_network_state(line, sizeof(line));
		waits_size = royale_gulag_write_waits(waits, sizeof(waits));
		CHECK(waits_size == 6, "the waits take %ld bytes", waits_size);
		at = fake_time;
		match(TRUE, TRUE);
		fake_time = at;
		CHECK(royale_gulag_read_network_state(line, line_size) == line_size &&
			royale_gulag_read_waits(waits, waits_size) == waits_size, "not read");
		royale_gulag_take_network_state();
		CHECK(royale_gulag_wait_seconds(player(0)) == host, "a client shows %ld, the host %ld",
			royale_gulag_wait_seconds(player(0)), host);
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
