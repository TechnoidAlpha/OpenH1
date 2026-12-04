/*
NETWORK_TEST.C

Automated system link sessions for testing the netcode without the menus
(debug.network_test in config.toml, HALO_NETWORK_TEST):

- "host:<map>[:<variant>[,<variant>...]]" hosts a game on that
  multiplayer map (bloodgulch, ...) with one of the built-in game variants
  (slayer by default; game_engine_get_variant_by_name), as the pregame
  screen's fast setup does, and starts it debug.network_test_start seconds
  later; with more variants, once a game is over (debug.network_test_score
  makes it short) the next, as the host's button on the scores does (also
  when the host's playlist or a change has a next game: network_host_game.c,
  which sets it up in the lobby and starts it). A map
  with a path is that level (custom_maps\a30, a Custom Edition map's), and
  the variant "coop" makes the game network co-op on it, at normal
  difficulty, as the Map screen does for a campaign level; a variant with
  a rotation entry's rules (team_slayer+ghosts=2+banshees=1) is built as a
  dedicated server builds that entry's;
- "local:<map>[:<variant>...]" the same with a local (split screen) game of
  one player, as Multiplayer > Split Screen of the Xbox's menus sets one up
  (no other machine joins it; the bots of bots.count join it, as they join
  a hosted game);
- "join" searches for games and joins the first it finds, as picking it in
  the system link list does;
- "browse" joins the game with the most players that the server browser
  lists after five seconds (internet play's public games: a host's with
  debug.network_test_public), co-op ones last, as picking it there does,
  and then as "join". It logs what it lists.
- "follow" (a party's member: debug.party) joins its party's leader's
  internet game once the party asks it to (p2p_party_follow), its invite's
  host reached, and then as "join": the Party screen's follow without the
  menus (and so without a player profile);
- "log" hosts and joins nothing: the game that runs (map_name, in init.txt,
  plays one without the menus) is logged, as below.
- "probe" (halo --probe [<invite>]: a list site's look at a server) searches
  as "join" does, joins nothing, and prints the first game it finds (with
  an invite, only its host's, over its tunnel; without, one on the LAN) on
  the standard output as one line of JSON, then exits (1, with ok false, if
  none is found in PROBE_SECONDS).

Once the game runs, every second each machine logs where every player's
unit is, so the machines' views of the game can be compared, and the host
how far its own run of each client's player came from the client's
(network_distributed_divergence): tools/net_compare.py compares two builds
so (port/linux/NETCODE.md, "Comparing two builds", has the line's format).

Scripted play for the netcode's parts the bots' wandering does not reach:
debug.network_test_kill (the host kills the last player every so often),
debug.network_test_shoot (every so often each machine's player hits the
next with their weapon's projectile, when the level's structure leaves a
line from their eye to the target, as the host checks: a client's through
its report to the host) and debug.network_test_vehicle (the host seats the last player as a
vehicle's driver that many seconds in, takes them out 15 seconds on, and 5
seconds later stands them at a vehicle's driver's entrance, where a joining
machine's player holds the action button, as getting in does; with
debug.network_test_hitch the frame then stops for that many seconds, as a
stall of the renderer or of the VR runtime stops it, which the host must
play through)
and debug.network_test_pickup (the last player stands on a weapon lying
about that many seconds in, and a joining machine's player holds the action
button a second later, to pick it up), and debug.network_test_elevator (every
player stood on a campaign level's elevator, which the host rides to its
other end and back, each frame of each machine logged: where the platform
and the players are drawn, and its own player's view).

debug.network_test_cues: console lines the host (or a game of one machine)
runs at their ticks, counted from the first tick every player of
debug.network_test_cue_players has a unit (tools/stagekit's scenarios).

The latency figures (NETCODE.md, "Measuring latency"), on the computer's own
clock (CLOCK_MONOTONIC, in microseconds, which every copy on one computer
shares): each machine logs when each player's unit first takes a pull of
the trigger or a push of the stick, at the sub-step that takes it ("press",
local on the player's own machine, remote on the others), and when a hit of
its own player's is reported, dealt by the host and its damage shown;
tools/net_compare.py --latency pairs them up.

Called from the main loop every frame (main.c).
*/

#include "cseries.h"
#include "game_modes.h"
#include "main/main.h"
#include "bink/bink_playback.h"
#include "interface/player_ui.h"
#include "saved games/player_profile.h"
#include "interface/ui_widget.h"
#include "networking/network_game_globals.h"
#include "networking/network_client_manager.h"
#include "networking/network_server_manager.h"
#include "demo.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "game/players.h"
#include "objects/objects.h"
#include "units/units.h"
#include "units/bipeds.h"
#include "units/unit_definitions.h"
#include "items/weapons.h"
#include "items/weapon_definitions.h"
#include "items/projectile_definitions.h"
#include "items/items.h"
#include "objects/damage.h"
#include "physics/collisions.h"
#include "scenario/scenario.h"
#include "tag_files/tag_files.h"
#include "camera/observer.h"
#include "hs/hs.h"
#include "cutscene/cinematics.h"
#include "devices/devices.h"
#include "devices/device_machines.h"
#include "devices/device_definitions.h"
#include "network_clock.h"
#include "network_distributed.h"

#include "../src/p2p.h" /* port: port/linux/src/p2p.c, p2p_lobby.c */
#include "network_chat.h"
#include "network_markers.h"
#include "server_gametypes.h"
#include "network_party.h"
#include "network_voice.h"
#include "sim_rate.h"
#include "network_standard.h"
#include "network_host_game.h"
#include "halo_keyboard.h"
#include "game/game_allegiance.h"
#include "bots.h"
#include "vehicle_hijack.h"
#include "network_coop.h"
#include "checkpoint_history.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the platform layer's (port/linux/src/port_config.c) */
const char *config_string(char const *name);
/* a player profile's own settings (port_config.h; player_settings.c) */
int config_profile_write(char const *folder, char const *name, char const *value);
int config_profile_viewmodel_weapon_write(char const *folder, char const *path, double const values[6]);
int player_settings_profile_folder(long profile_index, char *folder, unsigned long size);
void player_settings_update(void);
int config_boolean(char const *name);
double config_real(char const *name);
unsigned long config_changes(void);
long config_integer(char const *name);
int config_write(char const *name, char const *value);
void platform_log(char const *format, ...);
unsigned long system_milliseconds(void);
/* xbox_kernel.c's: the computer's monotonic clock, shared by its processes */
unsigned long long platform_shared_clock_microseconds(void);
/* bsp_switch_test.c's */
void bsp_switch_test_update(boolean main_menu_loaded);
/* damage.c's */
void damage_kill_object_for_player(long object_index, long player_index);
/* network_damage.c's */
void network_damage_demo_hit_begin(struct damage_data const *damage, long object_index, short node_index,
	short region_index, short material_index, real_vector3d const *object_normal);
/* network_distributed.c's */
void network_distributed_statistics(long *sent, long *received, long *corrections);
void network_distributed_remote_statistics(long *corrections, long *history_corrections, long *history_kept);
void network_distributed_remote_kind_statistics(short kind, long *corrections, long *history_corrections,
	long *history_kept, long *wrong);
void network_distributed_substep_request_statistics(long *asked, long *corrected, long *missed, long *taken);
void network_distributed_batch_bytes(long *to_host, long *to_clients, short *clients);
void network_distributed_batch_datagrams(long *to_host, long *to_clients);
void network_distributed_type_bytes(long bytes[256]);
void network_distributed_divergence(long *samples, long *apart, real *mean, real *largest);
void network_distributed_player_divergence(short player_index, long *samples, long *apart);
void network_distributed_item_statistics(long *creates, long *deletes, long *failures, long *removed);
void network_damage_statistics(long *sent_reports, long *dealt_reports, long *rejected_reports, long *replayed_events);
void network_damage_prediction_statistics(long *shown, long *answered, long *unanswered, long *kills,
	long *kills_confirmed, long *kills_refused);
long distributed_own_ping(void);
long distributed_player_measured_ping(short player_index);
/* xinput_sdl.c's */
void test_input_hold_action(int hold);
/* d3d8_device.c's: the next frame saved as debug.screenshot_directory's
<name>.bmp */
void halo_screenshot_named(const char *name);
void test_input_press(unsigned long buttons);
/* menu_functions.c's: whether the client's advertised game at the index is
an internet play peer's (over the tunnel), not the LAN's */
boolean menu_advertised_game_from_peer(long index);

enum
{
	/* how long a probe looks for a game (halo --probe), and the client's
	advertised games (network_client_manager.c's) */
	PROBE_SECONDS = 30,
	PROBE_MAXIMUM_GAMES = 9,
};

enum
{
	_network_test_off,
	_network_test_host,
	_network_test_join,
	_network_test_browse,
	_network_test_follow,
	_network_test_log,
	_network_test_probe,
	_network_test_campaign,
};

static struct
{
	boolean checked;
	short mode;
	char map_name[128];
	char variant_name[128];
	/* "local:": a local (split screen) game, not a system link one; its
	players (debug.network_test_players: split screen's views, the first
	controller's the first) */
	boolean local;
	short local_players;
	/* ... the variant of this game, of variant_name's list; and the seconds
	the last game's scores have been shown */
	short variant_index;
	real postgame_seconds;
	boolean game_over;
	real start_delay;
	real menu_seconds;
	boolean set_up;
	/* (the hosted game's whole invite logged, for the test that joins it:
	the game's own lines give its first digits only, since players post
	their logs. This is debug.network_test's host alone, a test's machine,
	whose log nobody posts) */
	boolean invite_logged;
	real setup_seconds;
	boolean started;
	boolean joined;
	boolean map_set;
	boolean player_added;
	real joined_seconds;
	boolean team_set;
	real kill_interval;
	real shoot_interval;
	real vehicle_time;
	real hitch_seconds;
	real pickup_time;
	/* debug.network_test_camouflage's */
	real camouflage_time;
	char pickup_weapon[64];
	/* debug.network_test_place's: where and which way, and when */
	boolean place;
	real_point3d place_position;
	real place_yaw, place_pitch, place_time;
	/* (and the second local player's, after a ";": a split screen's other
	player, a light of its own beside the first one's view) */
	boolean place_second;
	real_point3d place_second_position;
	real place_second_yaw, place_second_pitch;
	/* ... or ("object:<name>[:<distance>[:<degrees>]]"): that far from the
	nearest object lying about whose tag's name has it (one with a unit
	riding it first), facing it, from a side the level leaves a line from
	(the player's, turned that many degrees about it first: two machines'
	players at one object from two sides) */
	char place_object[64];
	real place_distance;
	real place_turn;
	/* ... and the object, the player's aim kept on it (from where they
	settle) until this tick */
	long place_target;
	long place_aim_until;
	/* debug.network_test_elevator's: when, which elevator, and the one
	chosen (NONE before), when its riders stood on it and it last stopped */
	real elevator_time;
	long elevator_choice;
	long elevator_index;
	long elevator_stood;
	long elevator_stopped;
	/* debug.network_test_deck's: the vehicle the first player was stood on
	(NONE before) */
	boolean deck;
	long deck_vehicle;
	/* debug.network_test_vehicle_seat's "<vehicle>:<seat>" */
	char vehicle_name[64];
	char seat_label[64];
	/* debug.network_test_hijack's: when, whether this machine's player
	watches (else jacks), and the vehicle it found */
	real hijack_time;
	boolean hijack_watch;
	boolean hijack_clients_jack;
	/* ... and whether the vehicle is left empty, for a stock entry to compare */
	boolean hijack_empty;
	long hijack_vehicle;
	long hijack_victim;
	/* ... its rounds (";" between them), the one under way, whether its
	vehicle drives past the jacker (":moving") and the vehicle's name
	(":vehicle=<name>", else debug.network_test_vehicle_seat's) */
	char hijack_rounds[256];
	short hijack_round;
	boolean hijack_moving;
	char hijack_vehicle_name[32];
	/* debug.network_test_chat's, and the lines said this game */
	real chat_time;
	short chat_lines_said;
	/* debug.network_test_party's */
	real party_time;
	/* debug.network_test_ping's, and the steps done this game */
	real ping_time;
	short ping_steps;
	/* debug.network_test_teammate_ping's, and whether it pinged this game */
	real teammate_ping_time;
	boolean teammate_pinged;
	long score_to_win;
	/* the most players the host's games take (debug.network_test_most_players;
	0: the game's own) */
	long maximum_players;
	long logged_time;
	boolean public_game;
	boolean browsing;
	boolean browse_listed;
	float browse_seconds;
	float probe_seconds;
	/* debug.network_test_cues: each line and its tick from the cues' start,
	the first tick every player of cue_players has a unit (NONE until then) */
	struct
	{
		long tick;
		char line[256];
	} cues[32];
	short cue_count;
	short next_cue;
	long cue_players;
	long cues_start;
	/* debug.network_test_stop: the ticks from cues_start the game plays
	before it quits, 0 never */
	long stop_ticks;
	/* debug.network_test_lobby_cues: the next one's place in its text */
	short next_lobby_cue;
} network_test;

/* the latency figures' presses: each player's unit at the last sub-step,
and what of it was down (a bit a kind of press) */
enum
{
	_network_test_press_fire,
	_network_test_press_move,
	NUMBER_OF_NETWORK_TEST_PRESSES
};
static struct
{
	long unit_index[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	byte down[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
} network_test_presses;

static void network_test_presses_substep(short substep_index, short substep_count, real seconds);

/* the variant at the index of the list (copied to name), FALSE past its end */
static boolean network_test_variant(
	short index,
	char *name,
	size_t size)
{
	char const *variant = network_test.variant_name;

	for (; index > 0 && variant; index--)
	{
		variant = strchr(variant, ',');
		if (variant)
			variant++;
	}
	if (!variant || !*variant)
		return FALSE;
	if (name)
	{
		size_t length = strcspn(variant, ",");

		snprintf(name, size, "%.*s", (int)length, variant);
	}
	return TRUE;
}

/* whether a test's settings that change the game's simulation work (the
HALO_ROYALE_* ones, debug.bot_player's and debug.bots_weapon): in a network
test's run alone (debug.network_test, as HALO_NETWORK_TEST_QUIT works only
in one), never in a player's game, where one machine's would part it from
the others' or give its player what the rules do not */
boolean network_test_hooks(
	void)
{
	return config_string("debug.network_test")[0] != 0;
}

/* debug.network_test_hijack's round (";" between them): "<seconds>[:watch|
:client][:empty][:moving][:vehicle=<name>]", taken up (none: its time 0) */
static void network_test_hijack_round(
	short round)
{
	char const *text = network_test.hijack_rounds;
	char segment[128];
	char const *end;
	char const *name;
	short index;

	for (index = 0; index < round && text; index++)
	{
		text = strchr(text, ';');
		if (text)
			text++;
	}
	network_test.hijack_round = round;
	network_test.hijack_vehicle = NONE;
	network_test.hijack_victim = NONE;
	network_test.hijack_time = 0.0f;
	network_test.hijack_vehicle_name[0] = 0;
	if (!text || !text[0])
		return;
	end = strchr(text, ';');
	snprintf(segment, sizeof(segment), "%.*s", end ? (int)(end - text) : (int)strlen(text), text);
	network_test.hijack_time = (real)atof(segment);
	network_test.hijack_watch = strstr(segment, ":watch") != NULL;
	network_test.hijack_clients_jack = strstr(segment, ":client") != NULL;
	network_test.hijack_empty = strstr(segment, ":empty") != NULL;
	network_test.hijack_moving = strstr(segment, ":moving") != NULL;
	name = strstr(segment, ":vehicle=");
	if (name)
	{
		name += strlen(":vehicle=");
		snprintf(network_test.hijack_vehicle_name, sizeof(network_test.hijack_vehicle_name), "%.*s",
			(int)strcspn(name, ":"), name);
	}
	if (round > 0)
		platform_log("network test: hijack: round %d at %.1f s: %s", round, network_test.hijack_time, segment);
}

/* ... its vehicle's name: the round's, else debug.network_test_vehicle_seat's,
else a Ghost */
static char const *network_test_hijack_vehicle_name(
	void)
{
	if (network_test.hijack_vehicle_name[0])
		return network_test.hijack_vehicle_name;
	return network_test.vehicle_name[0] ? network_test.vehicle_name : "ghost";
}

static void network_test_read_settings(
	void)
{
	char const *setting = config_string("debug.network_test");

	network_test.checked = TRUE;
	if ((!strncmp(setting, "host:", 5) && setting[5]) || (!strncmp(setting, "local:", 6) && setting[6]))
	{
		char *colon;

		network_test.mode = _network_test_host;
		network_test.local = setting[0] == 'l';
		snprintf(network_test.map_name, sizeof(network_test.map_name), "%s", strchr(setting, ':') + 1);
		snprintf(network_test.variant_name, sizeof(network_test.variant_name), "slayer");
		colon = strchr(network_test.map_name, ':');
		if (colon)
		{
			*colon = 0;
			snprintf(network_test.variant_name, sizeof(network_test.variant_name), "%s", colon + 1);
		}
	}
	/* "campaign:<level>": the campaign on this machine alone, its
	debug.network_test_players players in split screen (2: Multiplayer's
	SPLIT-SCREEN CO-OP, the Xbox's Cooperative Play) */
	else if (!strncmp(setting, "campaign:", 9) && setting[9])
	{
		network_test.mode = _network_test_campaign;
		snprintf(network_test.map_name, sizeof(network_test.map_name), "%s", setting + 9);
	}
	else if (!strcmp(setting, "join"))
	{
		network_test.mode = _network_test_join;
	}
	else if (!strcmp(setting, "browse"))
	{
		network_test.mode = _network_test_browse;
	}
	else if (!strcmp(setting, "follow"))
	{
		network_test.mode = _network_test_follow;
	}
	else if (!strcmp(setting, "log"))
	{
		network_test.mode = _network_test_log;
	}
	else if (!strcmp(setting, "probe"))
	{
		network_test.mode = _network_test_probe;
	}
	network_test.public_game = config_boolean("debug.network_test_public") != 0;
	network_test.start_delay = (real)config_real("debug.network_test_start");
	network_test.local_players = (short)PIN(config_integer("debug.network_test_players"), 1, MAXIMUM_NUMBER_OF_LOCAL_PLAYERS);
	network_test.kill_interval = (real)config_real("debug.network_test_kill");
	network_test.shoot_interval = (real)config_real("debug.network_test_shoot");
	network_test.vehicle_time = (real)config_real("debug.network_test_vehicle");
	network_test.deck = config_boolean("debug.network_test_deck") != 0;
	network_test.deck_vehicle = NONE;
	network_test.hitch_seconds = (real)config_real("debug.network_test_hitch");
	network_test.pickup_time = (real)config_real("debug.network_test_pickup");
	network_test.camouflage_time = (real)config_real("debug.network_test_camouflage");
	network_test.elevator_time = (real)config_real("debug.network_test_elevator");
	network_test.elevator_choice = config_integer("debug.network_test_elevator_index");
	network_test.elevator_index = NONE;
	network_test.elevator_stood = NONE;
	network_test.chat_time = (real)config_real("debug.network_test_chat");
	network_test.party_time = (real)config_real("debug.network_test_party");
	network_test.ping_time = (real)config_real("debug.network_test_ping");
	network_test.teammate_ping_time = (real)config_real("debug.network_test_teammate_ping");
	snprintf(network_test.pickup_weapon, sizeof(network_test.pickup_weapon), "%s",
		config_string("debug.network_test_pickup_weapon"));
	{
		char const *place = config_string("debug.network_test_place");
		char const *at = strchr(place, '@');
		float x, y, z, yaw, pitch;

		network_test.place = sscanf(place, "%f %f %f %f %f", &x, &y, &z, &yaw, &pitch) == 5;
		network_test.place_object[0] = 0;
		network_test.place_distance = 4.0f;
		network_test.place_turn = 0.0f;
		network_test.place_target = NONE;
		if (!strncmp(place, "object:", 7))
		{
			char const *name = place + 7;
			size_t length = strcspn(name, ":@");

			snprintf(network_test.place_object, sizeof(network_test.place_object), "%.*s", (int)length, name);
			if (name[length] == ':')
			{
				char const *turn = strchr(name + length + 1, ':');

				network_test.place_distance = (real)atof(name + length + 1);
				if (turn && (!at || turn < at))
					network_test.place_turn = (real)atof(turn + 1);
			}
			network_test.place = network_test.place_object[0] != 0;
			x = y = z = yaw = pitch = 0.0f;
		}
		network_test.place_position.x = x;
		network_test.place_position.y = y;
		network_test.place_position.z = z;
		network_test.place_yaw = yaw;
		network_test.place_pitch = pitch;
		network_test.place_time = at ? (real)atof(at + 1) : 1.0f;
		{
			char const *second = strchr(place, ';');

			network_test.place_second = second && sscanf(second + 1, "%f %f %f %f %f", &x, &y, &z, &yaw, &pitch) == 5;
			network_test.place_second_position.x = x;
			network_test.place_second_position.y = y;
			network_test.place_second_position.z = z;
			network_test.place_second_yaw = yaw;
			network_test.place_second_pitch = pitch;
		}
	}
	{
		char const *seat = config_string("debug.network_test_vehicle_seat");
		char const *colon = strchr(seat, ':');

		if (colon)
		{
			snprintf(network_test.vehicle_name, sizeof(network_test.vehicle_name), "%.*s", (int)(colon - seat), seat);
			snprintf(network_test.seat_label, sizeof(network_test.seat_label), "%s", colon + 1);
		}
		else
		{
			network_test.vehicle_name[0] = 0;
			snprintf(network_test.seat_label, sizeof(network_test.seat_label), "%s", seat);
		}
	}
	snprintf(network_test.hijack_rounds, sizeof(network_test.hijack_rounds), "%s",
		config_string("debug.network_test_hijack"));
	network_test_hijack_round(0);
	network_test.score_to_win = (long)config_integer("debug.network_test_score");
	network_test.maximum_players = (long)config_integer("debug.network_test_most_players");
	network_test.cue_players = MAX(1, config_integer("debug.network_test_cue_players"));
	network_test.cues_start = NONE;
	network_test.stop_ticks = MAX(0L, (long)(config_real("debug.network_test_stop") * TICKS_PER_SECOND + 0.5));
	{
		char const *cue = config_string("debug.network_test_cues");

		while (*cue)
		{
			char const *end = strchr(cue, '|');
			int length = end ? (int)(end - cue) : (int)strlen(cue);
			char *line;
			double second = strtod(cue, &line);
			short index;

			if (!(second >= 0.0 && second < 86400.0) || line == cue || line >= cue + length ||
				cue + length - line >= (int)sizeof(network_test.cues[0].line))
			{
				platform_log("network test: cue \"%.*s\" is not \"<second> <line>\" of %d characters at most: left out",
					length, cue, (int)sizeof(network_test.cues[0].line) - 1);
			}
			else if (network_test.cue_count >= (short)NUMBEROF(network_test.cues))
			{
				platform_log("network test: cues past %d left out", (int)NUMBEROF(network_test.cues));
			}
			else
			{
				/* (in the order they run) */
				long tick = (long)(second * TICKS_PER_SECOND + 0.5);

				for (index = network_test.cue_count; index > 0 && network_test.cues[index - 1].tick > tick; index--)
					network_test.cues[index] = network_test.cues[index - 1];
				network_test.cues[index].tick = tick;
				snprintf(network_test.cues[index].line, sizeof(network_test.cues[index].line), "%.*s",
					(int)(cue + length - line), line);
				network_test.cue_count++;
			}
			cue += length + (end != NULL);
		}
	}
	if (network_test.mode != _network_test_off)
		platform_log("network test: %s", setting);
	/* (the latency figures' presses, each sub-step: none without a test) */
	if (network_test.mode != _network_test_off && network_test.mode != _network_test_probe)
	{
		short player_index;

		for (player_index = 0; player_index < HALO_PORT_MAXIMUM_NETWORK_PLAYERS; player_index++)
			network_test_presses.unit_index[player_index] = NONE;
		sim_substep_register(_sim_substep_network_test, network_test_presses_substep);
	}
}

/* the computer's own clock, in microseconds: the same in every copy on one
computer, so that a press on one and its sight on another are timed alike */
static unsigned long long network_test_microseconds(
	void)
{
	return platform_shared_clock_microseconds();
}

/* (each sub-step, _sim_substep_network_test) each player's unit's pull of
the trigger and push of the stick, as the sub-step's units took them: on the
player's own machine their press, on the others its sight */
static void network_test_presses_substep(
	short substep_index,
	short substep_count,
	real seconds)
{
	static char const *const names[NUMBER_OF_NETWORK_TEST_PRESSES] = { "fire", "move" };
	short connection = game_connection();
	struct data_iterator iterator;
	struct player_datum *player;

	(void)substep_index;
	(void)substep_count;
	(void)seconds;
	if (connection != _game_connection_network_client && connection != _game_connection_network_server)
		return;
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		long absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);
		struct unit_datum *unit;
		byte down = 0;
		byte pressed;
		short kind;

		if (absolute_index < 0 || absolute_index >= HALO_PORT_MAXIMUM_NETWORK_PLAYERS)
			continue;
		if (player->unit_index == NONE)
		{
			network_test_presses.unit_index[absolute_index] = NONE;
			continue;
		}
		unit = unit_get(player->unit_index);
		if (TEST_FLAG(unit->unit.control_flags, _unit_control_weapon_primary_trigger_bit))
			down |= FLAG(_network_test_press_fire);
		if (unit->unit.throttle.i * unit->unit.throttle.i + unit->unit.throttle.j * unit->unit.throttle.j > 0.25f)
			down |= FLAG(_network_test_press_move);
		pressed = network_test_presses.unit_index[absolute_index] == player->unit_index ?
			(byte)(down & ~network_test_presses.down[absolute_index]) : 0;
		network_test_presses.unit_index[absolute_index] = player->unit_index;
		network_test_presses.down[absolute_index] = down;
		for (kind = 0; kind < NUMBER_OF_NETWORK_TEST_PRESSES; kind++)
		{
			if (TEST_FLAG(pressed, kind))
			{
				platform_log("network test: press %s player %ld %s at %llu", names[kind], absolute_index,
					player->local_player_index != NONE ? "local" : "remote", network_test_microseconds());
			}
		}
	}
}

/* (network_damage.c) a hit of this machine's player made (reported), dealt
by the host, or its damage shown on this machine */
void network_test_note_hit(
	char const *what,
	long object_index)
{
	if (network_test.mode == _network_test_off || network_test.mode == _network_test_probe)
		return;
	platform_log("network test: hit %s object %lx at %llu", what, (unsigned long)object_index,
		network_test_microseconds());
}

/* a hit sound played (hit_sounds.c): who hit whom, and their teams */
void network_test_note_hit_sound(
	long attacker_player_index,
	long victim_player_index)
{
	struct player_datum *attacker = player_try_and_get(attacker_player_index);
	struct player_datum *victim = player_try_and_get(victim_player_index);

	if (network_test.mode == _network_test_off || network_test.mode == _network_test_probe || !attacker || !victim)
		return;
	platform_log("network test: hit sound player %d team %ld hit player %d team %ld at %llu",
		(int)DATUM_INDEX_TO_ABSOLUTE_INDEX(attacker_player_index), (long)attacker->team_index,
		(int)DATUM_INDEX_TO_ABSOLUTE_INDEX(victim_player_index), (long)victim->team_index,
		network_test_microseconds());
}

/* appends to a line, cut short when it is full */
static void network_test_append(
	char *line,
	int size,
	int *length,
	char const *format,
	...)
{
	va_list arguments;
	int written;

	if (*length >= size - 1)
		return;
	va_start(arguments, format);
	written = vsnprintf(line + *length, (size_t)(size - *length), format, arguments);
	va_end(arguments);
	if (written > 0)
		*length = MIN(*length + written, size - 1);
}

/* every player's unit, as this machine sees it */
static void network_test_log_players(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	char line[4096];
	int length = 0;

	line[0] = 0;
	/* (each player's name, once a game: for tests that name a player, such
	as the host's ban command) */
	{
		static wchar_t named[HALO_PORT_MAXIMUM_NETWORK_PLAYERS][12];

		if (game_time_get() < 2 * TICKS_PER_SECOND)
			csmemset(named, 0, sizeof(named));
		data_iterator_new(&iterator, player_data);
		while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		{
			long absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);
			char name[13];
			short index;

			if (absolute_index >= HALO_PORT_MAXIMUM_NETWORK_PLAYERS ||
				!csmemcmp(named[absolute_index], player->name, sizeof(named[absolute_index])))
			{
				continue;
			}
			csmemcpy(named[absolute_index], player->name, sizeof(named[absolute_index]));
			for (index = 0; index < 12 && player->name[index]; index++)
				name[index] = player->name[index] >= 32 && player->name[index] < 127 ? (char)player->name[index] : '?';
			name[index] = 0;
			platform_log("network test: player %ld is named %s", absolute_index, name);
		}
	}
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		if (player->unit_index != NONE)
		{
			struct object_datum *object = object_get(player->unit_index);
			struct unit_datum *unit = unit_get(player->unit_index);
			short slot;

			/* (riding: where its vehicle is) */
			struct object_datum *placed = object->object.parent_object_index != NONE ?
				object_get(object->object.parent_object_index) : object;

			network_test_append(line, (int)sizeof(line), &length, " player %ld: (%.3f %.3f %.3f) h%.2f/%.2f%s%s g%d/%d w",
				(long)DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index), placed->object.position.x,
				placed->object.position.y, placed->object.position.z, object->object.body_vitality,
				object->object.shield_vitality, placed != object ? " riding" : "",
				TEST_FLAG(unit->unit.flags, _unit_active_camouflaged_bit) ? " camo" : "",
				unit->unit.grenade_counts[0], unit->unit.grenade_counts[1]);
			/* where it aims (yaw and pitch, degrees), its animation state and
			how hard it is moving */
			network_test_append(line, (int)sizeof(line), &length, " a%.0f/%.0f f%.0f l%.0f/%.0f as%d/%d st%d thr%.2f",
				atan2(unit->unit.aiming_vector.j, unit->unit.aiming_vector.i) * 57.29578,
				asin(PIN(unit->unit.aiming_vector.k, -1.0f, 1.0f)) * 57.29578,
				atan2(object->object.forward.j, object->object.forward.i) * 57.29578,
				atan2(unit->unit.looking_vector.j, unit->unit.looking_vector.i) * 57.29578,
				asin(PIN(unit->unit.looking_vector.k, -1.0f, 1.0f)) * 57.29578,
				(int)unit->unit.animation.aiming_screen_index, (int)unit->unit.animation.looking_screen_index,
				(int)unit->unit.animation.state,
				sqrt(unit->unit.throttle.i * unit->unit.throttle.i + unit->unit.throttle.j * unit->unit.throttle.j));
			for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
			{
				long weapon_index = unit->unit.weapon_object_indices[slot];

				if (weapon_index != NONE)
				{
					struct weapon_datum *weapon = weapon_get(weapon_index);

					network_test_append(line, (int)sizeof(line), &length, " %lx:%d",
						(unsigned long)weapon->definition_index & 0xFFFF, weapon->weapon.magazines[0].rounds_total +
						weapon->weapon.magazines[0].rounds_loaded);
				}
			}
		}
		else
		{
			network_test_append(line, (int)sizeof(line), &length, " player %ld: dead",
				(long)DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index));
		}
		/* the game type's score and the kills and deaths */
		network_test_append(line, (int)sizeof(line), &length, " s%ld k%d d%d f%d t%ld m%d",
			game_engine && game_engine->get_player_score ?
				game_engine->get_player_score(iterator.datum_index, _get_score_individual) : -1L,
			player->statistics.kills[0], player->statistics.deaths, player->statistics.friendly_fire_kills, (long)player->team_index,
			(int)player->network_player_data.machine_index);
	}
	{
		long sent, received, corrections;
		struct object_iterator objects;
		long ground_items = 0;
		long creates, deletes, failures, removed;
		long sent_reports, dealt_reports, rejected_reports, replayed_events;
		/* this machine's player and where its camera is (a player that never
		spawns leaves it where it began) */
		long local_player_index = local_player_get_player_index(0);
		struct observer_result const *camera = observer_get_camera(0);
		long divergence_samples, divergence_apart;
		real divergence_mean, divergence_largest;

		object_iterator_new(&objects, _object_mask_weapon | _object_mask_equipment, 0);
		while (object_iterator_next(&objects))
		{
			struct item_datum *item = item_get(objects.index);

			if (item->object.parent_object_index == NONE &&
				TEST_FLAG(item->object.flags, _object_connected_to_map_bit) &&
				!TEST_FLAG(item->item.flags, _item_attached_to_unit_bit))
			{
				ground_items++;
			}
		}
		network_distributed_statistics(&sent, &received, &corrections);
		network_distributed_item_statistics(&creates, &deletes, &failures, &removed);
		network_damage_statistics(&sent_reports, &dealt_reports, &rejected_reports, &replayed_events);
		network_distributed_divergence(&divergence_samples, &divergence_apart, &divergence_mean, &divergence_largest);

		platform_log("network test: tick %ld%s | items %ld (+%ld -%ld !%ld x%ld) | %s to %ld | sent %ld received %ld corrected %ld"
			" | hits %ld dealt %ld rejected %ld replayed %ld | local %ld camera (%.1f %.1f %.1f) respawn %ld"
			" | drift %ld %ld %.6f %.6f",
			game_time_get(), line, ground_items, creates, deletes, failures, removed,
			game_engine_can_score() ? "playing" : "game over",
			game_engine_running() ? (long)game_engine_get_variant()->universal_variant.score_to_win : 0L,
			sent, received, corrections,
			sent_reports, dealt_reports, rejected_reports, replayed_events,
			local_player_index == NONE ? -1L : (long)DATUM_INDEX_TO_ABSOLUTE_INDEX(local_player_index),
			camera ? camera->position.x : 0.0f, camera ? camera->position.y : 0.0f, camera ? camera->position.z : 0.0f,
			local_player_index == NONE ? 0L : (long)player_get(local_player_index)->respawn_timer,
			divergence_samples, divergence_apart, divergence_mean, divergence_largest);
		/* (a client: its own players' hits it showed at once, and how the
		host's word on them went: network_damage.c) */
		if (game_connection() == _game_connection_network_client)
		{
			long shown, answered, unanswered, kills, kills_confirmed, kills_refused;

			network_damage_prediction_statistics(&shown, &answered, &unanswered, &kills, &kills_confirmed,
				&kills_refused);
			platform_log("network test: predicted hits %ld answered %ld unanswered %ld | kills %ld confirmed %ld"
				" refused %ld", shown, answered, unanswered, kills, kills_confirmed, kills_refused);
		}
		/* (the bytes of the second's datagrams, the per-tick stream: to the
		host, and to the clients, each) */
		{
			long to_host, to_clients;
			short clients;

			network_distributed_batch_bytes(&to_host, &to_clients, &clients);
			platform_log("network test: bandwidth to host %ld to clients %ld (%d clients, %ld each) bytes a second",
				to_host, to_clients, (int)clients, clients ? to_clients / clients : 0L);
			network_distributed_batch_datagrams(&to_host, &to_clients);
			platform_log("network test: datagrams to host %ld to clients %ld a second", to_host, to_clients);
			/* (the host: the message types of those bytes, the largest five) */
			if (game_connection() == _game_connection_network_server)
			{
				long bytes[256];
				char text[160];
				short taken[5];
				short rank;

				network_distributed_type_bytes(bytes);
				text[0] = 0;
				for (rank = 0; rank < 5; rank++)
				{
					short type, best = NONE;

					for (type = 0; type < 256; type++)
					{
						short other;

						for (other = 0; other < rank && taken[other] != type; other++)
							;
						if (other == rank && bytes[type] && (best == NONE || bytes[type] > bytes[best]))
							best = type;
					}
					taken[rank] = best;
					if (best != NONE)
						snprintf(text + strlen(text), sizeof(text) - strlen(text), " %d:%ld", (int)best, bytes[best]);
				}
				platform_log("network test: bytes to clients by message type%s", text);
			}
			/* (the host's actors' states of those, and the entries a press or
			an aim alone sent) */
			if (game_connection() == _game_connection_network_server)
			{
				long all, pressed, aimed;

				network_actors_bytes_sent(&all, &pressed, &aimed);
				platform_log("network test: actors to clients %ld (pressed %ld aimed %ld) bytes a second", all,
					pressed, aimed);
			}
		}
		/* (a client: its corrections of the other players' units, all and
		against its history of them, and the host's states within that
		history's tolerance it would have pulled them back to before: since
		the game began) */
		{
			long remote_corrections, history_corrections, history_kept;

			network_distributed_remote_statistics(&remote_corrections, &history_corrections, &history_kept);
			platform_log("network test: remote corrected %ld history %ld kept %ld", remote_corrections,
				history_corrections, history_kept);
			/* (by kind: a bot, the host's player, a client's the forwarded
			input drives, a client's the relayed input does; each corrected,
			against its history, kept by it, and copies found wrong) */
			{
				static char const *const kinds[] = { "bot", "host", "forwarded", "relayed" };
				short kind;

				for (kind = 0; kind < (short)(sizeof(kinds) / sizeof(kinds[0])); kind++)
				{
					long wrong;

					network_distributed_remote_kind_statistics(kind, &remote_corrections, &history_corrections,
						&history_kept, &wrong);
					platform_log("network test: remote %s corrected %ld history %ld kept %ld wrong %ld", kinds[kind],
						remote_corrections, history_corrections, history_kept, wrong);
				}
			}
		}
		/* (an OpenH1 game of several sub-steps a tick: a client's asks for
		the host's states at its sub-steps, and its copies found wrong by a
		correction past the tolerance or a missed input; the host's asks
		taken: since the game began) */
		{
			long asked, corrected, missed, taken;

			network_distributed_substep_request_statistics(&asked, &corrected, &missed, &taken);
			platform_log("network test: substep asks %ld (wrong corrected %ld missed %ld) taken %ld", asked,
				corrected, missed, taken);
		}
		/* (the host: its ticks of each take of its OpenH1 clients' players'
		predictions as its ticks began, and the drift samples of the ticks
		after each, apart of compared: since the game began) */
		if (game_connection() == _game_connection_network_server)
		{
			long ticks[NUMBER_OF_DISTRIBUTED_TAKES];
			long samples[NUMBER_OF_DISTRIBUTED_TAKES];
			long apart[NUMBER_OF_DISTRIBUTED_TAKES];

			network_distributed_take_statistics(ticks, samples, apart);
			platform_log("network test: takes none %ld latest %ld late %ld earlier %ld lost %ld hold %ld"
				" | drift after latest %ld/%ld late %ld/%ld earlier %ld/%ld lost %ld/%ld hold %ld/%ld",
				ticks[_distributed_take_none], ticks[_distributed_take_latest], ticks[_distributed_take_late],
				ticks[_distributed_take_earlier], ticks[_distributed_take_lost], ticks[_distributed_take_hold],
				apart[_distributed_take_latest], samples[_distributed_take_latest],
				apart[_distributed_take_late], samples[_distributed_take_late],
				apart[_distributed_take_earlier], samples[_distributed_take_earlier],
				apart[_distributed_take_lost], samples[_distributed_take_lost],
				apart[_distributed_take_hold], samples[_distributed_take_hold]);
		}
		/* (a client of an OpenH1 game: the host's latest word on how long
		before its tick of their number this machine's inputs came, the
		words taken, and the ticks its clock skipped and the time it moved
		by to lead the host's, since the game began: network_clock.c) */
		if (game_connection() == _game_connection_network_client)
		{
			long early, reports, skipped;
			real moved;

			network_clock_statistics(&early, &reports, &skipped, &moved);
			platform_log("network test: clock early %ld reports %ld skipped %ld moved %ld us", early, reports,
				skipped, (long)(moved * 1000000.0f));
		}
		/* (the latency meter's round trips, with display.latency_meter on:
		a client's own, and each player's as this machine times it) */
		{
			char pings[512];
			int pings_length = 0;
			struct data_iterator players;

			pings[0] = 0;
			data_iterator_new(&players, player_data);
			while (data_iterator_next(&players))
			{
				short absolute_index = (short)DATUM_INDEX_TO_ABSOLUTE_INDEX(players.datum_index);
				long ping = distributed_player_measured_ping(absolute_index);

				if (ping != NONE)
					network_test_append(pings, (int)sizeof(pings), &pings_length, " %d:%ld", (int)absolute_index, ping);
			}
			platform_log("network test: ping own %ld | players%s", distributed_own_ping(),
				pings_length ? pings : " none");
		}
		/* (mixed games, network_standard.c: this machine's rate, the players it
		steps at 30 as OpenCE's, and, a client that joined as OpenCE does, what
		of OpenH1's own it heard: none of OpenH1's messages, no rate in its
		record; the host's drift, each client's player's) */
		{
			char opence[128];
			char drift[256];
			int opence_length = 0;
			int drift_length = 0;
			long openh1_messages, record_rate;
			struct data_iterator players;

			opence[0] = 0;
			drift[0] = 0;
			data_iterator_new(&players, player_data);
			while (data_iterator_next(&players))
			{
				short absolute_index = (short)DATUM_INDEX_TO_ABSOLUTE_INDEX(players.datum_index);
				long samples, apart;

				if (network_standard_player_is_opence(players.datum_index))
					network_test_append(opence, (int)sizeof(opence), &opence_length, " %d", (int)absolute_index);
				network_distributed_player_divergence(absolute_index, &samples, &apart);
				if (samples)
				{
					network_test_append(drift, (int)sizeof(drift), &drift_length, " %d:%ld/%ld", (int)absolute_index,
						apart, samples);
				}
			}
			network_standard_legacy_heard(&openh1_messages, &record_rate);
			platform_log("network test: rate %ld opence players%s | legacy heard openh1 %ld record %ld"
				" | drift by player%s",
				sim_rate_get(), opence_length ? opence : " none", openh1_messages, record_rate,
				drift_length ? drift : " none");
		}
	}
}

/* each of this machine's players hits the next player with their weapon's
projectile, as its impact would, when it is within the projectile's reach
(as a real shot is: the host checks it) */
static void network_test_shoot(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		struct data_iterator targets;
		struct player_datum *target = NULL;
		struct player_datum *candidate;
		struct unit_datum *unit;
		long weapon_index;
		struct weapon_definition *weapon;
		struct weapon_trigger_definition *trigger;
		long damage_index = NONE;
		real reach = 0.0f;
		boolean melee;
		struct damage_data damage;
		struct object_datum *target_object;
		real_vector3d direction;

		if (player->local_player_index == NONE || player->unit_index == NONE)
			continue;
		data_iterator_new(&targets, player_data);
		while ((candidate = (struct player_datum *)data_iterator_next(&targets)) != NULL)
		{
			if (candidate != player && candidate->unit_index != NONE)
			{
				target = candidate;
				break;
			}
		}
		unit = unit_get(player->unit_index);
		if (!target || unit->unit.current_weapon_index == NONE ||
			TEST_FLAG(object_get(target->unit_index)->object.damage_flags, _object_dead_bit))
		{
			continue;
		}
		weapon_index = unit->unit.weapon_object_indices[unit->unit.current_weapon_index];
		if (weapon_index == NONE)
			continue;
		weapon = weapon_definition_get(object_get(weapon_index)->definition_index);
		if (weapon->weapon.triggers.count > 0)
		{
			trigger = TAG_BLOCK_GET_ELEMENT(&weapon->weapon.triggers, 0, struct weapon_trigger_definition);
			if (trigger->projectile.index != NONE)
			{
				struct projectile_definition *projectile = projectile_definition_get(trigger->projectile.index);

				damage_index = projectile->projectile.impact_damage.index;
				/* (how far it flies: its range, or at its speed for as long as
				its timer runs; none for no bound, network_damage.c) */
				if (projectile->projectile.maximum_range > 0.0f)
					reach = projectile->projectile.maximum_range;
				else if (projectile->projectile.detonation_timer_starts == 0)
				{
					reach = projectile->projectile.timer_upper_bound * TICKS_PER_SECOND *
						MAX(projectile->projectile.initial_velocity, projectile->projectile.final_velocity);
				}
			}
		}
		/* (else its melee: a blow's epicenter is its striker's, as
		unit_cause_player_melee_damage has it) */
		melee = damage_index == NONE;
		if (melee)
			damage_index = weapon->weapon.melee_attack_damage.index;
		if (damage_index == NONE)
			continue;
		target_object = object_get(target->unit_index);
		/* (a blow reaches only a target at hand, as the host checks) */
		if (melee)
		{
			real dx = target_object->object.position.x - unit->object.position.x;
			real dy = target_object->object.position.y - unit->object.position.y;
			real dz = target_object->object.position.z - unit->object.position.z;

			if (dx * dx + dy * dy + dz * dz > 1.5f * 1.5f)
				continue;
		}
		/* (a shot reaches no further than its projectile flies, with a margin
		for how far the target is from where the shot started) */
		else if (reach > 0.0f)
		{
			real dx = target_object->object.position.x - unit->object.position.x;
			real dy = target_object->object.position.y - unit->object.position.y;
			real dz = target_object->object.position.z - unit->object.position.z;

			if (dx * dx + dy * dy + dz * dz > 0.9f * reach * 0.9f * reach)
				continue;
		}
		/* (a shot needs a line to the target, as the host checks:
		network_damage.c's distributed_report_line_of_sight, whose flags
		these are) */
		if (!melee)
		{
			unsigned long flags = FLAG(_collision_test_structure_bit) |
				FLAG(_collision_test_front_facing_surfaces_bit) | FLAG(_collision_test_ignore_invisible_surfaces_bit) |
				FLAG(_collision_test_ignore_breakable_surfaces_bit) | FLAG(_collision_test_ignore_two_sided_surfaces_bit);
			real_point3d eye;
			struct collision_result collision;

			unit_get_camera_position(player->unit_index, &eye);
			if (collision_test_line(flags, &eye, &target_object->object.bounding_sphere_center, NONE, &collision))
				continue;
		}
		damage_data_new(&damage, damage_index);
		damage.owner_player_index = iterator.datum_index;
		damage.owner_object_index = player->unit_index;
		damage.owner_team_index = unit->object.owner_team_index;
		damage.origin = melee ? unit->object.bounding_sphere_center : target_object->object.position;
		damage.epicenter = melee ? unit->object.bounding_sphere_center : target_object->object.position;
		direction.i = target_object->object.position.x - unit->object.position.x;
		direction.j = target_object->object.position.y - unit->object.position.y;
		direction.k = target_object->object.position.z - unit->object.position.z;
		normalize3d(&direction);
		damage.direction = direction;
		damage.scale = 1.0f;
		scenario_location_from_point(&damage.location, &damage.epicenter);
		/* (the host's: an event of a demo's, dealt again in its playback,
		demo.c) */
		network_damage_demo_hit_begin(&damage, target->unit_index, NONE, NONE, NONE, NULL);
		object_cause_damage(&damage, target->unit_index, NONE, NONE, NONE, NULL);
		demo_event_end();
		platform_log("network test: player %ld shoots player %ld",
			(long)DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index), (long)(target - (struct player_datum *)player_data->data));
	}
}

/* debug.network_test_hitch: the frame stopped for that many seconds, as
a stall of the renderer or of the VR runtime stops it (nothing sent, read
or ticked meanwhile) */
static void network_test_hitch(
	void)
{
	unsigned long start = system_milliseconds();
	unsigned long length = (unsigned long)(network_test.hitch_seconds * 1000.0f);

	if (network_test.hitch_seconds <= 0.0f)
		return;
	platform_log("network test: the frame stops for %.1f seconds", network_test.hitch_seconds);
	while (system_milliseconds() - start < length)
		;
}

/* debug.network_test_step_cost: a network game's client spends that many
milliseconds more on each step (each sub-step at 60 and 120) it runs, busy,
as a slower computer's heavier ticks would: a test of how its frames and
clock bear ticks that cost more than their time (game_time.c) */
void network_test_step_cost(
	void)
{
	static unsigned long read_at = (unsigned long)-1;
	static unsigned long long microseconds;
	unsigned long long start;

	if (read_at != config_changes())
	{
		read_at = config_changes();
		microseconds = (unsigned long long)(MAX(0.0, config_real("debug.network_test_step_cost")) * 1000.0);
	}
	if (!microseconds || !network_game_distributed_client())
		return;
	start = platform_shared_clock_microseconds();
	while (platform_shared_clock_microseconds() - start < microseconds)
		;
}

/* the host seats the last player as the nearest vehicle's driver, or out */
/* the host brings the players far from the first (on foot) near it, so
that they are within their weapons' reach (network_test_shoot shoots only
so near, as a player does); the host moving a client's player, as a
teleporter does */
static void network_test_gather(
	boolean leave_last)
{
	struct data_iterator iterator;
	struct player_datum *player;
	struct player_datum *first = NULL;
	struct player_datum *last = NULL;
	short count = 0;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		if (!first)
			first = player;
		last = player;
	}
	if (!first || first->unit_index == NONE)
		return;
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		struct object_datum const *center = object_get(first->unit_index);
		struct object_datum *unit;
		real_point3d position;
		real dx, dy, dz;

		if (player == first || player->unit_index == NONE || (leave_last && player == last))
			continue;
		count++;
		unit = object_get(player->unit_index);
		if (unit->object.parent_object_index != NONE || TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
			continue;
		dx = unit->object.position.x - center->object.position.x;
		dy = unit->object.position.y - center->object.position.y;
		dz = unit->object.position.z - center->object.position.z;
		if (dx * dx + dy * dy + dz * dz <= 20.0f * 20.0f)
			continue;
		/* (beside it, where the map is open: at its feet and its head) */
		{
			static real const offsets[][2] = { { 1.5f, 0.0f }, { -1.5f, 0.0f }, { 0.0f, 1.5f }, { 0.0f, -1.5f },
				{ 1.5f, 1.5f }, { -1.5f, -1.5f }, { 1.5f, -1.5f }, { -1.5f, 1.5f } };
			short try_index;

			for (try_index = 0; try_index < (short)NUMBEROF(offsets); try_index++)
			{
				short index = (short)((count + try_index) % (short)NUMBEROF(offsets));
				struct location feet, head;
				real_point3d above;

				position = center->object.position;
				position.x += offsets[index][0];
				position.y += offsets[index][1];
				position.z += 0.2f;
				above = position;
				above.z += 0.7f;
				scenario_location_from_point(&feet, &position);
				scenario_location_from_point(&head, &above);
				if (feet.cluster_index != NONE && head.cluster_index != NONE)
					break;
			}
			if (try_index >= (short)NUMBEROF(offsets))
				continue;
		}
		object_set_position(player->unit_index, &position, NULL, NULL);
		platform_log("network test: the host brings player %ld near the first",
			(long)(player - (struct player_datum *)player_data->data));
	}
}

/* the vehicle's first free seat whose label has debug.network_test_vehicle_seat's
seat in it (W-passenger, W-gunner), or NONE */
static short network_test_vehicle_seat_index(
	long vehicle_index)
{
	struct unit_definition *definition = unit_definition_get(object_get(vehicle_index)->definition_index);
	short seat_index;

	for (seat_index = 0; seat_index < definition->unit.seats.count; seat_index++)
	{
		struct unit_seat *seat = TAG_BLOCK_GET_ELEMENT(&definition->unit.seats, seat_index, struct unit_seat);

		if (strstr(seat->label, network_test.seat_label) && !unit_seat_filled(vehicle_index, seat_index))
			return seat_index;
	}
	return NONE;
}

static void network_test_vehicle(
	boolean enter)
{
	struct data_iterator iterator;
	struct player_datum *player;
	struct player_datum *last = NULL;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		last = player;
	if (!last || last->unit_index == NONE)
		return;
	if (!enter)
	{
		if (object_get(last->unit_index)->object.parent_object_index != NONE)
		{
			unit_exit_seat_end(last->unit_index);
			platform_log("network test: the last player leaves the vehicle");
		}
		return;
	}
	{
		struct object_iterator vehicles;
		long nearest_index = NONE;
		real nearest_distance = 0.0f;
		real_point3d const *position = &object_get(last->unit_index)->object.position;
		short seat_index;

		object_iterator_new(&vehicles, _object_mask_vehicle, 0);
		while (object_iterator_next(&vehicles))
		{
			real_point3d const *vehicle_position = &object_get(vehicles.index)->object.position;
			real distance = distance_squared3d(position, vehicle_position);

			/* (debug.network_test_vehicle_seat: only a vehicle of that name
			with a free seat of that label) */
			if (network_test.vehicle_name[0] &&
				!strstr(tag_get_name(object_get(vehicles.index)->definition_index), network_test.vehicle_name))
			{
				continue;
			}
			if (network_test.seat_label[0] && network_test_vehicle_seat_index(vehicles.index) == NONE)
				continue;
			if (nearest_index == NONE || distance < nearest_distance)
			{
				nearest_index = vehicles.index;
				nearest_distance = distance;
			}
		}
		if (nearest_index == NONE)
		{
			platform_log("network test: no vehicle");
			return;
		}
		if (network_test.seat_label[0])
		{
			seat_index = network_test_vehicle_seat_index(nearest_index);
			if (unit_enter_seat(last->unit_index, nearest_index, seat_index))
			{
				platform_log("network test: the last player takes seat %d of vehicle %lx", seat_index, nearest_index);
				network_test_hitch();
			}
			else
			{
				platform_log("network test: the last player cannot take seat %d of vehicle %lx", seat_index, nearest_index);
			}
			return;
		}
		for (seat_index = 0; seat_index < unit_definition_get(object_get(nearest_index)->definition_index)->unit.seats.count; seat_index++)
		{
			if (unit_seat_is_driver(nearest_index, seat_index) &&
				unit_enter_seat(last->unit_index, nearest_index, seat_index))
			{
				platform_log("network test: the last player drives vehicle %lx", nearest_index);
				network_test_hitch();
				return;
			}
		}
		platform_log("network test: the last player cannot drive vehicle %lx", nearest_index);
	}
}

/* debug.network_test_deck: the first player dropped onto the top of the
vehicle the last player drives (debug.network_test_vehicle), a second after
they take its wheel, to ride its deck; each frame from then on logs where the
first player's view and the vehicle are drawn (network_test_deck_frame) */
static void network_test_deck_stand(
	void)
{
	long first_unit = player_control_get_unit_index(0);
	long last_unit = NONE;
	struct data_iterator iterator;
	struct player_datum *player;
	struct object_datum *vehicle;
	real_point3d stand;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		last_unit = player->unit_index;
	if (first_unit == NONE || last_unit == NONE || last_unit == first_unit ||
		object_get(last_unit)->object.parent_object_index == NONE)
	{
		platform_log("network test: deck: the last player drives nothing");
		return;
	}
	network_test.deck_vehicle = object_get_ultimate_parent(last_unit);
	vehicle = object_get(network_test.deck_vehicle);
	stand = vehicle->object.bounding_sphere_center;
	stand.z += 0.5f * vehicle->object.bounding_sphere_radius + 1.0f;
	object_set_position(first_unit, &stand, NULL, NULL);
	platform_log("network test: deck: the first player dropped onto vehicle %lx at (%.2f %.2f %.2f)",
		network_test.deck_vehicle, stand.x, stand.y, stand.z);
}

/* (each frame) where the first player's view was drawn the frame before,
and the deck's vehicle's root node as drawn now */
static void network_test_deck_frame(
	void)
{
	real_matrix4x3 const *nodes;
	real_point3d camera;
	long unit_index = player_control_get_unit_index(0);
	struct biped_datum *biped;

	if (network_test.deck_vehicle == NONE || !game_in_progress() || !object_try_and_get(network_test.deck_vehicle) ||
		unit_index == NONE || config_boolean("debug.null_renderer") ||
		!render_interpolation_drawn_view_position(0, &camera))
	{
		return;
	}
	nodes = render_interpolation_object_node_matrices(network_test.deck_vehicle);
	if (!nodes)
		nodes = object_get_node_matrix(network_test.deck_vehicle, 0);
	biped = (struct biped_datum *)object_try_and_get_and_verify_type(unit_index, _object_mask_biped);
	platform_log("network test: deck frame %llu tick %ld view %.4f %.4f %.4f vehicle %.4f %.4f %.4f%s",
		network_test_microseconds(), game_time_get(), camera.x, camera.y, camera.z,
		nodes[0].position.x, nodes[0].position.y, nodes[0].position.z,
		biped && biped->biped.riding_object_index == network_test.deck_vehicle ? " riding" : "");
}

/* debug.network_test_view: (each frame) where the first local player's view
was drawn the frame before and which way it looked (yaw and pitch, degrees),
with the clock's tick, its fraction and its newest step's age */
static void network_test_view_frame(
	void)
{
	static int read, on;
	real_point3d camera;
	real_vector3d forward;
	real yaw, pitch;

	if (!read)
	{
		read = 1;
		on = config_boolean("debug.network_test_view") != 0;
	}
	if (!on || !game_in_progress() || config_boolean("debug.null_renderer") ||
		!render_interpolation_drawn_view(0, &camera, &forward))
	{
		return;
	}
	yaw = (real)atan2(forward.j, forward.i) * (180.0f / 3.14159265f);
	pitch = (real)asin(forward.k < -1.0f ? -1.0f : forward.k > 1.0f ? 1.0f : forward.k) * (180.0f / 3.14159265f);
	platform_log("network test: view frame %llu tick %ld f%.4f age %.4f view %.5f %.5f %.5f yaw %.4f pitch %.4f",
		network_test_microseconds(), game_time_get(), game_time_get_tick_fraction(), game_time_get_step_age(),
		camera.x, camera.y, camera.z, yaw, pitch);
}

/* debug.network_test_coop_continue_from: the host's co-op game goes on from
the kept checkpoint named (its base's last part), or the level's newest
("newest"), as Choose Mission's CONTINUE FROM... asks for it */
static char network_test_continue_map[128];

static void network_test_continue_from(
	char const *map_name,
	char const *which)
{
	static struct checkpoint_entry entries[CHECKPOINT_HISTORY_MAXIMUM];
	long count = checkpoint_history_list(entries, CHECKPOINT_HISTORY_MAXIMUM), index;

	for (index = 0; index < count; index++)
	{
		char const *name = strrchr(entries[index].base, '\\');

		name = name ? name + 1 : entries[index].base;
		if (strcmp(entries[index].label.map_name, map_name) || (strcmp(which, "newest") && strcmp(which, name)))
			continue;
		platform_log("network test: continuing from the kept checkpoint %s (%s)", name,
			entries[index].availability == _checkpoint_available ? "available" :
			checkpoint_history_unavailable_reason(entries[index].availability));
		checkpoint_history_request(entries[index].base, entries[index].label.map_name);
		network_coop_continue_request(TRUE);
		return;
	}
	platform_log("network test: no kept checkpoint %s of %s", which, map_name);
}

/* debug.network_test_profiles: each local player named plays with a profile
of their own ("Player <n>", made if they have none or a default one) with
the values given in it, as Settings sets them; "<player>:<setting>=<value>,
...;..." */
static void network_test_profiles(
	void)
{
	char const *cursor = config_string("debug.network_test_profiles");

	while (cursor && *cursor)
	{
		char entry[512], folder[1024];
		size_t length = strcspn(cursor, ";");
		short local_player_index;
		long profile_index;
		struct player_profile profile;
		char *setting, *next;

		snprintf(entry, sizeof(entry), "%.*s", (int)MIN(length, sizeof(entry) - 1), cursor);
		cursor += length + (cursor[length] == ';');
		local_player_index = (short)(atoi(entry) - 1);
		setting = strchr(entry, ':');
		if (local_player_index < 0 || local_player_index >= MAXIMUM_NUMBER_OF_LOCAL_PLAYERS || !setting)
		{
			platform_log("network test: debug.network_test_profiles' %s names no player 1 to 4", entry);
			continue;
		}
		profile_index = player_ui_get_active_player_profile_index(local_player_index);
		if (!player_settings_profile_folder(profile_index, folder, sizeof(folder)))
		{
			wchar_t name[MAXIMUM_PLAYER_PROFILE_NAME_LENGTH] = L"Player 1";

			name[7] = (wchar_t)(L'1' + local_player_index);
			profile_index = player_profile_new(local_player_index, name);
			/* (player 1's, made by an earlier test of the same saves: taken as
			the menus take it, the one used last, else the first, so a test
			goes on with its files, a co-op host's saved game's) */
			if (profile_index == NONE && local_player_index == 0)
			{
				profile_index = player_ui_get_player1_last_used_profile_index();
				if (profile_index == NONE)
				{
					word count = 1;

					player_profiles_enumerate_available_to_local_player_index(NONE, &count, &profile_index, FALSE);
					if ((short)count <= 0)
						profile_index = NONE;
				}
			}
			if (profile_index == NONE || !player_profile_get(profile_index, &profile) ||
				!player_settings_profile_folder(profile_index, folder, sizeof(folder)))
			{
				platform_log("network test: player %d's profile cannot be made", local_player_index + 1);
				continue;
			}
			player_ui_set_active_player_profile(local_player_index, profile_index, &profile);
		}
		for (setting++; *setting; setting = next)
		{
			char *equals;

			next = setting + strcspn(setting, ",");
			if (*next)
				*next++ = 0;
			equals = strchr(setting, '=');
			if (!equals)
				continue;
			*equals = 0;
			/* (a weapon's own offsets: display.viewmodel_weapon.<tag path>=x|y|z|pitch|yaw|roll) */
			if (!strncmp(setting, "display.viewmodel_weapon.", 25))
			{
				double values[6] = { 0 };
				char *value = equals + 1;
				short index;

				for (index = 0; index < 6 && *value; index++)
				{
					values[index] = atof(value);
					value += strcspn(value, "|");
					value += *value == '|';
				}
				if (config_profile_viewmodel_weapon_write(folder, setting + 25, values))
					platform_log("network test: player %d's profile has %s's offsets %s", local_player_index + 1,
						setting + 25, equals + 1);
				else
					platform_log("network test: player %d's profile cannot have %s's offsets", local_player_index + 1,
						setting + 25);
			}
			else if (config_profile_write(folder, setting, equals + 1))
				platform_log("network test: player %d's profile has %s = %s", local_player_index + 1, setting,
					equals + 1);
			else
				platform_log("network test: player %d's profile cannot have %s", local_player_index + 1, setting);
		}
	}
	/* (each player's folder named at once, before they join) */
	player_settings_update();
}

/* debug.network_test_name: the name the machine's first player takes (its
profile's, which it joins with), in ASCII; "<name>#<n>" also its colour
(the profile's colour of that index: 3 blue, 6 green) */
static void network_test_set_name(
	void)
{
	char const *name = config_string("debug.network_test_name");
	struct player_profile profile;
	short index;

	if (!name || !name[0])
		return;
	player_ui_get_active_player_profile(0, &profile);
	for (index = 0; name[index] && name[index] != '#' && index < MAXIMUM_PLAYER_PROFILE_NAME_LENGTH - 1; index++)
		profile.player_name[index] = (wchar_t)(unsigned char)name[index];
	profile.player_name[index] = 0;
	if (strchr(name, '#'))
		profile.primary_color_index = (short)atoi(strchr(name, '#') + 1);
	player_ui_set_active_player_profile(0, player_ui_get_active_player_profile_index(0), &profile);
	platform_log("network test: this machine's player is named %s", name);
}

/* debug.network_test_ping: each machine's first player pings what it aims
at that many seconds in, the same again 3 seconds on (taking it away), and
again 3 more on; a client then sends one as another machine's player's (the
host refuses it), and 3 seconds on each sends 6 at once (the host takes
MARKER_BURST); then the last player's machine mutes an ally's machine for
itself (the scoreboard's mute) as the other machines ping twice, 3 seconds
apart (it shows the ally's neither time), and unmutes it as the host mutes
the last player for everyone, and 3 seconds on that machine pings (the host
refuses it), and the host unmutes them 3 more on; the pings each machine
shows logged a second after each */
static short network_test_last_player_index(void);
static boolean network_test_last_player_local(void);

/* the machine of the first player of another machine who sees the first
local player's pings (their team; anyone in co-op), NONE for none */
static long network_test_ally_machine(
	void)
{
	short local_player_index = local_player_get_next(NONE);
	long viewer_index = local_player_index != NONE ? local_player_get_player_index(local_player_index) : NONE;
	struct player_datum *viewer = viewer_index != NONE ? player_get(viewer_index) : NULL;
	struct data_iterator iterator;
	struct player_datum *player;

	data_iterator_new(&iterator, player_data);
	while (viewer && (player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		if (player->local_player_index == NONE &&
			(!game_engine_running() || (game_engine_has_teams() && player->team_index == viewer->team_index)))
		{
			return player->network_player_data.machine_index;
		}
	}
	return NONE;
}

static void network_test_pings(
	void)
{
	long start = (long)(network_test.ping_time * TICKS_PER_SECOND);
	long now = game_time_get();
	short step = network_test.ping_steps;

	if (now < start - TICKS_PER_SECOND)
	{
		network_test.ping_steps = 0;
		return;
	}
	if (step % 2 == 1 && now >= start + (step / 2) * 3 * TICKS_PER_SECOND + TICKS_PER_SECOND)
	{
		short players[16];
		short count = network_markers_shown(players, NUMBEROF(players));
		char text[96];
		short index;
		int length = snprintf(text, sizeof(text), "network test: pings shown: %d", count);

		for (index = 0; index < count && length > 0 && length < (int)sizeof(text) - 8; index++)
			length += snprintf(text + length, sizeof(text) - length, " %d", players[index]);
		platform_log("%s", text);
		network_test.ping_steps++;
		return;
	}
	if (step % 2 != 0 || step >= 20 || now < start + (step / 2) * 3 * TICKS_PER_SECOND)
		return;
	switch (step / 2)
	{
	case 0:
	case 1:
	case 2:
		platform_log("network test: ping %d %s", step / 2, network_markers_ping_aimed() ? "sent" : "not sent");
		break;
	case 3:
		if (network_test.mode != _network_test_host)
			platform_log("network test: a forged ping %s", network_markers_ping_forged() ? "sent" : "not sent");
		break;
	case 4:
		platform_log("network test: a burst of pings, %d sent", network_markers_ping_burst(6));
		break;
	case 5:
	case 6:
		if (!network_test_last_player_local())
		{
			platform_log("network test: ping %d %s", step / 2, network_markers_ping_aimed() ? "sent" : "not sent");
		}
		else if (step / 2 == 5)
		{
			long ally = network_test_ally_machine();

			network_voice_mute_machine(ally, TRUE);
			platform_log("network test: machine %ld muted here", ally);
		}
		break;
	case 7:
		if (network_test.mode == _network_test_host)
			network_chat_host_mute(network_test_last_player_index(), TRUE);
		if (network_test_last_player_local())
		{
			long ally = network_test_ally_machine();

			network_voice_mute_machine(ally, FALSE);
			platform_log("network test: machine %ld unmuted here", ally);
		}
		break;
	case 8:
		if (network_test_last_player_local())
			platform_log("network test: ping %d %s", step / 2, network_markers_ping_aimed() ? "sent" : "not sent");
		break;
	default:
		if (network_test.mode == _network_test_host)
			network_chat_host_mute(network_test_last_player_index(), FALSE);
		break;
	}
	network_test.ping_steps++;
}

/* debug.network_test_chat: the host seats the last two players in one
vehicle, the nearest to the first of them with seats for both (any, a map's
own), for the vehicle chat (two joining machines' players, of one team: they
start near each other) */
static void network_test_seat_together(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	struct object_iterator vehicles;
	long units[2];
	long best_index = NONE;
	real best_distance = 0.0f;
	short count = 0;
	short index;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		if (player->unit_index == NONE)
			continue;
		units[0] = count ? units[1] : NONE;
		units[1] = player->unit_index;
		count++;
	}
	if (count < 2)
		return;
	object_iterator_new(&vehicles, _object_mask_vehicle, 0);
	while (object_iterator_next(&vehicles))
	{
		real distance;

		if (unit_definition_get(object_get(vehicles.index)->definition_index)->unit.seats.count < 2)
			continue;
		distance = distance_squared3d(&object_get(units[0])->object.position, &object_get(vehicles.index)->object.position);
		if (best_index == NONE || distance < best_distance)
		{
			best_index = vehicles.index;
			best_distance = distance;
		}
	}
	if (best_index == NONE)
	{
		platform_log("network test: no vehicle with two seats");
		return;
	}
	for (index = 0; index < (short)NUMBEROF(units); index++)
	{
		short seat_index;

		for (seat_index = 0;
			seat_index < unit_definition_get(object_get(best_index)->definition_index)->unit.seats.count; seat_index++)
		{
			if (!unit_seat_filled(best_index, seat_index) && unit_enter_seat(units[index], best_index, seat_index))
				break;
		}
	}
	platform_log("network test: the last two players ride vehicle %lx: %s, %s", best_index,
		object_get(units[0])->object.parent_object_index == best_index ? "in" : "out",
		object_get(units[1])->object.parent_object_index == best_index ? "in" : "out");
}

/* debug.network_test_chat: a line typed on the text chat's on-screen
keyboard with the controller's buttons, ticks since it began: each held
for two frames and let go for two, whatever the frame rate (a press of two
ticks falls between two frames of a machine drawing slowly) (the keyboard
opens on the first key, 'q': "gg ez", then D-pad Down to the team, then
Start) */
static void network_test_keyboard_line(
	long ticks)
{
	enum { STEP_FRAMES = 4 };
	static long frames;
	static long last_ticks = -1;
	static unsigned long const steps[] =
	{
		1UL << HALO_CHAT_PAD_UP,
		1UL << HALO_CHAT_PAD_STICK_DOWN,
		1UL << HALO_CHAT_PAD_STICK_RIGHT, 1UL << HALO_CHAT_PAD_STICK_RIGHT, 1UL << HALO_CHAT_PAD_STICK_RIGHT,
		1UL << HALO_CHAT_PAD_STICK_RIGHT,
		1UL << HALO_CHAT_PAD_A, 1UL << HALO_CHAT_PAD_A,
		1UL << HALO_CHAT_PAD_STICK_DOWN, 1UL << HALO_CHAT_PAD_STICK_DOWN,
		1UL << HALO_CHAT_PAD_A,
		1UL << HALO_CHAT_PAD_STICK_UP, 1UL << HALO_CHAT_PAD_STICK_UP, 1UL << HALO_CHAT_PAD_STICK_UP,
		1UL << HALO_CHAT_PAD_STICK_LEFT, 1UL << HALO_CHAT_PAD_STICK_LEFT,
		1UL << HALO_CHAT_PAD_A,
		1UL << HALO_CHAT_PAD_STICK_DOWN, 1UL << HALO_CHAT_PAD_STICK_DOWN,
		1UL << HALO_CHAT_PAD_STICK_LEFT, 1UL << HALO_CHAT_PAD_STICK_LEFT,
		1UL << HALO_CHAT_PAD_A,
		1UL << HALO_CHAT_PAD_DOWN,
		1UL << HALO_CHAT_PAD_START,
	};
	long step;

	/* (frames since it began: again for the next game's line) */
	if (ticks < last_ticks)
		frames = 0;
	last_ticks = ticks;
	step = frames / STEP_FRAMES;
	frames++;
	if (step >= (long)NUMBEROF(steps))
	{
		/* (after the line, let go: a held key would move nothing more) */
		if (step == (long)NUMBEROF(steps))
			test_input_press(0);
		return;
	}
	test_input_press((frames - 1) % STEP_FRAMES < STEP_FRAMES / 2 ? steps[step] : 0);
}

/* debug.network_test_chat: the last player (absolute index; NONE), whom the
host mutes; whether it is this machine's; and the first player's machine
(the network's index: the host's), which the last player's mutes */
static short network_test_last_player_index(
	void)
{
	struct data_iterator iterator;
	short last = NONE;

	data_iterator_new(&iterator, player_data);
	while (data_iterator_next(&iterator) != NULL)
		last = (short)DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);
	return last;
}

static boolean network_test_last_player_local(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	struct player_datum *last = NULL;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		last = player;
	return last && last->local_player_index != NONE;
}

static long network_test_first_player_machine(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;

	data_iterator_new(&iterator, player_data);
	player = (struct player_datum *)data_iterator_next(&iterator);
	return player ? player->network_player_data.machine_index : NONE;
}

/* debug.network_test_chat: the last player's name, in ASCII (the host
mutes it) */
static void network_test_last_player_name(
	char *name,
	short size)
{
	struct data_iterator iterator;
	struct player_datum *player;
	struct player_datum *last = NULL;
	short index;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		last = player;
	for (index = 0; last && index < size - 1 && index < (short)NUMBEROF(last->name) && last->name[index]; index++)
		name[index] = player_name_character_ascii(last->name[index]);
	name[index] = 0;
}

/* debug.network_test_party, that many seconds in: the host invites each
player it may to its party (one made for it), unless it leads one already
(debug.party), and a client asks each player in a party to let it in, as
their scoreboard menus do; then from three seconds on (its line shown) each
second each machine accepts the invite (or lets in the ask) it has, as its
key does (network_party.c) */
static void network_test_party(
	void)
{
	long party_time = (long)(network_test.party_time * TICKS_PER_SECOND);
	struct data_iterator iterator;
	struct player_datum *player;

	if (game_time_get() >= party_time && game_time_get() - party_time < TICKS_PER_SECOND)
	{
		data_iterator_new(&iterator, player_data);
		while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		{
			unsigned long actions = network_party_player_actions(iterator.datum_index);
			char name[16];
			short index;

			for (index = 0; index < 15 && index < (short)NUMBEROF(player->name) && player->name[index]; index++)
				name[index] = player_name_character_ascii(player->name[index]);
			name[index] = 0;
			platform_log("network test: party actions for %s: %s%s%s%s", name,
				TEST_FLAG(actions, _network_party_action_invite) ? "invite " : "",
				TEST_FLAG(actions, _network_party_action_join) ? "join " : "",
				TEST_FLAG(actions, _network_party_action_accept) ? "accept " : "",
				TEST_FLAG(actions, _network_party_action_add_friend) ? "add-friend" : "");
			/* (every machine sends each player it may a friend request, as the
			scoreboard's Add friend does: port/linux/src/p2p_friends.c) */
			if (TEST_FLAG(actions, _network_party_action_add_friend))
				network_party_player_act(iterator.datum_index, _network_party_action_add_friend);
			if (network_test.mode == _network_test_host && !*config_string("debug.party") &&
				TEST_FLAG(actions, _network_party_action_invite))
			{
				network_party_player_act(iterator.datum_index, _network_party_action_invite);
			}
			if (network_test.mode != _network_test_host && TEST_FLAG(actions, _network_party_action_join))
				network_party_player_act(iterator.datum_index, _network_party_action_join);
		}
	}
	if (game_time_get() >= party_time + 3 * TICKS_PER_SECOND && network_party_accept())
		platform_log("network test: a party invite accepted");
}

/* both machines stand the last player at the driver's entrance of the
nearest vehicle no one rides (a joining machine's player then holds the
action button, as a player getting in does) */
static void network_test_vehicle_approach(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	struct player_datum *last = NULL;
	struct object_iterator vehicles;
	long nearest_index = NONE;
	real nearest_distance = 0.0f;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		last = player;
	if (!last || last->unit_index == NONE || object_get(last->unit_index)->object.parent_object_index != NONE)
		return;
	object_iterator_new(&vehicles, _object_mask_vehicle, 0);
	while (object_iterator_next(&vehicles))
	{
		struct unit_datum *vehicle = unit_get(vehicles.index);
		/* (the same vehicle on every machine: the lowest index) */
		real distance = (real)DATUM_INDEX_TO_ABSOLUTE_INDEX(vehicles.index);

		if (vehicle->unit.driver_object_index != NONE || TEST_FLAG(vehicle->object.damage_flags, _object_dead_bit))
			continue;
		if (nearest_index == NONE || distance < nearest_distance)
		{
			nearest_index = vehicles.index;
			nearest_distance = distance;
		}
	}
	if (nearest_index != NONE)
	{
		short seat_index;

		for (seat_index = 0; seat_index < unit_definition_get(object_get(nearest_index)->definition_index)->unit.seats.count;
			seat_index++)
		{
			real_point3d entrance;
			real_point3d seat;

			if (unit_seat_is_driver(nearest_index, seat_index) &&
				unit_get_seat_entrance_point(last->unit_index, nearest_index, seat_index, &entrance, &seat, NULL))
			{
				object_set_position(last->unit_index, &entrance, NULL, NULL);
				platform_log("network test: the last player stands at vehicle %lx's driver's entrance (%.2f %.2f %.2f)",
					nearest_index, entrance.x, entrance.y, entrance.z);
				return;
			}
		}
	}
	platform_log("network test: no vehicle to get into");
}

/* debug.network_test_hijack: the ticks since its time, counted as the
scripted input's are (debug.test_input's script: from the cues' start, where
they have one) */
static long network_test_hijack_since(
	void)
{
	long start = network_test.cues_start != NONE ? network_test.cues_start : 0;

	return game_time_get() - start - (long)(network_test.hijack_time * TICKS_PER_SECOND);
}

/* ... the player whose side the test takes (the first not a bot), NONE for
none */
static long network_test_hijack_reference_player(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		if (player->unit_index != NONE && !bots_player_is_bot(iterator.datum_index))
		{
			return iterator.datum_index;
		}
	}
	return NONE;
}

static short network_test_hijack_driver_seat(long vehicle_index);

/* ... the vehicle of the test's kind (debug.network_test_vehicle_seat's
name, else a Ghost) nearest the unit, upright and whole: nobody's driving
it, or (driven) an enemy of the unit driving it */
static long network_test_hijack_vehicle(
	long unit_index,
	boolean driven)
{
	struct object_iterator vehicles;
	struct unit_datum *unit = unit_get(unit_index);
	char const *name = network_test_hijack_vehicle_name();
	long nearest_index = NONE;
	real nearest_distance = 0.0f;

	object_iterator_new(&vehicles, _object_mask_vehicle, 0);
	while (object_iterator_next(&vehicles))
	{
		struct unit_datum *vehicle = unit_get(vehicles.index);
		long driver_index = NONE;
		real distance = distance_squared3d(&unit->object.position, &vehicle->object.position);
		short seat_index;
		long child_index;

		if (!strstr(tag_get_name(vehicle->definition_index), name) ||
			TEST_FLAG(vehicle->object.damage_flags, _object_dead_bit) || vehicle->object.up.k < 0.7f)
		{
			continue;
		}
		/* (the rider of the test's seat: network_test_hijack_driver_seat's) */
		seat_index = network_test_hijack_driver_seat(vehicles.index);
		if (seat_index == NONE)
			continue;
		for (child_index = vehicle->object.first_child_object_index; child_index != NONE;
			child_index = object_get(child_index)->object.next_object_index)
		{
			if (TEST_FLAG(_object_mask_unit, object_get(child_index)->object.type) &&
				unit_get(child_index)->unit.parent_seat_index == seat_index)
			{
				driver_index = child_index;
			}
		}
		if (driven ? driver_index == NONE ||
			!game_team_is_enemy(unit->object.owner_team_index, unit_get(driver_index)->object.owner_team_index) :
			driver_index != NONE)
		{
			continue;
		}
		if (nearest_index == NONE || distance < nearest_distance)
		{
			nearest_index = vehicles.index;
			nearest_distance = distance;
		}
	}
	return nearest_index;
}

static short network_test_hijack_driver_seat(
	long vehicle_index)
{
	struct unit_definition *definition = unit_definition_get(object_get(vehicle_index)->definition_index);
	short seat_index;

	/* (debug.network_test_vehicle_seat's seat, "warthog:gunner", else the
	driver's) */
	for (seat_index = 0; seat_index < definition->unit.seats.count; seat_index++)
	{
		struct unit_seat *seat = TAG_BLOCK_GET_ELEMENT(&definition->unit.seats, seat_index, struct unit_seat);

		if (network_test.seat_label[0] ? strstr(seat->label, network_test.seat_label) != NULL :
			unit_seat_is_driver(vehicle_index, seat_index))
		{
			return seat_index;
		}
	}
	return NONE;
}

/* ... the host (or a game of this machine's own): an enemy of the test's
player in the driver's seat of the vehicle nearest them, held there a few
seconds (vehicle_hijack_test_hold): a bot of a multiplayer game, else the
nearest actor of the campaign's enemies that has the seat's animations */
static void network_test_hijack_seat(
	void)
{
	long reference_index = network_test_hijack_reference_player();
	struct unit_datum *reference;
	struct data_iterator players;
	struct player_datum *player;
	struct object_iterator units;
	long vehicle_index;
	long victim_index = NONE;
	real victim_distance = 0.0f;
	short seat_index;

	if (reference_index == NONE)
	{
		platform_log("network test: hijack: no player to take the test's side");
		return;
	}
	reference = unit_get(player_get(reference_index)->unit_index);
	vehicle_index = network_test_hijack_vehicle(player_get(reference_index)->unit_index, FALSE);
	/* (the campaign: the level's vehicle brought to the player, where its
	floor is about theirs, four units off one way or another) */
	if (vehicle_index != NONE && !game_engine_running() && game_connection() == _game_connection_local)
	{
		static real const ways[4][2] = { { 1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.0f, -1.0f }, { -1.0f, 0.0f } };
		real_vector3d forward = reference->object.forward;
		short way;

		forward.k = 0.0f;
		if (normalize3d(&forward) == 0.0f)
			forward = *global_forward3d;
		for (way = 0; way < 4; way++)
		{
			struct collision_result collision;
			real_point3d above;
			real_vector3d down = { 0.0f, 0.0f, -4.0f };

			above.x = reference->object.position.x + 4.0f * (forward.i * ways[way][0] - forward.j * ways[way][1]);
			above.y = reference->object.position.y + 4.0f * (forward.j * ways[way][0] + forward.i * ways[way][1]);
			above.z = reference->object.position.z + 1.5f;
			if (collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit),
				&above, &down, NONE, &collision) && fabsf(collision.point.z - reference->object.position.z) < 1.0f)
			{
				collision.point.z += 0.3f;
				object_set_position(vehicle_index, &collision.point, &forward, global_up3d);
				platform_log("network test: hijack: vehicle %lx brought to %.2f %.2f %.2f", vehicle_index,
					collision.point.x, collision.point.y, collision.point.z);
				break;
			}
		}
	}
	seat_index = vehicle_index != NONE ? network_test_hijack_driver_seat(vehicle_index) : NONE;
	if (seat_index == NONE)
	{
		struct object_iterator vehicles;

		platform_log("network test: hijack: no %s nobody drives; the vehicles:", network_test_hijack_vehicle_name());
		object_iterator_new(&vehicles, _object_mask_vehicle, 0);
		while (object_iterator_next(&vehicles))
		{
			struct unit_datum *vehicle = unit_get(vehicles.index);

			platform_log("network test: hijack:   vehicle %lx %s, up %.2f, driver %lx%s", vehicles.index,
				tag_get_name(vehicle->definition_index), vehicle->object.up.k, vehicle->unit.driver_object_index,
				TEST_FLAG(vehicle->object.damage_flags, _object_dead_bit) ? ", dead" : "");
		}
		return;
	}
	/* (":empty": nobody, the stock entry's comparison: the vehicle held
	still a while, its seat left to get into) */
	if (network_test.hijack_empty)
	{
		vehicle_hijack_test_hold(vehicle_index, 8 * TICKS_PER_SECOND);
		network_test.hijack_vehicle = vehicle_index;
		platform_log("network test: hijack: vehicle %lx (%s) left empty, held there", vehicle_index,
			tag_get_name(object_get(vehicle_index)->definition_index));
		return;
	}
	/* (a bot) */
	data_iterator_new(&players, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&players)) != NULL && victim_index == NONE)
	{
		if (player->unit_index != NONE && bots_player_is_bot(players.datum_index) &&
			!TEST_FLAG(object_get(player->unit_index)->object.damage_flags, _object_dead_bit) &&
			game_team_is_enemy(reference->object.owner_team_index, object_get(player->unit_index)->object.owner_team_index))
		{
			victim_index = player->unit_index;
		}
	}
	/* (else a split screen's second player, whose view is the thrown
	rider's) */
	data_iterator_new(&players, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&players)) != NULL && victim_index == NONE)
	{
		if (player->unit_index != NONE && player->local_player_index == 1 &&
			game_team_is_enemy(reference->object.owner_team_index, object_get(player->unit_index)->object.owner_team_index))
		{
			victim_index = player->unit_index;
		}
	}
	/* (else the nearest enemy actor that can drive it) */
	object_iterator_new(&units, _object_mask_biped, 0);
	while (victim_index == NONE && object_iterator_next(&units))
	{
		struct unit_datum *unit = unit_get(units.index);
		real distance = distance_squared3d(&reference->object.position, &unit->object.position);

		if (unit->unit.actor_index == NONE || TEST_FLAG(unit->object.damage_flags, _object_dead_bit) ||
			!game_team_is_enemy(reference->object.owner_team_index, unit->object.owner_team_index) ||
			!unit_has_animation_to_enter_seat(units.index, vehicle_index, seat_index))
		{
			continue;
		}
		if (victim_distance == 0.0f || distance < victim_distance)
			victim_distance = distance;
	}
	if (victim_index == NONE && victim_distance > 0.0f)
	{
		object_iterator_new(&units, _object_mask_biped, 0);
		while (object_iterator_next(&units))
		{
			struct unit_datum *unit = unit_get(units.index);

			if (unit->unit.actor_index != NONE && !TEST_FLAG(unit->object.damage_flags, _object_dead_bit) &&
				game_team_is_enemy(reference->object.owner_team_index, unit->object.owner_team_index) &&
				unit_has_animation_to_enter_seat(units.index, vehicle_index, seat_index) &&
				distance_squared3d(&reference->object.position, &unit->object.position) == victim_distance)
			{
				victim_index = units.index;
				break;
			}
		}
	}
	if (victim_index == NONE)
	{
		platform_log("network test: hijack: no enemy to seat in vehicle %lx; the players:", vehicle_index);
		data_iterator_new(&players, player_data);
		while ((player = (struct player_datum *)data_iterator_next(&players)) != NULL)
		{
			platform_log("network test: hijack:   player %lx: machine %d, local %d, bot %d, unit %lx, team %d",
				players.datum_index, (int)player->network_player_data.machine_index, (int)player->local_player_index,
				bots_player_is_bot(players.datum_index), player->unit_index,
				player->unit_index != NONE ? (int)object_get(player->unit_index)->object.owner_team_index : -1);
		}
		return;
	}
	if (object_get(victim_index)->object.parent_object_index != NONE)
		unit_exit_seat_end(victim_index);
	if (!unit_enter_seat(victim_index, vehicle_index, seat_index))
	{
		platform_log("network test: hijack: unit %lx cannot take seat %d of vehicle %lx", victim_index, seat_index,
			vehicle_index);
		return;
	}
	vehicle_hijack_test_hold(vehicle_index, 8 * TICKS_PER_SECOND);
	network_test.hijack_vehicle = vehicle_index;
	network_test.hijack_victim = victim_index;
	platform_log("network test: hijack: unit %lx (%s) drives vehicle %lx (%s), held there", victim_index,
		unit_get(victim_index)->unit.player_index != NONE ? "a bot" : "an AI", vehicle_index,
		tag_get_name(object_get(vehicle_index)->definition_index));
}

/* ... a player at the driver's entrance of the vehicle an enemy of the
test's player drives (to jack it), or (watch) off to that side: placed
(place: the host's, whose word every machine takes) and, a player of this
machine, turned to face it */
static void network_test_hijack_stand(
	long player_index,
	boolean watch,
	boolean place)
{
	struct player_datum *player = player_index != NONE ? player_get(player_index) : NULL;
	long reference_index = network_test_hijack_reference_player();
	long vehicle_index;
	short seat_index;
	real_point3d entrance, seat;
	real_point3d stand;
	real_vector3d facing;

	if (!player || player->unit_index == NONE || object_get(player->unit_index)->object.parent_object_index != NONE ||
		reference_index == NONE)
	{
		return;
	}
	vehicle_index = network_test_hijack_vehicle(player_get(reference_index)->unit_index, !network_test.hijack_empty);
	seat_index = vehicle_index != NONE ? network_test_hijack_driver_seat(vehicle_index) : NONE;
	if (seat_index == NONE ||
		!unit_get_seat_entrance_point(player->unit_index, vehicle_index, seat_index, &entrance, &seat, NULL))
	{
		platform_log("network test: hijack: no driven vehicle to %s", watch ? "watch" : "jack");
		return;
	}
	network_test.hijack_vehicle = vehicle_index;
	/* (a jacker out from the entrance the way the seat is entered, clear of
	the vehicle and within reach: the vault takes them the rest of the
	way) */
	stand = entrance;
	if (!watch)
	{
		real_vector3d out;

		vector_from_points3d(&seat, &entrance, &out);
		out.k = 0.0f;
		if (normalize3d(&out) > 0.0f)
		{
			stand.x += 0.8f * out.i;
			stand.y += 0.8f * out.j;
			stand.z += 0.02f;
		}
	}
	if (watch)
	{
		real_point3d const *center = &object_get(vehicle_index)->object.position;
		real_vector3d out;

		/* (on the entrance's side: out from the seat past its entrance,
		turned a little toward the vehicle's front, about four units off) */
		vector_from_points3d(&seat, &entrance, &out);
		out.k = 0.0f;
		if (normalize3d(&out) == 0.0f)
			out = *global_forward3d;
		stand.x = center->x + 3.5f * out.i + 1.5f * object_get(vehicle_index)->object.forward.i;
		stand.y = center->y + 3.5f * out.j + 1.5f * object_get(vehicle_index)->object.forward.j;
		stand.z = entrance.z + 0.1f;
	}
	/* (a campaign level's opening may have the players' input off still:
	on, for the jacker's hold) */
	if (place && !player_input_enabled())
	{
		player_input_enable(TRUE);
		platform_log("network test: hijack: the players' input turned on (the level had it off)");
	}
	if (place && !watch)
	{
		/* (the farthest out, a unit and two tenths to three tenths, where the
		seat is offered: as far from the vehicle as the hijack's reach lets a
		jacker stand; the stock entry's, where the vehicle's sphere touches
		the player's, players.c's player_examine_nearby_objects) */
		real_vector3d out;
		real distance;

		vector_from_points3d(&seat, &entrance, &out);
		out.k = 0.0f;
		if (normalize3d(&out) == 0.0f)
			out = *global_forward3d;
		for (distance = network_test.hijack_empty ? 0.4f : 1.2f; distance > 0.25f; distance -= 0.1f)
		{
			stand.x = entrance.x + distance * out.i;
			stand.y = entrance.y + distance * out.j;
			stand.z = entrance.z + 0.02f;
			object_set_position(player->unit_index, &stand, NULL, NULL);
			if (network_test.hijack_empty ?
				distance3d(&object_get(player->unit_index)->object.bounding_sphere_center,
					&object_get(vehicle_index)->object.bounding_sphere_center) <
				object_get(player->unit_index)->object.bounding_sphere_radius +
					object_get(vehicle_index)->object.bounding_sphere_radius - 0.1f :
				vehicle_hijack_seat_offered(player_index, vehicle_index) != NONE)
			{
				break;
			}
		}
		/* (":moving": two units on along the vehicle's way, which then drives
		past them at a Ghost's cruise, 4.5 units a second) */
		if (network_test.hijack_moving)
		{
			real_vector3d forward = object_get(vehicle_index)->object.forward;

			forward.k = 0.0f;
			if (normalize3d(&forward) > 0.0f)
			{
				stand.x += 2.0f * forward.i;
				stand.y += 2.0f * forward.j;
				object_set_position(player->unit_index, &stand, NULL, NULL);
			}
			vehicle_hijack_test_drive(vehicle_index, 0.15f);
		}
	}
	else if (place)
		object_set_position(player->unit_index, &stand, NULL, NULL);
	else
		stand = object_get(player->unit_index)->object.position;
	/* (from the eye, about 0.6 over the feet, to the vehicle's middle) */
	vector_from_points3d(&stand, watch ? &object_get(vehicle_index)->object.bounding_sphere_center : &seat, &facing);
	facing.k -= watch ? 0.3f : 0.6f;
	if (normalize3d(&facing) > 0.0f && player->local_player_index != NONE)
		player_control_set_facing(player->local_player_index, &facing);
	platform_log("network test: hijack: player %lx (%s) %s vehicle %lx's driver's seat from %.2f %.2f %.2f "
		"(tick %ld, the script's second %.1f)", player_index,
		player->local_player_index != NONE ? "this machine's" : "another machine's", watch ? "watches" : "stands at",
		vehicle_index, stand.x, stand.y, stand.z, game_time_get(),
		network_test.cues_start == NONE ? -1.0 : (double)(game_time_get() - network_test.cues_start) / TICKS_PER_SECOND);
	if (!watch)
	{
		platform_log("network test: hijack: the seat's entrance %.2f %.2f %.2f, its other point %.2f %.2f %.2f; "
			"offered seat %d", entrance.x, entrance.y, entrance.z, seat.x, seat.y, seat.z,
			vehicle_hijack_seat_offered(player_index, vehicle_index));
	}
}

/* ... the host: every player not a bot stood there, its own player to jack
and the others to watch (the other way round with ":client") */
static void network_test_hijack_approach(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		boolean local = player->local_player_index != NONE;

		/* (a split screen's second player rides, the rider: placed by the
		seat's) */
		if (player->unit_index == NONE || bots_player_is_bot(iterator.datum_index) ||
			object_get(player->unit_index)->object.parent_object_index != NONE)
		{
			continue;
		}
		/* (a split screen's first player jacks, the others watch) */
		network_test_hijack_stand(iterator.datum_index,
			local ? player->local_player_index != 0 || network_test.hijack_clients_jack : !network_test.hijack_clients_jack,
			TRUE);
	}
}

/* ... and on every machine, what came of it: who drives the vehicle, and
the riders it had */
static void network_test_hijack_result(
	void)
{
	long vehicle_index = network_test.hijack_vehicle;
	struct unit_datum *vehicle;
	long driver_index;
	long local_index = local_player_get_player_index(0);

	/* (a machine that placed nobody: the one of the kind a player drives,
	nearest the test's player) */
	if (vehicle_index == NONE)
	{
		struct object_iterator vehicles;
		long reference_index = network_test_hijack_reference_player();
		real nearest = 0.0f;

		object_iterator_new(&vehicles, _object_mask_vehicle, 0);
		while (reference_index != NONE && object_iterator_next(&vehicles))
		{
			long driver = unit_get(vehicles.index)->unit.driver_object_index;
			real distance = distance_squared3d(&object_get(vehicles.index)->object.position,
				&object_get(player_get(reference_index)->unit_index)->object.position);

			if (driver != NONE && unit_get(driver)->unit.player_index != NONE &&
				strstr(tag_get_name(object_get(vehicles.index)->definition_index),
					network_test_hijack_vehicle_name()) &&
				(vehicle_index == NONE || distance < nearest))
			{
				vehicle_index = vehicles.index;
				nearest = distance;
			}
		}
	}
	vehicle = vehicle_index != NONE ?
		(struct unit_datum *)object_try_and_get_and_verify_type(vehicle_index, _object_mask_vehicle) : NULL;
	if (!vehicle)
	{
		platform_log("network test: hijack result: no vehicle");
		return;
	}
	driver_index = vehicle->unit.driver_object_index;
	platform_log("network test: hijack result: vehicle %lx driven by unit %lx (%s)%s", vehicle_index, driver_index,
		driver_index == NONE ? "nobody" : unit_get(driver_index)->unit.player_index == NONE ? "an AI" :
		unit_get(driver_index)->unit.player_index == local_index ? "this machine's player" : "another player",
		vehicle_hijack_unit_held(driver_index) ? ", held" : "");
	{
		struct object_iterator units;

		/* (every biped near it, on foot or not, and where) */
		object_iterator_new(&units, _object_mask_biped, 0);
		while (object_iterator_next(&units))
		{
			struct unit_datum *unit = unit_get(units.index);

			if (units.index != driver_index && (units.index == network_test.hijack_victim ||
				distance3d(&unit->object.position, &vehicle->object.position) < 12.0f))
			{
				platform_log("network test: hijack result: unit %lx (%s) %s at %.2f %.2f %.2f, %s", units.index,
					unit->unit.player_index == NONE ? "an AI" : unit->unit.player_index == local_index ?
					"this machine's player" : "another player",
					unit->object.parent_object_index == NONE ? "on foot" : "in a vehicle", unit->object.position.x,
					unit->object.position.y, unit->object.position.z,
					TEST_FLAG(unit->object.damage_flags, _object_dead_bit) ? "dead" : "alive");
			}
		}
	}
}

/* the host gives the last player a second weapon, lying about */
static void network_test_second_weapon(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	struct player_datum *last = NULL;
	struct object_iterator weapons;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		last = player;
	if (!last || last->unit_index == NONE)
		return;
	object_iterator_new(&weapons, _object_mask_weapon, 0);
	while (object_iterator_next(&weapons))
	{
		struct object_datum *weapon = object_get(weapons.index);
		struct unit_datum *unit = unit_get(last->unit_index);
		long current_index = unit->unit.weapon_object_indices[0];

		if (weapon->object.parent_object_index == NONE && TEST_FLAG(weapon->object.flags, _object_connected_to_map_bit) &&
			(current_index == NONE || object_get(current_index)->definition_index != weapon->definition_index) &&
			unit_add_weapon_to_inventory(last->unit_index, weapons.index, TRUE))
		{
			platform_log("network test: the last player takes a second weapon (%lx)", weapon->definition_index);
			/* (and camouflage, as a powerup gives) */
			player_handle_powerup(DATUM_INDEX_NEW(last - (struct player_datum *)player_data->data, last->identifier),
				_player_powerup_active_camouflage, 10 * TICKS_PER_SECOND);
			return;
		}
	}
}

/* debug.network_test_lobby_cues: the host's console lines in its first
lobby, each at its second of the lobby's setup ("<second> <line>|..."), the
next once its second has come */
static void network_test_run_lobby_cues(
	void)
{
	char const *cues = config_string("debug.network_test_lobby_cues");
	char const *cue = cues;
	short index;

	for (index = 0; *cue && index < network_test.next_lobby_cue; index++)
	{
		cue = strchr(cue, '|');
		cue = cue ? cue + 1 : cues + strlen(cues);
	}
	if (*cue)
	{
		char *line;
		char text[256];
		double second = strtod(cue, &line);
		char const *end = strchr(cue, '|');
		int length = end ? (int)(end - line) : (int)strlen(line);

		if (network_test.setup_seconds < second)
			return;
		snprintf(text, sizeof(text), "%.*s", MAX(length, 0), line);
		platform_log("network test: lobby cue at %.1f s: %s", network_test.setup_seconds, text);
		hs_compile_and_evaluate(text);
		network_test.next_lobby_cue++;
	}
}

/* debug.network_test_cues: from the first tick every player waited for has a
unit (logged, cues or not: where a test's seconds start), each line at its
tick (the host's, or a game of one machine: a client runs none). A joining
machine's seconds start so too, for its scripted player (debug.test_input's
"script:", which plays on them: sim_trace.c's scenario clock) */
static void network_test_run_cues(
	void)
{
	/* (and a campaign game's: its scripted input's clock, sim_trace.c) */
	if (network_test.mode != _network_test_host && network_test.mode != _network_test_log &&
		network_test.mode != _network_test_join && network_test.mode != _network_test_campaign)
	{
		return;
	}
	/* (between two ticks, as a frame of a game at 30 always is: not between
	two sub-steps of an open tick, game.sim_rate's spread over the frames,
	whose time is still the tick's: sim_rate.h) */
	if (sim_substep_next())
		return;
	if (network_test.cues_start == NONE)
	{
		struct data_iterator iterator;
		struct player_datum *player;
		long players = 0;

		data_iterator_new(&iterator, player_data);
		while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
			players += player->unit_index != NONE;
		if (players < network_test.cue_players)
			return;
		network_test.cues_start = game_time_get();
		platform_log("network test: cues from tick %ld", network_test.cues_start);
	}
	if (network_test.mode == _network_test_join)
		return;
	while (network_test.next_cue < network_test.cue_count &&
		game_time_get() >= network_test.cues_start + network_test.cues[network_test.next_cue].tick)
	{
		platform_log("network test: cue at tick %ld: %s", game_time_get(), network_test.cues[network_test.next_cue].line);
		hs_compile_and_evaluate(network_test.cues[network_test.next_cue].line);
		network_test.next_cue++;
	}
}

/* both machines stand the last player on the first weapon lying about that
it does not carry (the same object on both: a client's own player is where
it has it, within a tolerance) */
static void network_test_pickup(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	struct player_datum *last = NULL;
	struct object_iterator weapons;
	long nearest_index = NONE;
	real nearest_distance = 0.0f;
	struct unit_datum *unit;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		last = player;
	if (!last || last->unit_index == NONE)
		return;
	unit = unit_get(last->unit_index);
	object_iterator_new(&weapons, _object_mask_weapon, 0);
	while (object_iterator_next(&weapons))
	{
		struct object_datum *weapon = object_get(weapons.index);
		short slot;
		boolean carried = FALSE;
		real distance;

		if (weapon->object.parent_object_index != NONE ||
			!TEST_FLAG(weapon->object.flags, _object_connected_to_map_bit))
		{
			continue;
		}
		for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
		{
			long carried_index = unit->unit.weapon_object_indices[slot];

			carried |= carried_index != NONE && object_get(carried_index)->definition_index == weapon->definition_index;
		}
		if (network_test.pickup_weapon[0] && !strstr(tag_get_name(weapon->definition_index), network_test.pickup_weapon))
			continue;
		distance = (real)DATUM_INDEX_TO_ABSOLUTE_INDEX(weapons.index);
		if (!carried && (nearest_index == NONE || distance < nearest_distance))
		{
			nearest_index = weapons.index;
			nearest_distance = distance;
		}
	}
	if (nearest_index != NONE)
	{
		real_point3d position = object_get(nearest_index)->object.position;

		position.z += 0.1f;
		object_set_position(last->unit_index, &position, NULL, NULL);
		platform_log("network test: the last player stands on weapon %lx (%lx)", nearest_index,
			object_get(nearest_index)->definition_index);
	}
}

/* debug.network_test_place: the first local player's unit put at a point,
facing (yaw, pitch in degrees) that way, as the debug camera's numbers give
them, once, for pictures of one place; whether it was */
static boolean network_test_place_one(
	short local_player,
	real_point3d const *position,
	real yaw,
	real pitch)
{
	long player_index = local_player_get_player_index(local_player);
	struct player_datum *player;
	struct unit_datum *unit;
	real_euler_angles2d angles;
	real_vector3d facing, forward;

	if (player_index == NONE)
		return FALSE;
	player = player_get(player_index);
	if (player->unit_index == NONE)
		return FALSE;
	angles.yaw = DEGREES_TO_RADIANS(yaw);
	angles.pitch = DEGREES_TO_RADIANS(pitch);
	vector3d_from_euler_angles2d(&facing, &angles);
	/* (by an object: the nearest whose tag's name has the name, not carried,
	from the side the player is on, the eye a little over its middle) */
	if (network_test.place_object[0])
	{
		struct object_iterator objects;
		real_point3d from = object_get(player->unit_index)->object.position;
		real_point3d center;
		long nearest_index = NONE;
		real nearest_distance = 0.0f;
		real_vector3d away;
		real radius;

		object_iterator_new(&objects, -1, 0);
		while (object_iterator_next(&objects))
		{
			struct object_datum *object = object_get(objects.index);
			real distance;

			if (object->object.parent_object_index != NONE || objects.index == player->unit_index ||
				!strstr(tag_get_name(object->definition_index), network_test.place_object))
			{
				continue;
			}
			/* (one with a rider first: debug.network_test_vehicle's) */
			distance = distance3d(&from, &object->object.position) -
				(object->object.first_child_object_index != NONE &&
					object_try_and_get_and_verify_type(object->object.first_child_object_index, _object_mask_unit) ?
					100000.0f : 0.0f);
			if (nearest_index == NONE || distance < nearest_distance)
			{
				nearest_index = objects.index;
				nearest_distance = distance;
			}
		}
		if (nearest_index == NONE)
			return FALSE;
		object_get_bounding_sphere(nearest_index, &center, &radius);
		away.i = from.x - center.x;
		away.j = from.y - center.y;
		away.k = 0.0f;
		if (normalize3d(&away) == 0.0f)
		{
			away.i = 1.0f;
			away.j = 0.0f;
		}
		if (network_test.place_turn != 0.0f)
		{
			real angle = DEGREES_TO_RADIANS(network_test.place_turn);
			real i = away.i * (real)cos(angle) - away.j * (real)sin(angle);

			away.j = away.i * (real)sin(angle) + away.j * (real)cos(angle);
			away.i = i;
		}
		/* (the first of 16 ways round it, from the player's side, from which
		the level leaves a line to its middle) */
		{
			short turn;

			for (turn = 0; turn < 16; turn++)
			{
				real angle = (turn % 2 ? -1.0f : 1.0f) * (real)((turn + 1) / 2) * (6.2831853f / 16.0f);
				real_vector3d way;
				real_point3d eye;
				real_vector3d line;
				struct collision_result result;

				way.i = away.i * (real)cos(angle) - away.j * (real)sin(angle);
				way.j = away.i * (real)sin(angle) + away.j * (real)cos(angle);
				way.k = 0.0f;
				eye.x = center.x + way.i * network_test.place_distance;
				eye.y = center.y + way.j * network_test.place_distance;
				eye.z = center.z + 0.8f;
				vector_from_points3d(&eye, &center, &line);
				if (!collision_test_vector(FLAG(_collision_test_structure_bit) |
					FLAG(_collision_test_front_facing_surfaces_bit), &eye, &line, NONE, &result))
				{
					away = way;
					break;
				}
			}
		}
		network_test.place_position.x = center.x + away.i * network_test.place_distance;
		network_test.place_position.y = center.y + away.j * network_test.place_distance;
		network_test.place_position.z = center.z + 0.2f;
		facing.i = -away.i * network_test.place_distance;
		facing.j = -away.j * network_test.place_distance;
		facing.k = -0.8f;
		normalize3d(&facing);
		platform_log("network test: placing by %s (%lx)", tag_get_name(object_get(nearest_index)->definition_index),
			nearest_index);
		network_test.place_target = nearest_index;
		network_test.place_aim_until = game_time_get() + 10 * TICKS_PER_SECOND;
	}
	forward = facing;
	forward.k = 0.0f;
	normalize3d(&forward);
	object_set_position(player->unit_index, position, &forward, NULL);
	unit = unit_get(player->unit_index);
	unit->unit.desired_facing_vector = forward;
	unit->unit.desired_aiming_vector = facing;
	unit->unit.desired_looking_vector = facing;
	player_control_set_facing(local_player, &facing);
	platform_log("network test: placed at %.3f %.3f %.3f, yaw %.1f pitch %.1f (local player %d)", position->x,
		position->y, position->z, yaw, pitch, local_player);
	return TRUE;
}

static boolean network_test_place(
	void)
{
	if (!network_test_place_one(0, &network_test.place_position, network_test.place_yaw, network_test.place_pitch))
		return FALSE;
	if (network_test.place_second)
	{
		network_test_place_one(1, &network_test.place_second_position, network_test.place_second_yaw,
			network_test.place_second_pitch);
	}
	return TRUE;
}

/* ... by an object: the first local player's aim kept on its middle, from
their eye as they settle, for a while */
static void network_test_place_aim(
	void)
{
	long player_index = local_player_get_player_index(0);
	struct player_datum *player = player_index != NONE ? player_get(player_index) : NULL;
	struct unit_datum *unit;
	real_point3d head, center;
	real_vector3d facing;
	real radius;

	if (network_test.place_target == NONE || game_time_get() >= network_test.place_aim_until ||
		!player || player->unit_index == NONE || !object_try_and_get(network_test.place_target))
	{
		return;
	}
	unit_get_head_position(player->unit_index, &head);
	object_get_bounding_sphere(network_test.place_target, &center, &radius);
	vector_from_points3d(&head, &center, &facing);
	if (normalize3d(&facing) == 0.0f)
		return;
	unit = unit_get(player->unit_index);
	unit->unit.desired_aiming_vector = facing;
	unit->unit.desired_looking_vector = facing;
	player_control_set_facing(0, &facing);
}

/* debug.network_test_elevator: the level's elevators (machines that carry
their riders), each logged with its name, where its platform is and the
group that moves it; the one of debug.network_test_elevator_index (by its
place in the list) is chosen, every player stood on its platform, and the
host sends it to its other end, back once it stops two seconds, and so on.
Each frame from then on each machine logs where the platform and every
player are drawn and where the tick has them, and its own player's view
(network_test_elevator_frame), for tools/elevator_jitter.py */
static long network_test_elevator_node(
	long machine_index)
{
	struct machine_datum *machine = machine_try_and_get(machine_index);
	struct machine_definition *definition;

	if (!machine)
		return NONE;
	definition = machine_definition_get(machine->definition_index);
	if (!TEST_FLAG(definition->machine.flags, _machine_is_elevator_bit) || definition->machine.elevator_node_index == NONE)
		return NONE;
	return definition->machine.elevator_node_index;
}

static void network_test_elevator_choose(
	void)
{
	struct object_iterator iterator;
	struct machine_datum *machine;
	struct scenario *scenario = global_scenario_get();
	long count = 0;

	object_iterator_new(&iterator, _object_mask_machine, 0);
	while ((machine = (struct machine_datum *)object_iterator_next(&iterator)) != NULL)
	{
		long node = network_test_elevator_node(iterator.index);
		real_point3d const *platform;
		char const *name = "";

		if (node == NONE)
			continue;
		platform = &object_get_node_matrix(iterator.index, (short)node)->position;
		if (machine->object.name_index != NONE && machine->object.name_index < scenario->object_names.count)
			name = TAG_BLOCK_GET_ELEMENT(&scenario->object_names, machine->object.name_index, struct scenario_object_name)->name;
		platform_log("network test: elevator %ld %lx '%s' %s at (%.2f %.2f %.2f) platform (%.2f %.2f %.2f) "
			"position %.3f group %d power %.2f", count, iterator.index, name, tag_get_name(machine->definition_index),
			machine->object.position.x, machine->object.position.y, machine->object.position.z,
			platform->x, platform->y, platform->z, machine->device.position, machine->device.position_group_index,
			machine->device.power);
		if (count == network_test.elevator_choice)
			network_test.elevator_index = iterator.index;
		count++;
	}
	platform_log("network test: elevators %ld, riding %lx", count, network_test.elevator_index);
}

/* whether this machine switches the structure bsp to the elevator's and
sends it: the host, or the campaign on this machine alone */
static boolean network_test_elevator_driver(
	void)
{
	return network_test.mode == _network_test_host || network_test.mode == _network_test_campaign;
}

/* the elevator's floor straight down from above the point (from well above
it, through the structure's floors and ceilings: a ray that starts outside
the structure finds nothing), if it is there */
static boolean network_test_elevator_floor(
	long ignore_index,
	real_point3d *point)
{
	struct collision_result collision;
	real_vector3d down = { 0.0f, 0.0f, -100.0f };
	real_point3d top = *point;
	short hits;

	top.z += 40.0f;
	for (hits = 0; hits < 8 && collision_test_vector(FLAG(_collision_test_front_facing_surfaces_bit) |
		FLAG(_collision_test_structure_bit) | FLAG(_collision_test_objects_bit) |
		FLAG(_collision_test_objects_machines_bit), &top, &down, ignore_index, &collision); hits++)
	{
		if (collision.type == _collision_result_object && collision.object_index == network_test.elevator_index)
		{
			*point = collision.point;
			return TRUE;
		}
		top = collision.point;
		top.z -= 0.05f;
	}
	return FALSE;
}

/* every player stood on the platform about its node, apart (nearer it where
the platform is narrow) */
static void network_test_elevator_stand(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	long node = network_test_elevator_node(network_test.elevator_index);
	real_point3d platform;
	short count = 0;

	if (node == NONE)
		return;
	platform = object_get_node_matrix(network_test.elevator_index, (short)node)->position;
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		real_point3d stand;
		real spread;
		boolean found = FALSE;

		if (player->unit_index == NONE)
			continue;
		/* (about the node, from the next player's place on: the first
		where the floor is) */
		for (spread = 0.6f; spread > 0.1f && !found; spread *= 0.5f)
		{
			short turn;

			for (turn = 0; turn < 8 && !found; turn++)
			{
				real angle = (real)((count * 3 + turn) % 8) * (real)(M_PI / 4.0);

				stand = platform;
				stand.x += spread * (real)cos(angle);
				stand.y += spread * (real)sin(angle);
				found = network_test_elevator_floor(player->unit_index, &stand);
			}
		}
		if (!found)
			stand = platform;
		count++;
		/* (dropped onto it, not on the plane, where it falls through) */
		stand.z += 0.25f;
		object_set_position(player->unit_index, &stand, NULL, NULL);
		platform_log("network test: elevator stands player %ld at (%.2f %.2f %.2f)%s",
			(long)DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index), stand.x, stand.y, stand.z,
			found ? " on its floor" : ", its floor not found");
	}
}

/* (each second) choose and stand at the time; the host moves it */
static void network_test_elevator_update(
	void)
{
	long time = (long)(network_test.elevator_time * TICKS_PER_SECOND);
	struct device_datum *device;

	if (game_time_get() < time)
	{
		network_test.elevator_index = NONE;
		network_test.elevator_stood = NONE;
		return;
	}
	if (network_test.elevator_stood == NONE)
	{
		struct data_iterator iterator;
		struct player_datum *player;
		long players = 0, units = 0;

		/* (once every player has a unit, out of the level's cutscene) */
		data_iterator_new(&iterator, player_data);
		while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		{
			players++;
			units += player->unit_index != NONE;
		}
		if (units < players || players < network_test.cue_players || cinematic_in_progress())
			return;
		network_test_elevator_choose();
		if (network_test.elevator_index == NONE)
		{
			network_test.elevator_stood = game_time_get();
			return;
		}
		/* (its structure bsp loaded: the host switches to the next until it
		is, as a loading zone does, and its clients follow) */
		{
			long node = network_test_elevator_node(network_test.elevator_index);
			real_point3d platform = object_get_node_matrix(network_test.elevator_index, (short)node)->position;
			short count = global_scenario_get()->structure_bsp_references.count;

			platform.z += 0.5f;
			if (scenario_leaf_index_from_point(&platform) == NONE)
			{
				if (network_test_elevator_driver() && count > 1 && game_time_get() % (3 * TICKS_PER_SECOND) < TICKS_PER_SECOND)
				{
					platform_log("network test: elevator not in structure bsp %d: switching", global_structure_bsp_index_get());
					main_switch_structure_bsp((short)((global_structure_bsp_index_get() + 1) % count));
				}
				network_test.elevator_index = NONE;
				return;
			}
		}
		network_test.elevator_stood = game_time_get();
		network_test.elevator_stopped = game_time_get();
		network_test_elevator_stand();
	}
	if (network_test.elevator_index == NONE || !object_try_and_get(network_test.elevator_index))
		return;
	device = device_get(network_test.elevator_index);
	if (device->device.position_velocity != 0.0f)
		network_test.elevator_stopped = game_time_get();
	else if (network_test_elevator_driver() && game_time_get() - network_test.elevator_stopped >= 2 * TICKS_PER_SECOND)
	{
		real target = device->device.position < 0.5f ? 1.0f : 0.0f;

		device_set_desired_position(network_test.elevator_index, target);
		network_test.elevator_stopped = game_time_get();
		platform_log("network test: elevator %lx sent from %.3f to %.0f", network_test.elevator_index,
			device->device.position, target);
	}
}

/* (each frame, as the frame's objects are drawn: game_time.c) */
void network_test_elevator_frame(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	long node;
	real_matrix4x3 const *drawn;
	char line[1024];
	int length;
	long local_unit;

	network_test_deck_frame();
	network_test_view_frame();
	if (network_test.elevator_index == NONE || !game_in_progress() || !object_try_and_get(network_test.elevator_index))
		return;
	node = network_test_elevator_node(network_test.elevator_index);
	if (node == NONE)
		return;
	drawn = render_interpolation_object_node_matrices(network_test.elevator_index);
	length = snprintf(line, sizeof(line), "network test: elevator frame %llu tick %ld f%.3f pos %.4f v%.5f drawn %.4f tick %.4f",
		network_test_microseconds(), game_time_get(), game_time_get_tick_fraction(),
		device_get(network_test.elevator_index)->device.position,
		device_get(network_test.elevator_index)->device.position_velocity,
		drawn ? drawn[node].position.z : object_get_node_matrix(network_test.elevator_index, (short)node)->position.z,
		machine_get(network_test.elevator_index)->machine.elevator_position.z);
	local_unit = player_control_get_unit_index(0);
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL && length < (int)sizeof(line) - 96)
	{
		real_point3d origin;
		struct biped_datum *biped;

		if (player->unit_index == NONE || !object_try_and_get(player->unit_index))
			continue;
		{
			real_matrix4x3 const *nodes = render_interpolation_object_node_matrices(player->unit_index);

			origin = nodes ? nodes[0].position : object_get_node_matrix(player->unit_index, 0)->position;
		}
		biped = (struct biped_datum *)object_try_and_get_and_verify_type(player->unit_index, _object_mask_biped);
		length += snprintf(line + length, sizeof(line) - length, " | p%ld drawn %.4f tick %.4f%s",
			(long)DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index), origin.z, object_get(player->unit_index)->object.position.z,
			biped && biped->biped.elevator_object_index == network_test.elevator_index ? " on" : "");
		if (player->unit_index == local_unit)
		{
			real_point3d camera;

			/* (the view the last frame drew, a frame behind the rest: none
			with debug.null_renderer, which draws none) */
			if (!config_boolean("debug.null_renderer") && render_interpolation_drawn_view_position(0, &camera))
				length += snprintf(line + length, sizeof(line) - length, " view %.4f", camera.z);
		}
	}
	/* (and each body on it: a dead biped, drawn and as the tick has it) */
	{
		struct object_iterator bodies;
		struct biped_datum *body;

		object_iterator_new(&bodies, _object_mask_biped, 0);
		while ((body = (struct biped_datum *)object_iterator_next(&bodies)) != NULL && length < (int)sizeof(line) - 64)
		{
			real_matrix4x3 const *nodes;

			if (!TEST_FLAG(body->object.damage_flags, _object_dead_bit) ||
				body->biped.elevator_object_index != network_test.elevator_index)
			{
				continue;
			}
			nodes = render_interpolation_object_node_matrices(bodies.index);
			length += snprintf(line + length, sizeof(line) - length, " | b%lx drawn %.4f tick %.4f",
				(long)DATUM_INDEX_TO_ABSOLUTE_INDEX(bodies.index),
				nodes ? nodes[0].position.z : object_get_node_matrix(bodies.index, 0)->position.z,
				body->object.position.z);
		}
	}
	platform_log("%s", line);
}

/* (a probe: halo --probe) the first game found, printed as JSON on the
standard output, and the end; when given_up, that none was. With an
invite (p2p.c joins the command line's), the invite's host's game alone:
the tunnel's peers are its host only, and a game on the LAN is another */
static void network_test_probe_answer(
	boolean given_up)
{
	static char const *const engines[] = { "none", "ctf", "slayer", "oddball", "king", "race" };
	struct network_advertised_game_summary game;
	long index;
	int stage;
	boolean invited = p2p_join_progress(&stage, NULL, 0) != P2P_JOIN_NONE;

	for (index = 0; index < PROBE_MAXIMUM_GAMES; index++)
	{
		char name[2 * NUMBEROF(game.name) + 1];
		char map[2 * sizeof(game.map_name) + 1];
		char const *last;
		long character, length = 0;

		if (!network_game_client_port_advertised_game_summary(index, &game) ||
			(invited && !menu_advertised_game_from_peer(index)))
		{
			continue;
		}
		/* (printable ASCII, quotes and backslashes escaped) */
		for (character = 0; character < (long)NUMBEROF(game.name) && game.name[character]; character++)
		{
			char ascii = game.name[character] >= 0x20 && game.name[character] < 0x7F ? (char)game.name[character] : '?';

			if (ascii == '"' || ascii == '\\')
				name[length++] = '\\';
			name[length++] = ascii;
		}
		name[length] = 0;
		/* (the map's name, the last part of its path) */
		last = strrchr(game.map_name, '\\');
		last = last ? last + 1 : game.map_name;
		for (length = 0, character = 0; last[character]; character++)
		{
			char ascii = (unsigned char)last[character] >= 0x20 && (unsigned char)last[character] < 0x7F ?
				last[character] : '?';

			if (ascii == '"' || ascii == '\\')
				map[length++] = '\\';
			map[length++] = ascii;
		}
		map[length] = 0;
		printf("{\"ok\":true,\"name\":\"%s\",\"map\":\"%s\",\"gametype\":\"%s\",\"players\":%d,"
			"\"max_players\":%d,\"teams\":%s,\"in_progress\":%s,\"open\":%s,\"dedicated\":%s,"
			"\"network_version\":%u,\"kind\":%u,\"tick_rate\":%d,\"openh1_version\":%u}\n", name, map,
			game.engine_type >= 0 && game.engine_type < (short)NUMBEROF(engines) ? engines[game.engine_type] : "none",
			game.player_count, game.maximum_player_count, game.has_teams ? "true" : "false",
			game.in_progress ? "true" : "false", game.open ? "true" : "false", game.dedicated ? "true" : "false",
			(unsigned)game.version, (unsigned)game.kind, (int)game.rate, (unsigned)game.openh1_version);
		fflush(stdout);
		exit(0);
	}
	if (given_up)
	{
		printf("{\"ok\":false,\"error\":\"no game answered in %d seconds%s\"}\n", PROBE_SECONDS,
			invited ? " from the invite's host" : "");
		fflush(stdout);
		exit(1);
	}
}

void network_test_update(
	boolean main_menu_loaded,
	real seconds)
{
	/* debug.bsp_switch_test (bsp_switch_test.c) */
	bsp_switch_test_update(main_menu_loaded);
	if (!network_test.checked)
		network_test_read_settings();
	if (network_test.mode == _network_test_off)
		return;

	/* (and in the lobby, a client's player whose lobby's on-screen keyboard
	is open, as A on its chat's line opens it: "gg ez" typed on it and sent,
	network_chat.c's lobby chat) */
	if (network_test.chat_time > 0.0f && network_test.mode != _network_test_host)
	{
		static long lobby_frames;
		boolean keyboard = FALSE;

		if (network_chat_lobby_typed(&keyboard) && keyboard)
			network_test_keyboard_line(++lobby_frames);
		else if (lobby_frames)
		{
			lobby_frames = 0;
			network_test_keyboard_line(0);
		}
	}
	/* debug.network_test_chat: each client's player types "gg ez" on the
	text chat's on-screen keyboard 32 seconds on, as a controller does, and
	sends it to the team (each frame, not each second, as the rest) */
	if (network_test.chat_time > 0.0f && network_test.mode != _network_test_host && game_in_progress() &&
		!main_menu_loaded &&
		game_time_get() >= (long)(network_test.chat_time * TICKS_PER_SECOND) + 32 * TICKS_PER_SECOND)
	{
		network_test_keyboard_line(game_time_get() - (long)(network_test.chat_time * TICKS_PER_SECOND) -
			32 * TICKS_PER_SECOND);
	}
	/* the game running: report (from the start of each game, or a revert to
	a checkpoint: the time starts over, and the cues with it) */
	if (game_in_progress() && game_time_get() < network_test.logged_time)
	{
		network_test.logged_time = 0;
		network_test.cues_start = NONE;
		network_test.next_cue = 0;
	}
	if (game_in_progress() && !main_menu_loaded)
		network_test_run_cues();
	/* (debug.network_test_hijack: a frame a tick from a second
	to seven in, debug.screenshot_directory's hijack<tick>.bmp, the prompt
	and the sequence; none with debug.screenshot_every, whose frames, every
	one, they would take the place of) */
	if (network_test.hijack_time > 0.0f && game_in_progress() && !main_menu_loaded &&
		config_integer("debug.screenshot_every") <= 0)
	{
		static long shot_tick = NONE;
		long since = network_test_hijack_since();

		if (since >= TICKS_PER_SECOND && since < 7 * TICKS_PER_SECOND && since != shot_tick)
		{
			char name[32];

			if (network_test.hijack_round > 0)
				snprintf(name, sizeof(name), "hijack%d_%04ld", network_test.hijack_round, since);
			else
				snprintf(name, sizeof(name), "hijack%04ld", since);
			halo_screenshot_named(name);
			shot_tick = since;
		}
	}
	if (game_in_progress() && !main_menu_loaded && game_time_get() - network_test.logged_time >= TICKS_PER_SECOND)
	{
		/* (each second's at the first frame on its first tick, so that every
		machine logs the same ticks: an OpenH1 game's client skips ticks to
		lead the host's, network_clock.c) */
		network_test.logged_time = game_time_get() - game_time_get() % TICKS_PER_SECOND;
		network_test_log_players();
		if (network_test.shoot_interval > 0.0f &&
			game_time_get() % MAX(1, (long)(network_test.shoot_interval * TICKS_PER_SECOND)) < TICKS_PER_SECOND)
		{
			network_test_shoot();
		}
		/* (the host brings the players near a second before they shoot;
		not the last while the vehicle test has it. A dedicated server's
		"log" too, which hosts with no player of its own) */
		if ((network_test.mode == _network_test_host ||
			(network_test.mode == _network_test_log && game_connection() == _game_connection_network_server)) &&
			network_test.shoot_interval > 0.0f &&
			(game_time_get() + TICKS_PER_SECOND) % MAX(1, (long)(network_test.shoot_interval * TICKS_PER_SECOND)) <
				TICKS_PER_SECOND)
		{
			long vehicle_time = (long)(network_test.vehicle_time * TICKS_PER_SECOND);

			network_test_gather(network_test.vehicle_time > 0.0f && game_time_get() >= vehicle_time - 2 * TICKS_PER_SECOND);
		}
		if (network_test.camouflage_time > 0.0f && network_test.mode == _network_test_host)
		{
			long camouflage_time = (long)(network_test.camouflage_time * TICKS_PER_SECOND);

			/* debug.network_test_camouflage: every player camouflaged, as the
			powerup does (through a second: a slow frame steps several
			ticks) */
			if (game_time_get() >= camouflage_time && game_time_get() - camouflage_time < TICKS_PER_SECOND)
			{
				struct data_iterator players;
				struct player_datum *player;

				data_iterator_new(&players, player_data);
				while ((player = (struct player_datum *)data_iterator_next(&players)) != NULL)
				{
					player_handle_powerup(DATUM_INDEX_NEW(player - (struct player_datum *)player_data->data,
						player->identifier), _player_powerup_active_camouflage, 20 * TICKS_PER_SECOND);
				}
				platform_log("network test: every player camouflaged");
			}
		}
		/* (at the first frame from then: a slow frame steps several ticks) */
		if (network_test.place && game_time_get() >= (long)(network_test.place_time * TICKS_PER_SECOND) &&
			network_test_place())
		{
			network_test.place = FALSE;
		}
		network_test_place_aim();
		if (network_test.pickup_time > 0.0f)
		{
			long pickup_time = (long)(network_test.pickup_time * TICKS_PER_SECOND);

			/* (two weapons first: picking up a third swaps) */
			if (network_test.mode == _network_test_host && game_time_get() >= pickup_time - 3 * TICKS_PER_SECOND &&
				game_time_get() - (pickup_time - 3 * TICKS_PER_SECOND) < TICKS_PER_SECOND)
			{
				network_test_second_weapon();
			}

			if (game_time_get() >= pickup_time && game_time_get() - pickup_time < TICKS_PER_SECOND)
			{
				network_test_pickup();
			}
			/* (standing there for four seconds, the button held from a second
			on) */
			if (network_test.mode == _network_test_join)
			{
				boolean hold = game_time_get() >= pickup_time &&
					game_time_get() < pickup_time + 4 * TICKS_PER_SECOND;

				test_input_hold_action(hold);
			}
		}
		/* debug.network_test_hijack: the host seats an enemy in a Ghost at
		its time; a second on it stands the players at its driver's entrance
		(or off to watch it), whose jacker holds the action button as the
		script says; six on, each machine logs what came of it */
		if (network_test.hijack_time > 0.0f)
		{
			long since = network_test_hijack_since();

			if (since >= 0 && since < TICKS_PER_SECOND && game_connection() != _game_connection_network_client)
				network_test_hijack_seat();
			if (since >= TICKS_PER_SECOND && since < 2 * TICKS_PER_SECOND &&
				game_connection() != _game_connection_network_client)
			{
				network_test_hijack_approach();
			}
			/* (a client's player, placed by the host, turned this machine's
			way) */
			if (since >= 2 * TICKS_PER_SECOND && since < 3 * TICKS_PER_SECOND &&
				game_connection() == _game_connection_network_client)
			{
				network_test_hijack_stand(local_player_get_player_index(0), network_test.hijack_watch, FALSE);
			}
			if (since >= 6 * TICKS_PER_SECOND && since < 7 * TICKS_PER_SECOND)
				network_test_hijack_result();
			/* (the next round, if there is one) */
			if (since >= 7 * TICKS_PER_SECOND && since < 8 * TICKS_PER_SECOND)
				network_test_hijack_round(network_test.hijack_round + 1);
			/* (the first player's offer each second until then, and where they
			are) */
			if (since >= TICKS_PER_SECOND && since < 6 * TICKS_PER_SECOND && local_player_get_player_index(0) != NONE &&
				network_test.hijack_vehicle != NONE)
			{
				struct player_datum *player = player_get(local_player_get_player_index(0));

				if (player->unit_index != NONE)
				{
					real_rgb_color const *color = &object_get(player->unit_index)->object.base_change_colors[0];

					platform_log("network test: hijack: tick %ld: the first player's action %d (seat %d offered), "
						"at %.2f %.2f %.2f, armor %.2f %.2f %.2f", since, player->action_result,
						vehicle_hijack_seat_offered(local_player_get_player_index(0), network_test.hijack_vehicle),
						object_get(player->unit_index)->object.position.x,
						object_get(player->unit_index)->object.position.y,
						object_get(player->unit_index)->object.position.z, color->red, color->green, color->blue);
				}
			}
		}
		if (network_test.elevator_time > 0.0f)
			network_test_elevator_update();
		if (network_test.party_time > 0.0f)
			network_test_party();
		if (network_test.ping_time > 0.0f)
			network_test_pings();
		/* debug.network_test_teammate_ping: an ally's ping, once a game */
		if (network_test.teammate_ping_time > 0.0f)
		{
			long start = (long)(network_test.teammate_ping_time * TICKS_PER_SECOND);

			if (game_time_get() < start - TICKS_PER_SECOND)
			{
				network_test.teammate_pinged = FALSE;
			}
			else if (game_time_get() >= start && !network_test.teammate_pinged)
			{
				network_test.teammate_pinged = TRUE;
				platform_log("network test: a teammate's ping %s",
					network_markers_ping_teammate() ? "sent" : "not sent");
			}
		}
		/* debug.network_test_chat: each machine's player says a line to
		everyone that many seconds in, one to the team two seconds on, and
		one to the vehicle two more on, the host having seated the last two
		players in one vehicle (the others in none) three seconds before;
		then the host mutes the last player for a minute (a client's /mute
		of the host refused), each says a line to everyone (the last
		player's going no further than the host), the host unmutes it, and
		each says another; then each says a line with a link (refused, as
		network.text_chat "on" refuses links), the host turns the text chat
		off (network.text_chat "off"), and each says a line (refused); then
		the host mutes the last player for everyone, as its scoreboard does,
		and each says a line, and the last player's machine mutes the host's
		for itself, as a client's scoreboard does, and each says another */
		if (network_test.chat_time > 0.0f)
		{
			long chat_time = (long)(network_test.chat_time * TICKS_PER_SECOND);
			char const *machine = network_test.mode == _network_test_host ? "the host" : "a client";
			char text[64];

			if (game_time_get() < chat_time - 3 * TICKS_PER_SECOND)
				network_test.chat_lines_said = 0;
			if (network_test.mode == _network_test_host && network_test.chat_lines_said == 0 &&
				game_time_get() >= chat_time - 3 * TICKS_PER_SECOND)
			{
				network_test_seat_together();
				network_test.chat_lines_said = -1;
			}
			if (network_test.chat_lines_said <= 0 && game_time_get() >= chat_time)
			{
				/* (long enough to wrap in the chat's column) */
				snprintf(text, sizeof(text), "hello everyone from %s, long enough to wrap the column", machine);
				network_chat_say(_chat_channel_everyone, text);
				network_test.chat_lines_said = 1;
			}
			if (network_test.chat_lines_said == 1 && game_time_get() >= chat_time + 2 * TICKS_PER_SECOND)
			{
				snprintf(text, sizeof(text), "hello team from %s", machine);
				network_chat_say(_chat_channel_team, text);
				network_test.chat_lines_said++;
			}
			if (network_test.chat_lines_said == 2 && game_time_get() >= chat_time + 4 * TICKS_PER_SECOND)
			{
				snprintf(text, sizeof(text), "hello vehicle from %s", machine);
				network_chat_say(_chat_channel_vehicle, text);
				network_test.chat_lines_said++;
			}
			if (network_test.chat_lines_said == 3 && game_time_get() >= chat_time + 6 * TICKS_PER_SECOND)
			{
				char name[16];

				network_test_last_player_name(name, sizeof(name));
				if (network_test.mode == _network_test_host)
					snprintf(text, sizeof(text), "/mute %s 1", name);
				else
					snprintf(text, sizeof(text), "/mute host");
				network_chat_say(_chat_channel_everyone, text);
				network_test.chat_lines_said++;
			}
			if (network_test.chat_lines_said == 4 && game_time_get() >= chat_time + 8 * TICKS_PER_SECOND)
			{
				snprintf(text, sizeof(text), "while muted from %s", machine);
				network_chat_say(_chat_channel_everyone, text);
				network_test.chat_lines_said++;
			}
			if (network_test.chat_lines_said == 5 && game_time_get() >= chat_time + 10 * TICKS_PER_SECOND)
			{
				char name[16];

				network_test_last_player_name(name, sizeof(name));
				if (network_test.mode == _network_test_host)
				{
					snprintf(text, sizeof(text), "/unmute %s", name);
					network_chat_say(_chat_channel_everyone, text);
				}
				network_test.chat_lines_said++;
			}
			if (network_test.chat_lines_said == 6 && game_time_get() >= chat_time + 12 * TICKS_PER_SECOND)
			{
				snprintf(text, sizeof(text), "after unmute from %s", machine);
				network_chat_say(_chat_channel_everyone, text);
				network_test.chat_lines_said++;
			}
			if (network_test.chat_lines_said == 7 && game_time_get() >= chat_time + 14 * TICKS_PER_SECOND)
			{
				/* (a client's sent past its own check, for the host to refuse) */
				snprintf(text, sizeof(text), "join us at discord(dot)gg/halo from %s", machine);
				if (network_test.mode == _network_test_host)
					network_chat_say(_chat_channel_everyone, text);
				else
					network_chat_say_unchecked(_chat_channel_everyone, text);
				network_test.chat_lines_said++;
			}
			if (network_test.chat_lines_said == 8 && game_time_get() >= chat_time + 16 * TICKS_PER_SECOND)
			{
				if (network_test.mode == _network_test_host && !config_write("network.text_chat", "off"))
					platform_log("network test: could not turn the text chat off");
				network_test.chat_lines_said++;
			}
			if (network_test.chat_lines_said == 9 && game_time_get() >= chat_time + 18 * TICKS_PER_SECOND)
			{
				snprintf(text, sizeof(text), "with the chat off from %s", machine);
				if (network_test.mode == _network_test_host)
					network_chat_say(_chat_channel_everyone, text);
				else
					network_chat_say_unchecked(_chat_channel_everyone, text);
				network_test.chat_lines_said++;
			}
			/* (and on again: config.toml is the executable's folder's, which
			every test of it shares) */
			if (network_test.chat_lines_said == 10 && game_time_get() >= chat_time + 20 * TICKS_PER_SECOND)
			{
				if (network_test.mode == _network_test_host && !config_write("network.text_chat", "on"))
					platform_log("network test: could not turn the text chat on");
				network_test.chat_lines_said++;
			}
			/* (the scoreboard's mutes: the host's of the last player for
			everyone, their lines and voice, then the last player's machine's
			own mute of the host's machine, here alone) */
			if (network_test.chat_lines_said == 11 && game_time_get() >= chat_time + 22 * TICKS_PER_SECOND)
			{
				if (network_test.mode == _network_test_host)
					network_chat_host_mute(network_test_last_player_index(), TRUE);
				network_test.chat_lines_said++;
			}
			if (network_test.chat_lines_said == 12 && game_time_get() >= chat_time + 24 * TICKS_PER_SECOND)
			{
				snprintf(text, sizeof(text), "after the scoreboard mute from %s", machine);
				network_chat_say(_chat_channel_everyone, text);
				network_test.chat_lines_said++;
			}
			if (network_test.chat_lines_said == 13 && game_time_get() >= chat_time + 28 * TICKS_PER_SECOND)
			{
				if (network_test.mode == _network_test_host)
					network_chat_host_mute(network_test_last_player_index(), FALSE);
				else if (network_test_last_player_local())
					network_voice_mute_machine(network_test_first_player_machine(), TRUE);
				network_test.chat_lines_said++;
			}
			if (network_test.chat_lines_said == 14 && game_time_get() >= chat_time + 30 * TICKS_PER_SECOND)
			{
				snprintf(text, sizeof(text), "after the local mute from %s", machine);
				network_chat_say(_chat_channel_everyone, text);
				network_test.chat_lines_said++;
			}
		}
		if (network_test.mode == _network_test_host && network_test.vehicle_time > 0.0f)
		{
			long enter_time = (long)(network_test.vehicle_time * TICKS_PER_SECOND);

			if (game_time_get() >= enter_time && game_time_get() - enter_time < TICKS_PER_SECOND)
				network_test_vehicle(TRUE);
			if (network_test.deck && network_test.deck_vehicle == NONE &&
				game_time_get() >= enter_time + TICKS_PER_SECOND &&
				game_time_get() - enter_time - TICKS_PER_SECOND < TICKS_PER_SECOND)
			{
				network_test_deck_stand();
			}
			if (game_time_get() >= enter_time + 15 * TICKS_PER_SECOND &&
				game_time_get() - enter_time - 15 * TICKS_PER_SECOND < TICKS_PER_SECOND)
			{
				network_test_vehicle(FALSE);
			}
		}
		/* ... and 20 seconds on, the last player getting in as a player does:
		at the entrance, the button held for three seconds */
		if (network_test.vehicle_time > 0.0f)
		{
			long approach_time = (long)(network_test.vehicle_time * TICKS_PER_SECOND) + 20 * TICKS_PER_SECOND;

			if (game_time_get() >= approach_time && game_time_get() - approach_time < TICKS_PER_SECOND)
				network_test_vehicle_approach();
			if (network_test.mode == _network_test_join && network_test.pickup_time <= 0.0f)
			{
				test_input_hold_action(game_time_get() >= approach_time + TICKS_PER_SECOND &&
					game_time_get() < approach_time + 4 * TICKS_PER_SECOND);
			}
		}
		/* debug.network_test_kill: the host kills the last player every so
		often, to test deaths and respawns reaching the clients */
		if (network_test.mode == _network_test_host && network_test.kill_interval > 0.0f &&
			game_time_get() % MAX(1, (long)(network_test.kill_interval * TICKS_PER_SECOND)) < TICKS_PER_SECOND)
		{
			struct data_iterator iterator;
			struct player_datum *player;
			struct player_datum *last = NULL;

			struct player_datum *first = NULL;
			long first_index = NONE;

			data_iterator_new(&iterator, player_data);
			while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
			{
				if (!first)
				{
					first = player;
					first_index = iterator.datum_index;
				}
				last = player;
			}
			if (last && last != first && last->unit_index != NONE && first->unit_index != NONE)
			{
				/* killed by the first player: a kill that scores */
				platform_log("network test: the first player kills the last");
				/* (an event of a demo's, done again in its playback: demo.c) */
				{
					unsigned long kill[2];

					kill[0] = (unsigned long)last->unit_index;
					kill[1] = (unsigned long)first_index;
					demo_event_begin('Y', kill, sizeof(kill));
				}
				damage_kill_object_for_player(last->unit_index, first_index);
				demo_event_end();
				/* and picks up a weapon lying about, and two grenades of each kind */
				{
					struct object_iterator objects;
					struct unit_datum *unit = unit_get(first->unit_index);
					long held_index = unit->unit.weapon_object_indices[0];
					long held_definition_index = held_index != NONE ? weapon_get(held_index)->definition_index : NONE;

					object_iterator_new(&objects, _object_mask_weapon, 0);
					while (object_iterator_next(&objects))
					{
						struct weapon_datum *weapon = weapon_get(objects.index);

						if (weapon->object.parent_object_index == NONE &&
							weapon->definition_index != held_definition_index)
						{
							if (unit_add_weapon_to_inventory(first->unit_index, objects.index, TRUE))
								platform_log("network test: the first player picks up a weapon");
							break;
						}
					}
					unit->unit.grenade_counts[0] = 2;
					unit->unit.grenade_counts[1] = 2;
				}
			}
		}
	}
	/* debug.network_test_stop: the game quits at a tick of the cues' clock,
	once that tick's second is logged and between two ticks (not between two
	sub-steps of an open one), so that every play of a test covers the same
	ticks, however fast the machine is (tools/stagekit's runner) */
	if (network_test.stop_ticks > 0 && game_in_progress() && !main_menu_loaded &&
		network_test.cues_start != NONE && !sim_substep_next() &&
		game_time_get() >= network_test.cues_start + network_test.stop_ticks)
	{
		platform_log("network test: stopped at tick %ld (debug.network_test_stop)", game_time_get());
		fflush(stdout);
		exit(0);
	}

	/* the next game of the list: once the scores have been shown a while,
	the host's button (the bots may press it first) */
	if (network_test.mode == _network_test_host && network_test.started && game_engine_running() &&
		!main_menu_loaded && !game_engine_can_score())
	{
		network_test.game_over = TRUE;
		if (game_engine_showing_postgame() && global_network_game_server_get())
		{
			struct server_entry next;
			boolean now;

			network_test.postgame_seconds += seconds;
			if (network_test.postgame_seconds >= 3.0f && (network_test_variant(network_test.variant_index + 1, NULL, 0) ||
				network_host_game_next(&next, &now)))
			{
				network_test.postgame_seconds = 0.0f;
				network_game_server_reset_to_pregame(global_network_game_server_get());
			}
			/* (HALO_NETWORK_TEST_QUIT=<seconds>: the last game of the list
			over and its scores shown that long, the test is done, rather
			than waiting on the scores for debug.exit_after: a long game's
			run, a Royale match's, ends with it) */
			else if (getenv("HALO_NETWORK_TEST_QUIT") && atoi(getenv("HALO_NETWORK_TEST_QUIT")) > 0 &&
				network_test.postgame_seconds >= (real)atoi(getenv("HALO_NETWORK_TEST_QUIT")))
			{
				platform_log("network test: the last game is over: quitting (HALO_NETWORK_TEST_QUIT)");
				exit(0);
			}
		}
	}
	/* (a joining machine's player: the other team again in the next game's
	lobby, whose variant may have teams where the last had none) */
	if (network_test.mode == _network_test_join && network_test.team_set && game_engine_running() &&
		!main_menu_loaded && !game_engine_can_score())
	{
		network_test.game_over = TRUE;
	}
	if (network_test.mode == _network_test_join && network_test.game_over && main_menu_loaded)
	{
		network_test.game_over = FALSE;
		network_test.team_set = FALSE;
		network_test.joined_seconds = 0.0f;
	}
	/* ... back in the lobby, set up as the first was */
	if (network_test.mode == _network_test_host && network_test.game_over && main_menu_loaded)
	{
		network_test.game_over = FALSE;
		network_test.postgame_seconds = 0.0f;
		if (network_test_variant(network_test.variant_index + 1, NULL, 0))
		{
			network_test.variant_index++;
			network_test.started = FALSE;
			network_test.map_set = FALSE;
			network_test.setup_seconds = 0.0f;
			network_test.menu_seconds = 0.0f;
			/* (as picking the next game's map does: the scores' map choice
			holds the countdown) */
			if (global_network_game_server_get())
				network_game_server_pause_countdown(global_network_game_server_get(), FALSE);
			/* a join that arrived as the last game ended would refuse every
			later one, the server holding it behind the queued player */
			network_game_server_port_clear_queued_players(global_network_game_server_get());
			platform_log("network test: the next game");
		}
	}

	if (!main_menu_loaded)
		return;
	/* the intro movie skipped first, as a button press does: the movie
	holds the texture cache's spare memory, which starting the map
	takes too (texture_cache_steal_memory's assertion) */
	if (bink_playback_in_progress())
	{
		bink_playback_stop();
		network_test.menu_seconds = 0.0f;
		platform_log("network test: skipped the movie");
		return;
	}
	network_test.menu_seconds += seconds;
	/* (the main menu settling first) */
	if (network_test.menu_seconds < 2.0f)
		return;

	switch (network_test.mode)
	{
	case _network_test_browse:
	{
		struct p2p_listing listed[8], games[8];
		int listed_count, count = 0, pass, index;

		if (!network_test.browsing)
		{
			network_test.browsing = TRUE;
			p2p_lobby_browse(TRUE);
			platform_log("network test: browsing the public games");
		}
		/* (listings arriving meanwhile from every broker) */
		network_test.browse_seconds += seconds;
		listed_count = p2p_lobby_games(listed, NUMBEROF(listed));
		if (!listed_count || network_test.browse_seconds < 5.0f)
			break;
		/* those that can be joined (no password, not failed): the list has
		the most players first; co-op, the game with no game engine, last */
		for (pass = 0; pass < 2; pass++)
		{
			for (index = 0; index < listed_count; index++)
			{
				if (listed[index].invite[0] && !listed[index].failed && !listed[index].engine_type == pass)
					games[count++] = listed[index];
			}
		}
		if (!network_test.browse_listed)
		{
			network_test.browse_listed = TRUE;
			for (index = 0; index < listed_count; index++)
			{
				platform_log("network test: listed %s's game (%s, %s) %d/%d players%s%s", listed[index].name,
					listed[index].map, listed[index].gametype, listed[index].player_count,
					listed[index].maximum_player_count, listed[index].engine_type ? "" : ", co-op",
					listed[index].invite[0] ? "" : ", locked");
			}
		}
		if (count > 0 && p2p_join_listing(&games[0]))
		{
			p2p_lobby_browse(FALSE);
			platform_log("network test: joining %s's game (%s) from the server browser", games[0].name, games[0].map);
			network_test.mode = _network_test_join;
		}
		break;
	}
	case _network_test_follow:
	{
		char link[128];
		unsigned long order = 0;

		/* (the leader's internet game: its host reached by its invite, then
		joined as "join" joins) */
		if (p2p_party_follow(link, sizeof(link), &order) == _p2p_party_game_invite && p2p_join_invite(link))
		{
			p2p_party_follow_result(order, _p2p_party_follow_joined);
			platform_log("network test: following the party's leader into its game");
			network_test.mode = _network_test_join;
		}
		break;
	}
	case _network_test_host:
		if (network_test.set_up && !network_test.local && !network_test.invite_logged)
		{
			char invite[256];

			if (p2p_invite_link(invite, sizeof(invite)))
			{
				network_test.invite_logged = TRUE;
				platform_log("network test: invite %s", invite);
			}
		}
		if (!network_test.set_up)
		{
			network_test.set_up = TRUE;
			main_set_multiplayer_map_name(network_test.map_name);
			if (network_test.local)
			{
				/* as Multiplayer > Split Screen does (split_screen_game_initialize) */
				ui_widgets_close_all();
				dispose_global_network_game_server();
				dispose_global_network_game_client();
				network_game_accept_remote_connections(FALSE);
				game_engine_playlist_initialize();
				if (create_global_network_game_server())
				{
					game_engine_playlist_begin();
					game_connection_set(_game_connection_network_server);
				}
				if (!global_network_game_client_get())
					create_global_network_game_client();
				ui_widget_load_by_name_or_tag(
					pc_menus_screen("ui\\shell\\main_menu\\multiplayer_type_select\\split_screen\\pregame\\splitscreen_pregame_wrapper_normal"),
					NONE, NULL, NONE, NONE, NONE, NONE);
				platform_log("network test: a local game on %s", network_test.map_name);
			}
			else
			{
				/* debug.network_test_most_players: a game of so many (as Server
				Setup's MAX PLAYERS has it) */
				if (network_test.maximum_players > 0)
				{
					extern void network_game_server_port_set_settings(wchar_t const *name, long maximum_players);

					network_game_server_port_set_settings(NULL, network_test.maximum_players);
				}
				player_ui_fast_setup_network_server();
				platform_log("network test: hosting %s", network_test.map_name);
				/* (in the server browser, as Create Game > Internet's PUBLIC) */
				if (network_test.public_game)
					p2p_set_hosting_public(TRUE);
			}
		}
		else if (!network_test.started)
		{
			network_test.setup_seconds += seconds;
			/* the map (fast setup clears it), and a player for controller 1, as
			pressing A in the lobby adds one */
			if (!network_test.map_set && network_test.setup_seconds >= 1.0f && global_network_game_server_get())
			{
				char path[128];
				char variant_name[128];
				struct game_variant variant;

				/* (a level of its own path, else a multiplayer map's name) */
				if (strchr(network_test.map_name, '\\'))
					snprintf(path, sizeof(path), "%s", network_test.map_name);
				else
					snprintf(path, sizeof(path), "levels\\test\\%s\\%s", network_test.map_name, network_test.map_name);
				network_test_variant(network_test.variant_index, variant_name, sizeof(variant_name));
				if (!strcmp(variant_name, "coop"))
				{
					/* (the Map screen's co-op: menu_functions.c) */
					extern boolean ui_widget_port_cooperative_level_choose(char const *map_name, short difficulty);

					if (!ui_widget_port_cooperative_level_choose(path, _game_difficulty_level_normal))
						platform_log("network test: %s is not a campaign level, for co-op", path);
					/* (co-op HOST's CONTINUE: coop_menu.inc) */
					network_coop_continue_request(config_boolean("debug.network_test_coop_continue") != 0);
					/* (Choose Mission's CONTINUE FROM...: a kept checkpoint of the level,
					checkpoint_history.c) */
					if (config_string("debug.network_test_coop_continue_from")[0])
						snprintf(network_test_continue_map, sizeof(network_test_continue_map), "%s", path);
					platform_log("network test: game %d, co-op", network_test.variant_index + 1);
				}
				else
				{
					struct game_variant_options options;
					/* (one of OpenCE's gametypes by its name: game_modes.c; a
					gametype with a rotation entry's rules, "team_slayer+ghosts=2":
					server_gametypes.c) */
					boolean opence = game_modes_gametype_by_name(variant_name, &variant, &options);

					if (!opence && strchr(variant_name, '+'))
					{
						static struct server_entry entry;
						char text[288], reason[128];

						snprintf(text, sizeof(text), "%s:%s", network_test.map_name, variant_name);
						if (server_rotation_parse_entry(text, (int)strlen(text), &entry) && !entry.rejected[0] &&
							server_gametype_build(entry.gametype, entry.rules, entry.rule_count, &variant, &options,
								reason, (long)sizeof(reason)))
						{
							opence = TRUE;
						}
						else
							platform_log("network test: the gametype %s cannot be built: %s", variant_name, entry.rejected);
					}

					network_game_server_change_map_name(global_network_game_server_get(), path);
					/* the variant, as picking the game settings does */
					if (!opence)
						variant = *game_engine_get_variant_by_name(&variant, variant_name);
					platform_log("network test: game %d, %s", network_test.variant_index + 1, variant_name);
					/* debug.network_test_score: a short game, to test the next */
					if (network_test.score_to_win > 0)
						variant.universal_variant.score_to_win = network_test.score_to_win;
					player_ui_set_game_variant(&variant);
					if (opence)
						player_ui_set_game_variant_options(&options);
					network_game_server_change_game_variant(global_network_game_server_get(), &variant);
				}
				network_test.map_set = TRUE;
			}
			if (!network_test.player_added && network_test.setup_seconds >= 2.0f && global_network_game_client_get())
			{
				network_test_profiles();
				network_test_set_name();
				/* (once player 1 has its profile, whose the kept checkpoints are) */
				if (network_test_continue_map[0])
					network_test_continue_from(network_test_continue_map,
						config_string("debug.network_test_coop_continue_from"));
				network_test.player_added = network_game_client_add_player(global_network_game_client_get(), 0);
				/* (a local game's others: split screen) */
				if (network_test.local)
				{
					short local_player_index;

					for (local_player_index = 1; local_player_index < network_test.local_players; local_player_index++)
						network_game_client_add_player(global_network_game_client_get(), local_player_index);
				}
			}
			/* (the host's first lobby: its cues) */
			if (network_test.map_set && !network_test.variant_index)
				network_test_run_lobby_cues();
			if (network_test.setup_seconds >= network_test.start_delay)
			{
				network_test.started = TRUE;
				network_game_client_request_immediate_start();
				platform_log("network test: starting the game");
			}
		}
		break;
	case _network_test_campaign:
		/* as SPLIT-SCREEN CO-OP and New Game start it, at Normal (menu_functions.c's
		coop_begin, coop_player2_choose and campaign_start): a local game whose
		players are the first controllers, each its own */
		if (!network_test.set_up)
		{
			short local_player_index;

			network_test.set_up = TRUE;
			player_spawn_count = network_test.local_players;
			player_ui_reset_single_player_local_player_controllers();
			for (local_player_index = 0; local_player_index < network_test.local_players; local_player_index++)
				player_ui_set_single_player_local_player_controller(local_player_index, local_player_index);
			main_set_map_name(network_test.map_name);
			main_set_difficulty(_game_difficulty_level_normal);
			game_connection_set(_game_connection_local);
			main_menu_switch_to_single_player();
			platform_log("network test: the campaign's %s, %d players", network_test.map_name,
				network_test.local_players);
		}
		break;
	case _network_test_probe:
		if (!network_test.set_up)
		{
			network_test.set_up = TRUE;
			dispose_global_network_game_client();
			dispose_global_network_game_server();
			if (create_global_network_game_client())
				game_connection_set(_game_connection_network_client);
		}
		else
		{
			network_test.probe_seconds += seconds;
			network_test_probe_answer(network_test.probe_seconds >= PROBE_SECONDS);
		}
		break;
	case _network_test_join:
		if (!network_test.set_up)
		{
			network_test.set_up = TRUE;
			dispose_global_network_game_client();
			dispose_global_network_game_server();
			network_test_set_name();
			if (create_global_network_game_client())
			{
				game_connection_set(_game_connection_network_client);
				/* (the player joined to multiplayer first, as a player picking
				their profile: the pregame screen then asks for them every
				frame until they are in the settings) */
				player_ui_local_player_joined_multiplayer_game(0);
				platform_log("network test: searching for games");
			}
		}
		else if (!network_test.joined && network_game_client_join_first_available_game())
		{
			network_test.joined = TRUE;
			ui_widgets_close_all();
			ui_widget_load_by_name_or_tag(
				pc_menus_screen("ui\\shell\\main_menu\\multiplayer_type_select\\connected\\pregame\\connected_pregame_screen"),
				NONE, NULL, NONE, NONE, NONE, NONE);
			platform_log("network test: joining");
		}
		else if (network_test.joined && !network_test.player_added)
		{
			network_test.joined_seconds += seconds;
			if (network_test.joined_seconds >= 3.0f && global_network_game_client_get())
				network_test.player_added = TRUE;
		}
		/* (the other team from the host's player: a team game needs both) */
		else if (network_test.player_added && !network_test.team_set)
		{
			network_test.joined_seconds += seconds;
			if (network_test.joined_seconds >= 5.0f)
				network_test.team_set = network_game_client_set_team(NONE);
		}
		break;
	}
}

/* the built-in benchmark's (benchmark.c): debug.network_test and the
rest read again at the next frame, the test begun anew (its settings set
for the run, config_set_for_run) */
void network_test_restart(
	void)
{
	csmemset(&network_test, 0, sizeof(network_test));
}

/* the game's time in seconds while a game runs, -1 otherwise: the scripted
player's clock (xinput_sdl.c, debug.test_input) */
double network_test_game_seconds(
	void)
{
	return game_time_initialized() && game_in_progress() ? (double)game_time_get() / TICKS_PER_SECOND : -1.0;
}

/* the tick a test's seconds count from (its cues', whether it has any):
the first every player waited for has a unit, NONE until then; 0 with no
test, a game's own start (port/linux/game/sim_trace.c) */
long network_test_cues_start_tick(
	void)
{
	if (!network_test.checked)
		network_test_read_settings();
	return network_test.mode == _network_test_off ? 0 : network_test.cues_start;
}
