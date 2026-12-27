/*
ROYALE.C

Royale, GOAT H1's battle royale (royale.h), a mode of free for all Slayer
(game_modes.c): squads of two, no respawns, downs and revives, the gulag,
the last squad alive wins.

The rules are royale_rules.c's, run by the host each tick (the game engine's
update, before the objects move); the host sends its clients the whole state
after Slayer's (game_engine_write_network_state), so every machine's HUD,
spectating and lanes read the same phases, squads and player states. A
player's slot is their absolute player index, as Infection's.

What core does in the game:
- spawning (game_engine_should_spawn_player): everyone spawns in the LOBBY
  (and respawns there); after it only a player a lane asked for
  (royale_request_spawn: the gulag's, insertion's redeploy).
- a lethal hit (damage.c) on an ALIVE player with a squadmate standing downs
  them: their unit keeps a little health, no shields, and crawls (crouched,
  slow, no weapons: royale_player_control); a hit on the downed kills them.
- a squadmate's held action within ROYALE_REVIVE_RADIUS revives; a downed
  player not revived in time bleeds out (their unit killed, no one's kill).
- a death goes to the gulag lane, then the player is out: they watch their
  squadmate (dead_spectate.c) and the Spartan link shows them their squad.
- RESULTS: the placements and kills over the screen, then the game ends.
- the lanes: each one's start on the game's first tick, tick each tick on
  every machine, draw in each local player's HUD (royale_lanes_stub.c gives
  a lane not linked in nothing to do).

Tests (a network test's run alone: royale_test_setting): HALO_ROYALE_LOBBY_SECONDS
and HALO_ROYALE_RESULTS_SECONDS shorten the lobby and the results,
HALO_ROYALE_TEST_END ends the match early, HALO_ROYALE_MAP_CONFIG=<file>
reads a map config from a file, HALO_ROYALE_BRING_BACK brings a Glassed
player out watching their squadmate back by a ride (royale_test_bring_back),
HALO_ROYALE_RETURN_NO_UNIT withholds that player's unit,
HALO_ROYALE_BEACON_CALL makes a squad call a Pelican at a beacon
(royale_beacon_test_call), and HALO_ROYALE_TEST_DROP_SPENT has a client
pass over the squads' spent calls it is sent (a planted fault).

Glassed's beacons (royale.h's royale_beacon_*): the host counts each call
held, as a revive's, and brings the mate back by a beacon's ride; it sends
the squads' spent calls and the calls being held after the map config's
hash. Every machine makes its own uplink at each beacon and works out from
the fire it models when a beacon goes dark.
*/

#include "cseries.h"
#include "cutscene/cinematics.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "game/players.h"
#include "interface/hud.h"
#include "interface/hud_draw.h"
#include "interface/hud_messaging.h"
#include "main/main.h"
#include "math/real_math.h"
#include "memory/data.h"
#include "networking/network_game_globals.h"
#include "objects/object_definitions.h"
#include "objects/objects.h"
#include "rasterizer/rasterizer.h"
#include "render/render.h"
#include "render/render_camera_projection.h"
#include "scenario/scenario.h"
#include "tag_files/tag_groups.h"
#include "text/draw_string.h"
#include "text/font_group.h"
#include "text/unicode.h"
#include "units/units.h"
#include "units/unit_control_data.h"
#include "bots.h"
#include "bots_royale_rules.h"
#include "game_modes.h"
#include "network_coop.h"
#include "glassed_ai.h"
#include "glassed_events.h"
#include "glassed_map.h"
#include "glassed_screen.h"
#include "network_distributed.h"
#include "network_standard.h"
#include "pool_watch.h"
#include "royale.h"
#include "royale_gulag.h"
#include "royale_beam.h"
#include "royale_rules.h"
#include "royale_audio.h"
#include "royale_cinema.h"
#include "royale_fx.h"
#include "royale_hud.h"
#include "royale_insertion.h"

#include <stdlib.h>
#include <string.h>

/* port/linux/src/port_config.c */
int config_boolean(char const *name);

void platform_log(char const *format, ...);
long game_engine_slayer_write_network_state(byte *buffer, long size);
boolean game_engine_slayer_read_network_state(byte const *buffer, long size, boolean first);
unsigned long game_options_random_seed(void);

/* a downed unit's health (of its maximum), and a revived one's */
#define ROYALE_DOWNED_HEALTH 0.3f
#define ROYALE_REVIVED_HEALTH 0.5f
/* how fast the downed crawl (of a walk) */
#define ROYALE_CRAWL_SPEED 0.3f
#define ROYALE_LOBBY_SECONDS 20
#define ROYALE_INSERTION_SECONDS 120
#define ROYALE_RESULTS_SECONDS 15
/* ENDGAME at this many squads alive or fewer */
#define ROYALE_ENDGAME_SQUADS 3
/* Slayer's score to win, never reached: Royale ends by its own rules */
#define ROYALE_NO_SCORE_TO_WIN 30000
/* a player in the fight with no unit this long after the drop is out */
#define ROYALE_UNITLESS_SECONDS 5
/* (Glassed's) the longest a spawn asked for holds that rule off: a slot
brought back whose unit never comes goes out, or its squad would count as
alive for good and the round never end */
#define ROYALE_SPAWN_WAIT_SECONDS 10
/* (a test's) the latest match second a test's switch may name: a day */
#define ROYALE_TEST_MAXIMUM_SECOND 86400
/* (Glassed's beacons) the calls held at once (one a squad, at most a few
beacons: more waits), how far above or below a beacon a caller may stand,
and its uplink: the scenery made at each, this far to its side (the way
inland, to the land's middle, turned a quarter to the left), off the
ground a caller stands on and a rider comes down on */
#define ROYALE_BEACON_MAXIMUM_CALLS 8
#define ROYALE_BEACON_REACH_HEIGHT 2.0f
#define ROYALE_BEACON_UPLINK_TAG "scenery\\c_uplink\\c_uplink"
#define ROYALE_BEACON_UPLINK_SIDE 1.5f

/* (Glassed's beacons) a call held at a beacon: the host's, sent (the caller,
the beacon, when it began); the host's own (the caller's health and shields
at the last tick: a hit breaks the call; a test's call, which asks no action
held or reach) */
struct royale_beacon_call
{
	long slot; /* NONE: no call */
	short beacon;
	long start; /* the match tick it began */
	real vitality;
	boolean forced;
};

static struct
{
	struct game_engine engine;
	struct game_engine slayer;
	struct royale_rules rules;
	struct royale_rules_settings settings;
	struct royale_map_config config;
	/* a Glassed game's own keys of its map file (zero in a Royale game) */
	struct royale_glassed_config glassed;
	boolean config_loaded;
	/* the lanes started (the game's first update) */
	boolean started;
	boolean results_logged;
	long test_end_ticks;
	/* (a test's, the host's: royale_test_bring_back) the match tick a return
	is asked from (0 never), the slot asked for (NONE: the first watching),
	the beacon flown over (NONE: the file's first, if it has one), whether it
	has been asked, and the slot brought back until its landing's kit is
	logged (NONE none) */
	long test_bring_back_ticks;
	long test_bring_back_slot;
	long test_bring_back_beacon;
	boolean test_bring_back_asked;
	long test_returned_slot;
	/* (a test's, the host's: HALO_ROYALE_RETURN_NO_UNIT) the next return's
	unit never spawns, and the slot it is withheld from (NONE none) */
	boolean test_withhold_unit;
	long test_withheld_slot;
	/* (Glassed's beacons) each squad's call of the match spent, and the
	calls being held: the host's, sent (royale_beacon_write); a client's,
	taken with the rest of its host's state */
	boolean beacon_spent[ROYALE_RULES_MAXIMUM_SQUADS];
	struct royale_beacon_call calls[ROYALE_BEACON_MAXIMUM_CALLS];
	/* every machine's: the beacons gone dark, and the squads' spent calls
	and the calls held as last logged (royale_beacon_update); the uplinks
	made; the slots a call brought back (out to aboard seen), for their
	banner until they are down on the island */
	boolean beacon_dark[ROYALE_GLASSED_MAXIMUM_BEACONS];
	boolean logged_spent[ROYALE_RULES_MAXIMUM_SQUADS];
	struct royale_beacon_call logged_calls[ROYALE_BEACON_MAXIMUM_CALLS];
	boolean beacon_uplinks_made;
	long beacon_uplinks[ROYALE_GLASSED_MAXIMUM_BEACONS];
	boolean returning[ROYALE_RULES_MAXIMUM_SLOTS];
	/* (a test's, the host's: HALO_ROYALE_BEACON_CALL) the match tick a
	squad's call is forced from (0 never), its slot, the beacon (NONE: the
	nearest lit), whether it has begun, and the last refusal logged; (a
	client's: HALO_ROYALE_TEST_DROP_SPENT) the spent calls passed over */
	long test_call_ticks;
	long test_call_slot;
	long test_call_beacon;
	boolean test_call_started;
	char const *test_call_told;
	boolean test_drop_spent;
	/* this tick's: who holds action (players.c), who revives whom, the
	rules' events */
	boolean action_held[ROYALE_RULES_MAXIMUM_SLOTS];
	long reviver[ROYALE_RULES_MAXIMUM_SLOTS];
	byte events[ROYALE_RULES_MAXIMUM_SLOTS];
	/* the host's: a spawn asked for (royale_request_spawn), and the unit
	killed by a bleed-out */
	boolean spawn_requested[ROYALE_RULES_MAXIMUM_SLOTS];
	long bled_unit[ROYALE_RULES_MAXIMUM_SLOTS];
	/* the host's: ticks a player in the fight has had no unit, and (Glassed's)
	ticks such a player has waited on a spawn asked for */
	long unitless_ticks[ROYALE_RULES_MAXIMUM_SLOTS];
	long spawn_waited_ticks[ROYALE_RULES_MAXIMUM_SLOTS];
	/* the host's: the player who holds each slot, NONE before anyone (a
	player keeps theirs all match: royale_take_player) */
	long slot_player[ROYALE_RULES_MAXIMUM_SLOTS];
	/* the host's: the clock's bytes at the end of the state last written
	(royale_network_state_clock_size); a client's: the host's clock taken */
	long clock_bytes;
	boolean clock_taken;
	/* every machine's: the states and phase last logged (royale_log_changes),
	and a client's states taken and clocks put right */
	byte logged_state[ROYALE_RULES_MAXIMUM_SLOTS];
	byte logged_phase;
	long states_taken;
	long clock_corrections;
	/* the hash of this machine's map config (royale_map_config_hash): the
	host's goes in the state; a client's that differs is told once */
	unsigned long config_hash;
	boolean config_mismatch_told;
} royale;

static void royale_beacon_clear(void);

/* (the rules, the gulag and the lanes by player slot: every player the
port allows) */
typedef char royale_slots_cover_players[ROYALE_RULES_MAXIMUM_SLOTS == ROYALE_MAXIMUM_PLAYERS &&
	ROYALE_MAXIMUM_PLAYERS >= HALO_PORT_MAXIMUM_NETWORK_PLAYERS ? 1 : -1];

/* ---- slots and players */

static long royale_slot(
	long player_index)
{
	long slot;

	if (player_index == NONE)
		return NONE;
	slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);
	return VALID_INDEX(slot, ROYALE_RULES_MAXIMUM_SLOTS) ? slot : NONE;
}

/* the player of a slot, NONE if none */
static long royale_player_of_slot(
	long slot)
{
	struct data_iterator iterator;

	if (!VALID_INDEX(slot, ROYALE_RULES_MAXIMUM_SLOTS))
		return NONE;
	data_iterator_new(&iterator, player_data);
	while (data_iterator_next(&iterator))
	{
		if (DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index) == slot)
			return iterator.datum_index;
	}
	return NONE;
}

static struct royale_rules_slot const *royale_entry(
	long player_index)
{
	long slot = royale_slot(player_index);

	return slot == NONE ? NULL : &royale.rules.slots[slot];
}

/* a player's living unit, NONE if none */
static long royale_living_unit(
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

/* ---- the interface (royale.h) */

boolean royale_enabled(
	void)
{
	return config_boolean("game.royale") != 0;
}

boolean royale_game_allowed(
	void)
{
	/* (a Standard game's host or client, or a game of this machine alone;
	the host's or this machine's game.royale on, as a client plays its
	host's game and a film its recording's) */
	return network_standard_simulation_fixes() &&
		(royale_enabled() || network_game_distributed_client() ||
			game_connection() == _game_connection_film_playback);
}

boolean royale_glassed_enabled(
	void)
{
	return config_boolean("game.glassed") != 0;
}

boolean royale_glassed_allowed(
	void)
{
	/* (as Royale's, by game.glassed) */
	return network_standard_simulation_fixes() &&
		(royale_glassed_enabled() || network_game_distributed_client() ||
			game_connection() == _game_connection_film_playback);
}

boolean royale_active(
	void)
{
	short mode = game_modes_mode();

	return mode == _game_mode_royale || mode == _game_mode_glassed;
}

boolean royale_glassed(
	void)
{
	return game_modes_mode() == _game_mode_glassed;
}

/* (pure) the squads are of one player each: the gametype's solos, unless two
share a squad or, before the draw, more have joined than there are squads
(royale_rules_draw_squads pairs them) */
static boolean royale_solos_rule(
	struct royale_rules const *rules,
	short squad_size)
{
	boolean taken[ROYALE_RULES_MAXIMUM_SQUADS];
	long joined = 0;
	long slot;

	if (squad_size != 1)
		return FALSE;
	csmemset(taken, 0, sizeof(taken));
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		byte squad = rules->slots[slot].squad;

		joined += rules->slots[slot].state != ROYALE_RULES_NONE ? 1 : 0;
		if (squad >= ROYALE_RULES_MAXIMUM_SQUADS)
			continue;
		if (taken[squad])
			return FALSE;
		taken[squad] = TRUE;
	}
	return rules->phase != ROYALE_RULES_PHASE_LOBBY || joined <= ROYALE_RULES_MAXIMUM_SQUADS;
}

boolean royale_solos(
	void)
{
	return royale_glassed() && royale_solos_rule(&royale.rules, royale.settings.squad_size);
}

enum royale_phase royale_phase(
	void)
{
	if (!royale_active())
		return ROYALE_PHASE_NONE;
	return royale.rules.phase >= ROYALE_RULES_PHASE_RESULTS ? ROYALE_PHASE_RESULTS : (enum royale_phase)royale.rules.phase;
}

boolean royale_player_watching(
	long player_index)
{
	enum royale_player_state state = royale_player_state(player_index);

	/* (ROYALE_PHASE_NONE outside Royale: below every phase) */
	return royale_phase() >= ROYALE_PHASE_INSERTION && (state == ROYALE_PLAYER_NONE ||
		state == ROYALE_PLAYER_SPECTATING || state == ROYALE_PLAYER_ELIMINATED);
}

long royale_phase_time(void) { return royale_active() ? royale.rules.phase_time : 0; }
long royale_match_time(void) { return royale_active() ? royale.rules.match_time : 0; }

short royale_squad_of(
	long player_index)
{
	struct royale_rules_slot const *entry = royale_entry(player_index);

	return royale_active() && entry && entry->squad != 0xFF ? entry->squad : NONE;
}

boolean royale_squad_alive(
	short squad)
{
	return royale_active() && royale_rules_squad_alive(&royale.rules, squad);
}

long royale_squad_member(
	short squad,
	short seat)
{
	long slot;
	short seen = 0;

	if (!royale_active() || squad == NONE)
		return NONE;
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		if (royale.rules.slots[slot].squad == squad && seen++ == seat)
			return royale_player_of_slot(slot);
	}
	return NONE;
}

long royale_squadmate_of(
	long player_index)
{
	long slot = royale_slot(player_index);

	if (!royale_active() || slot == NONE)
		return NONE;
	return royale_player_of_slot(royale_rules_squadmate(&royale.rules, slot));
}

/* (each player of a Glassed game has a team of their own, so the teams alone
call mates enemies; from the squads every machine has, so a client offers what
its host allows) */
boolean royale_glassed_mates(
	long player_index,
	long other_index)
{
	short squad = royale_glassed() ? royale_squad_of(player_index) : NONE;

	return squad != NONE && player_index != other_index && squad == royale_squad_of(other_index);
}

short royale_squad_count(void) { return royale_active() ? royale.rules.squad_count : 0; }
short royale_squads_alive(void) { return royale_active() ? royale.rules.squads_alive : 0; }

enum royale_player_state royale_player_state(
	long player_index)
{
	struct royale_rules_slot const *entry = royale_entry(player_index);

	if (!royale_active() || !entry || entry->state == ROYALE_RULES_NONE)
		return ROYALE_PLAYER_NONE;
	return (enum royale_player_state)entry->state;
}

struct royale_rules const *royale_rules_now(
	void)
{
	return &royale.rules;
}

long royale_slot_player(
	long slot)
{
	return VALID_INDEX(slot, ROYALE_RULES_MAXIMUM_SLOTS) ? royale.slot_player[slot] : NONE;
}

void royale_set_player_state(
	long player_index,
	enum royale_player_state state)
{
	long slot = royale_slot(player_index);

	/* (the host's: its clients take its state) */
	if (!royale_active() || slot == NONE || network_game_distributed_client() || state < 0 ||
		state >= NUMBER_OF_ROYALE_PLAYER_STATES)
	{
		return;
	}
	royale_rules_set_state(&royale.rules, &royale.settings, slot, (byte)state);
	glassed_events_scan(&royale.rules, royale.slot_player, _glassed_events_by_lane);
}

long royale_downed_ticks_left(
	long player_index)
{
	struct royale_rules_slot const *entry = royale_entry(player_index);

	return royale_active() && entry && entry->state == ROYALE_RULES_DOWNED ? entry->downed_ticks : 0;
}

real royale_revive_progress(
	long player_index)
{
	struct royale_rules_slot const *entry = royale_entry(player_index);

	if (!royale_active() || !entry || entry->state != ROYALE_RULES_DOWNED || entry->reviver == 0xFF ||
		royale.settings.revive_ticks <= 0)
	{
		return 0.0f;
	}
	return PIN((real)entry->revive_ticks / (real)royale.settings.revive_ticks, 0.0f, 1.0f);
}

long royale_spectate_target(
	long player_index)
{
	long mate;

	if (royale_player_state(player_index) != ROYALE_PLAYER_SPECTATING)
		return NONE;
	mate = royale_squadmate_of(player_index);
	return royale_living_unit(mate) != NONE ? mate : NONE;
}

enum royale_reclaimer_result royale_player_reclaimer(
	long player_index)
{
	struct royale_rules_slot const *entry = royale_entry(player_index);

	return royale_active() && entry ? (enum royale_reclaimer_result)entry->reclaimer : ROYALE_RECLAIMER_NONE;
}

/* (the rules' results are royale.h's) */
typedef char royale_reclaimer_results_alike[ROYALE_RULES_RECLAIMER_WON == ROYALE_RECLAIMER_WON &&
	ROYALE_RULES_RECLAIMER_LOST == ROYALE_RECLAIMER_LOST ? 1 : -1];

short royale_squad_placement(
	short squad)
{
	return royale_active() && VALID_INDEX(squad, ROYALE_RULES_MAXIMUM_SQUADS) ? royale.rules.placement[squad] : 0;
}

short royale_player_kills(
	long player_index)
{
	struct royale_rules_slot const *entry = royale_entry(player_index);

	return royale_active() && entry ? entry->kills : 0;
}

short royale_winning_squad(
	void)
{
	return royale_active() && royale.rules.phase >= ROYALE_RULES_PHASE_RESULTS && royale.rules.winner != 0xFF ?
		royale.rules.winner : NONE;
}

short royale_round_drawn(
	void)
{
	return royale_active() ? royale_rules_drawn(&royale.rules) : 0;
}

boolean royale_squad_drew(
	short squad)
{
	return royale_round_drawn() > 0 && squad != NONE && royale_squad_placement(squad) == 1;
}

boolean royale_round_none_left(
	void)
{
	return royale_active() && royale_glassed() && royale_rules_none_left(&royale.rules);
}

struct royale_map_config const *royale_map_config_get(
	void)
{
	return royale_active() ? &royale.config : NULL;
}

struct royale_glassed_config const *royale_glassed_config_get(
	void)
{
	return royale_glassed() ? &royale.glassed : NULL;
}

short royale_glassed_beacon_count(
	void)
{
	return royale_glassed() ? royale.glassed.beacon_count : 0;
}

boolean royale_glassed_beacon(
	short index,
	real_point3d *position)
{
	if (!VALID_INDEX(index, royale_glassed_beacon_count()))
		return FALSE;
	*position = royale.glassed.beacons[index];
	return TRUE;
}

long royale_seconds_to_ticks(
	real seconds)
{
	return (long)(seconds * TICKS_PER_SECOND + 0.5f);
}

long royale_revive_ticks(void) { return royale.settings.revive_ticks; }
long royale_bleed_out_ticks(void) { return royale.settings.bleed_out_ticks; }

unsigned long royale_match_seed(
	void)
{
	return game_options_random_seed();
}

void royale_request_spawn(
	long player_index)
{
	long slot = royale_slot(player_index);

	if (slot != NONE)
		royale.spawn_requested[slot] = TRUE;
}

/* ---- the bots (network_server_manager.c) */

boolean royale_bots_settled(
	long quit_ticks)
{
	/* (ten ticks more, so the leaving and the draw are never on one tick) */
	return royale_active() && (royale.rules.phase != ROYALE_RULES_PHASE_LOBBY ||
		royale.settings.lobby_ticks - royale.rules.phase_time <= quit_ticks + 10);
}

/* (pure) a bot's place in the order a full game gives them up in, by its
state, its squadmate's (ROYALE_RULES_NONE for none), and whether that is a
person */
static long royale_leave_rank_rule(
	byte state,
	byte mate_state,
	boolean mate_person)
{
	long rank;

	if (state == ROYALE_RULES_NONE || state == ROYALE_RULES_ELIMINATED)
		return 0;
	if (state == ROYALE_RULES_SPECTATING)
		rank = 1;
	else
		rank = royale_rules_out(mate_state) ? 3 : 2;
	return mate_person ? rank + 3 : rank;
}

long royale_bot_leave_rank(
	long player_index)
{
	long slot = royale_slot(player_index);
	long mate;
	long mate_player;
	struct player_datum *mate_datum;

	if (!royale_active() || slot == NONE)
		return 0;
	mate = royale_rules_squadmate(&royale.rules, slot);
	mate_player = royale_player_of_slot(mate);
	mate_datum = mate_player != NONE ? player_try_and_get(mate_player) : NULL;
	return royale_leave_rank_rule(royale.rules.slots[slot].state,
		mate != NONE ? royale.rules.slots[mate].state : ROYALE_RULES_NONE,
		mate_datum && !mate_datum->quit_out_of_game && !bots_player_is_bot(mate_player));
}

/* ---- the rules' settings and the game's start */

boolean network_test_hooks(void);

char const *royale_test_setting(
	char const *variable)
{
	char const *value = getenv(variable);

	if (!value || !*value)
		return NULL;
	if (!network_test_hooks())
	{
		platform_log("royale: %s ignored: a test's setting (a network test's run alone)", variable);
		return NULL;
	}
	return value;
}

static long royale_debug_seconds(
	char const *variable,
	long fallback)
{
	char const *value = royale_test_setting(variable);

	return value ? MAX(atol(value), 0) : fallback;
}

/* (a test's: HALO_ROYALE_BRING_BACK) "<second>[:<slot>[:<beacon>]]" read
strictly: each part whole digits and no more than its limit (a match second,
a player's slot, a beacon a file may have), the slot and the beacon NONE when
not named. FALSE, nothing written, for anything else ("70:", "70:abc",
"70:-1", "70:200") */
static boolean royale_test_bring_back_parse(
	char const *value,
	long *second,
	long *slot,
	long *beacon)
{
	long const limits[3] = { ROYALE_TEST_MAXIMUM_SECOND, ROYALE_RULES_MAXIMUM_SLOTS - 1,
		ROYALE_GLASSED_MAXIMUM_BEACONS - 1 };
	long numbers[3] = { 0, NONE, NONE };
	char const *cursor = value;
	short count = 0;

	while (cursor && count < 3)
	{
		long number = 0;
		short digits = 0;

		while (*cursor >= '0' && *cursor <= '9' && digits < 9)
		{
			number = number * 10 + (*cursor - '0');
			cursor++;
			digits++;
		}
		if (digits == 0 || number > limits[count])
			return FALSE;
		numbers[count++] = number;
		if (*cursor == ':')
			cursor++;
		else if (*cursor == 0)
			cursor = NULL;
		else
			return FALSE;
	}
	/* (a fourth part) */
	if (cursor)
		return FALSE;
	*second = numbers[0];
	*slot = numbers[1];
	*beacon = numbers[2];
	return TRUE;
}

static void royale_settings_build(
	void)
{
	struct game_variant_options const *options = game_variant_options_get();

	royale.settings.lobby_ticks = royale_debug_seconds("HALO_ROYALE_LOBBY_SECONDS", ROYALE_LOBBY_SECONDS) *
		TICKS_PER_SECOND;
	royale.settings.insertion_ticks = ROYALE_INSERTION_SECONDS * TICKS_PER_SECOND;
	royale.settings.bleed_out_ticks = (options->royale_bleed_out ? options->royale_bleed_out :
		ROYALE_DEFAULT_BLEED_OUT) * TICKS_PER_SECOND;
	royale.settings.revive_ticks = (options->royale_revive ? options->royale_revive : ROYALE_DEFAULT_REVIVE) *
		TICKS_PER_SECOND;
	royale.settings.results_ticks = royale_debug_seconds("HALO_ROYALE_RESULTS_SECONDS", ROYALE_RESULTS_SECONDS) *
		TICKS_PER_SECOND;
	royale.settings.endgame_squads = ROYALE_ENDGAME_SQUADS;
	royale.test_end_ticks = royale_debug_seconds("HALO_ROYALE_TEST_END", 0) * TICKS_PER_SECOND;
	{
		/* (<second>[:<slot>[:<beacon>]]; a beacon past the file's count is
		refused once the file is read, royale_initialize_for_new_map) */
		char const *value = royale_test_setting("HALO_ROYALE_BRING_BACK");
		long second = 0;

		royale.test_bring_back_slot = NONE;
		royale.test_bring_back_beacon = NONE;
		if (value && !royale_test_bring_back_parse(value, &second, &royale.test_bring_back_slot,
			&royale.test_bring_back_beacon))
		{
			platform_log("royale: HALO_ROYALE_BRING_BACK=%s refused: not <second>[:<slot>[:<beacon>]] in whole numbers "
				"(a slot below %d, a beacon below %d); the return is off", value, ROYALE_RULES_MAXIMUM_SLOTS,
				ROYALE_GLASSED_MAXIMUM_BEACONS);
		}
		royale.test_bring_back_ticks = second * TICKS_PER_SECOND;
		royale.test_bring_back_asked = FALSE;
		royale.test_returned_slot = NONE;
		/* (HALO_ROYALE_RETURN_NO_UNIT=1: the return's unit withheld, to see
		the no-unit rule's bound) */
		value = royale_test_setting("HALO_ROYALE_RETURN_NO_UNIT");
		royale.test_withhold_unit = value && atol(value) != 0;
		royale.test_withheld_slot = NONE;
	}
	{
		/* (Glassed's beacons, a test's: <second>:<slot>[:<beacon>], read as
		the return's; a beacon past the file's count is refused once the
		file is read) */
		char const *value = royale_test_setting("HALO_ROYALE_BEACON_CALL");
		long second = 0;

		royale.test_call_slot = NONE;
		royale.test_call_beacon = NONE;
		if (value && (!royale_test_bring_back_parse(value, &second, &royale.test_call_slot, &royale.test_call_beacon) ||
			royale.test_call_slot == NONE))
		{
			platform_log("royale: HALO_ROYALE_BEACON_CALL=%s refused: not <second>:<slot>[:<beacon>] in whole numbers "
				"(a slot below %d, a beacon below %d); no call is forced", value, ROYALE_RULES_MAXIMUM_SLOTS,
				ROYALE_GLASSED_MAXIMUM_BEACONS);
			second = 0;
		}
		royale.test_call_ticks = second * TICKS_PER_SECOND;
		royale.test_call_started = FALSE;
		royale.test_call_told = NULL;
		value = royale_test_setting("HALO_ROYALE_TEST_DROP_SPENT");
		royale.test_drop_spent = value && atol(value) != 0;
	}
	royale.settings.skip_insertion = !royale_insertion_running();
	/* (Glassed's rules) */
	royale.settings.no_downs = royale_glassed();
	royale.settings.squad_size = royale_glassed() && options->glassed_squad == 1 ? 1 : ROYALE_RULES_SQUAD_SIZE;
	royale.settings.draws = royale_glassed();
	royale.settings.bring_back = royale_glassed();
}

/* the map's name without its folders ("levels\b30\b30": "b30") */
static char const *royale_map_short_name(
	void)
{
	char const *name = global_scenario_index != NONE ? tag_get_name(global_scenario_index) : NULL;
	char const *last = name;

	if (!name)
		return "";
	for (; *name; name++)
	{
		if (*name == '\\' || *name == '/')
			last = name + 1;
	}
	return last;
}

static boolean royale_initialize_for_new_map(
	void)
{
	long slot;

	royale_rules_reset(&royale.rules);
	royale_settings_build();
	/* (Glassed's AI test, its switches read with the settings) */
	glassed_ai_new_map();
	csmemset(royale.action_held, 0, sizeof(royale.action_held));
	csmemset(royale.spawn_requested, 0, sizeof(royale.spawn_requested));
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		royale.reviver[slot] = NONE;
		royale.bled_unit[slot] = NONE;
		royale.unitless_ticks[slot] = 0;
		royale.spawn_waited_ticks[slot] = 0;
		royale.slot_player[slot] = NONE;
	}
	royale_beacon_clear();
	royale.started = FALSE;
	royale.results_logged = FALSE;
	royale.clock_bytes = 0;
	royale.clock_taken = FALSE;
	csmemset(royale.logged_state, ROYALE_RULES_NONE, sizeof(royale.logged_state));
	royale.logged_phase = ROYALE_RULES_PHASE_LOBBY;
	royale.states_taken = 0;
	royale.clock_corrections = 0;
	csmemset(&royale.glassed, 0, sizeof(royale.glassed));
	if (royale_glassed())
	{
		/* (Glassed's keys too, hashed on from the map config's: a Royale
		game's config and hash are Royale's alone) */
		royale.config_loaded = royale_map_config_load_glassed(royale_map_short_name(), &royale.config,
			&royale.glassed);
		royale.config_hash = royale_glassed_config_hash(royale_map_config_hash(&royale.config), &royale.glassed);
		/* (a test's return over a beacon the file has not: refused, the
		return off) */
		if (royale.test_bring_back_ticks > 0 && royale.test_bring_back_beacon != NONE &&
			royale.test_bring_back_beacon >= royale.glassed.beacon_count)
		{
			platform_log("royale: HALO_ROYALE_BRING_BACK refused: beacon %ld, and the island file has %d; the return is off",
				royale.test_bring_back_beacon, royale.glassed.beacon_count);
			royale.test_bring_back_ticks = 0;
		}
		if (royale.test_call_ticks > 0 && royale.test_call_beacon != NONE &&
			royale.test_call_beacon >= royale.glassed.beacon_count)
		{
			platform_log("royale: HALO_ROYALE_BEACON_CALL refused: beacon %ld, and the island file has %d; no call is forced",
				royale.test_call_beacon, royale.glassed.beacon_count);
			royale.test_call_ticks = 0;
		}
	}
	else
	{
		royale.config_loaded = royale_map_config_load(royale_map_short_name(), &royale.config);
		royale.config_hash = royale_map_config_hash(&royale.config);
	}
	platform_log("royale: map %s, config %s, insertion %s", royale_map_short_name(),
		royale.config_loaded ? "loaded" : "none", royale.settings.skip_insertion ? "skipped" : "on");
	/* (Royale ends by its own rules, never at Slayer's score) */
	game_engine_get_variant()->universal_variant.score_to_win = ROYALE_NO_SCORE_TO_WIN;
	return royale.slayer.initialize_for_new_map ? royale.slayer.initialize_for_new_map() : TRUE;
}

/* (Glassed's) the match's facts for its log's first line: the fire's ring,
its reach measured over the land as the beam measures it */
static void royale_events_start(
	void)
{
	struct game_variant_options const *options = game_variant_options_get();
	struct royale_glassed_config const *glassed = &royale.glassed;
	struct glassed_events_match match;
	real_point2d ring;

	if (!royale_glassed())
		return;
	csmemset(&match, 0, sizeof(match));
	match.seed = royale_match_seed();
	match.map = royale_map_short_name();
	match.config_hash = royale.config_hash;
	match.network_version = HALO_PORT_STANDARD_NETWORK_VERSION;
	match.solos = royale.settings.squad_size == 1;
	match.gulag = options->royale_gulag != 0;
	match.vehicles = !TEST_FLAG(options->glassed_left_out, _glassed_left_out_vehicles_bit);
	match.covenant = !TEST_FLAG(options->glassed_left_out, _glassed_left_out_covenant_bit);
	match.marines = match.covenant && !TEST_FLAG(options->glassed_left_out, _glassed_left_out_marines_bit);
	match.dedicated = network_coop_host_dedicated();
	match.ring_x = match.ring_y = match.reach_near = match.reach_far = -1.0f;
	if (royale_beam_ring_point(&ring))
	{
		struct bots_royale_box box;
		struct bots_royale_land land;
		boolean corners = glassed->land_corners[0] != 0.0f || glassed->land_corners[1] != 0.0f ||
			glassed->land_corners[2] != 0.0f || glassed->land_corners[3] != 0.0f;
		boolean own = glassed->land_maximum[0] > glassed->land_minimum[0];

		box.minimum_x = own ? glassed->land_minimum[0] : royale.config.bounds.minimum.x;
		box.minimum_y = own ? glassed->land_minimum[1] : royale.config.bounds.minimum.y;
		box.maximum_x = own ? glassed->land_maximum[0] : royale.config.bounds.maximum.x;
		box.maximum_y = own ? glassed->land_maximum[1] : royale.config.bounds.maximum.y;
		bots_royale_land_from_box(&box, corners ? glassed->land_corners : NULL, &land);
		match.ring_x = ring.x;
		match.ring_y = ring.y;
		bots_royale_land_reach(&land, ring.x, ring.y, &match.reach_near, &match.reach_far);
	}
	/* (the numbers the log's reader checks by, so a log stands alone) */
	match.fire = glassed->fire_count > 0;
	if (match.fire)
	{
		struct royale_glassed_fire const *fire = &glassed->fire;

		match.fire_table[0] = fire->start_share;
		match.fire_table[1] = fire->full_seconds;
		match.fire_table[2] = fire->rise_seconds;
		match.fire_table[3] = fire->top_seconds;
		match.fire_table[4] = fire->top_share;
		match.fire_table[5] = fire->cool_seconds;
		match.fire_table[6] = fire->back_seconds;
		match.fire_table[7] = fire->back_share;
	}
	match.last_surge = royale_beam_last_surge_start();
	match.wait_count = (short)MAX(MIN(glassed->gulag_wait_count, GLASSED_EVENTS_WAITS), 1);
	match.alone_count = (short)MAX(MIN(glassed->gulag_alone_count, GLASSED_EVENTS_WAITS), 1);
	{
		short surge;
		real longest, empty;

		for (surge = 0; surge < GLASSED_EVENTS_WAITS; surge++)
		{
			royale_gulag_wait_limits(glassed, surge, FALSE, &longest, &empty);
			match.waits[surge] = longest;
			match.alones[surge] = empty;
		}
		royale_gulag_wait_limits(glassed, 0, TRUE, &longest, &empty);
		match.closed_wait = longest;
	}
	glassed_events_start(&match);
}

/* the lanes' starts, once the map's objects are placed (the first update) */
static void royale_start_lanes(
	void)
{
	struct royale_map_config const *config = &royale.config;

	royale.started = TRUE;
	royale_map_start(config);
	royale_loot_start(config);
	royale_insertion_start(config);
	royale_beam_start(config);
	royale_gulag_start(config);
	royale_bots_start(config);
	royale_scale_start(config);
	royale_cinema_start(config);
	royale_audio_start(config);
	royale_fx_start(config);
	royale_hud_start(config);
	royale_vehicles_start(config);
	glassed_screen_start(config);
	glassed_map_start();
	pool_watch_start();
	royale_events_start();
}

void royale_reset(
	void)
{
	long slot;

	royale_rules_reset(&royale.rules);
	csmemset(&royale.config, 0, sizeof(royale.config));
	csmemset(&royale.glassed, 0, sizeof(royale.glassed));
	royale.config_loaded = FALSE;
	royale.config_hash = 0;
	royale.config_mismatch_told = FALSE;
	royale.started = FALSE;
	royale.results_logged = FALSE;
	royale.test_end_ticks = 0;
	royale.test_bring_back_ticks = 0;
	royale.test_bring_back_slot = NONE;
	royale.test_bring_back_beacon = NONE;
	royale.test_bring_back_asked = FALSE;
	royale.test_returned_slot = NONE;
	royale.test_withhold_unit = FALSE;
	royale.test_withheld_slot = NONE;
	royale.test_call_ticks = 0;
	royale.test_call_slot = NONE;
	royale.test_call_beacon = NONE;
	royale.test_call_started = FALSE;
	royale.test_call_told = NULL;
	royale.test_drop_spent = FALSE;
	royale_beacon_clear();
	royale.clock_bytes = 0;
	royale.clock_taken = FALSE;
	csmemset(royale.action_held, 0, sizeof(royale.action_held));
	csmemset(royale.events, 0, sizeof(royale.events));
	csmemset(royale.spawn_requested, 0, sizeof(royale.spawn_requested));
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		royale.reviver[slot] = NONE;
		royale.bled_unit[slot] = NONE;
		royale.unitless_ticks[slot] = 0;
		royale.spawn_waited_ticks[slot] = 0;
		royale.slot_player[slot] = NONE;
	}
	royale_map_reset();
	royale_loot_reset();
	royale_insertion_reset();
	royale_beam_reset();
	royale_gulag_reset();
	royale_bots_reset();
	royale_scale_reset();
	royale_cinema_reset();
	royale_audio_reset();
	royale_fx_reset();
	royale_hud_reset();
	royale_vehicles_reset();
	glassed_ai_reset();
	glassed_screen_reset();
	glassed_map_reset();
	pool_watch_reset();
	glassed_events_reset();
}

/* ---- the host's rules each tick */

static boolean royale_gulag_proc(
	long slot,
	long killer_slot)
{
	if (!game_variant_options_get()->royale_gulag)
		return FALSE;
	return royale_gulag_player_died(royale_player_of_slot(slot), royale_player_of_slot(killer_slot));
}

/* who revives each downed player this tick: their squadmate, standing on
foot within reach, holding action */
static void royale_find_revivers(
	void)
{
	long slot;

	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		long mate;
		long unit_index;
		long mate_unit_index;
		real_point3d position;
		real_point3d mate_position;
		real dx, dy, dz;

		royale.reviver[slot] = NONE;
		if (royale.rules.slots[slot].state != ROYALE_RULES_DOWNED)
			continue;
		mate = royale_rules_squadmate(&royale.rules, slot);
		if (mate == NONE || royale.rules.slots[mate].state != ROYALE_RULES_ALIVE || !royale.action_held[mate])
			continue;
		unit_index = royale_living_unit(royale_player_of_slot(slot));
		mate_unit_index = royale_living_unit(royale_player_of_slot(mate));
		if (unit_index == NONE || mate_unit_index == NONE ||
			object_get(mate_unit_index)->object.parent_object_index != NONE)
		{
			continue;
		}
		object_get_origin(unit_index, &position);
		object_get_origin(mate_unit_index, &mate_position);
		dx = position.x - mate_position.x;
		dy = position.y - mate_position.y;
		dz = position.z - mate_position.z;
		if (dx * dx + dy * dy + dz * dz <= ROYALE_REVIVE_RADIUS * ROYALE_REVIVE_RADIUS)
			royale.reviver[slot] = mate;
	}
}

/* (a test's: HALO_ROYALE_BRING_BACK=<second>[:<slot>[:<beacon>]], a Glassed
game's host) a player out watching their squadmate brought back by a ride, as
a beacon's call is to do: from that match second on, the first slot
SPECTATING whose player is still in the game, asked once a match; with a slot
given, that slot alone, asked at that second whatever its state (to see the
rules refuse). The rules decide; then the unit is asked for and a ride (a
beacon's) started, over the beacon given, else the island file's first, else
a spot as a gulag winner's, which seats the rider once the unit comes. The
landing's kit is logged */
static void royale_test_bring_back(
	void)
{
	long now = royale.rules.match_time;
	long slot = royale.test_returned_slot;
	long player_index;
	struct player_datum *player;

	if (!royale_glassed() || royale.test_bring_back_ticks <= 0)
		return;
	if (slot != NONE && royale.rules.slots[slot].state != ROYALE_RULES_IN_PELICAN &&
		royale.rules.slots[slot].state != ROYALE_RULES_FALLING)
	{
		long unit_index = royale_living_unit(royale_player_of_slot(slot));
		struct unit_datum *unit = unit_index != NONE ? unit_try_and_get(unit_index) : NULL;
		short index;

		royale.test_returned_slot = NONE;
		platform_log("royale: slot %ld back from its return in state %d at match tick %ld%s", slot,
			royale.rules.slots[slot].state, now, unit ? ", carrying:" : ", no unit");
		for (index = 0; unit && index < MAXIMUM_WEAPONS_PER_UNIT; index++)
		{
			long weapon_index = unit->unit.weapon_object_indices[index];

			if (weapon_index != NONE)
				platform_log("royale:   weapon %d %s", index, tag_get_name(object_get(weapon_index)->definition_index));
		}
		for (index = 0; unit && index < NUMBER_OF_UNIT_GRENADE_TYPES; index++)
			platform_log("royale:   grenades of kind %d: %d", index, unit->unit.grenade_counts[index]);
	}
	if (royale.test_bring_back_asked || now < royale.test_bring_back_ticks)
		return;
	slot = royale.test_bring_back_slot;
	if (slot == NONE)
	{
		for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
		{
			player_index = royale_player_of_slot(slot);
			player = player_index != NONE ? player_try_and_get(player_index) : NULL;
			if (royale.rules.slots[slot].state == ROYALE_RULES_SPECTATING && player && !player->quit_out_of_game)
				break;
		}
		if (slot >= ROYALE_RULES_MAXIMUM_SLOTS)
		{
			if (now == royale.test_bring_back_ticks)
				platform_log("royale: a test's return at match tick %ld: no one watching yet (phase %d)", now,
					royale.rules.phase);
			return;
		}
	}
	royale.test_bring_back_asked = TRUE;
	player_index = VALID_INDEX(slot, ROYALE_RULES_MAXIMUM_SLOTS) ? royale_player_of_slot(slot) : NONE;
	player = player_index != NONE ? player_try_and_get(player_index) : NULL;
	/* (the rules know nothing of who is still in the game: the caller's) */
	if (!player || player->quit_out_of_game)
	{
		platform_log("royale: a test's return of slot %ld refused: not in the game, match tick %ld", slot, now);
		return;
	}
	if (!royale_rules_bring_back(&royale.rules, &royale.settings, slot))
	{
		platform_log("royale: a test's return of slot %ld refused by the rules (state %d, phase %d), match tick %ld",
			slot, royale.rules.slots[slot].state, royale.rules.phase, now);
		return;
	}
	platform_log("royale: slot %ld returns by a beacon's ride (a test's HALO_ROYALE_BRING_BACK), match tick %ld", slot,
		now);
	royale_request_spawn(player_index);
	if (royale.test_withhold_unit)
	{
		royale.test_withheld_slot = slot;
		platform_log("royale: slot %ld's unit withheld (a test's HALO_ROYALE_RETURN_NO_UNIT), match tick %ld", slot, now);
	}
	royale_insertion_ride(player_index, ROYALE_INSERTION_RIDE_BEACON, royale.test_bring_back_beacon != NONE ?
		(short)royale.test_bring_back_beacon : royale_glassed_beacon_count() > 0 ? 0 : NONE);
	royale.test_returned_slot = slot;
}

/* ---- (Glassed's) the beacons: a squad's call for a Pelican (royale.h) */

/* (pure) a call may be held: in play, the caller ALIVE, the squadmate out
watching them (SPECTATING: one in the gulag is not out), the squad's call of
the match not spent, the beacon lit (the fire not on it). That the mate is
still in the game, and the caller on foot within reach holding action, are
the host's to know */
static boolean royale_beacon_call_allowed(
	byte phase,
	byte state,
	byte mate_state,
	boolean spent,
	boolean lit)
{
	if (phase != ROYALE_RULES_PHASE_PLAY && phase != ROYALE_RULES_PHASE_ENDGAME)
		return FALSE;
	return state == ROYALE_RULES_ALIVE && mate_state == ROYALE_RULES_SPECTATING && !spent && lit;
}

/* (pure) a player out of the fight may be called back: in play, they are out
watching, their squadmate lives on the island or rides or falls to it, the
squad's call of the match is not spent, and a beacon is lit. A squadmate in
the gulag has to win first */
static boolean royale_beacon_return_open(
	byte phase,
	byte state,
	byte mate_state,
	boolean spent,
	boolean lit)
{
	if (phase != ROYALE_RULES_PHASE_PLAY && phase != ROYALE_RULES_PHASE_ENDGAME)
		return FALSE;
	return state == ROYALE_RULES_SPECTATING && (mate_state == ROYALE_RULES_ALIVE ||
		mate_state == ROYALE_RULES_IN_PELICAN || mate_state == ROYALE_RULES_FALLING) && !spent && lit;
}

/* (pure) a call held through this tick: done once held hold_ticks from its
start, and the squad's one call of the match spent */
static boolean royale_beacon_call_done(
	long start,
	long now,
	long hold_ticks,
	boolean *spent)
{
	if (now - start < hold_ticks)
		return FALSE;
	*spent = TRUE;
	return TRUE;
}

/* (pure) the beacons' part of the state: the squads' count, a bit a squad
for its call spent, the calls' count, then each call's caller, beacon and
start (little-endian). The bytes written, 0 if size is too small */
static long royale_beacon_write(
	boolean const *spent,
	short squad_count,
	struct royale_beacon_call const *calls,
	byte *buffer,
	long size)
{
	long needed = 1 + (squad_count + 7) / 8 + 1;
	byte *cursor = buffer;
	short count = 0;
	short index;

	for (index = 0; index < ROYALE_BEACON_MAXIMUM_CALLS; index++)
		count += calls[index].slot != NONE ? 1 : 0;
	needed += count * 6;
	if (squad_count < 0 || squad_count > ROYALE_RULES_MAXIMUM_SQUADS || size < needed)
		return 0;
	*cursor++ = (byte)squad_count;
	for (index = 0; index < (squad_count + 7) / 8; index++)
	{
		byte bits = 0;
		short bit;

		for (bit = 0; bit < 8 && index * 8 + bit < squad_count; bit++)
			bits |= spent[index * 8 + bit] ? (byte)(1 << bit) : 0;
		*cursor++ = bits;
	}
	*cursor++ = (byte)count;
	for (index = 0; index < ROYALE_BEACON_MAXIMUM_CALLS; index++)
	{
		unsigned long start = (unsigned long)calls[index].start;

		if (calls[index].slot == NONE)
			continue;
		*cursor++ = (byte)calls[index].slot;
		*cursor++ = (byte)calls[index].beacon;
		*cursor++ = (byte)(start & 0xFF);
		*cursor++ = (byte)((start >> 8) & 0xFF);
		*cursor++ = (byte)((start >> 16) & 0xFF);
		*cursor++ = (byte)((start >> 24) & 0xFF);
	}
	return (long)(cursor - buffer);
}

/* (pure) the same read, for the rules' squads' count just read: the bytes
read, NONE if they are not a valid part (nothing written then) */
static long royale_beacon_read(
	byte const *buffer,
	long size,
	short squad_count,
	boolean *spent,
	struct royale_beacon_call *calls)
{
	byte const *cursor = buffer;
	short bytes;
	short count;
	short index;

	if (size < 2 || buffer[0] != squad_count)
		return NONE;
	bytes = (short)((squad_count + 7) / 8);
	if (size < 1 + bytes + 1)
		return NONE;
	count = buffer[1 + bytes];
	if (count > ROYALE_BEACON_MAXIMUM_CALLS || size < 1 + bytes + 1 + count * 6)
		return NONE;
	for (index = 0; index < count; index++)
	{
		byte const *call = buffer + 1 + bytes + 1 + index * 6;

		if (call[0] >= ROYALE_RULES_MAXIMUM_SLOTS || call[1] >= ROYALE_GLASSED_MAXIMUM_BEACONS || (call[5] & 0x80))
			return NONE;
	}
	cursor++;
	for (index = 0; index < ROYALE_RULES_MAXIMUM_SQUADS; index++)
		spent[index] = index < squad_count && (cursor[index / 8] & (1 << (index % 8))) != 0;
	cursor += bytes + 1;
	for (index = 0; index < ROYALE_BEACON_MAXIMUM_CALLS; index++)
	{
		csmemset(&calls[index], 0, sizeof(calls[index]));
		calls[index].slot = NONE;
		calls[index].beacon = NONE;
		if (index >= count)
			continue;
		calls[index].slot = cursor[0];
		calls[index].beacon = cursor[1];
		calls[index].start = (long)((unsigned long)cursor[2] | ((unsigned long)cursor[3] << 8) |
			((unsigned long)cursor[4] << 16) | ((unsigned long)cursor[5] << 24));
		cursor += 6;
	}
	return (long)(cursor - buffer);
}

static void royale_beacon_clear(
	void)
{
	short index;
	long slot;

	csmemset(royale.beacon_spent, 0, sizeof(royale.beacon_spent));
	csmemset(royale.logged_spent, 0, sizeof(royale.logged_spent));
	csmemset(royale.beacon_dark, 0, sizeof(royale.beacon_dark));
	for (index = 0; index < ROYALE_BEACON_MAXIMUM_CALLS; index++)
	{
		csmemset(&royale.calls[index], 0, sizeof(royale.calls[index]));
		royale.calls[index].slot = NONE;
		royale.calls[index].beacon = NONE;
		royale.logged_calls[index] = royale.calls[index];
	}
	royale.beacon_uplinks_made = FALSE;
	for (index = 0; index < ROYALE_GLASSED_MAXIMUM_BEACONS; index++)
		royale.beacon_uplinks[index] = NONE;
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
		royale.returning[slot] = FALSE;
}

boolean royale_beacon_lit(
	short index)
{
	real_point3d position;

	if (!royale_glassed_beacon(index, &position) || royale.beacon_dark[index])
		return FALSE;
	return royale_beam_margin(&position, FALSE) > 0.0f;
}

boolean royale_beacon_call_spent(
	short squad)
{
	return royale_glassed() && VALID_INDEX(squad, ROYALE_RULES_MAXIMUM_SQUADS) && royale.beacon_spent[squad];
}

boolean royale_beacon_called(
	short index)
{
	short call;

	for (call = 0; royale_glassed() && call < ROYALE_BEACON_MAXIMUM_CALLS; call++)
	{
		if (royale.calls[call].slot != NONE && royale.calls[call].beacon == index)
			return TRUE;
	}
	return FALSE;
}

/* (glassed_screen.c's) the call held at an index of the calls: its caller's
slot, beacon and the match tick it began; FALSE (nothing set) for none */
boolean royale_beacon_call_get(
	short index,
	long *slot,
	short *beacon,
	long *start)
{
	if (!royale_glassed() || !VALID_INDEX(index, ROYALE_BEACON_MAXIMUM_CALLS) || royale.calls[index].slot == NONE)
		return FALSE;
	*slot = royale.calls[index].slot;
	*beacon = royale.calls[index].beacon;
	*start = royale.calls[index].start;
	return TRUE;
}

/* the call a slot holds, NONE if none */
static short royale_beacon_call_of(
	long slot)
{
	short index;

	for (index = 0; slot != NONE && index < ROYALE_BEACON_MAXIMUM_CALLS; index++)
	{
		if (royale.calls[index].slot == slot)
			return index;
	}
	return NONE;
}

/* a slot's squad's call may be held at a beacon, by the rules' bytes */
static boolean royale_beacon_slot_allowed(
	long slot,
	short beacon)
{
	long mate = royale_rules_squadmate(&royale.rules, slot);
	byte squad = royale.rules.slots[slot].squad;

	return mate != NONE && squad != 0xFF && royale_beacon_call_allowed(royale.rules.phase,
		royale.rules.slots[slot].state, royale.rules.slots[mate].state, royale.beacon_spent[squad],
		royale_beacon_lit(beacon));
}

boolean royale_beacon_may_call(
	long player_index)
{
	long slot = royale_slot(player_index);
	long mate;
	byte squad;

	if (!royale_glassed() || royale.glassed.beacon_count <= 0 || slot == NONE)
		return FALSE;
	mate = royale_rules_squadmate(&royale.rules, slot);
	squad = royale.rules.slots[slot].squad;
	/* (any beacon: lit or not, that is the arrows' to say) */
	return mate != NONE && squad != 0xFF && royale_beacon_call_allowed(royale.rules.phase,
		royale.rules.slots[slot].state, royale.rules.slots[mate].state, royale.beacon_spent[squad], TRUE);
}

short royale_beacon_calling(
	long player_index,
	real *progress)
{
	short index = royale_beacon_call_of(royale_slot(player_index));
	long hold_ticks = royale_seconds_to_ticks(ROYALE_BEACON_CALL_SECONDS);

	*progress = 0.0f;
	if (!royale_glassed() || index == NONE)
		return NONE;
	*progress = hold_ticks > 0 ? PIN((real)(royale.rules.match_time - royale.calls[index].start) / (real)hold_ticks,
		0.0f, 1.0f) : 1.0f;
	return royale.calls[index].beacon;
}

boolean royale_beacon_returning(
	long player_index)
{
	long slot = royale_slot(player_index);

	return royale_glassed() && slot != NONE && royale.returning[slot];
}

boolean royale_beacon_may_return(
	long player_index)
{
	long slot = royale_slot(player_index);
	boolean lit = FALSE;
	long mate;
	byte squad;
	short index;

	if (!royale_glassed() || slot == NONE)
		return FALSE;
	mate = royale_rules_squadmate(&royale.rules, slot);
	squad = royale.rules.slots[slot].squad;
	if (mate == NONE || squad == 0xFF)
		return FALSE;
	for (index = 0; index < royale.glassed.beacon_count && !lit; index++)
		lit = royale_beacon_lit(index);
	return royale_beacon_return_open(royale.rules.phase, royale.rules.slots[slot].state, royale.rules.slots[mate].state,
		royale.beacon_spent[squad], lit);
}

short royale_beacon_in_reach(
	long player_index)
{
	long unit_index = royale_living_unit(player_index);
	real_point3d origin;
	real_point3d position;
	real best = ROYALE_BEACON_REACH * ROYALE_BEACON_REACH;
	short found = NONE;
	short index;

	if (!royale_glassed() || unit_index == NONE || object_get(unit_index)->object.parent_object_index != NONE)
		return NONE;
	object_get_origin(unit_index, &origin);
	for (index = 0; index < royale.glassed.beacon_count; index++)
	{
		real dx, dy, apart;

		if (!royale_beacon_lit(index) || !royale_glassed_beacon(index, &position) ||
			fabsf(origin.z - position.z) > ROYALE_BEACON_REACH_HEIGHT)
		{
			continue;
		}
		dx = origin.x - position.x;
		dy = origin.y - position.y;
		apart = dx * dx + dy * dy;
		if (apart <= best)
		{
			best = apart;
			found = index;
		}
	}
	return found;
}

/* the player's unit's health and shields (a call broken by a fall in them) */
static real royale_beacon_vitality(
	long unit_index)
{
	struct object_datum *object = unit_index != NONE ? object_get(unit_index) : NULL;

	return object ? object->object.body_vitality + object->object.shield_vitality : 0.0f;
}

/* (the host's) why a call held is broken this tick, NULL if it is kept: the
rules' (the caller no longer alive, the mate no longer out watching, the
squad's call spent, the fire on the beacon), the mate gone from the game,
the caller in a vehicle, let go, out of reach, or hit */
static char const *royale_beacon_call_broken(
	struct royale_beacon_call *call)
{
	long slot = call->slot;
	long mate = royale_rules_squadmate(&royale.rules, slot);
	long mate_player = royale_player_of_slot(mate);
	struct player_datum *mate_datum = mate_player != NONE ? player_try_and_get(mate_player) : NULL;
	long unit_index = royale_living_unit(royale_player_of_slot(slot));
	real vitality = royale_beacon_vitality(unit_index);
	boolean hit = vitality < call->vitality - 0.001f;

	call->vitality = vitality;
	/* (first: the rules have put one who left out for good already) */
	if (!mate_datum || mate_datum->quit_out_of_game)
		return "the mate left the game";
	if (!royale_beacon_slot_allowed(slot, call->beacon))
	{
		if (royale.rules.slots[slot].state != ROYALE_RULES_ALIVE)
			return "the caller is no longer alive";
		if (!royale_beacon_lit(call->beacon))
			return "the fire reached the beacon";
		if (mate == NONE || royale.rules.slots[mate].state != ROYALE_RULES_SPECTATING)
			return "the mate is no longer out watching";
		return "not allowed";
	}
	if (unit_index == NONE)
		return "the caller has no unit";
	if (object_get(unit_index)->object.parent_object_index != NONE)
		return "the caller is in a vehicle";
	if (hit)
		return "the caller was hit";
	if (call->forced)
		return NULL;
	if (!royale.action_held[slot])
		return "let go";
	if (royale_beacon_in_reach(royale_player_of_slot(slot)) != call->beacon)
		return "out of reach";
	return NULL;
}

/* (the host's) a call begun */
static void royale_beacon_call_start(
	long slot,
	short beacon,
	boolean forced)
{
	short index;

	for (index = 0; index < ROYALE_BEACON_MAXIMUM_CALLS && royale.calls[index].slot != NONE; index++)
		;
	if (index >= ROYALE_BEACON_MAXIMUM_CALLS)
		return;
	royale.calls[index].slot = slot;
	royale.calls[index].beacon = beacon;
	royale.calls[index].start = royale.rules.match_time;
	royale.calls[index].vitality = royale_beacon_vitality(royale_living_unit(royale_player_of_slot(slot)));
	royale.calls[index].forced = forced;
	platform_log("royale: beacon: slot %ld starts a call at beacon %d for slot %ld%s, match tick %ld (second %.1f)", slot,
		beacon, royale_rules_squadmate(&royale.rules, slot), forced ? " (a test's HALO_ROYALE_BEACON_CALL)" : "",
		royale.rules.match_time, (real)royale.rules.match_time / TICKS_PER_SECOND);
	glassed_events_beacon_call(&royale.rules, slot, beacon);
}

/* (the host's) a call done: the squad's call spent, the mate brought back,
asked a unit (with the start kit) and flown to the beacon */
static void royale_beacon_call_finish(
	struct royale_beacon_call const *call)
{
	long mate = royale_rules_squadmate(&royale.rules, call->slot);
	long mate_player = royale_player_of_slot(mate);

	platform_log("royale: beacon: slot %ld's call at beacon %d done after %.1f s: squad %d's call spent, match tick %ld "
		"(second %.1f)", call->slot, call->beacon, (real)(royale.rules.match_time - call->start) / TICKS_PER_SECOND,
		royale.rules.slots[call->slot].squad, royale.rules.match_time, (real)royale.rules.match_time / TICKS_PER_SECOND);
	glassed_events_beacon_done(&royale.rules, call->slot);
	if (mate_player == NONE || !royale_rules_bring_back(&royale.rules, &royale.settings, mate))
	{
		platform_log("royale: beacon: slot %ld not brought back by the rules (state %d, phase %d), match tick %ld", mate,
			mate != NONE ? royale.rules.slots[mate].state : -1, royale.rules.phase, royale.rules.match_time);
		return;
	}
	platform_log("royale: beacon: slot %ld comes back by a Pelican to beacon %d, match tick %ld", mate, call->beacon,
		royale.rules.match_time);
	royale_request_spawn(mate_player);
	royale_loot_owe_kit(mate_player);
	royale_insertion_ride(mate_player, ROYALE_INSERTION_RIDE_BEACON, call->beacon);
}

/* (a test's: HALO_ROYALE_BEACON_CALL=<second>:<slot>[:<beacon>], a Glassed
game's host) from that match second on, the slot's squad calls: the one of
its two who is ALIVE with the other out watching, at the beacon given, else
the lit one nearest them, with no action held or reach asked; the rest of a
call's rules hold, and a hit breaks it. Each tick until one begins (a
refusal logged once each), once a match */
static void royale_beacon_test_call(
	void)
{
	long now = royale.rules.match_time;
	long slot = royale.test_call_slot;
	long mate;
	long caller = NONE;
	short beacon = (short)royale.test_call_beacon;
	char const *refused = NULL;

	if (royale.test_call_ticks <= 0 || royale.test_call_started || now < royale.test_call_ticks)
		return;
	mate = royale_rules_squadmate(&royale.rules, slot);
	if (royale.rules.slots[slot].state == ROYALE_RULES_ALIVE)
		caller = slot;
	else if (mate != NONE && royale.rules.slots[mate].state == ROYALE_RULES_ALIVE)
		caller = mate;
	if (caller == NONE)
		refused = "no one of the squad alive";
	else if (royale_beacon_call_of(caller) != NONE)
		refused = "a call held already";
	else
	{
		long unit_index = royale_living_unit(royale_player_of_slot(caller));
		long other = royale_rules_squadmate(&royale.rules, caller);
		long other_player = royale_player_of_slot(other);
		struct player_datum *other_datum = other_player != NONE ? player_try_and_get(other_player) : NULL;

		if (beacon == NONE && unit_index != NONE)
		{
			real_point3d origin;
			real best = REAL_MAX;
			short index;

			object_get_origin(unit_index, &origin);
			for (index = 0; index < royale.glassed.beacon_count; index++)
			{
				real_point3d position;
				real dx, dy;

				if (!royale_beacon_lit(index) || !royale_glassed_beacon(index, &position))
					continue;
				dx = origin.x - position.x;
				dy = origin.y - position.y;
				if (dx * dx + dy * dy < best)
				{
					best = dx * dx + dy * dy;
					beacon = index;
				}
			}
		}
		if (unit_index == NONE)
			refused = "the caller has no unit";
		else if (beacon == NONE)
			refused = "no beacon lit";
		else if (!royale_beacon_slot_allowed(caller, beacon))
			refused = "refused by the rules";
		else if (!other_datum || other_datum->quit_out_of_game)
			refused = "the mate is not in the game";
	}
	if (refused)
	{
		if (refused != royale.test_call_told)
		{
			royale.test_call_told = refused;
			platform_log("royale: beacon: a test's call for slot %ld's squad waits: %s (states %d and %d, beacon %d%s), "
				"match tick %ld", slot, refused, royale.rules.slots[slot].state,
				mate != NONE ? royale.rules.slots[mate].state : -1, beacon,
				beacon != NONE && !royale_beacon_lit(beacon) ? ", dark" : "", now);
		}
		return;
	}
	royale.test_call_started = TRUE;
	royale_beacon_call_start(caller, beacon, TRUE);
}

/* (the host's, each tick) the calls held: kept, broken or done; then a call
begun by each who may: on foot within reach of a lit beacon, holding action,
their mate out watching them and still in the game */
static void royale_beacon_host_tick(
	void)
{
	long now = royale.rules.match_time;
	long hold_ticks = royale_seconds_to_ticks(ROYALE_BEACON_CALL_SECONDS);
	long slot;
	short index;

	if (!royale_glassed() || royale.glassed.beacon_count <= 0)
		return;
	for (index = 0; index < ROYALE_BEACON_MAXIMUM_CALLS; index++)
	{
		struct royale_beacon_call *call = &royale.calls[index];
		char const *broken;
		byte squad;

		if (call->slot == NONE)
			continue;
		broken = royale_beacon_call_broken(call);
		if (broken)
		{
			platform_log("royale: beacon: slot %ld's call at beacon %d broken after %.1f s: %s, match tick %ld (second %.1f)",
				call->slot, call->beacon, (real)(now - call->start) / TICKS_PER_SECOND, broken, now,
				(real)now / TICKS_PER_SECOND);
			call->slot = NONE;
			call->beacon = NONE;
			continue;
		}
		squad = royale.rules.slots[call->slot].squad;
		if (!royale_beacon_call_done(call->start, now, hold_ticks, &royale.beacon_spent[squad]))
			continue;
		royale_beacon_call_finish(call);
		call->slot = NONE;
		call->beacon = NONE;
	}
	royale_beacon_test_call();
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		long player_index;
		long mate_player;
		struct player_datum *mate_datum;
		short beacon;

		if (!royale.action_held[slot] || royale.rules.slots[slot].state != ROYALE_RULES_ALIVE ||
			royale_beacon_call_of(slot) != NONE)
		{
			continue;
		}
		player_index = royale_player_of_slot(slot);
		beacon = royale_beacon_in_reach(player_index);
		if (beacon == NONE || !royale_beacon_slot_allowed(slot, beacon))
			continue;
		mate_player = royale_player_of_slot(royale_rules_squadmate(&royale.rules, slot));
		mate_datum = mate_player != NONE ? player_try_and_get(mate_player) : NULL;
		if (!mate_datum || mate_datum->quit_out_of_game)
			continue;
		royale_beacon_call_start(slot, beacon, FALSE);
	}
}

/* (every machine, each tick) the uplinks made once (each machine its own,
as the supply pods' crates are), each beacon gone dark logged once (the
uplink stays standing), and the squads' spent calls and the calls held
logged as they change, so the host's and a client's logs compare */
static void royale_beacon_update(
	void)
{
	long now = royale.rules.match_time;
	short index;

	if (!royale_glassed() || royale.glassed.beacon_count <= 0)
		return;
	if (!royale.beacon_uplinks_made)
	{
		long tag_index = tag_loaded('scen', ROYALE_BEACON_UPLINK_TAG);

		royale.beacon_uplinks_made = TRUE;
		for (index = 0; index < royale.glassed.beacon_count && tag_index != NONE; index++)
		{
			struct object_placement_data placement;
			real_point3d position;
			struct royale_glassed_config const *glassed = &royale.glassed;
			real middle_x = 0.5f * (glassed->land_minimum[0] + glassed->land_maximum[0]);
			real middle_y = 0.5f * (glassed->land_minimum[1] + glassed->land_maximum[1]);
			real way;

			royale_glassed_beacon(index, &position);
			way = atan2f(middle_y - position.y, middle_x - position.x) + 0.5f * _pi;
			object_placement_data_new(&placement, tag_index, NONE);
			placement.position = position;
			placement.position.x += ROYALE_BEACON_UPLINK_SIDE * cosf(way);
			placement.position.y += ROYALE_BEACON_UPLINK_SIDE * sinf(way);
			placement.forward.i = cosf(way);
			placement.forward.j = sinf(way);
			placement.forward.k = 0.0f;
			placement.up = *global_up3d;
			royale.beacon_uplinks[index] = object_new(&placement);
			platform_log("royale: beacon %d at (%.1f, %.1f, %.1f): its uplink %s at (%.1f, %.1f), radius %.2f", index,
				position.x, position.y, position.z, royale.beacon_uplinks[index] != NONE ? "made" : "NOT made",
				placement.position.x, placement.position.y,
				object_definition_get(tag_index)->object.bounding_radius);
		}
		if (tag_index == NONE)
			platform_log("royale: beacons: no uplink tag (%s): none made", ROYALE_BEACON_UPLINK_TAG);
	}
	for (index = 0; index < royale.glassed.beacon_count; index++)
	{
		real_point3d position;

		if (royale.beacon_dark[index] || !royale_glassed_beacon(index, &position) ||
			royale_beam_margin(&position, FALSE) > 0.0f)
		{
			continue;
		}
		royale.beacon_dark[index] = TRUE;
		platform_log("royale: beacon %d dark: the fire reached it, match tick %ld (second %.1f)", index, now,
			(real)now / TICKS_PER_SECOND);
	}
	for (index = 0; index < royale.rules.squad_count && index < ROYALE_RULES_MAXIMUM_SQUADS; index++)
	{
		if (royale.logged_spent[index] == royale.beacon_spent[index])
			continue;
		royale.logged_spent[index] = royale.beacon_spent[index];
		platform_log("royale: beacon: squad %d's call %s, match tick %ld", index,
			royale.beacon_spent[index] ? "spent" : "not spent", now);
	}
	for (index = 0; index < ROYALE_BEACON_MAXIMUM_CALLS; index++)
	{
		struct royale_beacon_call const *call = &royale.calls[index];
		struct royale_beacon_call *logged = &royale.logged_calls[index];

		if (call->slot == logged->slot && call->beacon == logged->beacon && call->start == logged->start)
			continue;
		if (logged->slot != NONE)
			platform_log("royale: beacon: call %d (slot %ld at beacon %d) ends, match tick %ld", index, logged->slot,
				logged->beacon, now);
		if (call->slot != NONE)
			platform_log("royale: beacon: call %d: slot %ld at beacon %d since match tick %ld, match tick %ld", index,
				call->slot, call->beacon, call->start, now);
		*logged = *call;
	}
	/* (a network test's, at second 60: the uplinks in the world, the map's own two
	of bsp 0 and the beacons', each machine's own) */
	if (now == 60 * TICKS_PER_SECOND && network_test_hooks())
	{
		struct object_iterator iterator;
		long tag_index = tag_loaded('scen', ROYALE_BEACON_UPLINK_TAG);
		short count = 0;

		object_iterator_new(&iterator, _object_mask_scenery, 0);
		while (object_iterator_next(&iterator))
			count += object_get(iterator.index)->definition_index == tag_index ? 1 : 0;
		platform_log("royale: beacons: %d uplinks in the world at match second 60", count);
	}
}

/* (the no-unit rule) whether a spawn asked for (requested) still holds the
rule off for a slot in the fight with no unit: bounded (a Glassed game's),
for ROYALE_SPAWN_WAIT_SECONDS of waiting at most, counted in *waited;
otherwise (Royale's) for as long as it is asked. No spawn asked for clears
the wait */
static boolean royale_spawn_wait_holds(
	boolean requested,
	boolean bounded,
	long *waited)
{
	if (!requested)
	{
		*waited = 0;
		return FALSE;
	}
	if (!bounded)
		return TRUE;
	return ++*waited < ROYALE_SPAWN_WAIT_SECONDS * TICKS_PER_SECOND;
}

/* (the host's) the slot's player now. Another than it had, after the lobby,
starts with nothing of the one who left: a slot is a player's index, which
the next to join takes */
static void royale_take_player(
	long slot,
	long player_index)
{
	if (royale.slot_player[slot] == player_index)
		return;
	royale.slot_player[slot] = player_index;
	if (royale.rules.phase == ROYALE_RULES_PHASE_LOBBY)
		return;
	if (royale.rules.slots[slot].state != ROYALE_RULES_NONE)
		platform_log("royale: slot %ld has a new player, watching, match tick %ld", slot, royale.rules.match_time);
	royale_rules_new_player(&royale.rules, &royale.settings, slot);
	royale.spawn_requested[slot] = FALSE;
	royale.bled_unit[slot] = NONE;
	royale.unitless_ticks[slot] = 0;
	royale.spawn_waited_ticks[slot] = 0;
}

static void royale_host_tick(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	long slot;
	byte phase = royale.rules.phase;

	/* (Glassed's draws: the last tick's deaths settled before anyone's
	leave, so one who quits after a round is decided does not share it) */
	royale_rules_settle(&royale.rules, &royale.settings);
	/* (the lobby's players in; any who left out) */
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		slot = royale_slot(iterator.datum_index);
		if (slot == NONE)
			continue;
		/* (the log's: a leaver's lines while the slot is still theirs) */
		glassed_events_holder(&royale.rules, royale.slot_player, slot, iterator.datum_index);
		if (player->quit_out_of_game)
			royale_rules_leave(&royale.rules, &royale.settings, slot, royale_gulag_proc);
		else
		{
			royale_take_player(slot, iterator.datum_index);
			royale_rules_join(&royale.rules, slot);
		}
	}
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		if (royale.rules.slots[slot].state != ROYALE_RULES_NONE && royale_player_of_slot(slot) == NONE)
			royale_rules_leave(&royale.rules, &royale.settings, slot, royale_gulag_proc);
	}
	/* (debug: HALO_ROYALE_TEST_END=<seconds> puts every squad but the first
	out at that time of the match, for the results screen) */
	if (royale.test_end_ticks > 0 && royale.rules.match_time == royale.test_end_ticks)
	{
		for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
		{
			if (royale.rules.slots[slot].squad != 0xFF && royale.rules.slots[slot].squad != 0)
				royale_rules_leave(&royale.rules, &royale.settings, slot, royale_gulag_proc);
		}
		platform_log("royale: test end");
	}
	glassed_events_scan(&royale.rules, royale.slot_player, _glassed_events_by_leaver);
	royale_test_bring_back();
	royale_beacon_host_tick();
	{
		long held[ROYALE_BEACON_MAXIMUM_CALLS];
		short index;

		for (index = 0; index < ROYALE_BEACON_MAXIMUM_CALLS; index++)
			held[index] = royale.calls[index].slot;
		glassed_events_beacons_held(&royale.rules, held, ROYALE_BEACON_MAXIMUM_CALLS);
		glassed_events_scan(&royale.rules, royale.slot_player, _glassed_events_by_lane);
	}
	/* (a player in the fight with no unit for ROYALE_UNITLESS_SECONDS, once
	the drop is over, is out: a unit lost without a death, or a seat never
	taken, would keep their squad alive for ever. Not the gulag's, whose
	lane spawns them. A spawn asked for holds it off: in a Glassed game for
	ROYALE_SPAWN_WAIT_SECONDS at most, then the slot is out at once, by the
	same call) */
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		byte state = royale.rules.slots[slot].state;
		boolean in_fight = state == ROYALE_RULES_IN_PELICAN || state == ROYALE_RULES_FALLING ||
			state == ROYALE_RULES_ALIVE || state == ROYALE_RULES_DOWNED;

		if (!in_fight || royale.rules.phase < ROYALE_RULES_PHASE_PLAY ||
			royale.rules.phase >= ROYALE_RULES_PHASE_RESULTS ||
			royale_living_unit(royale_player_of_slot(slot)) != NONE)
		{
			royale.unitless_ticks[slot] = 0;
			royale.spawn_waited_ticks[slot] = 0;
			continue;
		}
		if (royale_spawn_wait_holds(royale.spawn_requested[slot], royale_glassed(), &royale.spawn_waited_ticks[slot]))
		{
			royale.unitless_ticks[slot] = 0;
			continue;
		}
		if (royale.spawn_requested[slot])
		{
			/* (the unit never came: no longer asked for. A ride that still
			holds the slot lets go of it in its fly step, this tick) */
			platform_log("royale: slot %ld out: no unit %d seconds after one was asked for (state %d), match tick %ld",
				slot, ROYALE_SPAWN_WAIT_SECONDS, state, royale.rules.match_time);
			royale.spawn_requested[slot] = FALSE;
			royale.spawn_waited_ticks[slot] = 0;
			royale.unitless_ticks[slot] = 0;
			royale_rules_died(&royale.rules, &royale.settings, slot, NONE, royale_gulag_proc);
			glassed_events_scan(&royale.rules, royale.slot_player, _glassed_events_by_no_unit);
			continue;
		}
		if (++royale.unitless_ticks[slot] >= ROYALE_UNITLESS_SECONDS * TICKS_PER_SECOND)
		{
			platform_log("royale: slot %ld out: no unit for %d seconds (state %d)", slot, ROYALE_UNITLESS_SECONDS,
				state);
			royale.unitless_ticks[slot] = 0;
			royale_rules_died(&royale.rules, &royale.settings, slot, NONE, royale_gulag_proc);
			glassed_events_scan(&royale.rules, royale.slot_player, _glassed_events_by_no_unit);
		}
	}
	royale_find_revivers();
	royale_rules_tick(&royale.rules, &royale.settings, royale.reviver, royale.events, royale_match_seed(),
		royale_gulag_proc);
	glassed_events_scan(&royale.rules, royale.slot_player, _glassed_events_by_rules_tick);
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		long player_index;
		long unit_index;

		if (!royale.events[slot])
			continue;
		player_index = royale_player_of_slot(slot);
		unit_index = royale_living_unit(player_index);
		if (royale.events[slot] & ROYALE_RULES_EVENT_REVIVED)
		{
			if (unit_index != NONE)
				object_get(unit_index)->object.body_vitality = ROYALE_REVIVED_HEALTH;
			platform_log("royale: slot %ld revived", slot);
		}
		if (royale.events[slot] & ROYALE_RULES_EVENT_BLED_OUT)
		{
			/* (its unit's death is the death: player_killed_player hears it) */
			if (unit_index == NONE)
				royale_rules_died(&royale.rules, &royale.settings, slot, NONE, royale_gulag_proc);
			else if (royale.bled_unit[slot] != unit_index)
			{
				royale.bled_unit[slot] = unit_index;
				unit_kill(unit_index);
			}
		}
	}
	if (phase != royale.rules.phase)
		platform_log("royale: phase %d (%d squads alive)", royale.rules.phase, royale.rules.squads_alive);
	glassed_events_tick(&royale.rules, royale.slot_player);
}

/* every machine: the downed have no shields */
static void royale_downed_update(
	void)
{
	long slot;

	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		long unit_index;
		struct object_datum *object;

		if (royale.rules.slots[slot].state != ROYALE_RULES_DOWNED)
			continue;
		unit_index = royale_living_unit(royale_player_of_slot(slot));
		if (unit_index == NONE)
			continue;
		object = object_get(unit_index);
		object->object.shield_vitality = 0.0f;
	}
}

/* every machine logs each phase and player state as it comes, alike, with
the match time: a host's and a client's logs compare line by line */
static void royale_log_changes(
	void)
{
	long slot;

	if (royale.logged_phase != royale.rules.phase)
	{
		platform_log("royale: phase %d -> %d at match tick %ld (play began %ld; %ld host states taken, %ld clock fixes)",
			royale.logged_phase, royale.rules.phase, royale.rules.match_time, royale.rules.play_start,
			royale.states_taken, royale.clock_corrections);
		royale.logged_phase = royale.rules.phase;
	}
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		if (royale.logged_state[slot] == royale.rules.slots[slot].state)
			continue;
		platform_log("royale: slot %ld state %d -> %d at match tick %ld", slot, royale.logged_state[slot],
			royale.rules.slots[slot].state, royale.rules.match_time);
		/* (Glassed's: brought back from out watching, for the banner, until
		down on the island or out again) */
		if (royale.logged_state[slot] == ROYALE_RULES_SPECTATING &&
			royale.rules.slots[slot].state == ROYALE_RULES_IN_PELICAN)
		{
			royale.returning[slot] = TRUE;
		}
		else if (royale.rules.slots[slot].state != ROYALE_RULES_IN_PELICAN &&
			royale.rules.slots[slot].state != ROYALE_RULES_FALLING)
		{
			royale.returning[slot] = FALSE;
		}
		royale.logged_state[slot] = royale.rules.slots[slot].state;
	}
}

static void royale_log_results(
	void)
{
	short squad;

	/* (every machine, each tick: its pools' highest counts and late lines) */
	pool_watch_tick(royale.rules.match_time, royale.rules.play_start);
	if (royale.results_logged || royale.rules.phase < ROYALE_RULES_PHASE_RESULTS)
		return;
	royale.results_logged = TRUE;
	if (royale_round_none_left())
	{
		platform_log("royale: results: no squad left, the fire took the last, after %ld ticks (%d squads)",
			royale.rules.match_time, royale.rules.squad_count);
	}
	else
	{
		platform_log("royale: results: squad %d wins after %ld ticks (%d squads)",
			royale.rules.winner == 0xFF ? -1 : royale.rules.winner, royale.rules.match_time, royale.rules.squad_count);
	}
	if (network_game_distributed_client())
	{
		platform_log("royale: client took %ld host states, its clock put right %ld times", royale.states_taken,
			royale.clock_corrections);
	}
	for (squad = 0; squad < royale.rules.squad_count; squad++)
	{
		long a = royale_squad_member(squad, 0);
		long b = royale_squad_member(squad, 1);

		platform_log("royale: squad %d place %d kills %d+%d", squad, royale.rules.placement[squad],
			royale_player_kills(a), royale_player_kills(b));
	}
	/* (the pools' lines, each machine's own) */
	pool_watch_end();
}

static void royale_update(
	void)
{
	if (royale.slayer.update)
		royale.slayer.update();
	if (!royale.started)
		royale_start_lanes();
	if (!network_game_distributed_client())
		royale_host_tick();
	/* (a client's clock goes on by itself, as the host's: the host's state
	only corrects it) */
	else
		royale_rules_advance(&royale.rules, &royale.settings);
	royale_downed_update();
	royale_log_changes();
	royale_beacon_update();
	royale_log_results();
	/* (the lanes, on every machine, before the objects move) */
	royale_map_tick();
	royale_loot_give_owed();
	royale_insertion_tick();
	royale_loot_tick();
	royale_beam_tick();
	royale_gulag_tick();
	royale_bots_tick();
	royale_scale_tick();
	royale_cinema_tick();
	royale_audio_tick();
	royale_fx_tick();
	royale_hud_tick();
	royale_vehicles_tick();
	glassed_ai_tick();
	glassed_screen_tick();
	csmemset(royale.action_held, 0, sizeof(royale.action_held));
}

static void royale_player_killed_player(
	long killing_player_index,
	long killing_object_index,
	long dead_player_index,
	boolean friendly_fire)
{
	long slot = royale_slot(dead_player_index);

	if (royale.slayer.player_killed_player)
		royale.slayer.player_killed_player(killing_player_index, killing_object_index, dead_player_index, friendly_fire);
	if (slot == NONE)
		return;
	royale.bled_unit[slot] = NONE;
	/* (a client's rules and gulag line are the host's: royale_read_network_state) */
	if (!network_game_distributed_client())
	{
		platform_log("royale: slot %ld died (state %d) to slot %ld at tick %ld", slot,
			royale.rules.slots[slot].state, royale_slot(killing_player_index), royale.rules.match_time);
		glassed_events_death(&royale.rules, slot, royale_slot(killing_player_index));
		royale_rules_died(&royale.rules, &royale.settings, slot, royale_slot(killing_player_index),
			royale_gulag_proc);
		glassed_events_scan(&royale.rules, royale.slot_player, _glassed_events_by_death);
	}
}

/* a player's score, as the scoreboard and the postgame's places rank them:
their squad's place first (100 a squad beaten), then their kills, so the
winning squad's players come first */
static long royale_get_player_score(
	long player_index,
	enum get_score_type score_type)
{
	short squad = royale_squad_of(player_index);
	short place = squad != NONE ? royale_squad_placement(squad) : 0;
	long score = royale_player_kills(player_index);

	(void)score_type;
	if (place > 0)
		score += (long)(royale.rules.squad_count + 1 - place) * 100;
	return score;
}

/* the scoreboard's and the carnage report's score: the squad's kills, as
their Kills column counts them (the game's statistics: the Reclaimer's
too) */
static wchar_t *royale_format_player_score(
	long player_index,
	wchar_t *text)
{
	struct player_datum *player = player_try_and_get(player_index);
	long mate = royale_squadmate_of(player_index);
	struct player_datum *mate_player = mate != NONE ? player_try_and_get(mate) : NULL;
	long kills = (player ? player->statistics.kills[0] : 0) + (mate_player ? mate_player->statistics.kills[0] : 0);

	usprintf(text, L"%ld", kills);
	return text;
}

static wchar_t *royale_format_score_name(
	wchar_t *text)
{
	usprintf(text, royale_solos() ? L"Kills" : L"Squad kills");
	return text;
}

/* (the game's "won" and "lost": the winning squad's players won, everyone
else lost; NONE before there is a winner) */
static long royale_did_player_win(
	long player_index)
{
	short winners = royale_winning_squad();

	if (winners == NONE)
		return NONE;
	return royale_squad_of(player_index) == winners ? TRUE : FALSE;
}

long royale_player_place(
	long player_index)
{
	short squad = royale_squad_of(player_index);
	short place = squad != NONE ? royale_squad_placement(squad) : 0;

	return place > 0 ? (long)(place - 1) : NONE;
}

boolean royale_winners_label(
	wchar_t *text,
	short count)
{
	short squad = royale.rules.winner != 0xFF ? (short)royale.rules.winner : NONE;
	wchar_t names[2][16];
	short seat;

	/* (a draw: every player of the squads that shared it) */
	if (royale_active() && royale_round_drawn() && count >= 2)
	{
		short length = 0;

		usnprintf(text, count - 1, L"DRAW:");
		text[count - 1] = 0;
		for (squad = 0; squad < royale_squad_count(); squad++)
		{
			if (!royale_squad_drew(squad))
				continue;
			for (seat = 0; seat < 2; seat++)
			{
				struct player_datum *player = player_try_and_get(royale_squad_member(squad, seat));
				short index;

				if (!player)
					continue;
				for (index = 0; index < (short)NUMBEROF(player->name) && index < 15 && player->name[index]; index++)
					names[0][index] = player->name[index];
				names[0][index] = 0;
				for (length = 0; length < count - 1 && text[length]; length++)
					;
				usnprintf(text + length, count - 1 - length, L"%s%s", length > 5 ? L", " : L" ", names[0]);
				text[count - 1] = 0;
			}
		}
		return TRUE;
	}
	/* (Glassed's lone squad taken by the fire: no one won, as its own
	screens say) */
	if (royale_active() && royale_round_none_left() && count >= 2)
	{
		usnprintf(text, count - 1, royale_solos() ? L"NO ONE LEFT" : L"NO SQUAD LEFT");
		text[count - 1] = 0;
		return TRUE;
	}
	if (!royale_active() || squad == NONE || count < 2)
		return FALSE;
	for (seat = 0; seat < 2; seat++)
	{
		struct player_datum *player = player_try_and_get(royale_squad_member(squad, seat));
		short index;

		for (index = 0; player && index < (short)NUMBEROF(player->name) && index < 15 && player->name[index]; index++)
			names[seat][index] = player->name[index];
		names[seat][index] = 0;
	}
	if (names[1][0])
		usnprintf(text, count - 1, L"%s & %s WIN", names[0], names[1]);
	else
		usnprintf(text, count - 1, L"%s WINS", names[0]);
	text[count - 1] = 0;
	return TRUE;
}

/* (royale_beam.c's) the fire on a player is told of their hits */
void royale_beam_player_hurt(long attacker, long victim);

/* the game calls this on the host alone, for every hit with a player on both
sides, the killing one too */
static void royale_player_damaged_player(
	long damaging_player_index,
	long dead_player_index,
	boolean damage_type)
{
	if (royale.slayer.player_damaged_player)
		royale.slayer.player_damaged_player(damaging_player_index, dead_player_index, damage_type);
	royale_beam_player_hurt(damaging_player_index, dead_player_index);
}

struct game_engine *royale_engine_get(
	struct game_engine const *slayer)
{
	royale.slayer = *slayer;
	royale.engine = *slayer;
	royale.engine.initialize_for_new_map = royale_initialize_for_new_map;
	royale.engine.update = royale_update;
	royale.engine.player_damaged_player = royale_player_damaged_player;
	royale.engine.player_killed_player = royale_player_killed_player;
	royale.engine.get_player_score = royale_get_player_score;
	royale.engine.format_player_score = royale_format_player_score;
	royale.engine.format_score_name = royale_format_score_name;
	royale.engine.did_player_win = royale_did_player_win;
	return &royale.engine;
}

/* ---- the game's hooks */

boolean royale_should_spawn(
	long player_index)
{
	long slot = royale_slot(player_index);

	if (slot == NONE || !royale_active())
		return FALSE;
	if (royale.rules.phase == ROYALE_RULES_PHASE_LOBBY)
		return TRUE;
	/* (a test's HALO_ROYALE_RETURN_NO_UNIT: the returned slot's unit never
	comes) */
	if (slot == royale.test_withheld_slot)
		return FALSE;
	return royale.spawn_requested[slot] && !royale_rules_out(royale.rules.slots[slot].state);
}

void royale_postspawn(
	long player_index)
{
	long slot = royale_slot(player_index);
	struct player_datum *player = player_get(player_index);
	real_point3d position;
	real_vector3d facing;

	if (slot != NONE)
	{
		royale.spawn_requested[slot] = FALSE;
		royale.bled_unit[slot] = NONE;
	}
	if (player->unit_index != NONE && royale_gulag_spawn_point(player_index, &position, &facing))
		object_set_position(player->unit_index, &position, &facing, NULL);
	/* (the lobby's: stepped off the start they spawned at, in a ring by
	their slot, so the map's few starts (a campaign level's) stay free for
	the rest of a big game's players) */
	else if (player->unit_index != NONE && slot != NONE && royale.rules.phase == ROYALE_RULES_PHASE_LOBBY)
	{
		real angle = (real)(slot % 16) * (6.2831853f / 16.0f);
		real radius = 0.6f + 0.45f * (real)(slot / 16);

		object_get_origin(player->unit_index, &position);
		position.x += radius * cosf(angle);
		position.y += radius * sinf(angle);
		position.z += 0.1f;
		object_set_position(player->unit_index, &position, NULL, NULL);
	}
	royale_loot_postspawn(player_index);
	royale_gulag_postspawn(player_index);
}

boolean royale_game_over(
	void)
{
	return royale_active() && royale.rules.phase == ROYALE_RULES_PHASE_OVER;
}

boolean royale_absorb_lethal_damage(
	long object_index,
	long attacker_player_index)
{
	struct unit_datum *unit;
	long player_index;
	long slot;
	boolean downed;

	if (!royale_active())
		return FALSE;
	unit = (struct unit_datum *)object_try_and_get_and_verify_type(object_index, _object_mask_biped);
	if (!unit || unit->unit.player_index == NONE)
		return FALSE;
	player_index = unit->unit.player_index;
	slot = royale_slot(player_index);
	if (slot == NONE)
		return FALSE;
	if (network_game_distributed_client())
	{
		/* (a client's prediction, by the host's own rule on the host's
		state; its kill comes from the host if they die) */
		downed = !royale.settings.no_downs && royale_rules_can_be_downed(&royale.rules, slot);
	}
	else
	{
		downed = royale_rules_lethal(&royale.rules, &royale.settings, slot, royale_slot(attacker_player_index));
		if (downed)
			platform_log("royale: slot %ld downed by %ld", slot, royale_slot(attacker_player_index));
	}
	if (!downed)
		return FALSE;
	unit->object.body_vitality = ROYALE_DOWNED_HEALTH;
	unit->object.shield_vitality = 0.0f;
	return TRUE;
}

void royale_player_control(
	long player_index,
	struct unit_control_data *control)
{
	long slot = royale_slot(player_index);

	if (!royale_active() || slot == NONE)
		return;
	if (TEST_FLAG(control->control_flags, _unit_control_action_bit))
		royale.action_held[slot] = TRUE;
	if (royale.rules.slots[slot].state != ROYALE_RULES_DOWNED)
		return;
	/* (crawling: crouched, slow, no shots, grenades, melee, jumps, swaps or
	equipment) */
	control->control_flags = (word)((control->control_flags & ~(UNIT_CONTROL_GUNNER_MASK |
		FLAG(_unit_control_jump_bit) | FLAG(_unit_control_use_equipment_bit) | FLAG(_unit_control_action_bit))) |
		FLAG(_unit_control_crouch_modifier_bit));
	control->primary_trigger = 0.0f;
	control->throttle.i *= ROYALE_CRAWL_SPEED;
	control->throttle.j *= ROYALE_CRAWL_SPEED;
}

/* ---- the network state: Slayer's (its size first), then the rules'
discrete part and the gulag's line, then the clock

What changes only with events comes first: the host sends the state when it
changes (game_engine_write_network_state). The clock comes last, outside
that check (royale_network_state_clock_size): every machine advances its own
(royale_rules_advance), and the host's rides along as a correction with each
state, and at least every few seconds (network_distributed.c). */

/* a client's clock more than this off the host's (the message's age added)
is put right; nearer, it keeps its own steady count */
#define ROYALE_CLOCK_SLACK_TICKS (TICKS_PER_SECOND / 4)

/* (a client) the host's map config's hash against this machine's: the host's
config rules (its bounds, beam and gulag are the game's: the host decides
every death); a client whose own differs draws and predicts by a wrong one,
which its player is told, once a game */
static void royale_config_check(
	unsigned long host_hash)
{
	short local_player_index;

	if (host_hash == royale.config_hash || royale.config_mismatch_told)
		return;
	royale.config_mismatch_told = TRUE;
	platform_log("royale: this machine's map config (%08lx) is not the host's (%08lx): the host's rules hold, "
		"this machine's beam, bounds and gulag may show wrong", royale.config_hash, host_hash);
	for (local_player_index = 0; local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		if (local_player_get_player_index(local_player_index) != NONE)
			hud_print_message(local_player_index, royale_glassed() ?
				L"Your Glassed map data differs from the host's: update the game." :
				L"Your Royale map data differs from the host's: update the game.");
	}
}

long royale_write_network_state(
	byte *buffer,
	long size)
{
	long slayer_size;
	long written;
	long rules_size;
	long gulag_size;
	long clock_size;
	byte *cursor;
	byte *end = buffer + size;

	royale.clock_bytes = 0;
	if (size < (long)sizeof(long))
		return 0;
	/* (Slayer's whole, then Royale's in what is left: Slayer's takes 2.4 KB
	with 64-bit longs, and given less it writes nothing, which a client
	refuses) */
	slayer_size = game_engine_slayer_write_network_state(buffer + sizeof(long), size - (long)sizeof(long));
	if (slayer_size <= 0)
		return 0;
	csmemcpy(buffer, &slayer_size, sizeof(slayer_size));
	cursor = buffer + sizeof(long) + slayer_size;
	rules_size = royale_rules_write_discrete(&royale.rules, cursor, (long)(end - cursor));
	if (!rules_size)
		return 0;
	cursor += rules_size;
	gulag_size = royale_gulag_write_network_state(cursor, (long)(end - cursor));
	if (!gulag_size)
		return 0;
	cursor += gulag_size;
	/* (the host's map config's hash: a client's own that differs is told,
	royale_config_check) */
	if (end - cursor < (long)sizeof(royale.config_hash))
		return 0;
	csmemcpy(cursor, &royale.config_hash, sizeof(royale.config_hash));
	cursor += sizeof(royale.config_hash);
	/* (Glassed's: the squads' spent calls and the calls held, then its
	Marines' fight and the players they have turned on, glassed_ai.c) */
	if (royale_glassed())
	{
		long beacon_size = royale_beacon_write(royale.beacon_spent, royale.rules.squad_count, royale.calls, cursor,
			(long)(end - cursor));
		long glassed_size;
		long waits_size;

		if (!beacon_size)
			return 0;
		cursor += beacon_size;
		glassed_size = glassed_ai_write_network_state(cursor, (long)(end - cursor));
		if (!glassed_size)
			return 0;
		cursor += glassed_size;
		/* (then the gulag's waits) */
		waits_size = royale_gulag_write_waits(cursor, (long)(end - cursor));
		if (!waits_size)
			return 0;
		cursor += waits_size;
	}
	/* (more of the discrete part goes here: the clock stays last) */
	clock_size = royale_rules_write_clock(&royale.rules, cursor, (long)(end - cursor));
	if (!clock_size)
		return 0;
	cursor += clock_size;
	written = (long)(cursor - buffer);
	royale.clock_bytes = clock_size;
	return written;
}

long royale_network_state_clock_size(
	void)
{
	return royale_active() ? royale.clock_bytes : 0;
}

boolean royale_read_network_state(
	byte const *buffer,
	long size,
	boolean first)
{
	long slayer_size;
	long read;
	struct royale_rules rules;
	unsigned long host_config_hash;
	boolean spent[ROYALE_RULES_MAXIMUM_SQUADS];
	struct royale_beacon_call calls[ROYALE_BEACON_MAXIMUM_CALLS];
	byte const *cursor;
	byte const *end = buffer + size;

	if (!network_game_distributed_client() || size < (long)sizeof(long))
		return FALSE;
	csmemcpy(&slayer_size, buffer, sizeof(slayer_size));
	if (slayer_size < 0 || slayer_size > size - (long)sizeof(long))
		return FALSE;
	cursor = buffer + sizeof(long) + slayer_size;
	read = royale_rules_read_discrete(cursor, (long)(end - cursor), &rules);
	if (read == NONE)
		return FALSE;
	cursor += read;
	read = royale_gulag_read_network_state(cursor, (long)(end - cursor));
	if (read == NONE)
		return FALSE;
	cursor += read;
	if (end - cursor < (long)sizeof(host_config_hash))
		return FALSE;
	csmemcpy(&host_config_hash, cursor, sizeof(host_config_hash));
	cursor += sizeof(host_config_hash);
	if (royale_glassed())
	{
		read = royale_beacon_read(cursor, (long)(end - cursor), rules.squad_count, spent, calls);
		if (read == NONE)
			return FALSE;
		cursor += read;
		read = glassed_ai_read_network_state(cursor, (long)(end - cursor));
		if (read == NONE)
			return FALSE;
		cursor += read;
		read = royale_gulag_read_waits(cursor, (long)(end - cursor));
		if (read == NONE)
			return FALSE;
		cursor += read;
	}
	read = royale_rules_read_clock(cursor, (long)(end - cursor), &rules);
	if (read == NONE || cursor + read != end)
		return FALSE;
	if (!game_engine_slayer_read_network_state(buffer + sizeof(long), slayer_size, first))
		return FALSE;
	if (royale_glassed())
	{
		/* (a test's planted fault: the spent calls passed over) */
		if (!royale.test_drop_spent)
			csmemcpy(royale.beacon_spent, spent, sizeof(royale.beacon_spent));
		csmemcpy(royale.calls, calls, sizeof(royale.calls));
	}
	/* (the host's clock was its own when it sent this, half a round trip
	ago) */
	{
		long before = royale.rules.match_time;
		long ahead = (long)(distributed_own_round_trip_ticks() / 2.0f + 0.5f);

		royale_rules_take(&royale.rules, &rules, ahead, ROYALE_CLOCK_SLACK_TICKS, first || !royale.clock_taken);
		royale.states_taken++;
		if (royale.rules.match_time != before)
		{
			royale.clock_corrections++;
			platform_log("royale: client clock %ld -> %ld (host's %ld, %ld ticks ago)", before, royale.rules.match_time,
				rules.match_time, ahead);
		}
	}
	royale.clock_taken = TRUE;
	royale_gulag_take_network_state();
	glassed_ai_take_network_state();
	royale_config_check(host_config_hash);
	return TRUE;
}

long royale_play_start_time(
	void)
{
	return royale_active() ? royale.rules.play_start : NONE;
}

/* ---- the HUD */

static void royale_text(
	rectangle2d const *bounds,
	short justification,
	wchar_t const *text,
	real red,
	real green,
	real blue,
	real alpha)
{
	long font_index = hud_get_font_index();
	real_argb_color color;

	if (font_index == NONE)
		return;
	color.alpha = alpha;
	color.red = red;
	color.green = green;
	color.blue = blue;
	/* (Glassed's: smaller where the view is too narrow for the line) */
	if (justification == 2 && royale_glassed())
	{
		royale_hud_fitted_text(bounds, text, &color);
		return;
	}
	draw_string_set_draw_mode(font_index, NONE, justification, 0, &color);
	rasterizer_draw_unicode_string(bounds, NULL, NULL, 0, text);
}

static short royale_line_height(
	void)
{
	long font_index = hud_get_font_index();
	struct font_header *font;

	if (font_index == NONE)
		return 16;
	font = font_definition_get(font_index);
	return (short)MAX(font->ascending_height + font->descending_height + font->leading_height, 8);
}

/* the view's window in the view's coordinates */
static rectangle2d royale_window(
	void)
{
	rectangle2d window = render.camera.window_bounds;

	offset_rectangle2d(&window, -render.camera.viewport_bounds.x0, -render.camera.viewport_bounds.y0);
	return window;
}

void royale_hud_row(
	short row,
	short *top,
	short *bottom)
{
	rectangle2d window = royale_window();
	short line = royale_line_height();

	*top = (short)(window.y0 + line / 2 + row * line);
	*bottom = (short)(*top + line);
}

/* (Glassed's) a sealed door's line (the island file's letters) as the
banner's text */
static void royale_door_text(
	char const *line,
	wchar_t *text,
	short size)
{
	short index;

	for (index = 0; index < size - 1 && line[index]; index++)
		text[index] = (wchar_t)(unsigned char)line[index];
	text[index] = 0;
}

/* the line at the top: the lobby's countdown, DROP while this player is
aboard or falling (Glassed's says to press jump once that takes them out),
RECLAIMED, or Glassed's BACK FROM THE GULAG, while a gulag winner rides or
falls back, and (Glassed's) a sealed door's line while this player stands at
it (once down, the squads left and the kills are the HUD's: royale_hud.c) */
static void royale_draw_banner(
	long player_index)
{
	rectangle2d window = royale_window();
	rectangle2d bounds;
	wchar_t text[96];
	long seconds;
	enum royale_player_state state = royale_player_state(player_index);
	char const *door_line = royale_map_door_line(player_index);

	switch (royale.rules.phase)
	{
	case ROYALE_RULES_PHASE_LOBBY:
		seconds = MAX(royale.settings.lobby_ticks - royale.rules.phase_time, 0) / TICKS_PER_SECOND;
		if (royale_solos())
			usnprintf(text, NUMBEROF(text) - 1, L"GLASSED  -  THE DROP IS IN %ld", seconds + 1);
		else if (royale_glassed())
			usnprintf(text, NUMBEROF(text) - 1, L"GLASSED  -  SQUADS DRAWN IN %ld", seconds + 1);
		else
			usnprintf(text, NUMBEROF(text) - 1, L"ROYALE  -  SQUADS DRAWN IN %ld", seconds + 1);
		break;
	case ROYALE_RULES_PHASE_INSERTION:
		if (door_line)
			royale_door_text(door_line, text, NUMBEROF(text));
		else if (state != ROYALE_PLAYER_IN_PELICAN && state != ROYALE_PLAYER_FALLING)
			return;
		else if (royale_glassed() && royale_insertion_may_jump(player_index))
			usnprintf(text, NUMBEROF(text) - 1, ROYALE_PRESS_JUMP_LINE);
		else
			usnprintf(text, NUMBEROF(text) - 1, royale_solos() ? L"DROP  -  %d PLAYERS" : L"DROP  -  %d SQUADS",
				royale.rules.squads_alive);
		break;
	case ROYALE_RULES_PHASE_PLAY:
	case ROYALE_RULES_PHASE_ENDGAME:
		/* (a gulag's winner riding back to the island, Glassed's, then
		falling back to it) */
		if (state == ROYALE_PLAYER_IN_PELICAN && royale_glassed())
			usnprintf(text, NUMBEROF(text) - 1, royale_beacon_returning(player_index) ? L"CALLED BACK  -  JUMP WHEN READY" :
				L"BACK FROM THE GULAG  -  JUMP WHEN READY");
		else if (state == ROYALE_PLAYER_FALLING)
			usnprintf(text, NUMBEROF(text) - 1, royale_beacon_returning(player_index) ? L"CALLED BACK  -  DROPPING IN" :
				royale_glassed() ? L"BACK FROM THE GULAG  -  DROPPING IN" : L"RECLAIMED  -  REDEPLOYING");
		else if (door_line)
			royale_door_text(door_line, text, NUMBEROF(text));
		else
			return;
		break;
	default:
		return;
	}
	text[NUMBEROF(text) - 1] = 0;
	bounds.x0 = window.x0;
	bounds.x1 = window.x1;
	royale_hud_row(ROYALE_HUD_ROW_BANNER, &bounds.y0, &bounds.y1);
	royale_text(&bounds, 2, text, 1.0f, 0.85f, 0.4f, 1.0f);
}

void royale_draw(
	short local_player_index)
{
	long player_index = local_player_get_player_index(local_player_index);

	if (!royale_active() || player_index == NONE || cinematic_in_progress())
		return;
	/* (the flyover, the victory and the carnage report: the cinema's
	alone, royale_cinema.c) */
	if (royale.rules.phase >= ROYALE_RULES_PHASE_RESULTS || royale_cinema_owns_screen(local_player_index))
	{
		royale_cinema_draw(local_player_index);
		return;
	}
	/* (in the gulag: its lines alone; the beam, the squad and the map are
	not theirs until they win) */
	if (royale_player_state(player_index) == ROYALE_PLAYER_GULAG)
	{
		royale_gulag_draw();
		return;
	}
	/* (the squadmate, the downed/out lines and the counts are the HUD's:
	royale_hud.c) */
	royale_draw_banner(player_index);
	royale_loot_draw();
	royale_insertion_draw();
	royale_beam_draw();
	royale_gulag_draw();
	royale_fx_draw(local_player_index);
	royale_hud_draw(local_player_index);
	royale_cinema_draw(local_player_index);
}
