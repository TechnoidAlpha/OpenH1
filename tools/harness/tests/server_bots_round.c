/*
SERVER_BOTS_ROUND.C (test)

The bots of a game in progress as people come and go
(source/networking/network_server_manager.c). With FILL TO the bots and the
people make one number, so a person who joined took a bot out of the game:
in a Royale or Glassed round, where they can only watch, a bot still in the
fight, and in Duel one of the two fighting. A round keeps its bots now, and a
game with no free place gives up one that is out first. One the bots fill
starts with places to spare, a number every machine keeps from the start,
and the host's MAX PLAYERS, set again or changed, leaves that number alone.
test_server_bots_round.py takes the constants (config.inc), the server's
records (records.inc), Royale's and Duel's rules (rules.inc) and the code
(under_test.inc).
*/

#include "harness.h"
#include <wchar.h>

#define VALID_INDEX(index, count) ((index) >= 0 && (index) < (count))
#define MIN(a, b) ((a) > (b) ? (b) : (a))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define PIN(n, floor, ceiling) ((n) < (floor) ? (floor) : MIN((n), (ceiling)))
#define csmemset memset

#include "config.inc"
#include "rules.inc"

struct network_player
{
	signed char machine_index;
	signed char controller_index;
	signed char team_index;
	short primary_color_index;
	short player_list_index;
};

struct game_variant
{
	long game_engine_index;
	struct { boolean teams; } universal_variant;
};

struct game_variant_options { short mode; };

struct network_game
{
	wchar_t name[16];
	short player_count;
	byte maximum_players;
	struct game_variant variant;
	struct game_variant_options variant_options;
	struct network_player players[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
};

struct network_game_server
{
	short state;
	boolean sent_start_game_message;
	struct network_game game;
	boolean queued_player_valid;
	short waiting_player_count;
};

/* (only what the code reads) */
struct player_datum { boolean quit_out_of_game; };

#include "records.inc"

static struct network_game_server server;

/* ---------- the settings (bots.c) */

static struct { long count; boolean make_room; long fill_to; } settings;

enum { _bots_teams_even, _bots_teams_against };

static long bots_wanted_count(void) { return settings.count; }
static int bots_make_room(void) { return settings.make_room; }
static long bots_fill_to(void) { return settings.fill_to; }
static short bots_teams(void) { return _bots_teams_even; }
static int bots_play_game_engine(long game_engine_index) { (void)game_engine_index; return TRUE; }
boolean bots_match_bots_alone(void) { return FALSE; }
static int bots_machine_is_bot(long machine_index)
{
	return machine_index >= BOTS_FIRST_MACHINE && machine_index < BOTS_FIRST_MACHINE + BOTS_MAXIMUM;
}
static long bots_team(long bot_index, long players_team, long chosen_team)
{
	(void)bot_index; (void)players_team;
	return chosen_team;
}
static void bots_network_player(long bot_index, struct network_player *player)
{
	memset(player, NONE, sizeof(*player));
	player->machine_index = (signed char)(BOTS_FIRST_MACHINE + bot_index);
	player->controller_index = 0;
}

/* ---------- the game's players: a player's datum is its slot's index */

static struct player_datum players[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
static long scores[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
static long player_lists[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_LOCAL_PLAYERS];

static boolean network_player_is_valid(struct network_player *player)
{
	return player->machine_index >= 0 && player->controller_index >= 0;
}
static long *machine_get_player_list(long machine_index) { return player_lists[machine_index]; }
static long game_engine_network_player_score(long player_index) { return scores[player_index]; }
static struct player_datum *player_try_and_get(long player_index) { return &players[player_index]; }
static int bots_player_is_bot(long player_index)
{
	return bots_machine_is_bot(server.game.players[player_index].machine_index);
}
static long royale_player_of_slot(long slot)
{
	return VALID_INDEX(slot, HALO_PORT_MAXIMUM_NETWORK_PLAYERS) &&
		network_player_is_valid(&server.game.players[slot]) ? slot : NONE;
}

static boolean network_game_has_free_player_slot(struct network_game *game)
{
	return game->player_count < game->maximum_players;
}
static boolean network_game_add_player(struct network_game *game, struct network_player *player)
{
	long slot;

	if (game->player_count >= game->maximum_players)
		return FALSE;
	for (slot = 0; slot < HALO_PORT_MAXIMUM_NETWORK_PLAYERS; slot++)
	{
		if (!network_player_is_valid(&game->players[slot]))
		{
			player->player_list_index = (short)slot;
			game->players[slot] = *player;
			game->player_count++;
			player_lists[player->machine_index][player->controller_index] = slot;
			scores[slot] = 0;
			return TRUE;
		}
	}
	return FALSE;
}
static boolean network_game_remove_player(struct network_game *game, struct network_player *player)
{
	long slot;

	for (slot = 0; slot < HALO_PORT_MAXIMUM_NETWORK_PLAYERS; slot++)
	{
		if (game->players[slot].machine_index == player->machine_index &&
			game->players[slot].controller_index == player->controller_index)
		{
			player_lists[player->machine_index][player->controller_index] = NONE;
			memset(&game->players[slot], NONE, sizeof(game->players[slot]));
			game->player_count--;
			return TRUE;
		}
	}
	return FALSE;
}
static void get_unique_random_color(struct network_game_server *s, struct network_player *player)
{
	(void)s;
	player->primary_color_index = 0;
}

/* ---------- the clock, and what the server sends */

static unsigned long now_milliseconds = 100000;
static int quits;
static int joins;
/* the slot of the last bot told to go */
static long quit_slot = NONE;

static unsigned long system_milliseconds(void) { return now_milliseconds; }
static long game_time_get(void) { return (long)(now_milliseconds / 33); }
static void network_event(char const *text, ...) { (void)text; }
static boolean network_game_is_splitscreen_local(void) { return FALSE; }
static long network_party_held_slots(void) { return 0; }
static void *create_network_game_message(short type, void const *packet, long size)
{
	struct message_server_remove_player_ingame const *remove = packet;

	CHECK(type == _message_server_remove_player_ingame && size == sizeof(*remove), "message %d", type);
	quits++;
	quit_slot = remove->player.player_list_index;
	return &server;
}
static boolean network_game_server_send_message_to_all_machines(struct network_game_server *s, void *message)
{
	(void)s; (void)message;
	return TRUE;
}
static boolean network_game_server_send_player_joined_info_ingame(struct network_game_server *s,
	struct network_player *player)
{
	(void)s; (void)player;
	joins++;
	return TRUE;
}
static boolean network_game_server_send_game_data_pregame(struct network_game_server *s) { (void)s; return TRUE; }

/* ---------- the modes */

static struct
{
	struct royale_rules rules;
	struct royale_rules_settings settings;
} royale;

static struct { struct duel_rules rules; } duel;

static short game_modes_variant_mode(struct game_variant const *variant, struct game_variant_options const *options)
{
	(void)variant;
	return options->mode;
}
static boolean royale_active(void)
{
	return server.game.variant_options.mode == _game_mode_royale ||
		server.game.variant_options.mode == _game_mode_glassed;
}
static boolean duel_active(void) { return server.game.variant_options.mode == _game_mode_duel; }
static long duel_slot(long player_index)
{
	return player_index != NONE ? DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index) : NONE;
}

static void ustrncpy(wchar_t *to, void const *from, long count) { (void)from; memset(to, 0, count * sizeof(*to)); }
static struct network_game_server *global_network_game_server_get(void) { return &server; }
static struct { wchar_t name[16]; long maximum_players; } network_game_server_port_settings;
#include "under_test.inc"

/* ---------- the fixture */

enum { LOBBY_TICKS = 600 };

static struct network_game_server_bots_census census_now(void)
{
	struct network_game_server_bots_census census;

	network_game_server_port_bots_census(&server, &census);
	return census;
}

/* the server's word to a person who asks to join, and the join
(network_game_server_add_player_to_game): FALSE if they are refused */
static boolean person_joins(long machine_index)
{
	struct network_player player;

	if (!network_game_server_has_room_for_player(&server))
		return FALSE;
	memset(&player, 0, sizeof(player));
	player.machine_index = (signed char)machine_index;
	player.team_index = 0;
	network_game_server_port_bots_make_room(&server);
	CHECK(network_game_add_player(&server.game, &player), "told there is room, and no place: machine %ld", machine_index);
	return TRUE;
}

static void person_leaves(long machine_index)
{
	struct network_player player;

	memset(&player, 0, sizeof(player));
	player.machine_index = (signed char)machine_index;
	CHECK(network_game_remove_player(&server.game, &player), "fixture: no machine %ld", machine_index);
}

/* a game in progress with FILL TO: people in the first slots, then bots (of
the two teams in turn) */
static void game(short mode, long people, long bots, long maximum, long fill_to, boolean teams)
{
	long index;

	memset(&server, 0, sizeof(server));
	memset(&network_game_server_bots, 0, sizeof(network_game_server_bots));
	memset(server.game.players, NONE, sizeof(server.game.players));
	memset(player_lists, NONE, sizeof(player_lists));
	memset(players, 0, sizeof(players));
	memset(scores, 0, sizeof(scores));
	settings.count = BOTS_MAXIMUM;
	settings.make_room = TRUE;
	settings.fill_to = fill_to;
	server.state = _network_game_server_state_ingame;
	server.game.maximum_players = (byte)maximum;
	server.game.variant_options.mode = mode;
	server.game.variant.universal_variant.teams = teams;
	for (index = 0; index < people + bots; index++)
	{
		struct network_player player;

		if (index < people)
		{
			memset(&player, 0, sizeof(player));
			player.machine_index = (signed char)index;
		}
		else
			bots_network_player(index - people, &player);
		player.team_index = (signed char)(index & 1);
		CHECK(network_game_add_player(&server.game, &player), "fixture: no place %ld", index);
	}
	quits = joins = 0;
	quit_slot = NONE;
	royale_rules_reset(&royale.rules);
	memset(&royale.settings, 0, sizeof(royale.settings));
	memset(&duel, 0, sizeof(duel));
	duel.rules.fighter[0] = duel.rules.fighter[1] = NONE;
	/* (the server's last look at its bots) */
	network_game_server_bots.humans = people;
	network_game_server_port_bots_human_maximum(&server);
}

/* Royale's round in play: everyone alive, two by two in the slots' order */
static void round_in_play(void)
{
	long slot;

	royale.settings.lobby_ticks = LOBBY_TICKS;
	royale.settings.draws = TRUE;
	royale.rules.phase = ROYALE_RULES_PHASE_PLAY;
	for (slot = 0; slot < server.game.player_count; slot++)
	{
		royale.rules.slots[slot].state = ROYALE_RULES_ALIVE;
		royale.rules.slots[slot].squad = (byte)(slot / 2);
		royale.rules.squad_count = (byte)(slot / 2 + 1);
	}
}

static void passes(int count)
{
	while (count-- > 0)
	{
		network_game_server_port_bots_ingame(&server);
		now_milliseconds += 33;
	}
}

/* the game starts: every machine takes the host's record as it is then, and
keeps its number */
static long started_maximum;

static void starts(void)
{
	server.state = _network_game_server_state_pregame;
	server.sent_start_game_message = FALSE;
	network_game_server_port_bots_start_room(&server);
	started_maximum = server.game.maximum_players;
	server.sent_start_game_message = TRUE;
	server.state = _network_game_server_state_ingame;
}

/* the host's number the clients' still, and every player it has added there
too (network_game_add_player refuses one past the number) */
static void clients_agree(char const *when)
{
	CHECK(server.game.maximum_players == started_maximum, "%s: the host takes %d, its clients %ld", when,
		server.game.maximum_players, started_maximum);
	CHECK(server.game.player_count <= started_maximum, "%s: %d players, the clients take %ld", when,
		server.game.player_count, started_maximum);
}

static short const round_modes[] = { _game_mode_royale, _game_mode_glassed };

/* ---------- the cases */

/* one who joins in play watches: the bots stay, all of them, for good */
static void case_joiner_in_play(void)
{
	int index;

	for (index = 0; index < 2; index++)
	{
		game(round_modes[index], 1, 7, 16, 8, FALSE);
		round_in_play();
		CHECK(person_joins(1), "mode %d: refused with places free", round_modes[index]);
		passes(200);
		CHECK(census_now().bots == 7 && !quits, "mode %d: a bot left the round for one who watches (%d left, %d bots)",
			round_modes[index], quits, (int)census_now().bots);
	}
}

/* a person who leaves is not replaced: a bot back in play would only watch */
static void case_leaver_in_play(void)
{
	int index;

	for (index = 0; index < 2; index++)
	{
		game(round_modes[index], 2, 6, 16, 8, FALSE);
		round_in_play();
		passes(2);
		person_leaves(1);
		passes(400);
		CHECK(census_now().bots == 6 && !joins && !quits, "mode %d: %d bots came and %d went in play", round_modes[index],
			joins, quits);
	}
}

/* the round's own lobby, where a joiner plays: a bot makes room, until so
late that it would be drawn into a squad before it was gone */
static void case_lobby_phase(void)
{
	static struct { long left; int leave; } const looks[] = { { 300, 1 }, { 44, 1 }, { 43, 0 }, { 1, 0 } };
	int index;

	for (index = 0; index < 4; index++)
	{
		game(_game_mode_glassed, 1, 7, 16, 8, FALSE);
		royale.settings.lobby_ticks = LOBBY_TICKS;
		royale.rules.phase = ROYALE_RULES_PHASE_LOBBY;
		royale.rules.phase_time = LOBBY_TICKS - looks[index].left;
		CHECK(person_joins(1), "%s", "refused with places free");
		passes(1);
		CHECK(quits == looks[index].leave, "%ld ticks of the lobby left: %d bots left, not %d", looks[index].left, quits,
			looks[index].leave);
	}
}

/* with no person left the bots go, one a look, as in any game */
static void case_no_people(void)
{
	game(_game_mode_glassed, 1, 7, 16, 8, FALSE);
	round_in_play();
	person_leaves(0);
	passes(3);
	CHECK(census_now().bots == 4, "%d bots after three looks with nobody left", (int)census_now().bots);
	passes(10);
	CHECK(census_now().bots == 0, "%d bots play on with nobody left", (int)census_now().bots);
}

/* a full game: the one who joins gets in, and the bot already out goes, whose
score is the highest */
static void case_full_out_first(void)
{
	game(_game_mode_glassed, 1, 7, 8, 8, FALSE);
	round_in_play();
	royale.rules.slots[4].state = royale.rules.slots[5].state = ROYALE_RULES_ELIMINATED;
	scores[4] = 300;
	scores[5] = 301;
	CHECK(person_joins(1), "%s", "refused in a game with bots to spare");
	CHECK(quits == 1 && quit_slot == 4, "%d bots left, the last in slot %ld, not the one out in slot 4", quits, quit_slot);
	passes(200);
	CHECK(quits == 1, "%d bots left for one person", quits);
}

/* the order a full game gives its bots up in: one out for good; one whose
squadmate fights on; one in the fight with a mate in it too; the last of a
squad; then the same for a person's squadmates */
static void case_full_order(void)
{
	enum { PERSON_A, PERSON_B, PERSON_C, OUT, OUT_TOO, WATCHING, LAST, PAIR, PAIR_TOO, MATE_WATCHING, MATE_ALIVE, MATE_LAST };
	static struct { byte state; byte squad; long score; } const slots[] =
	{
		{ ROYALE_RULES_ALIVE, 0, 0 }, { ROYALE_RULES_ALIVE, 1, 0 }, { ROYALE_RULES_SPECTATING, 2, 0 },
		{ ROYALE_RULES_ELIMINATED, 3, 900 }, { ROYALE_RULES_ELIMINATED, 3, 901 },
		{ ROYALE_RULES_SPECTATING, 4, 800 }, { ROYALE_RULES_ALIVE, 4, 600 },
		{ ROYALE_RULES_ALIVE, 5, 700 }, { ROYALE_RULES_ALIVE, 5, 701 },
		{ ROYALE_RULES_SPECTATING, 0, 3 }, { ROYALE_RULES_ALIVE, 1, 2 }, { ROYALE_RULES_ALIVE, 2, 1 },
	};
	/* (once one of the pair goes the other is the last of its squad: the
	lower score of the two such) */
	static long const order[] = { OUT, OUT_TOO, WATCHING, PAIR, LAST, PAIR_TOO, MATE_WATCHING, MATE_ALIVE, MATE_LAST };
	long index;

	game(_game_mode_glassed, 3, 9, 12, 12, FALSE);
	royale.settings.draws = TRUE;
	royale.rules.phase = ROYALE_RULES_PHASE_PLAY;
	royale.rules.squad_count = 6;
	for (index = 0; index < 12; index++)
	{
		royale.rules.slots[index].state = slots[index].state;
		royale.rules.slots[index].squad = slots[index].squad;
		scores[index] = slots[index].score;
	}
	for (index = 0; index < 9; index++)
	{
		struct network_game_server_bots_census census = census_now();
		long slot = network_game_server_port_bots_leaver(&server, &census);

		CHECK(slot == order[index], "bot %ld to go: slot %ld, not %ld", index, slot, order[index]);
		CHECK(network_game_server_port_bots_leave(&server, slot), "slot %ld did not go", slot);
		royale_rules_leave(&royale.rules, &royale.settings, slot, NULL);
	}
}

/* Duel, where a joiner plays, in the line: a bot of the line goes, never a
fighter in the round's countdown or fight; one goes in the pause */
static void case_duel_line(void)
{
	game(_game_mode_duel, 1, 3, 16, 4, FALSE);
	duel.rules.fighter[0] = 1;
	duel.rules.fighter[1] = 2;
	duel.rules.phase = DUEL_RULES_PHASE_FIGHT;
	scores[3] = 9;
	CHECK(person_joins(1), "%s", "refused with places free");
	passes(1);
	CHECK(quits == 1 && quit_slot == 3, "%d bots left, slot %ld, not the one in the line", quits, quit_slot);
	CHECK(person_joins(2), "%s", "refused with places free");
	passes(100);
	CHECK(quits == 1, "%s", "a fighter was taken out of the fight");
	duel.rules.phase = DUEL_RULES_PHASE_COUNTDOWN;
	passes(100);
	CHECK(quits == 1, "%s", "a fighter was taken out of the countdown");
	duel.rules.phase = DUEL_RULES_PHASE_ROUND_OVER;
	passes(1);
	CHECK(quits == 2, "%d bots gone once the round was over, not 2", quits);
	passes(100);
	CHECK(quits == 2 && census_now().bots == 1, "%d bots gone for two people", quits);
}

/* another game: as before, a bot out as a person joins (of the larger team,
the lowest score) and one back a while after a person leaves */
static void case_slayer(void)
{
	game(_game_mode_none, 1, 7, 16, 8, FALSE);
	scores[1] = scores[2] = scores[3] = scores[5] = scores[6] = scores[7] = 5;
	scores[4] = 2;
	CHECK(person_joins(1), "%s", "refused with places free");
	passes(1);
	CHECK(quits == 1 && quit_slot == 4, "%d bots left, slot %ld, not the lowest score's", quits, quit_slot);
	passes(200);
	CHECK(quits == 1 && !joins, "%d bots left and %d came", quits, joins);
	person_leaves(1);
	passes(BOTS_RETURN_MILLISECONDS / 33 - 2);
	CHECK(!joins, "%s", "a bot back at once");
	passes(10);
	CHECK(joins == 1 && census_now().bots == 7, "%d bots back, %d in the game", joins, (int)census_now().bots);
	/* (teams: five bots on the second, one with the two people on the first) */
	game(_game_mode_none, 1, 6, 16, 7, TRUE);
	scores[1] = 4;
	scores[3] = 1;
	scores[5] = 3;
	server.game.players[2].team_index = server.game.players[4].team_index = 1;
	scores[2] = 2;
	scores[4] = 5;
	CHECK(person_joins(1), "%s", "refused with places free");
	passes(1);
	CHECK(quits == 1 && quit_slot == 3, "%d bots left, slot %ld, not the larger team's lowest score", quits, quit_slot);
}

/* 16 places filled to 16: one who joins in play has a place, and all the
bots, every one alive, stay; back in the lobby the number is the people's */
static void case_room_kept(void)
{
	int index;

	for (index = 0; index < 2; index++)
	{
		game(round_modes[index], 1, 15, 16, 16, FALSE);
		starts();
		round_in_play();
		CHECK(started_maximum == 32, "mode %d: starts with room for %ld", round_modes[index], started_maximum);
		CHECK(person_joins(1), "mode %d: refused with 15 bots in the game", round_modes[index]);
		passes(200);
		CHECK(!quits && census_now().bots == 15, "mode %d: %d bots left for one who watches", round_modes[index], quits);
		clients_agree("a joiner");
		server.state = _network_game_server_state_pregame;
		server.sent_start_game_message = FALSE;
		CHECK(network_game_server_port_bots_room(&server, 15) && server.game.maximum_players == 16,
			"mode %d: the lobby shows %d places", round_modes[index], server.game.maximum_players);
	}
}

/* a game started full of people, one gone in the round's lobby and a bot in
their place, then another person in play; and FILL TO raised in the round's
lobby: the host's number is the clients' all along */
static void case_numbers_agree(void)
{
	game(_game_mode_glassed, 16, 0, 16, 16, FALSE);
	starts();
	royale.settings.lobby_ticks = 30000;
	royale.rules.phase = ROYALE_RULES_PHASE_LOBBY;
	passes(2);
	person_leaves(3);
	passes(200);
	CHECK(joins == 1 && census_now().bots == 1, "%d bots came for the one who left", joins);
	clients_agree("a bot in the round's lobby");
	round_in_play();
	CHECK(person_joins(20), "%s", "refused with 15 people in a game of 16");
	passes(200);
	CHECK(!quits, "%s", "the bot left for one who watches");
	clients_agree("a person in play");
	game(_game_mode_glassed, 1, 7, 16, 8, FALSE);
	starts();
	royale.settings.lobby_ticks = 30000;
	royale.rules.phase = ROYALE_RULES_PHASE_LOBBY;
	settings.fill_to = 16;
	passes(2000);
	CHECK(census_now().bots == 15, "%d bots once FILL TO was raised", (int)census_now().bots);
	clients_agree("FILL TO raised in the round's lobby");
	round_in_play();
	CHECK(person_joins(20), "%s", "refused with one person in the game");
	clients_agree("a person in play");
}

/* the people's most is the host's still */
static void case_people_capped(void)
{
	game(_game_mode_glassed, 16, 0, 16, 16, FALSE);
	starts();
	round_in_play();
	CHECK(server.game.maximum_players > 16, "%s", "no places over the people's");
	CHECK(!person_joins(20), "%s", "a seventeenth person in a game of 16");
}

/* the other games' number as it was: FILL TO's the people's, ADD's with its
bots, in play too */
static void case_other_room(void)
{
	static short const modes[] = { _game_mode_none, _game_mode_duel };
	int index;

	for (index = 0; index < 2; index++)
	{
		game(modes[index], 1, 15, 16, 16, FALSE);
		starts();
		CHECK(started_maximum == 16, "mode %d: starts with room for %ld", modes[index], started_maximum);
	}
	game(_game_mode_none, 1, 4, 16, 16, FALSE);
	settings.make_room = FALSE;
	settings.count = 4;
	server.state = _network_game_server_state_pregame;
	network_game_server_port_bots_room(&server, 4);
	starts();
	CHECK(started_maximum == 20, "ADD 4: starts with room for %ld", started_maximum);
	settings.count = 3;
	passes(1);
	CHECK(quits == 1 && server.game.maximum_players == 19, "ADD's number in play is %d", server.game.maximum_players);
}

/* the session's most: no places over it, so the game is full, and the bot
out goes first */
static void case_top(void)
{
	game(_game_mode_glassed, 64, 64, 128, 128, FALSE);
	starts();
	round_in_play();
	CHECK(started_maximum == 128, "starts with room for %ld", started_maximum);
	royale.rules.slots[100].state = royale.rules.slots[101].state = ROYALE_RULES_ELIMINATED;
	scores[100] = 6400;
	scores[101] = 6401;
	/* (a second player of the first machine) */
	CHECK(person_joins(0), "%s", "refused with 64 bots in the game");
	CHECK(quits == 1 && quit_slot == 100, "%d bots left, slot %ld, not the one out", quits, quit_slot);
}

static long most(void) { return network_game_server_port_bots_human_maximum(&server); }
static void case_max_raised(void)
{
	game(_game_mode_glassed, 1, 7, 16, 8, FALSE);
	starts();
	round_in_play();
	network_game_server_port_set_settings(NULL, 24);
	CHECK(most() == 24, "MAX PLAYERS put to 24 in play is %ld", most());
	CHECK(server.game.maximum_players <= started_maximum, "the host takes %d, its clients %ld", server.game.maximum_players, started_maximum);
}
static void case_max_new_game(void)
{
	game(_game_mode_glassed, 1, 15, 16, 16, FALSE);
	starts();
	round_in_play();
	memset(&server, 0, sizeof(server));
	memset(server.game.players, NONE, sizeof(server.game.players));
	server.state = _network_game_server_state_pregame;
	server.game.variant_options.mode = _game_mode_glassed;
	network_game_server_port_settings.maximum_players = 32;
	network_game_server_port_settings_apply(&server);
	network_game_server_port_bots_room(&server, 0);
	CHECK(server.game.maximum_players == 32, "a new lobby of 32 has %d places", server.game.maximum_players);
}
/* a dedicated server's settings applied again in play, the number the same */
static void case_max_again(void)
{
	game(_game_mode_glassed, 1, 15, 16, 16, FALSE);
	starts();
	round_in_play();
	CHECK(person_joins(1), "%s", "refused");
	network_game_server_port_set_settings(NULL, 16);
	CHECK(most() == 16, "the people's most is %ld", most());
	CHECK(person_joins(2), "%s", "refused");
	passes(200);
	CHECK(!quits, "%d bots left for one who watches", quits);
	clients_agree("the settings applied again");
}
/* past what the clients hold: the host's number is never over theirs */
static void case_max_past(void)
{
	long machine;

	game(_game_mode_glassed, 1, 15, 16, 16, FALSE);
	starts();
	round_in_play();
	network_game_server_port_set_settings(NULL, 64);
	for (machine = 1; machine < 40; machine++)
		person_joins(machine);
	clients_agree("a raise past the clients' number");
}
/* another game, in play and with ADD: the new number, the bots' places over it at the next look */
static void case_max_slayer(void)
{
	game(_game_mode_none, 1, 4, 16, 16, FALSE);
	settings.make_room = FALSE;
	settings.count = 4;
	network_game_server_port_set_settings(NULL, 24);
	CHECK(most() == 24 && server.game.maximum_players == 24, "%ld and %d", most(), server.game.maximum_players);
	settings.count = 3;
	passes(1);
	CHECK(server.game.maximum_players == 27, "%d", server.game.maximum_players);
}

int main(int argc, char **argv)
{
	const char *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "joiner-in-play")) case_joiner_in_play();
	else if (!strcmp(name, "leaver-in-play")) case_leaver_in_play();
	else if (!strcmp(name, "lobby-phase")) case_lobby_phase();
	else if (!strcmp(name, "no-people")) case_no_people();
	else if (!strcmp(name, "full-out-first")) case_full_out_first();
	else if (!strcmp(name, "full-order")) case_full_order();
	else if (!strcmp(name, "duel-line")) case_duel_line();
	else if (!strcmp(name, "slayer")) case_slayer();
	else if (!strcmp(name, "room-kept")) case_room_kept();
	else if (!strcmp(name, "numbers-agree")) case_numbers_agree();
	else if (!strcmp(name, "people-capped")) case_people_capped();
	else if (!strcmp(name, "other-room")) case_other_room();
	else if (!strcmp(name, "top")) case_top();
	else if (!strcmp(name, "max-raised")) case_max_raised();
	else if (!strcmp(name, "max-new-game")) case_max_new_game();
	else if (!strcmp(name, "max-again")) case_max_again();
	else if (!strcmp(name, "max-past")) case_max_past();
	else if (!strcmp(name, "max-slayer")) case_max_slayer();
	else
	{
		fprintf(stderr, "no case %s\n", name);
		return 2;
	}
	return 0;
}
