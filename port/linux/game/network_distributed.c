/*
NETWORK_DISTRIBUTED.C

The distributed netcode's own messages (port/linux/NETCODE.md): the game's
"data" message kind (message header type 2, which the Xbox game never sent),
beside its packets, and handled here (network_*_message_handler.c).

The host decides; its clients predict their own players and show the
rest as the host has it:

- The game's objects (units, vehicles, weapons, equipment) are the host's,
  at the same datum index on every machine (network_objects.c): the host
  says which it has, where they are and what units carry.
- Every tick, a client sends the host its own players' input, each tick's
  buttons again with the next three ticks' (a press is lost only with four
  datagrams in a row), and the host takes each tick's buttons once. The
  host sends every client the other players' input as its tick ran it, the
  same way, and the clients drive those players with it
  (player_queues_new.c).
- Every tick, a client sends the host where its own players' units are (it
  predicts them from its own input); the host takes that as they are,
  within a tolerance, as later Halo engines do, at its next tick (riding
  an elevator, moving or underfoot at rest, only across: its own elevator
  takes them up and down).
- Every tick, the host sends every client every player's unit: which unit
  the player has, alive or not, the seat it rides, its shields and health
  (down, recharging, the damage they show), and where it is (dead: who
  killed it, which a client announces when its copy dies). A client binds,
  kills, seats and places its copies to match (it decides no deaths or
  spawns itself), and its own only when far off (a respawn, a teleport).
  Players far from a client's own, or out of their sight, are sent to it
  (their units and their input) less often, but at once when they come into
  sight, and their input every tick while their buttons change.
- Twice a second, and with every kill, the host sends the players'
  statistics (kills, deaths, ...) that changed, and once a second a few
  more round them all, which clients take as they are; a machine that has
  loaded, all of them.
- The host sends the game type's state (the scores, the flags, the balls
  and the hill) when it changes (looked at five times a second), once a
  second, and to a machine that has loaded, which clients take as it is
  (game_engine_write_network_state).
- Damage is the host's: a client reports its own players' hits, which the
  host checks and deals, and replays the damage the host deals for its
  effects (network_damage.c).

The unreliable messages of a tick to a machine go in as few datagrams (a
batch) as they fill, and each carries its tick (its header's game time):
one that arrives after a newer of its kind is dropped. Vectors travel in 16
bits a part, and a unit's state and a player's input only with the parts
that are not their defaults.

Players are named by their absolute index, which is the same on every
machine (their datum identifiers need not be).
*/

#include "cseries.h"
#include "mcc_cache.h"
#include "cseries/errors.h"
#include "cache/cache_files.h"
#include "devices/devices.h"
#include "models/model_animation_definitions.h"
#include "game/game.h"
#include "game/game_globals.h"
#include "game/players.h"
#include "game/game_engine.h"
#include "main/main.h"
#include "game/player_queues_new.h"
#include "networking/network_game_globals.h"
#include "networking/network_connection.h"
#include "networking/network_server_manager.h"
#include "objects/objects.h"
#include "objects/damage.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "structures/structure_bsp_definitions.h"
#include "units/units.h"
#include "units/biped_definitions.h"
#include "units/bipeds.h"
#include "network_clock.h"
#include "vehicle_riding.h"
#include "network_coop.h"
#include "vehicle_hijack.h"
#include "network_distributed.h"
#include "network_legacy.h"
#include "network_link.h"
#include "network_voice.h"
#include "mcc_network.h"
#include "mcc_script_effects.h"
#include "mcc_object_names_network.h"
#include "mcc_game_speed.h"
#include "network_chat.h"
#include "network_aim_assist.h"
#include "network_party.h"
#include "network_host_controls.h"
#include "network_host_rules.h"
#include "network_hijack.h"
#include "campaign_score.h"
#include "network_campaign_score.h"
#include "network_markers.h"
#include "network_shield_effects.h"
#include "network_time_of_day.h"
#include "network_substeps.h"
#include "bots.h"
#include "royale.h"
#include "network_latency_trace.h"
#include "sim_rate.h"
#include "network_standard.h"
#include "network_bits.h"
#include "network_riding_map.h"
#include "map_share.h"
#include "mcc_share.h"
#include "mcc_admission.h"
#include "mcc_load_network.h"
#include "network_afk.h"
#include "network_map_vote.h"
#include "network_admin.h"
#include "latency_meter.h"
#include "profile_sections.h"
#include "server_director.h"
#include "demo.h"
#include "bots_command.h"
#include "bots.h"

#include <limits.h>
#include <stdio.h>
#include <time.h>
#include <math.h>

/* network_game_globals.c's and network_server_message_handler.c's */
boolean network_distributed_client_send(void *message, word size);
boolean network_distributed_client_send_reliably(void *message, word size);
boolean network_distributed_server_send_to_all_reliably(void *message, word size);
boolean network_distributed_server_send_to_machine(long machine_index, void *message, word size);
boolean network_distributed_server_send_to_machine_reliably(long machine_index, void *message, word size);
short network_distributed_server_machines(long *machine_indices, short maximum);
/* players.c's */
void network_player_attach_unit(long player_index, long unit_index);
void network_player_detach_unit(long player_index);
void network_player_show_pickup(long player_index, short kind, long definition_index, short count);
/* game_engine.c's */
long game_engine_write_network_state(byte *buffer, long size);
void game_engine_read_network_state(byte const *buffer, long size);
long game_engine_network_state_clock_size(void);
/* physics.c's (world units a tick, each tick) */
extern real global_gravity;
/* network_server_manager.c's, cseries_windows.c's, console.c's, p2p.c's */
void network_game_server_kick_machine(long machine_index, boolean kept_out);
unsigned long network_game_server_machine_address(long machine_index);
char const *network_game_server_machine_hardware_id(long machine_index);
long network_game_server_port_kept_out_count(void);
unsigned long network_game_server_port_kept_out_address(long index);
void network_game_server_port_release_kept_out(long index);
void p2p_hardware_id_sanitize(char *destination, int size, const char *source);
void p2p_discord_sanitize(char *destination, int size, const char *source, int name);
void p2p_discord_identity(char *id, int id_size, char *name, int name_size);
unsigned long p2p_peer_endpoint_address(unsigned long virtual_address);
/* network_connection.c's */
boolean network_connection_last_read_was_unreliable(void);
unsigned long system_milliseconds(void);
void platform_log(char const *format, ...);
/* xbox_kernel.c's */
unsigned long long platform_shared_clock_microseconds(void);
/* network_server_manager.c's and xnet.c's: a dedicated server's datagrams
read between its frames */
long network_game_server_port_datagram_socket(void);
void network_game_server_port_read_datagrams(void);
int xnet_socket_wait_readable(long socket, long milliseconds);
/* network_receive.c's */
boolean network_receive_in_wait(real *left_milliseconds);
/* player_queues_new.c's */
long update_queues_distributed_input_key(long absolute_player_index);
/* main.c's and port_mods.c's: this build, and the mods it plays */
void main_build_identity(long *number, char *flavor, size_t flavor_size, char *repository, size_t repository_size,
	char *version, size_t version_size);
int port_mods_list(char *text, unsigned long size);
void console_warning(const char *format, ...);
/* port_config.c's */
int config_boolean(char const *name);
int halo_network_forms_before(void);
long config_integer(char const *name);

/* the host: a client's game run faster than its clock (a speed hack, which
speeds up the machine's own clock: nothing on it can tell), found by its
ticks, which its messages are stamped with, going by faster than the
host's own clock's time, and ahead of the host's (a client's clock is not
much: it starts at the host's, and recovers toward reliable host time only
when behind; an OpenH1 game's leads it by its trip there, no more than
CLOCK_LEAD_LIMIT_TICKS ahead of the host's latest it has heard,
network_clock.c; a host that stalled has every client ahead, their ticks
going by as fast as time). Measured over each window this long
(milliseconds)... */
#define CLIENT_CLOCK_WINDOW_MILLISECONDS 2000
/* ... faster than this many times as fast as time, and this many ticks
ahead of the host at its end: its players' predictions not taken (the
host's copies go as its own ticks have them) ... */
#define CLIENT_CLOCK_FAST_RATE 1.1f
#define CLIENT_CLOCK_AHEAD_TICKS 15
/* ... and so many windows in a row, dropped */
#define CLIENT_CLOCK_FAST_WINDOWS 5
/* the longest notice's text (_distributed_message_notice) */
#define MAXIMUM_NOTICE_LENGTH 160
/* how far a datagram's tick may be from its sender's clock as this machine
has it, either way (distributed_sender_offsets): as long as a machine may go
silent before it is dropped (player_queues_new.h's bound on a tick a message
states, DISTRIBUTED_TICK_WINDOW_TICKS, is the same) */
#define DISTRIBUTED_TIME_WINDOW_TICKS DISTRIBUTED_TICK_WINDOW_TICKS
/* a Discord user's id and name as kept, with their ends (p2p.h's
P2P_DISCORD_ID_SIZE and P2P_DISCORD_NAME_SIZE) */
#define DISCORD_ID_SIZE 24
#define DISCORD_NAME_SIZE 40
/* where the host logs the players it dropped for cheating, a line each */
#define CHEATERS_FILE "d:\\cheaters.txt"
/* ... and those it bans (by hand, and cheaters): their addresses refused */
#define BANS_FILE "d:\\bans.txt"

/* a client's Discord user, as told (_distributed_message_client_identity) */
struct distributed_client_identity
{
	char discord_id[DISCORD_ID_SIZE];
	char discord_name[DISCORD_NAME_SIZE];
};

enum
{
	STATISTICS_INTERVAL_TICKS = 15,
	/* the players' statistics sent unchanged once a second, round them all
	(the message is unreliable): to an OpenCE machine, and every machine where
	debug.network_forms_before, 16 players a second; to an OpenH1 one, which
	has each change twice (at once and on the next look, STATISTICS_INTERVAL_TICKS
	on), 2 (round 16 players in 8 seconds: a change lost twice, as rare as two
	lost datagrams half a second apart, heals by then) */
	STATISTICS_REFRESH_TICKS = TICKS_PER_SECOND,
	STATISTICS_REFRESH_PLAYERS = 16,
	STATISTICS_OPENH1_REFRESH_PLAYERS = 2,
	/* the game type's state looked at, and sent unchanged */
	GAME_STATE_INTERVAL_TICKS = 6,
	/* ... when it changes (reliably: no refresh), no more often than this
	(the king's and the ball's scores change every tick), but the game's end
	at once */
	GAME_STATE_MINIMUM_TICKS = 2 * GAME_STATE_INTERVAL_TICKS,
	/* ... and a state ending in a clock every machine advances itself
	(game_engine_network_state_clock_size: Royale's, Duel's) at least this often,
	its clock the only change: a correction */
	GAME_STATE_CLOCK_REFRESH_TICKS = 3 * TICKS_PER_SECOND,
	MAXIMUM_GAME_STATE_SIZE = 0xF00,
	/* an OpenH1 client of an OpenH1 game is sent the state's changes since
	the state last sent it (the header's count GAME_STATE_CHANGES; 0, the
	whole state, as an OpenCE machine is sent it), and the whole state again
	this long after its last whole one where changes went since (a client
	that could not take them heals by it) */
	GAME_STATE_CHANGES = 1,
	GAME_STATE_REFRESH_TICKS = 10 * TICKS_PER_SECOND,
	/* (a run of changed bytes: its offset in 16 bits and its length in a
	byte; runs nearer than their own header joined) */
	GAME_STATE_RUN_HEADER_SIZE = 3,
	GAME_STATE_MAXIMUM_RUN = 255,
	/* (the changes' own header: the state's size, 16 bits, and the
	checksum of the state they make) */
	GAME_STATE_CHANGES_HEADER_SIZE = 2 + 4,
	MAXIMUM_STATISTICS_PER_MESSAGE = 64,
	/* the players' pings sent, for the scoreboard */
	PING_INTERVAL_TICKS = 2 * TICKS_PER_SECOND,
	MAXIMUM_PINGS_PER_MESSAGE = 128,
	/* a ping not known */
	UNKNOWN_PING = 0xFFFF,
	MAXIMUM_PICKUPS_PER_TICK = 64,
	/* ticks a client's own player may ride where the host says it does not
	(or the other way round) before it is put where the host has it: its
	own prediction reaches the host and comes back in about a round trip */
	SEAT_DISAGREEMENT_TICKS = 15,
	/* how long a client waits for a player's killing blow once the host's
	states say the player died, before the unit dies without it (an
	actor's waits as long: network_objects.c) */
	DEATH_BLOW_WAIT_TICKS = TICKS_PER_SECOND / 2,
	/* the machines, and the host: a client's messages' sender */
	MAXIMUM_SENDERS = HALO_PORT_MAXIMUM_NETWORK_MACHINES + 1,
	HOST_SENDER = HALO_PORT_MAXIMUM_NETWORK_MACHINES,
	/* a round trip before one is measured, and the longest taken (ticks) */
	DEFAULT_ROUND_TRIP_TICKS = 6,
	MAXIMUM_ROUND_TRIP_TICKS = 60,
	/* ... and beyond it, the ticks a client's own player may ride otherwise
	than the host has it */
	SEAT_DISAGREEMENT_SLACK_TICKS = 6,
	/* the latency meter (latency_meter.c): the same round trips timed in
	milliseconds, by when each of the last ticks was sent (a power of two,
	more than the longest round trip); the longest shown; how often what is
	shown is refreshed; and how long the host (to a client) or a client (to
	the host) says nothing before it is said to have a connection problem */
	TICK_SENT_TIMES = 64,
	MAXIMUM_PING_MILLISECONDS = 9999,
	PING_REFRESH_TICKS = TICKS_PER_SECOND / 2,
	CONNECTION_PROBLEM_MILLISECONDS = 2000,
	/* a client: where its own players' units were, the last ticks (a power
	of two, more than the longest round trip) */
	OWN_POSITION_TICKS = 64,
	/* ... and its copies of the other clients' players, by the input of
	their client's tick each ran (a power of two: more than the ticks the
	host's word on them comes after their forwarded input) */
	REMOTE_POSITION_TICKS = 32,
	/* the host: the ticks after it took a client's player's position that it
	still tells the client which of its ticks it has them at */
	PREDICTION_ECHO_TICKS = 3,
	/* ... and a client: how far past its own latest tick it takes the host's
	word to name (distributed_correct_own_unit) */
	PREDICTION_ECHO_LEAD_TICKS = 2,
	/* ... and the client's ticks it takes as run since the anchor beyond
	the host's (its messages delayed, then bunched) */
	PREDICTION_JITTER_TICKS = 6,
	/* ... and the most of a client's round trip it takes a client's player
	in the air to be ahead of its copy by (distributed_on_foot_ceiling) */
	PREDICTION_CEILING_LEAD_TICKS = 15,
	/* ... how long it measures predictions from one it took, the anchor,
	before it takes a newer as the anchor (the jitter and the blend granted
	once a second, not once a tick) */
	PREDICTION_ANCHOR_TICKS = TICKS_PER_SECOND,
	/* ... and how long it remembers how fast its own copy of a client's
	player went (an anchor's second, and the client's round trip: a client
	learns of an explosion that throws its player a round trip late) */
	PREDICTION_SPEED_TICKS = PREDICTION_ANCHOR_TICKS + MAXIMUM_ROUND_TRIP_TICKS,
};

/* world units: how far apart the host's run of a client's player and the
client's may be, a tick from the same place, and agree (distributed_divergence:
well past the last bits' rounding, well short of a player running 1% faster) */
#define DIVERGENCE_APART_DISTANCE 0.0001f

/* world units: how far a client's own player's unit may be from the host's
before the host takes it no longer, and before the client is put where the
host has it (no further than that: between the two they would disagree for
good, the host's player somewhere its own is not) */
#define HOST_ACCEPT_TOLERANCE 3.5f
#define LOCAL_CORRECTION_TOLERANCE 3.0f
/* world units: how far below or above the host's echo of its prediction a
client's own player standing on the same elevator may be and keep its own
floor's height (distributed_correct_own_unit). The two machines' elevators
are apart by what the platform travels in a round trip (the history below
holds 64 ticks, two seconds); a greater difference is not that lag but a
teleport, a fall or a platform out of step, and is corrected. */
#define ELEVATOR_PHASE_TOLERANCE 4.0f
/* how fast a client's own player's unit moves at most (world units a tick) */
#define MAXIMUM_PREDICTED_SPEED 2.0f
/* ... on foot: this many times as fast as a player runs and jumps, or as
fast as the host's ticks threw its copy lately, whichever is more; and how
much further a tick than that it may be (world units a tick) */
#define PREDICTED_ON_FOOT_SPEED_SCALE 2.0f
#define PREDICTED_ON_FOOT_SPEED_MARGIN 0.05f
/* ... and how much higher than a jump takes it above where the host last
had it on the ground it may be (world units: steps climbed in the ticks a
prediction is late, where the host and the client have the ground) */
#define PREDICTED_RISE_TOLERANCE 1.0f

/* how far players are from a client's own (world units) before the host
sends them to it (their units and their input) every second tick, every
third, and every fourth; one no cluster of the client's players' can see
(the map's potentially visible set), or dead, every sixth. The set errs on
the side of seeing: a player comes into view in it before any line of sight
does, and is sent at once when they do, as a player whose buttons have
changed in the ticks their input carries is sent every tick (HIDDEN_PLAYER_PERIOD_TICKS:
network_distributed.h, as the host's moving objects go). A player a client's player
aims near is sent at least every second tick, and every tick through a
scope (a sniper sees a far player as well as a near one, as Ares does).
(Cosines of the half angles.) */
#define NEAR_PLAYER_DISTANCE 25.0f
#define MIDDLE_PLAYER_DISTANCE 60.0f
#define FAR_PLAYER_DISTANCE 120.0f
#define AIMED_AT_COSINE 0.819f /* 35 degrees: on the screen */
#define SCOPED_AT_COSINE 0.940f /* 20 degrees: in a scope's view, and round it */

/* shields, health and the damage they show in 16 bits: 0 to 4 */
#define VITALITY_SCALE 16384.0f

/* a sub-step's state of a player on foot as its difference from the tick's
state the client was last sent of them (distributed_substep_state_write):
the tick states a client keeps to read them against (a power of two), and
the position's difference in 16 bits, of 1/4096 of a world unit (rounded,
an 8192th off at most, where a client corrects another player only past a
twentieth, REMOTE_CORRECTION_TOLERANCE: 8 world units each way) */
enum
{
	SUBSTEP_BASE_TICKS = 8,
	/* a player's state of a sub-step the same as the last sent the client
	(distributed_substep_state_unchanged) is not sent again until this long
	after it went: one lost heals by then (and by the tick's own states,
	which go every tick or every second tick to a client the sub-steps' go to) */
	SUBSTEP_STATE_REFRESH_TICKS = 6,
};
#define SUBSTEP_POSITION_SCALE 4096.0f
/* (an OpenH1 client's prediction) a part of its velocity slower than this
(world units a tick) goes as none: slower than a step of the grid the host
sends positions on (1/SUBSTEP_POSITION_SCALE) in a minute, which the host's
copy cannot tell from rest. A biped standing still keeps a velocity its
physics takes a part of each tick and never brings to nothing (1e-26 one
tick, -0.75 of that the next), which made every prediction a change: none
went held (distributed_input_held) */
#define PREDICTION_REST_SPEED 1e-7f
/* a client's copy of another player is moved by the same physics and the
same forwarded controls as the host's, and corrected against each tick's
state (distributed_correct_remote_unit), so the states of the sub-steps
between tell it nothing while its copy is right. They go to a client only
for a player it asked for (_distributed_message_substep_state_requests,
distributed_client_send_substep_requests): where a tick's state, or a
sub-step's, moved its copy further than REMOTE_CORRECTION_TOLERANCE, or a
forwarded input of the player was missed (its tick not the one after the
last run). The host sends them for SUBSTEP_REQUEST_TICKS of its ticks from
the ask (at most SUBSTEP_REQUEST_MAXIMUM_TICKS), and the client asks again
while the copy keeps going wrong, at most once in SUBSTEP_REQUEST_RENEW_TICKS
a player; a lost ask is made again at the next correction past the
tolerance. debug.network_forms_before sends them every sub-step
as before */
enum
{
	SUBSTEP_REQUEST_TICKS = 15,
	SUBSTEP_REQUEST_RENEW_TICKS = 5,
	SUBSTEP_REQUEST_MAXIMUM_TICKS = 30,
};
struct distributed_substep_request
{
	byte player_index;
	byte ticks;
};

typedef char distributed_substep_request_size_assert[sizeof(struct distributed_substep_request) == 2 ? 1 : -1];
/* a sub-step's state's first byte: the full state follows (a unit state's
bytes, distributed_unit_state_write), or its difference: the player, the
host's ticks since the tick's state (its message's), and (predicted) the
client's tick's difference from the state's, in a byte; the position's in
three 16-bit parts; the velocity's and the facing's in three bytes each,
or (full) as in a unit state, and the up, when not the tick state's, as in
a unit state */
enum
{
	_substep_state_difference_bit = 0,
	_substep_state_predicted_bit,
	_substep_state_velocity_full_bit,
	_substep_state_forward_full_bit,
	_substep_state_up_bit,
};

/* an OpenH1 game's tick states to its OpenH1 clients
(_distributed_message_unit_state_differences): each as its difference from
a state of the player the client said it took (distributed_unit_difference_write),
or whole. The host's states as sent are on a grid of 1/4096 of a world unit
(an 8192th off at most), so that a difference and the whole state come to
the same, whatever the state it is a difference from. The ticks of states
each machine keeps of each player (a power of two), and the ticks the host
remembers sending each client each player */
enum
{
	UNIT_BASE_TICKS = 32,
	UNIT_SENT_TICKS = 4,
	/* (a client's input's word on them: the host's ticks since the latest
	it took, or this, none: send them whole) */
	UNIT_STATES_WHOLE = 255,
};
/* a difference's first byte (a unit_difference_form): the whole state
follows (a unit state's bytes, distributed_unit_state_write), or the player,
the host's ticks since the state it is a difference from, and the parts that
differ (16 bits, as below), each as the state has it but the position (its
difference on the grid, 16 bits a part), and the velocity, facing and
client's tick, each its difference in a byte a part where it fits
("small"), else whole; and (a deck) after them the deck part, where it
differs from the state's it is a difference of: a byte, 1 when the state
has one (a rider in a vehicle's window, vehicle_riding.c) and its bytes
follow (distributed_deck_put), 0 when it has none (from protocol 31) */
enum unit_difference_form
{
	_unit_difference_form_whole = 0,
	_unit_difference_form_difference,
	_unit_difference_form_deck,
};
enum
{
	_unit_difference_flags_bit = 0,
	_unit_difference_killer_bit,
	_unit_difference_unit_bit,
	_unit_difference_riding_bit,
	_unit_difference_position_bit,
	_unit_difference_velocity_small_bit,
	_unit_difference_velocity_bit,
	_unit_difference_forward_small_bit,
	_unit_difference_forward_bit,
	_unit_difference_up_bit,
	_unit_difference_predicted_small_bit,
	_unit_difference_predicted_bit,
	_unit_difference_vitality_bit,
	_unit_difference_damage_bit,
	_unit_difference_powerups_bit,
	_unit_difference_camouflage_bit,
};
/* a packed difference (unless debug.network_forms_before, which sends the
forms above): its first byte its high bit, the deck bit (the deck part
follows, as a deck form's) and the host's ticks since the state it is a
difference from (5 bits: UNIT_BASE_TICKS); the player's byte; then in bits
(network_bits.h) the parts that differ, the first 8 and (more) the next 8,
and each part that differs, in this order: the flags, the killer, the unit,
the riding (as the state has them), the position (its grid's steps less
where the state's velocity takes the one it is from in its ticks, a width
for the three), the velocity (its parts' differences, a width for the
three), the facing (a unit vector, network_bits_put_unit_vector, its parts'
differences), the up (as the state has it), the client's tick (its
difference from the one it is from, moved on by the ticks between where
both are predicted), the vitality and the damage (their differences, a
width for each), the powerups and the camouflage (as the state has them).
Every part is the state's exactly, as a difference of the forms above */
enum
{
	UNIT_PACKED_FORM_BIT = 7,
	UNIT_PACKED_DECK_BIT = 6,
	UNIT_PACKED_AGE_MASK = 0x1F,
	/* the fewest bytes of a tick state's entry: a packed difference's form,
	player and parts with no part (distributed_unit_packed_read), as a dead
	player's or one standing still is; a whole state's entry has a byte more */
	UNIT_DIFFERENCE_MINIMUM_SIZE = 3,
};
enum
{
	_unit_packed_position_bit = 0,
	_unit_packed_velocity_bit,
	_unit_packed_forward_bit,
	_unit_packed_predicted_bit,
	_unit_packed_vitality_bit,
	_unit_packed_damage_bit,
	_unit_packed_flags_bit,
	_unit_packed_more_bit,
	_unit_packed_killer_bit,
	_unit_packed_unit_bit,
	_unit_packed_riding_bit,
	_unit_packed_up_bit,
	_unit_packed_powerups_bit,
	_unit_packed_camouflage_bit,
};
/* (the grid's steps a velocity's step moves a state in a tick) */
#define UNIT_PACKED_VELOCITY_STEPS ((long)(SUBSTEP_POSITION_SCALE / DISTRIBUTED_VELOCITY_SCALE))
typedef char unit_packed_age_assert[UNIT_BASE_TICKS - 1 <= UNIT_PACKED_AGE_MASK ? 1 : -1];

/* a client's player's input at one of its ticks, with the buttons of the
ticks before it */
struct distributed_player_input
{
	byte player_index;
	/* co-op: the structure BSP the client has loaded */
	byte structure_bsp_index;
	/* co-op: the player chose to play without friendly fire */
	byte coop_no_friendly_fire;
	byte pad;
	/* the client's tick */
	long tick;
	/* the latest host tick the client has had a message of (the host
	measures the round trip by it) */
	long host_time;
	struct player_action action;
	unsigned short control_flags[DISTRIBUTED_INPUT_HISTORY];
};

typedef char distributed_player_input_size_assert[
	sizeof(struct distributed_player_input) == 12 + 0x20 + 2 * DISTRIBUTED_INPUT_HISTORY ? 1 : -1];
typedef char distributed_player_input_action_offset_assert[
	offsetof(struct distributed_player_input, action) == 12 ? 1 : -1];

/* an OpenH1 client's input, or prediction, of a tick the same as the last it
sent whole (_distributed_message_player_inputs_held, _prediction_held): the
player, the tick and host_time and pad as an input's (a prediction's unused),
and the checksum of the input or prediction it repeats (distributed_input_checksum,
distributed_prediction_checksum). The host takes it as that whole one again,
of this tick, where it has it (its checksum the same); the round trip and
the clock by it either way. A change goes whole INPUT_HELD_REPEATS ticks
running, and the whole again INPUT_HELD_REFRESH_TICKS after the last
(distributed_input_held) */
struct distributed_player_held
{
	byte player_index;
	byte pad;
	word unused;
	long tick;
	long host_time;
	unsigned long checksum;
};

typedef char distributed_player_held_size_assert[sizeof(struct distributed_player_held) == 16 ? 1 : -1];

enum
{
	INPUT_HELD_REPEATS = 3,
	INPUT_HELD_REFRESH_TICKS = 6,
};

/* (a client) what it last sent whole of an input or a prediction of one of
its players: the checksum, how many ticks running, and when it last went */
struct distributed_held_sent
{
	boolean valid;
	short repeats;
	unsigned long checksum;
	long whole_time;
};

/* a player's input as the host ran it, as this machine has it: the host's
update (the same for every player of a tick) goes once a message, and on
the wire the ticks' buttons before the latest only where they differ from
the tick after (distributed_relayed_action_write) */
struct distributed_relayed_action
{
	byte player_index;
	signed char desired_weapon_index;
	signed char desired_grenade_index;
	signed char desired_zoom_level;
	unsigned short control_flags[DISTRIBUTED_INPUT_HISTORY];
	/* of a turn */
	short yaw;
	short pitch;
	/* of 127, and 255 */
	signed char throttle_i;
	signed char throttle_j;
	byte primary_trigger;
};

/* a relayed action's parts on the wire: which of the ticks' buttons before
the latest it has (bit h - 1 for tick h), the others those of the tick
after */
typedef char distributed_relayed_action_parts_assert[DISTRIBUTED_INPUT_HISTORY - 1 <= 8 ? 1 : -1];

enum
{
	/* a client's prediction's bytes on the wire: a unit state's
	(network_legacy.h) with, in an OpenH1 game, its velocity at full
	precision (_distributed_unit_part_fine_velocity_bit), and a relayed
	action's (past the update each message has first) */
	DISTRIBUTED_PREDICTION_MAXIMUM_SIZE = DISTRIBUTED_UNIT_STATE_MAXIMUM_SIZE + 12,
	DISTRIBUTED_RELAYED_ACTION_MINIMUM_SIZE = 14,
	DISTRIBUTED_RELAYED_ACTION_MAXIMUM_SIZE = 14 + 2 * (DISTRIBUTED_INPUT_HISTORY - 1),
	/* ... and a forwarded input's: a relayed action, its client's tick and
	its sub-steps (network_substeps_forward_write) */
	DISTRIBUTED_FORWARDED_INPUT_MINIMUM_SIZE = DISTRIBUTED_RELAYED_ACTION_MINIMUM_SIZE + 4 + 1,
	DISTRIBUTED_FORWARDED_INPUT_MAXIMUM_SIZE = DISTRIBUTED_RELAYED_ACTION_MAXIMUM_SIZE + 4 +
		NETWORK_SUBSTEPS_FORWARD_MAXIMUM_SIZE,
	/* the host's ticks after it forwarded a player's input to a client that
	its tick relays the client none of the same tick or before (the forward
	was it; past them, a client gone silent, the tick's relays go again) */
	FORWARDED_INPUT_RELAY_TICKS = 2,
	/* ... and sends what came on no sooner than this after it last did
	(milliseconds: a host drawing hundreds of frames a second sent a datagram
	to each client nearly every frame, as it read them once a frame); a host
	that reads its datagrams as they come (network_distributed_server_receive:
	a dedicated server, a host's wait for its step or for the display), this,
	and with its step's datagram only what it reads within this of it */
	FORWARDED_INPUT_INTERVAL_MILLISECONDS = 8,
	FORWARDED_INPUT_SERVER_INTERVAL_MILLISECONDS = 2,
	/* (an OpenH1 client's) a player's relayed input goes on a change only
	(distributed_relayed_action_due): a change at once and again on the
	player's next tick of its plan, so one lost datagram heals within the
	plan's period (6 ticks at most); and the same unchanged once this long
	after it last went, for a change whose both sends were lost. A second:
	two losses in a row are rare, the player's unit states (each period)
	keep correcting where the player is meanwhile, and the inventories'
	and statistics' refresh heal as slowly */
	RELAYED_ACTION_REFRESH_TICKS = TICKS_PER_SECOND,
};

struct distributed_pickup
{
	byte player_index;
	byte kind;
	short count;
	long definition_index;
};

typedef char distributed_pickup_size_assert[sizeof(struct distributed_pickup) == 8 ? 1 : -1];

struct distributed_player_statistics
{
	short player_index;
	short pad;
	struct game_statistics statistics;
};

typedef char distributed_player_statistics_size_assert[
	sizeof(struct distributed_player_statistics) == 4 + sizeof(struct game_statistics) ? 1 : -1];

struct distributed_statistics_message
{
	struct distributed_message_header header;
	struct distributed_player_statistics players[MAXIMUM_STATISTICS_PER_MESSAGE];
};

/* a player's ping, in milliseconds (UNKNOWN_PING: not known) */
struct distributed_player_ping
{
	byte player_index;
	byte pad;
	word milliseconds;
};

typedef char distributed_player_ping_size_assert[sizeof(struct distributed_player_ping) == 4 ? 1 : -1];

struct distributed_pings_message
{
	struct distributed_message_header header;
	struct distributed_player_ping players[MAXIMUM_PINGS_PER_MESSAGE];
};

/* a batch's datagram: its header, then each message's size and its bytes
past its message header. A compact one's (an OpenH1 machine's to an OpenH1
machine: distributed_batch_compact, _distributed_message_compact_batch):
its message header and kind, the low byte of its world (checkpoint epoch)
and the low 16 bits of its tick (game_time, the first message's), which the
receiver has whole within its window of the sender's clock
(distributed_compact_batch_handle); then each message's length past its
header, doubled and one more for a message of the tick after the batch's,
in a byte (below 128) or two (the first's top bit set: its low 7 bits, then
the rest), its kind, its count and its entries. A message of another world,
or of a tick other than the batch's or the next, goes in a datagram of its
own (the batch sent first) */
struct distributed_batch
{
	word size;
	boolean compact;
	long game_time;
	unsigned long checkpoint_epoch;
	byte data[DATAGRAM_MAXIMUM_SIZE];
};

/* what each message in a batch takes besides its entries: its size, and
its header but for its message header */
#define BATCH_MESSAGE_OVERHEAD \
	((word)(sizeof(word) + sizeof(struct distributed_message_header) - sizeof(message_header)))
/* ... and in a compact batch (at most), and the compact batch's header */
#define COMPACT_BATCH_MESSAGE_OVERHEAD ((word)(2 + 2 * sizeof(byte)))
#define COMPACT_BATCH_HEADER_SIZE ((word)(sizeof(message_header) + 4))
/* a datagram's IPv4 and UDP headers, which a client's byte budget counts
(distributed_budget_tick) */
#define DATAGRAM_IP_UDP_BYTES 28

/* messages of entries of a size of their own, to one machine (or the host),
each as long as the batch has room for (distributed_packer_add): nothing
else goes into that batch while it packs */
struct distributed_packer
{
	short sender;
	byte type;
	short count;
	/* the bytes every message has first (the relayed actions' update), and
	the bytes past the header so far, of room */
	word prefix_size;
	word size;
	word room;
	struct
	{
		struct distributed_message_header header;
		byte data[DATAGRAM_MAXIMUM_SIZE];
	} message;
};

/* ---------- globals */

static long distributed_last_sent_time = NONE;

/* the tick's steps, timed in the profiling build */
PROFILE_SECTION(distributed_tick_apply_predictions_section, "network_distributed_tick.apply_predictions")
PROFILE_SECTION(distributed_tick_demo_netcode_section, "network_distributed_tick.demo_netcode")
PROFILE_SECTION(distributed_tick_apply_vehicle_predictions_section, "network_distributed_tick.apply_vehicle_predictions")
PROFILE_SECTION(distributed_tick_objects_host_tick_section, "network_distributed_tick.objects_host_tick")
PROFILE_SECTION(distributed_tick_plan_players_section, "network_distributed_tick.plan_players")
PROFILE_SECTION(distributed_tick_damage_host_tick_section, "network_distributed_tick.damage_host_tick")
PROFILE_SECTION(distributed_tick_send_statistics_section, "network_distributed_tick.send_statistics")
PROFILE_SECTION(distributed_tick_send_pings_section, "network_distributed_tick.send_pings")
PROFILE_SECTION(distributed_tick_send_structure_bsp_section, "network_distributed_tick.send_structure_bsp")
PROFILE_SECTION(distributed_tick_send_players_section, "network_distributed_tick.send_players")
PROFILE_SECTION(distributed_tick_actors_host_tick_section, "network_distributed_tick.actors_host_tick")
PROFILE_SECTION(distributed_tick_coop_host_tick_section, "network_distributed_tick.coop_host_tick")
PROFILE_SECTION(distributed_tick_send_pickups_section, "network_distributed_tick.send_pickups")
PROFILE_SECTION(distributed_tick_send_game_state_section, "network_distributed_tick.send_game_state")
PROFILE_SECTION(distributed_tick_note_own_positions_section, "network_distributed_tick.note_own_positions")
PROFILE_SECTION(distributed_tick_send_inputs_section, "network_distributed_tick.send_inputs")
PROFILE_SECTION(distributed_tick_send_predictions_section, "network_distributed_tick.send_predictions")
PROFILE_SECTION(distributed_tick_objects_client_tick_section, "network_distributed_tick.objects_client_tick")
PROFILE_SECTION(distributed_tick_damage_client_tick_section, "network_distributed_tick.damage_client_tick")
PROFILE_SECTION(distributed_tick_coop_client_tick_section, "network_distributed_tick.coop_client_tick")
PROFILE_SECTION(distributed_tick_batches_flush_section, "network_distributed_tick.batches_flush")

/* how each player last died, by absolute index: the host's own, which it
sends its clients, and a client's copy of the host's */
static struct distributed_death
{
	boolean valid;
	/* the killer's absolute index, or NONE */
	short killing_player_index;
	boolean friendly_fire;
	boolean killed_by_vehicle;
	/* a client: when the host's states first said the player's living unit
	here was dead (NONE: not), to wait for the killing blow
	(DEATH_BLOW_WAIT_TICKS) */
	long dead_since;
} distributed_deaths[MAXIMUM_TRACKED_PLAYERS];
/* the host: a kill this tick, whose statistics the clients should have
with it */
static boolean distributed_statistics_due;
/* the host: what players on other machines picked up this tick */
static struct distributed_pickup distributed_pickups[MAXIMUM_PICKUPS_PER_TICK];
static short distributed_pickup_count;
/* a client: the ticks each of its own players has ridden other than as
the host has it */
static short distributed_seat_disagreements[MAXIMUM_TRACKED_PLAYERS];

/* the host: each client's player's latest prediction, taken at the next
tick, and the client's tick of the one taken last and when */
static struct
{
	boolean valid;
	long time;
	struct distributed_unit_state state;
	long taken_time;
	long taken_host_time;
} distributed_predictions[MAXIMUM_TRACKED_PLAYERS];
/* ... the latest heard, which a tick takes as it begins (network_distributed_tick_begun), as it
takes the input heard: at 60 and 120 a tick's sub-steps may be spread over several frames, and a
prediction heard between them is the next tick's, as its input is (at 30, where a tick runs in
one frame, a prediction heard is always the next tick's) */
static struct
{
	boolean valid;
	long time;
	struct distributed_unit_state state;
} distributed_predictions_heard[MAXIMUM_TRACKED_PLAYERS];
/* ... and (distributed_prediction_at_tick_start) the one heard before it,
not yet taken: a tick that begins after a prediction came but before the
input of the client's tick after it takes this one, of the input it has */
static struct
{
	boolean valid;
	long time;
	struct distributed_unit_state state;
} distributed_predictions_earlier[MAXIMUM_TRACKED_PLAYERS];
/* ... and (distributed_prediction_at_tick_start) the client's tick after the
latest prediction it took as a tick began: the input that tick runs, at
least (distributed_host_run_time) */
static long distributed_host_run_times[MAXIMUM_TRACKED_PLAYERS];
/* ... the client's tick its tick before ran (distributed_host_run_time),
whether that tick held (_distributed_take_hold), this tick's take, and that
of the tick before, whose move this tick's drift sample measures; and (the
tests' reports) the ticks of each take, and the drift samples after each */
static struct
{
	long last_run[MAXIMUM_TRACKED_PLAYERS];
	boolean held[MAXIMUM_TRACKED_PLAYERS];
	short take[MAXIMUM_TRACKED_PLAYERS];
	short sampled_take[MAXIMUM_TRACKED_PLAYERS];
	long ticks[NUMBER_OF_DISTRIBUTED_TAKES];
	long samples[NUMBER_OF_DISTRIBUTED_TAKES];
	long apart[NUMBER_OF_DISTRIBUTED_TAKES];
} distributed_host_takes;
/* the host: the anchor, where it took each client's player to be (one
taken, a newer once a second: the next may be no further from it than the
player moves in the client's ticks since), at which of the client's ticks
and its own; and when it last took one, and where that left its unit */
static struct distributed_accepted_state
{
	boolean valid;
	long unit_index;
	long time;
	long host_time;
	real_point3d position;
	long taken_host_time;
	real_point3d taken_host_position;
	long vehicle_index;
	real_point3d place;
	real_point3d taken_host_place;
	boolean transition_sampled;
	boolean transition_client_spent;
	long transition_unit_index;
	long transition_until;
	short transition_host_ticks;
	short transition_client_ticks;
	long transition_host_vehicle;
	long transition_client_vehicle;
	long transition_leash_time;
	long transition_board_vehicle;
	long transition_board_until;
	long taken_air_unit_index;
	long taken_air_vehicle;
} distributed_accepted[MAXIMUM_TRACKED_PLAYERS];
/* fixed before either pass, since taking a word clears its valid bit */
static boolean distributed_rider_pass[MAXIMUM_TRACKED_PLAYERS];
/* ... what its own ticks did to its copy of each client's player's unit on
foot, beyond the client's word it took (an explosion's throw, a jump): how
fast they sent it, and how fast up, the most of this span of
PREDICTION_SPEED_TICKS and of the one before; the unit (NONE: none on
foot), the velocity it took (what its next tick started from) and whether
the unit was on the ground then; where it last had the unit on the ground
(or where it started: a new life, a ride's end, a teleporter) and the
highest it has had it since; and those speeds kept through a flight begun
while it had them (a throw's flight outlasting the span) */
static struct distributed_host_speed
{
	long time;
	real speeds[2];
	real rises[2];
	real flight_speed;
	real flight_rise;
	long unit_index;
	real_vector3d velocity;
	real_vector3d frame_velocity;
	boolean window;
	long vehicle_index;
	boolean grounded;
	real ground_height;
	real ground_frame_k;
	real ground_place_height;
	real top_height;
	/* the last tick it had the unit on the ground (or where it started) */
	long ground_time;
} distributed_host_speeds[MAXIMUM_TRACKED_PLAYERS];
/* a client: where each of its own players' units was at its last ticks,
and how long the host takes to have them (ticks) */
static struct distributed_own_position
{
	long time;
	long unit_index;
	real_point3d position;
	/* local history only: NONE after jumping or walking off the platform */
	long elevator_index;
	boolean deck_present;
	struct vehicle_riding_deck deck;
	long window;
	long air_episode;
	boolean air_baseline_valid;
} distributed_own_positions[MAXIMUM_LOCAL_PLAYERS][OWN_POSITION_TICKS];
static long distributed_own_windows[MAXIMUM_LOCAL_PLAYERS];
static long distributed_own_air_episodes[MAXIMUM_LOCAL_PLAYERS];
static real distributed_own_round_trip;
/* a client of an OpenH1 game of several sub-steps a tick: where its copy of
each other client's player was as each of its ticks ended, by their
client's tick whose input (forwarded) that tick ran, and how fast it went
(distributed_correct_remote_unit) */
static struct distributed_remote_position
{
	long key;
	long unit_index;
	real_point3d position;
	real_vector3d velocity;
} distributed_remote_positions[MAXIMUM_TRACKED_PLAYERS][REMOTE_POSITION_TICKS];
/* ... and as each sub-step of those ticks but the last ended (the last's is
the tick's), by the same key: the host's states of its sub-steps name them
(_distributed_message_substep_states) */
static struct distributed_remote_position
	distributed_remote_substep_positions[MAXIMUM_TRACKED_PLAYERS][REMOTE_POSITION_TICKS][MAXIMUM_SIM_SUBSTEPS - 1];
/* a client: the host's latest state of each player of one of its sub-steps
taken, by the host's tick (its message's) and the sub-step; a tick's state
no later than it leaves where the player is to it */
static struct
{
	long time;
	short substep_index;
} distributed_substep_states_taken[MAXIMUM_TRACKED_PLAYERS];
/* a tick's state of a player on foot, as a sub-step's state is written
against it (distributed_substep_state_write): the host's last sent each
client of each player, and a client's last SUBSTEP_BASE_TICKS taken of the
host's, by the host's tick (its message's: NONE for none) */
struct distributed_substep_base
{
	long time;
	long unit_index;
	real_point3d position;
	struct distributed_vector velocity;
	struct distributed_vector forward;
	struct distributed_vector up;
	short predicted_time;
	byte flags;
	byte pad;
};
static struct distributed_substep_base
	distributed_sent_substep_bases[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_TRACKED_PLAYERS];
/* the host: the state of a sub-step last sent each client of each player
(what its entry tells: distributed_substep_state_unchanged), and the tick
it went (NONE: none) */
struct distributed_substep_sent
{
	long time;
	long unit_index;
	real_point3d position;
	struct distributed_vector velocity;
	struct distributed_vector forward;
	struct distributed_vector up;
	real_vector3d fine_velocity;
	short predicted_time;
	boolean predicted;
	boolean fine;
};
static struct distributed_substep_sent
	distributed_substep_sents[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_TRACKED_PLAYERS];
static struct distributed_substep_base distributed_taken_substep_bases[MAXIMUM_TRACKED_PLAYERS][SUBSTEP_BASE_TICKS];
/* the host: the tick (its own) until which each client asked for the
states of each player at its sub-steps (NONE: none asked) */
static long distributed_substep_requested_until[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_TRACKED_PLAYERS];
/* a client: of each other player, the tick of their client's whose
forwarded input its last tick ran (network_substeps_forwarded_key, NONE:
none), whether its copy went wrong since the last ask, and when it last
asked (NONE: never) */
static struct
{
	long last_key;
	long asked_time;
	boolean wrong;
} distributed_substep_wants[MAXIMUM_TRACKED_PLAYERS];
/* the tests' figures (network_distributed_substep_request_statistics):
a client's asks sent, and copies found wrong by a correction or by a
missed input; the host's asks taken */
static struct
{
	long asked;
	long corrected;
	long missed;
	long taken;
} distributed_substep_request_counts;
static void distributed_substep_base_from_state(struct distributed_unit_state const *state, boolean predicted,
	long time, struct distributed_substep_base *base);
static word distributed_substep_state_read(byte const *buffer, byte const *end, long time,
	struct distributed_unit_state *state, boolean *known);
static boolean distributed_vector_difference(struct distributed_vector const *vector,
	struct distributed_vector const *from, signed char *difference);
/* the host: each player's state of each of its last UNIT_BASE_TICKS ticks,
on the grid (distributed_unit_state_snap), by its tick (NONE: none); the
ticks it last sent each client each player's state (NONE: none); and the
latest of its ticks whose states each client said it took (NONE: none, or
they are to go whole) */
static struct distributed_unit_state distributed_tick_states[MAXIMUM_TRACKED_PLAYERS][UNIT_BASE_TICKS];
static long distributed_tick_state_times[MAXIMUM_TRACKED_PLAYERS][UNIT_BASE_TICKS];
static long distributed_unit_sent_times[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_TRACKED_PLAYERS][UNIT_SENT_TICKS];
static long distributed_unit_acked_times[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
/* (the host) whether the client being sent its tick states
(distributed_tick_states_begin) takes them in the forms before packing
(debug.network_forms_before) */
static boolean distributed_tick_states_unpacked;
/* a client: the host's states of each player it took of the host's last
UNIT_BASE_TICKS ticks, as written to it, by the host's tick (NONE: none);
the host's latest tick it took states of; and whether a difference came
from a state it has not (lost: it asks for them whole) */
static struct distributed_unit_state distributed_unit_bases[MAXIMUM_TRACKED_PLAYERS][UNIT_BASE_TICKS];
static long distributed_unit_base_times[MAXIMUM_TRACKED_PLAYERS][UNIT_BASE_TICKS];
static long distributed_unit_taken_time;
static boolean distributed_unit_bases_missing;
static long distributed_unit_missing_time;
/* ... and, of each player whose difference it passed over, the host's tick
of the latest (NONE: none, or a state of them taken since): it asks on
until it has taken one of each (distributed_unit_players_missing) */
static long distributed_unit_missing_times[MAXIMUM_TRACKED_PLAYERS];
/* the host: the players each machine had when it last told the host that it
had loaded (a machine new at its index has none of the old one's state) */
static long distributed_machine_players[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_LOCAL_PLAYERS];
/* the host: what each player's unit was last sent as (a change goes to
every client at once) */
static struct
{
	byte flags;
	long unit_index;
	long vehicle_index;
	short seat_index;
} distributed_sent_units[MAXIMUM_TRACKED_PLAYERS];

/* the host: whether each client's players could see each player last tick
(one who comes into sight is sent at once) */
static boolean distributed_seen[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_TRACKED_PLAYERS];
/* the host: where each client's players were when last alive (a client
whose players are dead watches from there) */
static struct distributed_viewer
{
	boolean valid;
	short cluster_index;
	real_point3d position;
	real_vector3d aim;
} distributed_viewers[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_LOCAL_PLAYERS];
/* the host, this tick: every player's unit and input, what each client is
sent of each player (decided before the damage, which goes where the
players it hurt do), and the client each player is on (NONE for none: the
host's own) */
enum
{
	_distributed_send_state_bit = 0,
	_distributed_send_action_bit,
	/* the client's players can see the player (whether its state goes this
	tick or not): what hurts the player it is told of */
	_distributed_send_sees_bit,
};
static struct distributed_unit_state distributed_host_states[MAXIMUM_TRACKED_PLAYERS];
static struct distributed_relayed_action distributed_host_actions[MAXIMUM_TRACKED_PLAYERS];
static long distributed_host_update_number;
static byte distributed_sends[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_TRACKED_PLAYERS];
static long distributed_player_machines[MAXIMUM_TRACKED_PLAYERS];
/* the host of an OpenH1 game: a client's players' input sent on to its other
OpenH1 clients as it comes (_distributed_message_forwarded_inputs), not at
its next tick: each player's latest input heard this frame, of its client's
tick (pending: not yet sent on), and whether its buttons or choices changed
in the ticks it carries; how often the last tick's plan sends each player to
each client (0: none, or its own; forwarded at 1 and 2, the presses its
sub-steps ran at any: distributed_far_live); and the client's tick of
the latest of each player's input forwarded to each client, and the host's
tick then (the host's tick relays no input it has forwarded lately) */
static struct
{
	boolean pending;
	boolean valid;
	long tick;
	struct distributed_relayed_action action;
	boolean changed;
} distributed_forwards[MAXIMUM_TRACKED_PLAYERS];
static byte distributed_forward_periods[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_TRACKED_PLAYERS];
static long distributed_forwarded_ticks[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_TRACKED_PLAYERS];
static long distributed_forwarded_times[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_TRACKED_PLAYERS];
/* the host: each player's presses as its sub-steps ran them, as last sent
to each client its plan does not forward the player to (NETCODE.md,
"Presses to far clients") */
static struct live_control_far distributed_far_live[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_TRACKED_PLAYERS];
/* the host: whether each client can react to each player (in sight of its
players, or near them: distributed_reacts_at), as the last plan found or
since (distributed_forward_reacts): their presses go at once. One it cannot
react to, its latest press owed (far_owed), rides the tick's last
datagram, with the tick's own messages */
static boolean distributed_forward_immediate[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_TRACKED_PLAYERS];
static boolean distributed_far_owed[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_TRACKED_PLAYERS];
/* the host: each client's byte budget (network.client_budget, KB a second):
its balance, the bytes it may yet be sent (each tick adds its share of the
second, up to a quarter second's; each datagram sent it takes its bytes
and its IP and UDP headers'), and how many times over its period what it
cannot react to goes to it (distributed_budget_stretch) */
static long distributed_budget_balances[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
static short distributed_budget_stretches[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
/* the host: each player's input as last relayed to each OpenH1 client
(distributed_relayed_action_due): whether any was, what, when, whether it
is to go again on the player's next tick of the plan (a change's second
send), and whether the last plan forwarded the player to the client
instead (the client takes the relayed again when the forwards stop) */
static struct distributed_relayed_sent
{
	boolean valid;
	boolean repeat;
	boolean covered;
	long time;
	struct distributed_relayed_action action;
} distributed_relayed_sent[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_TRACKED_PLAYERS];
/* the host: each player's statistics as last sent (only a change is sent,
and once a second a few players' whatever they are, round them all), where
the refreshes of the OpenCE and of the OpenH1 machines have come to, and
each player's change yet to go again to the OpenH1 ones, and of which tick
(distributed_send_statistics) */
static unsigned long distributed_sent_statistics[MAXIMUM_TRACKED_PLAYERS];
static short distributed_statistics_cursor;
static short distributed_statistics_openh1_cursor;
static long distributed_statistics_repeat_times[MAXIMUM_TRACKED_PLAYERS];
/* the host: the game type's state as last sent (its checksum and its
leading postgame state), and when */
static unsigned long distributed_game_state_checksum;
static long distributed_game_state_postgame;
static long distributed_game_state_time;
/* the host: the game type's state as last sent every client, and each
client's: whether what it has is that (shared: it is sent its changes),
when it was last sent the whole state, and whether changes went since */
static byte distributed_game_state_sent[MAXIMUM_GAME_STATE_SIZE];
static long distributed_game_state_sent_size;
struct distributed_game_state_machine
{
	boolean shared;
	boolean changed_since_whole;
	long whole_time;
};
static struct distributed_game_state_machine distributed_game_state_machines[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
/* a client: the game type's state as the host last sent it (0 bytes: none,
and its changes are not taken until a whole state comes) */
static byte distributed_game_state_had[MAXIMUM_GAME_STATE_SIZE];
static long distributed_game_state_had_size;
/* a client: its players' inputs and predictions last sent whole
(distributed_input_held); the host: each client player's last had whole,
which one held repeats (its checksum the same) */
static struct distributed_held_sent distributed_inputs_held_sent[MAXIMUM_LOCAL_PLAYERS];
static struct distributed_held_sent distributed_predictions_held_sent[MAXIMUM_LOCAL_PLAYERS];
static struct
{
	boolean valid;
	unsigned long checksum;
	struct distributed_player_input input;
} distributed_held_inputs[MAXIMUM_TRACKED_PLAYERS];
static struct
{
	boolean valid;
	unsigned long checksum;
	word size;
	byte bytes[DISTRIBUTED_PREDICTION_MAXIMUM_SIZE];
} distributed_held_predictions[MAXIMUM_TRACKED_PLAYERS];

/* the latest tick of each kind of message had in a datagram from each sender
(a machine, or the host), NONE for none: the kinds whose every message is the
whole of what it tells (distributed_message_stale) */
static long distributed_received_times[MAXIMUM_SENDERS][NUMBER_OF_DISTRIBUTED_MESSAGES];
/* the host's kinds each of whose messages tells of some things only (an
inventory, an object, a player): the latest tick of each thing had, by its
key (the entry's first field, or the object it names), in a slot by the
key's low bits; a key other than the slot's is new (distributed_keyed_fresh) */
enum
{
	KEYED_FRESHNESS_SLOTS = 2048,
};
struct distributed_keyed_kind
{
	byte type;
	byte offset;
	byte size;
};
static struct distributed_keyed_kind const distributed_keyed_kinds[] =
{
	{ _distributed_message_inventories, 0, sizeof(long) },
	{ _distributed_message_object_states, 0, sizeof(long) },
	{ _distributed_message_player_statistics, 0, sizeof(short) },
	{ _distributed_message_pings, 0, sizeof(byte) },
	{ _distributed_message_coop_object_transforms, 4, sizeof(long) },
	{ _distributed_message_coop_object_looks, 4, sizeof(long) },
	{ _distributed_message_coop_device_states, 0, sizeof(short) },
};
static struct distributed_keyed_time
{
	long key;
	long time;
} distributed_keyed_times[NUMBEROF(distributed_keyed_kinds)][KEYED_FRESHNESS_SLOTS];
/* each sender's clock as this machine has it: the ticks from its own clock
(distributed_sender_clock). 0 (each machine's clock began at the host's, and
follows it) until a message over the sender's stream, which only it can send,
comes stamped further than DISTRIBUTED_TIME_WINDOW_TICKS from it, and moves
it there; a datagram, which anyone can send as from another machine, never
moves it, and further than that from it is dropped (one stamped far ahead
would have every newer one of the sender's taken for stale, and its clock
for fast: distributed_message_time_bounded) */
static long distributed_sender_offsets[MAXIMUM_SENDERS];
/* Outside saved game state. A restored handle may name a new life; packets
from the world before the restore must not act on it. Zero means that a
client is still waiting for the host's ordered boundary. */
static unsigned long distributed_checkpoint_epoch;
static unsigned long distributed_host_epoch;
static boolean distributed_checkpoint_synchronized;
/* the host: each client machine's clock, measured (CLIENT_CLOCK_WINDOW_MILLISECONDS):
its latest tick, and its tick and the host's time as the window began
(NONE: none begun); how many windows in a row it went fast, and whether
the last did; and whether, since they began, a message that came over its
stream was that far ahead too (a datagram's source address is all that
says which machine sent it, and anyone can send one as from another's: a
machine is banned only on its stream's word, distributed_note_client_clock) */
/* the host: each client machine's Discord user, as it told it, the text
kept only of what is allowed (p2p_discord_sanitize) */
static struct distributed_client_identity distributed_client_identities[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
/* a client: its Discord user as last sent this game, and whether it was */
static struct distributed_client_identity distributed_sent_identity;
/* the host: each client's build, as it told it, and whether it did; a
client: whether it sent its own this game */
static struct distributed_client_build distributed_client_builds[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
static boolean distributed_client_build_known[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
static boolean distributed_build_sent;
static boolean distributed_identity_sent;
static struct distributed_client_clock
{
	long latest_tick;
	long window_tick;
	unsigned long window_time;
	short fast_windows;
	boolean fast;
	boolean ahead_on_stream;
	/* (its datagrams' word logged, unverified, while they go on saying so) */
	boolean logged_unverified;
} distributed_client_clocks[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
/* the host: whether the message being handled came over its machine's
stream (network_distributed_handle_stream_message) */
static boolean distributed_handling_stream_message;
/* a client: the host's latest tick it has had a message of, and when that
message came (system_milliseconds) */
static long distributed_host_time = NONE;
static unsigned long distributed_host_time_received;
/* the host: each client's round trip, in ticks, and its jitter; the same
in milliseconds (the latency meter's); and when the client was last heard
from (system_milliseconds) */
static struct
{
	boolean valid;
	real average;
	real deviation;
	boolean milliseconds_valid;
	real milliseconds;
	unsigned long heard;
	/* (logged: silent since when it was heard, 0 for not silent) */
	unsigned long silent_since;
} distributed_round_trips[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
/* the latency meter: when each of this machine's last ticks was sent
(system_milliseconds), by tick; a round trip coming back naming one of
them is timed by it */
static struct
{
	long time;
	unsigned long milliseconds;
} distributed_tick_sent_times[TICK_SENT_TIMES];
/* ... a client: its own round trip in milliseconds, as the host has its
players and tells it back, and whether it is measured; and since when the
host has been silent (logged), 0 for not silent */
static boolean distributed_own_ping_valid;
static real distributed_own_ping_milliseconds;
static unsigned long distributed_host_silent_since;
/* ... what is shown (refreshed in the tick every PING_REFRESH_TICKS, so
the render reads it whole): each player's round trip as this machine times
it (the host: each client's, its own players' 0; a client: its own
players'), a client's own, and the host's slowest client's; NONE for none */
static long distributed_shown_pings[MAXIMUM_TRACKED_PLAYERS];
static long distributed_shown_own_ping = NONE;
static long distributed_shown_slowest_ping = NONE;
/* a client: each player's ping as the host last told it (UNKNOWN_PING: not
told) */
static word distributed_player_pings[MAXIMUM_TRACKED_PLAYERS];

/* the host: its clients' machines, found once a tick */
static struct
{
	boolean in_tick;
	boolean valid;
	short count;
	long indices[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
} distributed_machines;

/* the unreliable messages of this tick, a batch for each machine and one
for the host */
static struct distributed_batch distributed_batches[MAXIMUM_SENDERS];
/* (the largest messages, packed a machine at a time) */
static struct distributed_packer distributed_packer;
/* (the host) the batches holding what a tick's last sub-step sent on, for
the tick's flush that follows it at once (distributed_batches_flush; or, if
none came, the next frame's: network_distributed_frame_received) */
static boolean distributed_forward_held;

/* for the automated tests' reports (network_test.c) */
static struct
{
	long sent;
	long received;
	long corrections;
	/* (a client) of the other players' units: put where the host has them
	(as a whole), of those against its history of them
	(distributed_correct_remote_unit), and states of them within the
	tolerance of that history but not of where its copy is: pulled back
	before #287's stage 2c */
	long remote_corrections;
	long remote_history_corrections;
	long remote_history_kept;
} distributed_statistics;
/* ... and (a client) those by the kind of player (a bot, the host's own, a
client's its forwarded input drives, a client's the relayed input does),
with the copies found wrong by them */
enum
{
	_remote_kind_bot,
	_remote_kind_host,
	_remote_kind_forwarded,
	_remote_kind_relayed,
	NUMBER_OF_REMOTE_KINDS
};
static struct
{
	long corrections;
	long history_corrections;
	long history_kept;
	long wrong;
} distributed_remote_kinds[NUMBER_OF_REMOTE_KINDS];
/* ... and (the host) how far apart a client's player moved in a tick on the
client and on the host, where the host took the client's last prediction
the tick before, that was of the client's tick before, and the host's tick
ran the player with the client's input of that tick: both machines then
moved the player one tick with the same input from much the same place, so
builds that simulate alike move it alike to the last bit (but where the
player touched something the two have in different places), and a build
that moves a player otherwise moves it otherwise, every tick the player
moves (tools/net_compare.py). The move, not where it ends: the host's
copy is put only halfway to a prediction a little off, and would be as far
off the next for ticks after. Since network_distributed_divergence last
read them: how many such ticks, how many of them further apart than
DIVERGENCE_APART_DISTANCE, and the mean and the largest distance. */
static struct
{
	long samples;
	long apart;
	real total;
	real largest;
	/* the tick of the client's and of the host's last prediction taken */
	long taken_time[MAXIMUM_TRACKED_PLAYERS];
	long taken_host_time[MAXIMUM_TRACKED_PLAYERS];
	/* where that prediction had the player, and where it left the host's */
	real_point3d taken_position[MAXIMUM_TRACKED_PLAYERS];
	real_point3d taken_host_position[MAXIMUM_TRACKED_PLAYERS];
	/* the client's tick of the latest input the host has of each player,
	and of the one the host's tick ran it with: the latest as the tick began
	(network_distributed_tick_begun). At 60 and 120 a tick's sub-steps may be
	spread over several frames, between which a newer input may come, which
	the next tick takes */
	long input_heard_time[MAXIMUM_TRACKED_PLAYERS];
	long input_time[MAXIMUM_TRACKED_PLAYERS];
	/* ... where the host takes a client's player's input and prediction as
	its tick begins (distributed_prediction_at_tick_start): the client's tick
	of the input its last tick ran (NONE: none new, the input before it held),
	and of the input its tick before took */
	long ran_time[MAXIMUM_TRACKED_PLAYERS];
	long last_input_time[MAXIMUM_TRACKED_PLAYERS];
	/* ... and each player's ticks compared and apart (a mixed game's OpenCE
	and OpenH1 players told apart: network_standard.c) */
	long player_samples[MAXIMUM_TRACKED_PLAYERS];
	long player_apart[MAXIMUM_TRACKED_PLAYERS];
} distributed_divergence;

/* ---------- shared (network_distributed.h) */

/* the bytes of the datagrams sent to each machine (to the host, a client's
HOST_SENDER) since the tests last asked (network_distributed_batch_bytes) */
static long distributed_batch_bytes[MAXIMUM_SENDERS];
/* ... and how many datagrams (network_distributed_batch_datagrams) */
static long distributed_batch_datagrams[MAXIMUM_SENDERS];
/* ... and the bytes of each type of message to the clients
(network_distributed_type_bytes) */
static long distributed_type_bytes[256];

/* the bytes each type of message took in the datagrams to the clients
since the tests last asked, by type */
void network_distributed_type_bytes(
	long bytes[256])
{
	csmemcpy(bytes, distributed_type_bytes, sizeof(distributed_type_bytes));
	csmemset(distributed_type_bytes, 0, sizeof(distributed_type_bytes));
}

void network_distributed_batch_datagrams(
	long *to_host,
	long *to_clients)
{
	short sender;

	*to_host = distributed_batch_datagrams[HOST_SENDER];
	*to_clients = 0;
	for (sender = 0; sender < MAXIMUM_SENDERS; sender++)
	{
		if (sender != HOST_SENDER)
			*to_clients += distributed_batch_datagrams[sender];
		distributed_batch_datagrams[sender] = 0;
	}
}

void network_distributed_batch_bytes(
	long *to_host,
	long *to_clients,
	short *clients)
{
	short sender;

	*to_host = distributed_batch_bytes[HOST_SENDER];
	*to_clients = 0;
	*clients = 0;
	for (sender = 0; sender < MAXIMUM_SENDERS; sender++)
	{
		if (sender != HOST_SENDER && distributed_batch_bytes[sender])
		{
			*to_clients += distributed_batch_bytes[sender];
			(*clients)++;
		}
		distributed_batch_bytes[sender] = 0;
	}
	distributed_batch_bytes[HOST_SENDER] = 0;
}

void network_distributed_statistics(
	long *sent,
	long *received,
	long *corrections)
{
	*sent = distributed_statistics.sent;
	*received = distributed_statistics.received;
	*corrections = distributed_statistics.corrections;
}

void network_distributed_remote_statistics(
	long *corrections,
	long *history_corrections,
	long *history_kept)
{
	*corrections = distributed_statistics.remote_corrections;
	*history_corrections = distributed_statistics.remote_history_corrections;
	*history_kept = distributed_statistics.remote_history_kept;
}

void network_distributed_remote_kind_statistics(
	short kind,
	long *corrections,
	long *history_corrections,
	long *history_kept,
	long *wrong)
{
	if (kind < 0 || kind >= NUMBER_OF_REMOTE_KINDS)
		kind = 0;
	*corrections = distributed_remote_kinds[kind].corrections;
	*history_corrections = distributed_remote_kinds[kind].history_corrections;
	*history_kept = distributed_remote_kinds[kind].history_kept;
	*wrong = distributed_remote_kinds[kind].wrong;
}

void network_distributed_substep_request_statistics(
	long *asked,
	long *corrected,
	long *missed,
	long *taken)
{
	*asked = distributed_substep_request_counts.asked;
	*corrected = distributed_substep_request_counts.corrected;
	*missed = distributed_substep_request_counts.missed;
	*taken = distributed_substep_request_counts.taken;
}

void distributed_count_correction(
	void)
{
	distributed_statistics.corrections++;
}

void network_distributed_divergence(
	long *samples,
	long *apart,
	real *mean,
	real *largest)
{
	*samples = distributed_divergence.samples;
	*apart = distributed_divergence.apart;
	*mean = distributed_divergence.samples ? distributed_divergence.total / (real)distributed_divergence.samples : 0.0f;
	*largest = distributed_divergence.largest;
	distributed_divergence.samples = 0;
	distributed_divergence.apart = 0;
	distributed_divergence.total = 0.0f;
	distributed_divergence.largest = 0.0f;
}

void network_distributed_tick_begun(
	void)
{
	short player_index;

	/* (the host: each client's player's latest prediction heard, taken as
	the tick ends; a player whose prediction its tick takes as it begins,
	network_distributed_host_actions_given, not here) */
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		if (distributed_predictions_heard[player_index].valid &&
			!distributed_prediction_at_tick_start(player_index))
		{
			distributed_predictions[player_index].valid = TRUE;
			distributed_predictions[player_index].time = distributed_predictions_heard[player_index].time;
			distributed_predictions[player_index].state = distributed_predictions_heard[player_index].state;
			distributed_predictions_heard[player_index].valid = FALSE;
		}
	}
	/* (the tests' reports: the input each player's unit takes this tick) */
	csmemcpy(distributed_divergence.input_time, distributed_divergence.input_heard_time,
		sizeof(distributed_divergence.input_time));
	/* (the host: when its tick of each number began, which its OpenH1
	clients' inputs are timed against: network_clock.c) */
	network_clock_tick_begun();
	/* (debug.network_latency_trace: the tick, and the input each remote
	player's unit takes in it) */
	if (network_latency_trace_on)
	{
		boolean client = game_connection() == _game_connection_network_client;

		network_latency_trace_tick_begun(game_time_get(), client, distributed_host_time);
		for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
		{
			struct player_datum *player = distributed_player(player_index);
			long key = update_queues_distributed_input_key(player_index);

			if (player && player->local_player_index == NONE && key != NONE &&
				(!client || update_client_input_forwarded(player_index)))
			{
				network_latency_trace_applied('I', player_index, key, 0, game_time_get(), 0);
			}
		}
	}
}

boolean distributed_prediction_at_tick_start(
	short player_index)
{
	long machine_index;

	if (game_connection() != _game_connection_network_server || !network_substeps_active())
		return FALSE;
	machine_index = distributed_player_machine(player_index);
	return machine_index != NONE && network_standard_machine_is_openh1(machine_index);
}

boolean distributed_input_at_tick_start(
	void)
{
	return game_connection() == _game_connection_network_client && network_substeps_active();
}

static void distributed_apply_predictions(boolean at_tick_start, boolean riders);
static void distributed_note_rider_passes(void);
static void distributed_client_send_inputs(void);

long distributed_host_run_time(
	short player_index)
{
	long key;
	long time;

	if (player_index < 0 || player_index >= MAXIMUM_TRACKED_PLAYERS)
		return NONE;
	key = update_queues_distributed_input_key(player_index);
	time = distributed_host_run_times[player_index];
	if (!distributed_prediction_at_tick_start(player_index) || time == NONE)
		return key;
	/* (its prediction of the tick before the input heard: that input's own
	message follows it by a sub-step. The client's word, kept from
	overflowing: a time far from the input's is the game begun again) */
	return key == NONE || (time > key && time - key <= TICKS_PER_SECOND) ? time : key;
}

short distributed_host_take_choice(
	short player_index,
	long key,
	long time,
	boolean earlier_valid,
	long earlier_time)
{
	/* (the input of the latest's tick come, or none heard: the latest. The
	client's word kept from overflowing: a time far from the input's is its
	game begun again) */
	if (player_index < 0 || player_index >= MAXIMUM_TRACKED_PLAYERS || key == NONE ||
		!(time > key && time - key <= TICKS_PER_SECOND))
	{
		return _distributed_take_latest;
	}
	/* (the one before it, of the input heard; one older, the prediction of
	the input heard lost: the input runs from the host's own copy, which the
	one before it would put a tick behind it) */
	if (earlier_valid && earlier_time <= key && key - earlier_time <= TICKS_PER_SECOND)
		return earlier_time == key ? _distributed_take_earlier : _distributed_take_lost;
	/* (the input heard ran the tick before: the prediction comes before its
	tick's input, a phase that taking it would keep, running each tick the
	client's tick after the input heard. Held once, the next prediction
	finds this one not yet taken) */
	if (distributed_host_takes.last_run[player_index] == key && !distributed_host_takes.held[player_index])
		return _distributed_take_hold;
	return _distributed_take_late;
}

void network_distributed_take_statistics(
	long *ticks,
	long *samples,
	long *apart)
{
	csmemcpy(ticks, distributed_host_takes.ticks, sizeof(distributed_host_takes.ticks));
	csmemcpy(samples, distributed_host_takes.samples, sizeof(distributed_host_takes.samples));
	csmemcpy(apart, distributed_host_takes.apart, sizeof(distributed_host_takes.apart));
}

void network_distributed_host_actions_given(
	void)
{
	short player_index;

	if (game_connection() != _game_connection_network_server || !network_substeps_active())
		return;
	/* (riders after the vehicles they ride: distributed_rider_pass) */
	distributed_note_rider_passes();
	profile_scope(distributed_tick_apply_predictions_section, distributed_apply_predictions(TRUE, FALSE);)
	profile_scope(distributed_tick_apply_vehicle_predictions_section,
		network_objects_apply_vehicle_predictions(TRUE);)
	profile_scope(distributed_tick_apply_predictions_section, distributed_apply_predictions(TRUE, TRUE);)
	/* (the tests' reports: the input this tick runs, NONE where it holds the
	one its tick before ran) */
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		long key = distributed_host_run_time(player_index);

		distributed_divergence.ran_time[player_index] =
			key != NONE && key != distributed_divergence.last_input_time[player_index] ? key : NONE;
		distributed_divergence.last_input_time[player_index] = key;
		/* (what the next tick's take is decided from) */
		distributed_host_takes.last_run[player_index] = key;
		distributed_host_takes.held[player_index] =
			distributed_host_takes.take[player_index] == _distributed_take_hold;
	}
}

void network_distributed_client_substep_inputs(
	void)
{
	long next_time = game_time_get() + 1;

	if (!distributed_input_at_tick_start())
		return;
	profile_scope(distributed_tick_send_inputs_section, distributed_client_send_inputs();)
	/* (when it went: the host's word names the tick after for the input it
	ran, and the latency meter's round trip is timed from here) */
	distributed_tick_sent_times[next_time & (TICK_SENT_TIMES - 1)].time = next_time;
	distributed_tick_sent_times[next_time & (TICK_SENT_TIMES - 1)].milliseconds = system_milliseconds();
}

void network_distributed_player_divergence(
	short player_index,
	long *samples,
	long *apart)
{
	*samples = 0;
	*apart = 0;
	if (player_index < 0 || player_index >= MAXIMUM_TRACKED_PLAYERS)
		return;
	*samples = distributed_divergence.player_samples[player_index];
	*apart = distributed_divergence.player_apart[player_index];
	distributed_divergence.player_samples[player_index] = 0;
	distributed_divergence.player_apart[player_index] = 0;
}

boolean distributed_real_valid(
	real value)
{
	/* (NaN and the infinities less themselves are not 0) */
	return value - value == 0.0f;
}

boolean distributed_point_valid(
	real_point3d const *point,
	real bound)
{
	return fabsf(point->x) <= bound && fabsf(point->y) <= bound && fabsf(point->z) <= bound;
}

/* whether a tag index from the host really is a tag of that group */
boolean distributed_tag_of_group(
	long tag_index,
	unsigned long group_tag)
{
	struct tag_iterator iterator;
	long index;

	tag_iterator_new(&iterator, group_tag);
	while ((index = tag_iterator_next(&iterator)) != NONE)
	{
		if (index == tag_index)
			return TRUE;
	}

	return FALSE;
}

/* the graph's animation, if the graph tag and index are valid */
struct animation *distributed_graph_animation(
	long animation_graph_index,
	short animation_index)
{
	struct animation_graph *graph;

	if (!distributed_tag_of_group(animation_graph_index, ANIMATION_GRAPH_TAG))
		return NULL;
	graph = animation_graph_definition_get(animation_graph_index);
	if (animation_index < 0 || animation_index >= graph->animations.count)
		return NULL;

	return TAG_BLOCK_GET_ELEMENT(&graph->animations, animation_index, struct animation);
}

boolean distributed_object_index_valid(
	long object_index)
{
	return object_index != NONE && DATUM_INDEX_TO_IDENTIFIER(object_index) != 0;
}

boolean distributed_axes_make_valid(
	real_vector3d *forward,
	real_vector3d *up)
{
	real forward_length = (real)sqrt(forward->i * forward->i + forward->j * forward->j + forward->k * forward->k);
	real up_length = (real)sqrt(up->i * up->i + up->j * up->j + up->k * up->k);
	real dot;
	real length;

	if (!(forward_length > 0.5f && forward_length < 1.5f && up_length > 0.5f && up_length < 1.5f))
		return FALSE;
	forward->i /= forward_length;
	forward->j /= forward_length;
	forward->k /= forward_length;
	dot = (forward->i * up->i + forward->j * up->j + forward->k * up->k) / up_length;
	if (!(fabsf(dot) < 0.1f))
		return FALSE;
	/* (up square to forward) */
	up->i -= dot * up_length * forward->i;
	up->j -= dot * up_length * forward->j;
	up->k -= dot * up_length * forward->k;
	length = (real)sqrt(up->i * up->i + up->j * up->j + up->k * up->k);
	up->i /= length;
	up->j /= length;
	up->k /= length;
	return TRUE;
}

void distributed_vector_pack(
	real_vector3d const *vector,
	real scale,
	struct distributed_vector *result)
{
	real parts[3];
	short index;

	parts[0] = vector->i;
	parts[1] = vector->j;
	parts[2] = vector->k;
	for (index = 0; index < 3; index++)
	{
		real value = parts[index] * scale;

		value = value > 32767.0f ? 32767.0f : value < -32767.0f ? -32767.0f : value;
		parts[index] = (real)floor(value + 0.5f);
	}
	result->i = (short)parts[0];
	result->j = (short)parts[1];
	result->k = (short)parts[2];
}

void distributed_vector_unpack(
	struct distributed_vector const *vector,
	real scale,
	real_vector3d *result)
{
	result->i = (real)vector->i / scale;
	result->j = (real)vector->j / scale;
	result->k = (real)vector->k / scale;
}

void distributed_unit_vector_unpack(
	struct distributed_vector const *vector,
	real_vector3d *result)
{
	real length;

	distributed_vector_unpack(vector, DISTRIBUTED_UNIT_SCALE, result);
	length = (real)sqrt(result->i * result->i + result->j * result->j + result->k * result->k);
	if (length > 0.0f)
	{
		result->i /= length;
		result->j /= length;
		result->k /= length;
	}
}

word distributed_vitality_pack(
	real value)
{
	value *= VITALITY_SCALE;
	value = value > 65535.0f ? 65535.0f : value < 0.0f ? 0.0f : value;
	return (word)(long)floor(value + 0.5f);
}

real distributed_vitality_unpack(
	word value)
{
	return (real)value / VITALITY_SCALE;
}

short distributed_angle_pack(
	real angle)
{
	real turns = angle / (2.0f * _pi);

	turns -= (real)floor(turns);
	return (short)(word)((long)floor(turns * 65536.0f + 0.5f) & 0xFFFF);
}

real distributed_angle_unpack(
	short value,
	boolean signed_angle)
{
	real angle = (real)(word)value * (2.0f * _pi) / 65536.0f;

	if (signed_angle && angle >= _pi)
		angle -= 2.0f * _pi;
	return angle;
}

static void distributed_batch_flush(
	short sender)
{
	struct distributed_batch *batch = &distributed_batches[sender];
	struct distributed_message_header *header = (struct distributed_message_header *)batch->data;
	unsigned long long handed;

	if (!batch->size)
		return;
	if (batch->compact)
	{
		message_header word_header = 0;

		build_message_header(&word_header, batch->size, 2, 0);
		csmemcpy(batch->data, &word_header, sizeof(word_header));
		batch->data[sizeof(message_header)] = _distributed_message_compact_batch;
		batch->data[sizeof(message_header) + 1] = (byte)(batch->checkpoint_epoch & 0xFF);
		batch->data[sizeof(message_header) + 2] = (byte)(batch->game_time & 0xFF);
		batch->data[sizeof(message_header) + 3] = (byte)((batch->game_time >> 8) & 0xFF);
	}
	else
	{
		header->type = _distributed_message_batch;
		header->count = 0;
		header->game_time = game_time_get();
		header->checkpoint_epoch = distributed_checkpoint_epoch;
		header->header = 0;
		build_message_header(&header->header, batch->size, 2, 0);
	}
	/* (when it was handed to the socket, which on one computer has it at the
	other end before the send returns: debug.network_latency_trace) */
	handed = network_latency_trace_on ? network_latency_trace_clock() : 0;
	if (sender == HOST_SENDER)
		network_distributed_client_send(batch->data, batch->size);
	else
	{
		network_distributed_server_send_to_machine(sender, batch->data, batch->size);
		distributed_budget_balances[sender] -= batch->size + DATAGRAM_IP_UDP_BYTES;
	}
	NETWORK_LATENCY_TRACE(network_latency_trace_sent(sender == HOST_SENDER ? -1 : sender, handed));
	distributed_batch_bytes[sender] += batch->size;
	distributed_batch_datagrams[sender]++;
	batch->size = 0;
}

/* whether the machine's batches (or the host's, HOST_SENDER) are compact:
an OpenH1 machine's to an OpenH1 machine (the host's to an OpenH1 client,
a client's of an OpenH1 game to its host); never to an OpenCE machine, or
of a Legacy game */
static boolean distributed_batch_compact(
	short sender)
{
	struct distributed_batch const *batch = &distributed_batches[sender];

	if (batch->size)
		return batch->compact;
	return sender == HOST_SENDER ? network_standard_agreed_rate() != 0 :
		network_standard_machine_is_openh1(sender);
}

/* the bytes a message's entries (past its header) have in the machine's
batch now; when fewer than minimum, the batch is sent first, and they are
an empty batch's */
static word distributed_batch_room(
	short sender,
	word minimum)
{
	struct distributed_batch *batch = &distributed_batches[sender];
	boolean compact = distributed_batch_compact(sender);
	word empty = compact ? COMPACT_BATCH_HEADER_SIZE : (word)sizeof(struct distributed_message_header);
	word overhead = compact ? COMPACT_BATCH_MESSAGE_OVERHEAD : BATCH_MESSAGE_OVERHEAD;
	word used = batch->size ? batch->size : empty;

	if (used + overhead + minimum > DATAGRAM_MAXIMUM_SIZE)
	{
		distributed_batch_flush(sender);
		used = empty;
	}
	return (word)(DATAGRAM_MAXIMUM_SIZE - used - overhead);
}

/* a message's header and entries into the machine's batch, which has room
for them */
static void distributed_batch_append(
	short sender,
	struct distributed_message_header const *header,
	byte const *entries,
	word entries_size)
{
	struct distributed_batch *batch = &distributed_batches[sender];
	word length = (word)(sizeof(*header) - sizeof(message_header) + entries_size);

	if (distributed_batch_compact(sender))
	{
		word value;

		/* (of another world, or neither the batch's tick nor the next: the
		batch sent first, this the first of the next) */
		if (batch->size && (header->checkpoint_epoch != batch->checkpoint_epoch ||
			(unsigned long)(header->game_time - batch->game_time) > 1))
		{
			distributed_batch_flush(sender);
		}
		if (!batch->size)
		{
			batch->compact = TRUE;
			batch->game_time = header->game_time;
			batch->checkpoint_epoch = header->checkpoint_epoch;
			batch->size = COMPACT_BATCH_HEADER_SIZE;
		}
		value = (word)(entries_size << 1 | (header->game_time != batch->game_time ? 1 : 0));
		if (value < 0x80)
			batch->data[batch->size++] = (byte)value;
		else
		{
			batch->data[batch->size++] = (byte)(0x80 | (value & 0x7F));
			batch->data[batch->size++] = (byte)(value >> 7);
		}
		batch->data[batch->size++] = header->type;
		batch->data[batch->size++] = header->count;
		csmemcpy(batch->data + batch->size, entries, entries_size);
		batch->size += entries_size;
		return;
	}
	if (!batch->size)
	{
		batch->compact = FALSE;
		batch->size = sizeof(struct distributed_message_header);
	}
	csmemcpy(batch->data + batch->size, &length, sizeof(word));
	csmemcpy(batch->data + batch->size + sizeof(word), (byte const *)header + sizeof(message_header),
		sizeof(*header) - sizeof(message_header));
	csmemcpy(batch->data + batch->size + BATCH_MESSAGE_OVERHEAD, entries, entries_size);
	batch->size += (word)(BATCH_MESSAGE_OVERHEAD + entries_size);
	if (sender != HOST_SENDER)
		distributed_type_bytes[header->type] += BATCH_MESSAGE_OVERHEAD + entries_size;
}

/* where a message's bytes past its message header go: a machine's batch,
sent at the tick's end (or sooner, full). A message of entries of
entry_size bytes each is split where a batch is full, the rest going in
the next; one not to be split (entry_size 0) goes whole, and one larger
than a datagram, which is a mistake, is dropped. */
static void distributed_batch_add(
	short sender,
	void const *message,
	word size,
	word entry_size)
{
	struct distributed_message_header header;
	byte const *entries = (byte const *)message + sizeof(header);
	word entries_size;
	short count;

	if (size < sizeof(header))
		return;
	csmemcpy(&header, message, sizeof(header));
	/* (none of OpenH1's own messages to an OpenCE machine of a mixed game:
	network_standard.c) */
	if (sender != HOST_SENDER && !network_standard_message_goes_to(sender, header.type))
		return;
	entries_size = (word)(size - sizeof(header));
	count = header.count;
	if (!entry_size || !count || entries_size != count * entry_size)
	{
		if (distributed_batch_room(sender, entries_size) < entries_size)
		{
			error(_error_silent, "distributed message of type #%d is #%d bytes, too large for a datagram; dropped",
				header.type, size);
			return;
		}
		distributed_batch_append(sender, &header, entries, entries_size);
		return;
	}
	while (count > 0)
	{
		short fit = (short)MIN(count, distributed_batch_room(sender, entry_size) / entry_size);

		if (fit <= 0)
		{
			error(_error_silent,
				"distributed message of type #%d has entries of #%d bytes, too large for a datagram; dropped",
				header.type, entry_size);
			return;
		}
		header.count = (byte)fit;
		distributed_batch_append(sender, &header, entries, (word)(fit * entry_size));
		entries += fit * entry_size;
		count -= fit;
	}
}

/* (the machines' datagrams in a turn that starts one further each tick:
none always last) */
static void distributed_batches_flush(
	void)
{
	short first = (short)((unsigned long)game_time_get() % MAXIMUM_SENDERS);
	short step;

	for (step = 0; step < MAXIMUM_SENDERS; step++)
		distributed_batch_flush((short)((first + step) % MAXIMUM_SENDERS));
	distributed_forward_held = FALSE;
}

static boolean distributed_fill_header(
	void *message,
	byte type,
	short count,
	word size)
{
	struct distributed_message_header *header = (struct distributed_message_header *)message;

	/* Until the ordered snapshot finishes, surviving local replicas are
	still being replaced. They cannot supply new-world input or hit reports. */
	if (game_in_progress() && game_connection() == _game_connection_network_client &&
		!distributed_checkpoint_synchronized && type != _distributed_message_client_ready)
		return FALSE;
	header->type = type;
	header->count = (byte)count;
	header->game_time = game_time_get();
	header->checkpoint_epoch = distributed_checkpoint_epoch;
	header->header = 0;
	build_message_header(&header->header, size, 2, 0);
	distributed_statistics.sent++;
	return TRUE;
}

/* the size of each of a message's entries, when they are alike, else 0 */
static word distributed_entry_size(
	short count,
	word size)
{
	word entries_size = (word)(size - sizeof(struct distributed_message_header));

	if (count <= 0 || size <= sizeof(struct distributed_message_header) || entries_size % count)
		return 0;
	return (word)(entries_size / count);
}

void distributed_send(
	void *message,
	byte type,
	short count,
	word size,
	short destination)
{
	if (!distributed_fill_header(message, type, count, size))
		return;
	switch (destination)
	{
	case _distributed_to_clients:
	{
		long machine_indices[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
		short machine_count = distributed_client_machines(machine_indices, HALO_PORT_MAXIMUM_NETWORK_MACHINES);
		short index;

		for (index = 0; index < machine_count; index++)
			distributed_batch_add((short)machine_indices[index], message, size, distributed_entry_size(count, size));
		break;
	}
	case _distributed_to_clients_reliably: network_distributed_server_send_to_all_reliably(message, size); break;
	case _distributed_to_host:
		distributed_batch_add(HOST_SENDER, message, size, distributed_entry_size(count, size));
		break;
	case _distributed_to_host_reliably: network_distributed_client_send_reliably(message, size); break;
	}
}

void distributed_send_to_machine(
	long machine_index,
	void *message,
	byte type,
	short count,
	word size)
{
	if (machine_index < 0 || machine_index >= HALO_PORT_MAXIMUM_NETWORK_MACHINES)
		return;
	if (!distributed_fill_header(message, type, count, size))
		return;
	distributed_batch_add((short)machine_index, message, size, distributed_entry_size(count, size));
}

void distributed_send_to_machine_reliably(
	long machine_index,
	void *message,
	byte type,
	short count,
	word size)
{
	if (!network_standard_message_goes_to(machine_index, type))
		return;
	if (!distributed_fill_header(message, type, count, size))
		return;
	network_distributed_server_send_to_machine_reliably(machine_index, message, size);
}

void distributed_checkpoint_to_machine(long machine_index)
{
	struct distributed_message_header message;

	if (game_connection() != _game_connection_network_server ||
		machine_index < 0 || machine_index >= HALO_PORT_MAXIMUM_NETWORK_MACHINES)
		return;
	distributed_send_to_machine_reliably(machine_index, &message, _distributed_message_checkpoint, 0, sizeof(message));
}

boolean distributed_checkpoint_ready(void)
{
	return distributed_checkpoint_synchronized;
}

/* a packer's messages of the type, to the machine (or the host), each
beginning with the prefix */
static void distributed_packer_begin(
	struct distributed_packer *packer,
	short sender,
	byte type,
	void const *prefix,
	word prefix_size)
{
	packer->sender = sender;
	packer->type = type;
	packer->count = 0;
	packer->prefix_size = prefix_size;
	packer->size = prefix_size;
	packer->room = 0;
	if (prefix_size)
		csmemcpy(packer->message.data, prefix, prefix_size);
}

/* the message packed so far, into the batch */
static void distributed_packer_flush(
	struct distributed_packer *packer)
{
	word size = (word)(sizeof(packer->message.header) + packer->size);

	if (!packer->count)
		return;
	if (distributed_fill_header(&packer->message, packer->type, packer->count, size))
		distributed_batch_add(packer->sender, &packer->message, size, 0);
	packer->count = 0;
	packer->size = packer->prefix_size;
}

/* whether an entry of the size goes into the message packed so far (else
distributed_packer_add begins another with it) */
static boolean distributed_packer_joins(
	struct distributed_packer const *packer,
	word entry_size)
{
	return packer->count && packer->size + entry_size <= packer->room && packer->count < 255;
}

/* an entry into the message, which goes into the batch first when the
entry would not fit it (and a batch full goes first then) */
static void distributed_packer_add(
	struct distributed_packer *packer,
	void const *entry,
	word entry_size)
{
	if (packer->count && (packer->size + entry_size > packer->room || packer->count >= 255))
		distributed_packer_flush(packer);
	if (!packer->count)
		packer->room = MIN(distributed_batch_room(packer->sender, (word)(packer->prefix_size + entry_size)),
			(word)sizeof(packer->message.data));
	if (packer->size + entry_size > packer->room)
		return;
	csmemcpy(packer->message.data + packer->size, entry, entry_size);
	packer->size += entry_size;
	packer->count++;
}

/* the bytes of what a message says, in order: written, and read no further
than its end (FALSE past it) */
static byte *distributed_put(
	byte *cursor,
	void const *data,
	short size)
{
	csmemcpy(cursor, data, size);
	return cursor + size;
}

static boolean distributed_take(
	byte const **cursor,
	byte const *end,
	void *data,
	short size)
{
	if (end - *cursor < size)
		return FALSE;
	csmemcpy(data, *cursor, size);
	*cursor += size;
	return TRUE;
}

struct player_datum *distributed_player(
	short player_index)
{
	struct player_datum *player;

	if (player_index < 0 || player_index >= player_data->maximum_count)
		return NULL;
	player = (struct player_datum *)((byte *)player_data->data + player_index * player_data->size);
	return player->identifier ? player : NULL;
}

byte distributed_player_to_byte(
	long player_index)
{
	return player_index != NONE ? (byte)DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index) : NO_PLAYER;
}

long distributed_player_from_byte(
	byte player_index)
{
	struct player_datum *player = player_index != NO_PLAYER ? distributed_player(player_index) : NULL;

	return player ? DATUM_INDEX_NEW(player_index, player->identifier) : NONE;
}

boolean distributed_player_is_local(
	long player_index)
{
	struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;

	return player && player->local_player_index != NONE;
}

long distributed_living_unit(
	struct player_datum const *player)
{
	if (!player || player->unit_index == NONE || !object_try_and_get(player->unit_index) ||
		TEST_FLAG(object_get(player->unit_index)->object.damage_flags, _object_dead_bit))
	{
		return NONE;
	}
	return player->unit_index;
}

boolean distributed_machine_has_player(
	long machine_index,
	short player_index)
{
	long *player_list = machine_get_player_list(machine_index);
	short local_player_index;

	for (local_player_index = 0; local_player_index < MAXIMUM_LOCAL_PLAYERS; local_player_index++)
	{
		if (player_list[local_player_index] != NONE &&
			DATUM_INDEX_TO_ABSOLUTE_INDEX(player_list[local_player_index]) == player_index)
		{
			return TRUE;
		}
	}
	return FALSE;
}

/* whether the machine's players are this machine's (the host's own machine
is in the game as its clients are) */
static boolean distributed_machine_is_local(
	long machine_index)
{
	long *player_list = machine_get_player_list(machine_index);
	short local_player_index;

	for (local_player_index = 0; local_player_index < MAXIMUM_LOCAL_PLAYERS; local_player_index++)
	{
		struct player_datum *player = player_list[local_player_index] != NONE ?
			player_try_and_get(player_list[local_player_index]) : NULL;

		if (player && player->local_player_index != NONE)
			return TRUE;
	}
	return FALSE;
}

short distributed_client_machines(
	long *machine_indices,
	short maximum)
{
	short index;

	/* (found once a tick: the machines do not change during one) */
	if (!distributed_machines.valid)
	{
		short count = network_distributed_server_machines(distributed_machines.indices,
			HALO_PORT_MAXIMUM_NETWORK_MACHINES);

		distributed_machines.count = 0;
		for (index = 0; index < count; index++)
		{
			if (distributed_machines.indices[index] >= 0 &&
				distributed_machines.indices[index] < HALO_PORT_MAXIMUM_NETWORK_MACHINES &&
				!distributed_machine_is_local(distributed_machines.indices[index]))
			{
				distributed_machines.indices[distributed_machines.count++] = distributed_machines.indices[index];
			}
		}
		distributed_machines.valid = distributed_machines.in_tick;
	}
	for (index = 0; index < distributed_machines.count && index < maximum; index++)
		machine_indices[index] = distributed_machines.indices[index];
	return index;
}

/* (the host) a machine has loaded the game: if it is new at its index (its
players are not those the index had), none of the old machine's state, and
TRUE (it has none of the game's either); FALSE for one that asks again */
static boolean distributed_machine_loaded(
	long machine_index)
{
	long *player_list;
	short type;
	short player_index;

	if (machine_index < 0 || machine_index >= HALO_PORT_MAXIMUM_NETWORK_MACHINES)
		return FALSE;
	player_list = machine_get_player_list(machine_index);
	if (!csmemcmp(distributed_machine_players[machine_index], player_list,
		sizeof(distributed_machine_players[machine_index])))
	{
		return FALSE;
	}
	csmemcpy(distributed_machine_players[machine_index], player_list,
		sizeof(distributed_machine_players[machine_index]));
	for (type = 0; type < NUMBER_OF_DISTRIBUTED_MESSAGES; type++)
		distributed_received_times[machine_index][type] = NONE;
	distributed_sender_offsets[machine_index] = 0;
	csmemset(&distributed_round_trips[machine_index], 0, sizeof(distributed_round_trips[machine_index]));
	csmemset(distributed_viewers[machine_index], 0, sizeof(distributed_viewers[machine_index]));
	csmemset(&distributed_client_clocks[machine_index], 0, sizeof(distributed_client_clocks[machine_index]));
	distributed_client_clocks[machine_index].window_tick = NONE;
	network_clock_machine_reset(machine_index);
	csmemset(&distributed_client_identities[machine_index], 0, sizeof(distributed_client_identities[machine_index]));
	csmemset(&distributed_client_builds[machine_index], 0, sizeof(distributed_client_builds[machine_index]));
	distributed_client_build_known[machine_index] = FALSE;
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		distributed_seen[machine_index][player_index] = FALSE;
		distributed_substep_sents[machine_index][player_index].time = NONE;
		distributed_substep_requested_until[machine_index][player_index] = NONE;
	}
	csmemset(distributed_relayed_sent[machine_index], 0, sizeof(distributed_relayed_sent[machine_index]));
	return TRUE;
}

long distributed_latest_host_time(
	void)
{
	return distributed_host_time;
}

real distributed_own_round_trip_ticks(
	void)
{
	return distributed_own_round_trip;
}

long distributed_player_machine(
	short player_index)
{
	return player_index >= 0 && player_index < MAXIMUM_TRACKED_PLAYERS ?
		distributed_player_machines[player_index] : NONE;
}

boolean distributed_machine_sees_player(
	long machine_index,
	short player_index)
{
	return machine_index >= 0 && machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES &&
		player_index >= 0 && player_index < MAXIMUM_TRACKED_PLAYERS &&
		TEST_FLAG(distributed_sends[machine_index][player_index], _distributed_send_sees_bit);
}

long distributed_machine_ping(
	long machine_index)
{
	if (game_connection() != _game_connection_network_server || machine_index < 0 ||
		machine_index >= HALO_PORT_MAXIMUM_NETWORK_MACHINES || !distributed_round_trips[machine_index].valid)
	{
		return NONE;
	}
	return (long)(distributed_round_trips[machine_index].average * 1000.0f / TICKS_PER_SECOND + 0.5f);
}

long distributed_player_ping(
	short player_index)
{
	long machine_index;

	if (player_index < 0 || player_index >= MAXIMUM_TRACKED_PLAYERS || !distributed_player(player_index))
		return NONE;
	if (game_connection() == _game_connection_network_client)
		return distributed_player_pings[player_index] == UNKNOWN_PING ? NONE : (long)distributed_player_pings[player_index];
	if (game_connection() != _game_connection_network_server)
		return NONE;
	/* (the host: its own players' none, a client's its machine's) */
	machine_index = distributed_player_machines[player_index];
	if (machine_index == NONE)
		return 0;
	if (machine_index < 0 || machine_index >= HALO_PORT_MAXIMUM_NETWORK_MACHINES ||
		!distributed_round_trips[machine_index].valid)
	{
		return NONE;
	}
	return (long)(distributed_round_trips[machine_index].average * 1000.0f / TICKS_PER_SECOND + 0.5f);
}

real distributed_machine_round_trip_ticks(
	long machine_index)
{
	if (machine_index < 0 || machine_index >= HALO_PORT_MAXIMUM_NETWORK_MACHINES ||
		!distributed_round_trips[machine_index].valid)
	{
		return (real)DEFAULT_ROUND_TRIP_TICKS;
	}
	return distributed_round_trips[machine_index].average + 2.0f * distributed_round_trips[machine_index].deviation;
}

/* ---------- the latency meter's round trips */

/* the milliseconds since this machine sent the messages of its tick (at
most MAXIMUM_PING_MILLISECONDS), NONE if that tick is not one of the last
TICK_SENT_TIMES */
static long distributed_milliseconds_since_tick(
	long time)
{
	unsigned long elapsed;

	if (time == NONE || distributed_tick_sent_times[time & (TICK_SENT_TIMES - 1)].time != time)
		return NONE;
	elapsed = system_milliseconds() - distributed_tick_sent_times[time & (TICK_SENT_TIMES - 1)].milliseconds;
	return elapsed > (unsigned long)MAXIMUM_PING_MILLISECONDS ? MAXIMUM_PING_MILLISECONDS : (long)elapsed;
}

/* a round trip in milliseconds into a smoothed one (as TCP smooths its own,
an eighth), the first as it is */
static void distributed_smooth_ping(
	boolean *valid,
	real *milliseconds,
	long sample)
{
	if (!*valid)
	{
		*valid = TRUE;
		*milliseconds = (real)sample;
	}
	else
	{
		*milliseconds += ((real)sample - *milliseconds) / 8.0f;
	}
}

/* (a client) the milliseconds since the host's latest message came, NONE
before the first */
static long distributed_host_silence(
	void)
{
	return distributed_host_time == NONE ? NONE : (long)(system_milliseconds() - distributed_host_time_received);
}

/* (the host) whether the client machine has said nothing for a while */
static boolean distributed_machine_silent(
	long machine_index)
{
	return game_engine_in_play() && machine_index >= 0 && machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES &&
		distributed_round_trips[machine_index].heard &&
		system_milliseconds() - distributed_round_trips[machine_index].heard > CONNECTION_PROBLEM_MILLISECONDS;
}

/* (a client) the host has its players (or its vehicle) at that tick of this
machine's, as told now: its own round trip timed */
void distributed_note_own_round_trip(
	long time)
{
	long sample = distributed_milliseconds_since_tick(time);

	if (sample != NONE && game_connection() == _game_connection_network_client)
		distributed_smooth_ping(&distributed_own_ping_valid, &distributed_own_ping_milliseconds, sample);
}

/* what the latency meter shows, refreshed in the tick (with Latency meter
On): a client's own round trip, the host's slowest client's (one silent
for a while as long as it has been); and in the log, each connection
problem as it starts and ends, and the round trips every ten seconds */
static void distributed_refresh_pings(
	void)
{
	short connection = game_connection();
	short player_index;

	distributed_shown_own_ping = NONE;
	distributed_shown_slowest_ping = NONE;
	if (connection == _game_connection_network_client && distributed_own_ping_valid)
		distributed_shown_own_ping = (long)(distributed_own_ping_milliseconds + 0.5f);
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		long ping = NONE;

		if (!distributed_player(player_index))
			;
		else if (connection == _game_connection_network_server)
		{
			long machine_index = distributed_player_machines[player_index];

			if (machine_index == NONE)
				ping = 0;
			else if (machine_index >= 0 && machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES &&
				distributed_round_trips[machine_index].milliseconds_valid)
			{
				ping = (long)(distributed_round_trips[machine_index].milliseconds + 0.5f);
			}
		}
		else if (distributed_player_is_local(player_index))
		{
			ping = distributed_shown_own_ping;
		}
		distributed_shown_pings[player_index] = ping;
	}
	if (connection == _game_connection_network_server)
	{
		long machine_indices[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
		short count = distributed_client_machines(machine_indices, HALO_PORT_MAXIMUM_NETWORK_MACHINES);
		boolean log_round_trips = game_time_get() % (10 * TICKS_PER_SECOND) == 0;
		char line[512];
		int length = 0;
		short index;

		line[0] = 0;
		for (index = 0; index < count; index++)
		{
			long machine_index = machine_indices[index];
			boolean silent;
			long ping;

			if (machine_index < 0 || machine_index >= HALO_PORT_MAXIMUM_NETWORK_MACHINES)
				continue;
			silent = distributed_machine_silent(machine_index);
			if (silent && !distributed_round_trips[machine_index].silent_since)
			{
				distributed_round_trips[machine_index].silent_since = distributed_round_trips[machine_index].heard;
				platform_log("latency: machine %ld silent for %lu ms: connection problem", machine_index,
					system_milliseconds() - distributed_round_trips[machine_index].heard);
			}
			else if (!silent && distributed_round_trips[machine_index].silent_since)
			{
				platform_log("latency: machine %ld heard again after %lu ms", machine_index,
					distributed_round_trips[machine_index].heard - distributed_round_trips[machine_index].silent_since);
				distributed_round_trips[machine_index].silent_since = 0;
			}
			if (!distributed_round_trips[machine_index].milliseconds_valid)
				continue;
			ping = (long)(distributed_round_trips[machine_index].milliseconds + 0.5f);
			if (silent)
			{
				ping = MAX(ping, (long)MIN(system_milliseconds() - distributed_round_trips[machine_index].heard,
					(unsigned long)MAXIMUM_PING_MILLISECONDS));
			}
			distributed_shown_slowest_ping = MAX(distributed_shown_slowest_ping, ping);
			if (log_round_trips && length < (int)sizeof(line) - 64)
			{
				length += snprintf(line + length, sizeof(line) - length, "%s machine %ld %ld ms (%.1f ticks)%s",
					length ? "," : "", machine_index, ping, distributed_round_trips[machine_index].average,
					silent ? " silent" : "");
			}
		}
		if (length)
			platform_log("latency: the clients' round trips:%s", line);
	}
	else if (connection == _game_connection_network_client)
	{
		boolean problem = distributed_connection_problem();

		if (problem && !distributed_host_silent_since)
		{
			distributed_host_silent_since = distributed_host_time_received ? distributed_host_time_received : 1;
			platform_log("latency: the host silent for %ld ms: connection problem", distributed_host_silence());
		}
		else if (!problem && distributed_host_silent_since)
		{
			platform_log("latency: the host heard again after %lu ms",
				distributed_host_time_received - distributed_host_silent_since);
			distributed_host_silent_since = 0;
		}
		if (game_time_get() % (10 * TICKS_PER_SECOND) == 0 && distributed_own_ping_valid)
		{
			platform_log("latency: round trip to the host %ld ms (%.1f ticks)%s", distributed_shown_own_ping,
				distributed_own_round_trip, problem ? ", connection problem" : "");
		}
	}
}

long distributed_player_measured_ping(
	short player_index)
{
	return player_index >= 0 && player_index < MAXIMUM_TRACKED_PLAYERS ? distributed_shown_pings[player_index] : NONE;
}

long distributed_own_ping(
	void)
{
	return game_connection() == _game_connection_network_client ? distributed_shown_own_ping : NONE;
}

long distributed_slowest_client_ping(
	void)
{
	return game_connection() == _game_connection_network_server ? distributed_shown_slowest_ping : NONE;
}

boolean distributed_connection_problem(
	void)
{
	/* (a game over: the host sends nothing of it) */
	if (game_connection() == _game_connection_network_client && game_engine_in_play())
	{
		long silence = distributed_host_silence();

		return silence != NONE && silence > CONNECTION_PROBLEM_MILLISECONDS;
	}
	return FALSE;
}

/* ---------- units */

/* Relayed input does not describe a scripted pose. A late join can process
input before the presentation disables it, and then retain that local aim
indefinitely. Body orientation is not a substitute: the host's desired and
current aim/look can differ from it and from each other. Ordinary input keeps
its prediction path and sends none of these additional vectors. */
static void distributed_scripted_pose_from_unit(struct unit_datum const *unit,
	struct distributed_unit_state *state)
{
	if (game_connection() != _game_connection_network_server)
		return;
	SET_FLAG(state->unit_flags, _distributed_unit_suspended_bit,
		TEST_FLAG(unit->unit.flags, _unit_suspended_bit));
	state->scripted_pose = !player_input_enabled() || TEST_FLAG(unit->unit.flags, _unit_suspended_bit);
	if (!state->scripted_pose)
		return;
	distributed_vector_pack(&unit->unit.desired_facing_vector, DISTRIBUTED_UNIT_SCALE, &state->pose[_distributed_pose_facing]);
	distributed_vector_pack(&unit->unit.desired_aiming_vector, DISTRIBUTED_UNIT_SCALE, &state->pose[_distributed_pose_aiming]);
	distributed_vector_pack(&unit->unit.desired_looking_vector, DISTRIBUTED_UNIT_SCALE, &state->pose[_distributed_pose_looking]);
	distributed_vector_pack(&unit->unit.aiming_vector, DISTRIBUTED_UNIT_SCALE, &state->pose[_distributed_pose_current_aiming]);
	distributed_vector_pack(&unit->unit.looking_vector, DISTRIBUTED_UNIT_SCALE, &state->pose[_distributed_pose_current_looking]);
}

boolean distributed_scripted_pose_valid(struct distributed_unit_state const *state)
{
	short index;
	for (index = 0; index < NUMBER_OF_DISTRIBUTED_POSE_VECTORS; index++)
	{
		real_vector3d vector;
		real length_squared;
		distributed_vector_unpack(&state->pose[index], DISTRIBUTED_UNIT_SCALE, &vector);
		length_squared = vector.i * vector.i + vector.j * vector.j + vector.k * vector.k;
		/* Unit normals quantized to signed 16-bit components; reject zero
		and non-unit data before any of the decoded state is applied. */
		if (length_squared < 0.99f || length_squared > 1.01f)
			return FALSE;
	}
	return TRUE;
}

static void distributed_scripted_pose_apply(struct unit_datum *unit,
	struct distributed_unit_state const *state)
{
	SET_FLAG(unit->unit.flags, _unit_suspended_bit,
		TEST_FLAG(state->unit_flags, _distributed_unit_suspended_bit));
	if (!state->scripted_pose)
		return;
	distributed_unit_vector_unpack(&state->pose[_distributed_pose_facing], &unit->unit.desired_facing_vector);
	distributed_unit_vector_unpack(&state->pose[_distributed_pose_aiming], &unit->unit.desired_aiming_vector);
	distributed_unit_vector_unpack(&state->pose[_distributed_pose_looking], &unit->unit.desired_looking_vector);
	distributed_unit_vector_unpack(&state->pose[_distributed_pose_current_aiming], &unit->unit.aiming_vector);
	distributed_unit_vector_unpack(&state->pose[_distributed_pose_current_looking], &unit->unit.looking_vector);
}

/* (network_legacy.c's too) a deck part's bytes (DISTRIBUTED_DECK_SIZE): its vehicle, node and
place, its velocity, ticks and flags, and its peak, the velocity and the
peak at the velocity's scale */
byte *distributed_deck_put(
	byte *cursor,
	struct vehicle_riding_deck const *deck)
{
	struct distributed_vector velocity;
	struct distributed_vector peak;
	real_vector3d peak_vector;

	distributed_vector_pack(&deck->velocity, DISTRIBUTED_VELOCITY_SCALE, &velocity);
	peak_vector.i = deck->peak;
	peak_vector.j = 0.0f;
	peak_vector.k = 0.0f;
	distributed_vector_pack(&peak_vector, DISTRIBUTED_VELOCITY_SCALE, &peak);
	cursor = distributed_put(cursor, &deck->vehicle_index, sizeof(deck->vehicle_index));
	cursor = distributed_put(cursor, &deck->node_index, sizeof(deck->node_index));
	cursor = distributed_put(cursor, &deck->place, sizeof(deck->place));
	cursor = distributed_put(cursor, &velocity, sizeof(velocity));
	cursor = distributed_put(cursor, &deck->ticks, sizeof(deck->ticks));
	cursor = distributed_put(cursor, &deck->flags, sizeof(deck->flags));
	return distributed_put(cursor, &peak.i, sizeof(peak.i));
}

/* a deck part from the wire: FALSE when it is cut short; present only
whole, its vehicle one this machine has by the salted lookup and every
value one it can be (vehicle_riding_deck_valid), else absent and the
deck left as it was */
boolean distributed_deck_take(
	byte const **cursor,
	byte const *end,
	boolean *present,
	struct vehicle_riding_deck *deck)
{
	struct vehicle_riding_deck taken;
	struct distributed_vector velocity;
	struct distributed_vector peak;
	real_vector3d peak_vector;

	csmemset(&taken, 0, sizeof(taken));
	csmemset(&peak, 0, sizeof(peak));
	if (!distributed_take(cursor, end, &taken.vehicle_index, sizeof(taken.vehicle_index)) ||
		!distributed_take(cursor, end, &taken.node_index, sizeof(taken.node_index)) ||
		!distributed_take(cursor, end, &taken.place, sizeof(taken.place)) ||
		!distributed_take(cursor, end, &velocity, sizeof(velocity)) ||
		!distributed_take(cursor, end, &taken.ticks, sizeof(taken.ticks)) ||
		!distributed_take(cursor, end, &taken.flags, sizeof(taken.flags)) ||
		!distributed_take(cursor, end, &peak.i, sizeof(peak.i)))
	{
		return FALSE;
	}
	distributed_vector_unpack(&velocity, DISTRIBUTED_VELOCITY_SCALE, &taken.velocity);
	distributed_vector_unpack(&peak, DISTRIBUTED_VELOCITY_SCALE, &peak_vector);
	taken.peak = peak_vector.i;
	*present = vehicle_riding_deck_vehicle_named(taken.vehicle_index) &&
		vehicle_riding_deck_valid(&taken, biped_riding_vehicle_node_count(taken.vehicle_index));
	if (*present)
		*deck = taken;
	return TRUE;
}

/* a player's state as this machine has it, as of the end of the tick before
time (the host: the client's tick it has a client's player at counted to
it, game_time_get() as a tick ends, one more in a sub-step of it) */
static void distributed_state_from_player(
	short player_index,
	long time,
	struct distributed_unit_state *state)
{
	struct player_datum *player = distributed_player(player_index);
	long unit_index = distributed_living_unit(player);

	csmemset(state, 0, sizeof(*state));
	state->player_index = (byte)player_index;
	state->unit_index = NONE;
	state->vehicle_index = NONE;
	state->seat_index = NONE;
	if (unit_index != NONE)
	{
		struct unit_datum *unit = unit_get(unit_index);
		struct damage_network_state damage;
		real camouflage = unit->unit.active_camouflage;

		state->unit_index = unit_index;
		SET_FLAG(state->flags, _distributed_unit_alive_bit, TRUE);
		SET_FLAG(state->flags, _distributed_unit_placed_bit, unit->object.parent_object_index == NONE);
		if (unit->object.parent_object_index != NONE && unit->unit.parent_seat_index != NONE)
		{
			state->vehicle_index = unit->object.parent_object_index;
			state->seat_index = unit->unit.parent_seat_index;
		}
		state->position = unit->object.position;
		distributed_vector_pack(&unit->object.translational_velocity, DISTRIBUTED_VELOCITY_SCALE, &state->velocity);
		distributed_vector_pack(&unit->object.forward, DISTRIBUTED_UNIT_SCALE, &state->forward);
		distributed_vector_pack(&unit->object.up, DISTRIBUTED_UNIT_SCALE, &state->up);
		/* (in a vehicle's window: where on its deck, as it is now) */
		state->deck_present = TEST_FLAG(state->flags, _distributed_unit_placed_bit) &&
			biped_riding_deck(unit_index, &state->deck);
		damage_get_network_state(unit_index, &damage);
		SET_FLAG(state->flags, _distributed_unit_shield_depleted_bit, damage.shield_depleted);
		SET_FLAG(state->flags, _distributed_unit_shield_charging_bit, damage.shield_charging);
		SET_FLAG(state->flags, _distributed_unit_shield_over_charging_bit, damage.shield_over_charging);
		state->body_vitality = distributed_vitality_pack(damage.body_vitality);
		state->shield_vitality = distributed_vitality_pack(damage.shield_vitality);
		state->current_body_damage = distributed_vitality_pack(damage.current_body_damage);
		state->recent_body_damage = distributed_vitality_pack(damage.recent_body_damage);
		state->current_shield_damage = distributed_vitality_pack(damage.current_shield_damage);
		state->recent_shield_damage = distributed_vitality_pack(damage.recent_shield_damage);
		csmemcpy(state->powerup_durations, player->powerup_durations, sizeof(state->powerup_durations));
		SET_FLAG(state->unit_flags, _distributed_unit_camouflaged_bit,
			TEST_FLAG(unit->unit.flags, _unit_active_camouflaged_bit));
		SET_FLAG(state->unit_flags, _distributed_unit_super_camouflaged_bit,
			TEST_FLAG(unit->unit.flags, _unit_super_camouflaged_bit));
		camouflage = camouflage > 1.0f ? 1.0f : camouflage < 0.0f ? 0.0f : camouflage;
		state->active_camouflage = (byte)(long)floor(camouflage * 255.0f + 0.5f);
		distributed_scripted_pose_from_unit(unit, state);
		/* (the host) a client's player where the client had them: at which of
		its ticks (with the ticks run since) */
		if (game_connection() == _game_connection_network_server && player_index < MAXIMUM_TRACKED_PLAYERS &&
			distributed_predictions[player_index].taken_host_time != NONE &&
			time - distributed_predictions[player_index].taken_host_time <
				PREDICTION_ECHO_TICKS + (distributed_prediction_at_tick_start(player_index) ? 1 : 0))
		{
			SET_FLAG(state->flags, _distributed_unit_predicted_bit, TRUE);
			state->predicted_time = (short)(word)(distributed_predictions[player_index].taken_time +
				time - distributed_predictions[player_index].taken_host_time);
		}
	}
	state->killing_player_index = NO_PLAYER;
	if (unit_index == NONE && player_index < MAXIMUM_TRACKED_PLAYERS && distributed_deaths[player_index].valid)
	{
		struct distributed_death const *death = &distributed_deaths[player_index];

		if (death->killing_player_index != NONE)
			state->killing_player_index = (byte)death->killing_player_index;
		SET_FLAG(state->flags, _distributed_unit_friendly_fire_bit, death->friendly_fire);
		SET_FLAG(state->flags, _distributed_unit_killed_by_vehicle_bit, death->killed_by_vehicle);
	}
}

/* ---------- tick states as differences
An OpenH1 game's host writes each tick's states of the players to an OpenH1
client as their differences from states the client said it took
(_distributed_message_unit_state_differences; NETCODE.md, "Tick states as
differences"): the client's input says the host's latest tick it took
states of, or that a difference came from a state it has not, and the host
sends the states whole until it says it took them. */

/* a coordinate on the grid of 1/4096 of a world unit, as a whole number of
its steps (rounded) */
static long distributed_grid_steps(
	real coordinate)
{
	real steps = coordinate * SUBSTEP_POSITION_SCALE;

	return (long)(steps >= 0.0f ? steps + 0.5f : steps - 0.5f);
}

/* (the host) a state's position on the grid, as its states are sent to its
OpenH1 clients */
static void distributed_unit_state_snap(
	struct distributed_unit_state *state)
{
	if (TEST_FLAG(state->flags, _distributed_unit_alive_bit) && TEST_FLAG(state->flags, _distributed_unit_placed_bit) &&
		distributed_point_valid(&state->position, UNIT_WORLD_BOUND))
	{
		state->position.x = (real)distributed_grid_steps(state->position.x) / SUBSTEP_POSITION_SCALE;
		state->position.y = (real)distributed_grid_steps(state->position.y) / SUBSTEP_POSITION_SCALE;
		state->position.z = (real)distributed_grid_steps(state->position.z) / SUBSTEP_POSITION_SCALE;
	}
}

/* a state as a client has it from its bytes on the wire (the predicted tick
only where predicted, the parts that go only where they are not their
defaults at them): written and read back */
static void distributed_unit_state_as_written(
	struct distributed_unit_state const *state,
	boolean predicted,
	struct distributed_unit_state *written)
{
	byte buffer[DISTRIBUTED_UNIT_STATE_MAXIMUM_SIZE];
	word size = distributed_unit_state_write(state, predicted, buffer);

	if (!distributed_unit_state_read(buffer, buffer + size, written))
		*written = *state;
}

/* (a client) the state of the player it took of the host's tick age ticks
before time (a difference's, of its message's tick), NULL for none: lost,
or older than it keeps */
static struct distributed_unit_state const *distributed_unit_base_of(
	byte player_index,
	byte age,
	long time)
{
	return player_index < MAXIMUM_TRACKED_PLAYERS && age > 0 && age < UNIT_BASE_TICKS &&
		distributed_unit_base_times[player_index][(time - age) & (UNIT_BASE_TICKS - 1)] == time - age ?
		&distributed_unit_bases[player_index][(time - age) & (UNIT_BASE_TICKS - 1)] : NULL;
}

/* (a client) a difference's deck part from its bytes, no further than end:
present, whole and of a vehicle this machine has, or none (from protocol
31); FALSE for none that make one */
static boolean distributed_unit_deck_take(
	byte const **cursor,
	byte const *end,
	struct distributed_unit_state *read)
{
	byte deck_present;

	if (!distributed_take(cursor, end, &deck_present, sizeof(deck_present)) || deck_present > 1)
		return FALSE;
	read->deck_present = FALSE;
	return !deck_present || distributed_deck_take(cursor, end, &read->deck_present, &read->deck);
}

/* the client's tick a packed difference's part leaves out stands for: the
one of the state it is from, moved on by the host's ticks since where both
states are predicted (a player's client's tick runs with the host's) */
static short distributed_unit_packed_time(
	byte flags,
	struct distributed_unit_state const *base,
	byte age)
{
	return TEST_FLAG(flags, _distributed_unit_predicted_bit) && TEST_FLAG(base->flags, _distributed_unit_predicted_bit) ?
		(short)(word)((word)base->predicted_time + age) : base->predicted_time;
}

/* (the host) a tick state (written) as its packed difference from base, of
age ticks before it, no longer than limit bytes (the whole state's): the
bytes, 0 where it would not be shorter or a part does not fit (the whole
state goes then). Both states as written, on the grid */
static word distributed_unit_packed_write(
	struct distributed_unit_state const *written,
	struct distributed_unit_state const *base,
	byte age,
	boolean placed,
	byte *buffer,
	word limit)
{
	struct network_bits bits;
	word parts = 0;
	long values[4];
	short axis;
	boolean deck = FALSE;
	byte *cursor;
	byte written_deck[DISTRIBUTED_DECK_SIZE];
	byte base_deck[DISTRIBUTED_DECK_SIZE];
	long deck_size;

	if (written->flags != base->flags)
		SET_FLAG(parts, _unit_packed_flags_bit, TRUE);
	if (written->killing_player_index != base->killing_player_index)
		SET_FLAG(parts, _unit_packed_killer_bit, TRUE);
	if (written->unit_index != base->unit_index)
		SET_FLAG(parts, _unit_packed_unit_bit, TRUE);
	if (written->vehicle_index != base->vehicle_index || written->seat_index != base->seat_index)
		SET_FLAG(parts, _unit_packed_riding_bit, TRUE);
	/* (the parts of a unit on foot, as the forms before) */
	if (placed && (written->position.x != base->position.x || written->position.y != base->position.y ||
		written->position.z != base->position.z))
	{
		for (axis = 0; axis < 3; axis++)
		{
			/* (on the grid, both: else whole) */
			if ((real)distributed_grid_steps((&written->position.x)[axis]) / SUBSTEP_POSITION_SCALE !=
					(&written->position.x)[axis] ||
				(real)distributed_grid_steps((&base->position.x)[axis]) / SUBSTEP_POSITION_SCALE !=
					(&base->position.x)[axis])
			{
				return 0;
			}
		}
		SET_FLAG(parts, _unit_packed_position_bit, TRUE);
	}
	if (placed && (written->velocity.i != base->velocity.i || written->velocity.j != base->velocity.j ||
		written->velocity.k != base->velocity.k))
	{
		SET_FLAG(parts, _unit_packed_velocity_bit, TRUE);
	}
	if (placed && (written->forward.i != base->forward.i || written->forward.j != base->forward.j ||
		written->forward.k != base->forward.k))
	{
		SET_FLAG(parts, _unit_packed_forward_bit, TRUE);
	}
	if (placed && (written->up.i != base->up.i || written->up.j != base->up.j || written->up.k != base->up.k))
		SET_FLAG(parts, _unit_packed_up_bit, TRUE);
	if (written->predicted_time != distributed_unit_packed_time(written->flags, base, age))
		SET_FLAG(parts, _unit_packed_predicted_bit, TRUE);
	if (written->body_vitality != base->body_vitality || written->shield_vitality != base->shield_vitality)
		SET_FLAG(parts, _unit_packed_vitality_bit, TRUE);
	if (written->current_body_damage != base->current_body_damage ||
		written->recent_body_damage != base->recent_body_damage ||
		written->current_shield_damage != base->current_shield_damage ||
		written->recent_shield_damage != base->recent_shield_damage)
	{
		SET_FLAG(parts, _unit_packed_damage_bit, TRUE);
	}
	if (csmemcmp(written->powerup_durations, base->powerup_durations, sizeof(written->powerup_durations)))
		SET_FLAG(parts, _unit_packed_powerups_bit, TRUE);
	if (written->unit_flags != base->unit_flags || written->active_camouflage != base->active_camouflage)
		SET_FLAG(parts, _unit_packed_camouflage_bit, TRUE);
	if (parts >> 8)
		SET_FLAG(parts, _unit_packed_more_bit, TRUE);
	/* (the deck part, where it is not the state's it is from) */
	if (written->deck_present || base->deck_present)
	{
		if (written->deck_present)
			distributed_deck_put(written_deck, &written->deck);
		if (base->deck_present)
			distributed_deck_put(base_deck, &base->deck);
		deck = written->deck_present != base->deck_present ||
			csmemcmp(written_deck, base_deck, DISTRIBUTED_DECK_SIZE);
	}
	deck_size = deck ? 1 + (written->deck_present ? DISTRIBUTED_DECK_SIZE : 0) : 0;
	if ((long)limit <= 2 + deck_size)
		return 0;
	buffer[0] = (byte)(FLAG(UNIT_PACKED_FORM_BIT) | (deck ? FLAG(UNIT_PACKED_DECK_BIT) : 0) | age);
	buffer[1] = written->player_index;
	/* (no more bytes than leave it shorter than the whole state) */
	network_bits_begin_write(&bits, buffer + 2, (long)limit - 1 - 2 - deck_size);
	network_bits_put(&bits, parts & 0xFF, 8);
	if (TEST_FLAG(parts, _unit_packed_more_bit))
		network_bits_put(&bits, parts >> 8, 8);
	if (TEST_FLAG(parts, _unit_packed_flags_bit))
		network_bits_put(&bits, written->flags, 8);
	if (TEST_FLAG(parts, _unit_packed_killer_bit))
		network_bits_put(&bits, written->killing_player_index, 8);
	if (TEST_FLAG(parts, _unit_packed_unit_bit))
		network_bits_put(&bits, (unsigned long)written->unit_index, 32);
	if (TEST_FLAG(parts, _unit_packed_riding_bit))
	{
		network_bits_put(&bits, (unsigned long)written->vehicle_index, 32);
		network_bits_put(&bits, (word)written->seat_index, 16);
	}
	if (TEST_FLAG(parts, _unit_packed_position_bit))
	{
		for (axis = 0; axis < 3; axis++)
		{
			values[axis] = distributed_grid_steps((&written->position.x)[axis]) -
				distributed_grid_steps((&base->position.x)[axis]) -
				UNIT_PACKED_VELOCITY_STEPS * (long)(&base->velocity.i)[axis] * age;
		}
		network_bits_put_group(&bits, values, 3);
	}
	if (TEST_FLAG(parts, _unit_packed_velocity_bit))
	{
		for (axis = 0; axis < 3; axis++)
			values[axis] = (long)(&written->velocity.i)[axis] - (long)(&base->velocity.i)[axis];
		network_bits_put_group(&bits, values, 3);
	}
	if (TEST_FLAG(parts, _unit_packed_forward_bit))
		network_bits_put_unit_vector(&bits, &written->forward.i, &base->forward.i, TRUE);
	if (TEST_FLAG(parts, _unit_packed_up_bit))
	{
		for (axis = 0; axis < 3; axis++)
			network_bits_put(&bits, (word)(&written->up.i)[axis], 16);
	}
	if (TEST_FLAG(parts, _unit_packed_predicted_bit))
	{
		values[0] = (short)(word)((word)written->predicted_time -
			(word)distributed_unit_packed_time(written->flags, base, age));
		network_bits_put_group(&bits, values, 1);
	}
	if (TEST_FLAG(parts, _unit_packed_vitality_bit))
	{
		values[0] = (short)(word)(written->body_vitality - base->body_vitality);
		values[1] = (short)(word)(written->shield_vitality - base->shield_vitality);
		network_bits_put_group(&bits, values, 2);
	}
	if (TEST_FLAG(parts, _unit_packed_damage_bit))
	{
		values[0] = (short)(word)(written->current_body_damage - base->current_body_damage);
		values[1] = (short)(word)(written->recent_body_damage - base->recent_body_damage);
		values[2] = (short)(word)(written->current_shield_damage - base->current_shield_damage);
		values[3] = (short)(word)(written->recent_shield_damage - base->recent_shield_damage);
		network_bits_put_group(&bits, values, 4);
	}
	if (TEST_FLAG(parts, _unit_packed_powerups_bit))
	{
		for (axis = 0; axis < NUMBER_OF_PLAYER_POWERUPS; axis++)
			network_bits_put(&bits, (word)written->powerup_durations[axis], 16);
	}
	if (TEST_FLAG(parts, _unit_packed_camouflage_bit))
	{
		network_bits_put(&bits, written->unit_flags, 8);
		network_bits_put(&bits, written->active_camouflage, 8);
	}
	if (bits.failed)
		return 0;
	cursor = buffer + 2 + network_bits_bytes(&bits);
	if (deck)
	{
		*cursor++ = written->deck_present ? 1 : 0;
		if (written->deck_present)
			cursor = distributed_deck_put(cursor, &written->deck);
	}
	return (word)(cursor - buffer);
}

/* (a client) a packed difference (distributed_unit_packed_write) from its
bytes, no further than end, of the host's tick time, its first byte form:
the bytes it took, 0 for none that make one; *known FALSE for one from a
state this machine has not, which is passed over */
static word distributed_unit_packed_read(
	byte const *buffer,
	byte const *end,
	long time,
	struct distributed_unit_state *state,
	boolean *known)
{
	struct network_bits bits;
	struct distributed_unit_state const *base;
	struct distributed_unit_state from;
	struct distributed_unit_state read;
	byte form = buffer[0];
	byte age = (byte)(form & UNIT_PACKED_AGE_MASK);
	byte player_index;
	byte const *cursor;
	word parts;
	long values[4];
	short axis;

	*known = TRUE;
	if (end - buffer < 3 || (form & ~(FLAG(UNIT_PACKED_FORM_BIT) | FLAG(UNIT_PACKED_DECK_BIT) | UNIT_PACKED_AGE_MASK)) ||
		age == 0)
	{
		return 0;
	}
	player_index = buffer[1];
	base = distributed_unit_base_of(player_index, age, time);
	if (base)
		from = *base;
	else
		csmemset(&from, 0, sizeof(from));
	read = from;
	read.player_index = player_index;
	network_bits_begin_read(&bits, buffer + 2, end - buffer - 2);
	parts = (word)network_bits_take(&bits, 8);
	if (TEST_FLAG(parts, _unit_packed_more_bit))
		parts |= (word)(network_bits_take(&bits, 8) << 8);
	if (TEST_FLAG(parts, _unit_packed_flags_bit))
		read.flags = (byte)network_bits_take(&bits, 8);
	if (TEST_FLAG(parts, _unit_packed_killer_bit))
		read.killing_player_index = (byte)network_bits_take(&bits, 8);
	if (TEST_FLAG(parts, _unit_packed_unit_bit))
		read.unit_index = (long)(int)network_bits_take(&bits, 32);
	if (TEST_FLAG(parts, _unit_packed_riding_bit))
	{
		read.vehicle_index = (long)(int)network_bits_take(&bits, 32);
		read.seat_index = (short)(word)network_bits_take(&bits, 16);
	}
	if (TEST_FLAG(parts, _unit_packed_position_bit))
	{
		network_bits_take_group(&bits, values, 3);
		for (axis = 0; axis < 3; axis++)
		{
			(&read.position.x)[axis] = (real)(distributed_grid_steps((&from.position.x)[axis]) +
				UNIT_PACKED_VELOCITY_STEPS * (long)(&from.velocity.i)[axis] * age + values[axis]) /
				SUBSTEP_POSITION_SCALE;
		}
	}
	if (TEST_FLAG(parts, _unit_packed_velocity_bit))
	{
		network_bits_take_group(&bits, values, 3);
		for (axis = 0; axis < 3; axis++)
		{
			values[axis] += (&from.velocity.i)[axis];
			if (values[axis] < -32768 || values[axis] > 32767)
				return 0;
			(&read.velocity.i)[axis] = (short)values[axis];
		}
	}
	if (TEST_FLAG(parts, _unit_packed_forward_bit) &&
		!network_bits_take_unit_vector(&bits, &read.forward.i, &from.forward.i, TRUE))
	{
		return 0;
	}
	if (TEST_FLAG(parts, _unit_packed_up_bit))
	{
		for (axis = 0; axis < 3; axis++)
			(&read.up.i)[axis] = (short)(word)network_bits_take(&bits, 16);
	}
	read.predicted_time = distributed_unit_packed_time(read.flags, &from, age);
	if (TEST_FLAG(parts, _unit_packed_predicted_bit))
	{
		network_bits_take_group(&bits, values, 1);
		read.predicted_time = (short)(word)((word)read.predicted_time + (word)values[0]);
	}
	if (TEST_FLAG(parts, _unit_packed_vitality_bit))
	{
		network_bits_take_group(&bits, values, 2);
		read.body_vitality = (word)(from.body_vitality + (word)values[0]);
		read.shield_vitality = (word)(from.shield_vitality + (word)values[1]);
	}
	if (TEST_FLAG(parts, _unit_packed_damage_bit))
	{
		network_bits_take_group(&bits, values, 4);
		read.current_body_damage = (word)(from.current_body_damage + (word)values[0]);
		read.recent_body_damage = (word)(from.recent_body_damage + (word)values[1]);
		read.current_shield_damage = (word)(from.current_shield_damage + (word)values[2]);
		read.recent_shield_damage = (word)(from.recent_shield_damage + (word)values[3]);
	}
	if (TEST_FLAG(parts, _unit_packed_powerups_bit))
	{
		for (axis = 0; axis < NUMBER_OF_PLAYER_POWERUPS; axis++)
			read.powerup_durations[axis] = (short)(word)network_bits_take(&bits, 16);
	}
	if (TEST_FLAG(parts, _unit_packed_camouflage_bit))
	{
		read.unit_flags = (byte)network_bits_take(&bits, 8);
		read.active_camouflage = (byte)network_bits_take(&bits, 8);
	}
	if (bits.failed)
		return 0;
	cursor = buffer + 2 + network_bits_bytes(&bits);
	/* (the deck part: present, whole and of a vehicle this machine has, or
	none; else no state) */
	if (TEST_FLAG(form, UNIT_PACKED_DECK_BIT) && !distributed_unit_deck_take(&cursor, end, &read))
		return 0;
	if (!base)
	{
		*known = FALSE;
		return (word)(cursor - buffer);
	}
	/* (as the whole state would have come) */
	distributed_unit_state_as_written(&read, TEST_FLAG(read.flags, _distributed_unit_predicted_bit), state);
	return (word)(cursor - buffer);
}

/* (the host) a player's tick state to an OpenH1 client (at most
1 + DISTRIBUTED_UNIT_STATE_MAXIMUM_SIZE bytes): its difference from the
latest state of the player sent the client at a tick no later than the one
it said it took, within UNIT_BASE_TICKS; else whole. The state is on the
grid (distributed_tick_states) */
static word distributed_unit_difference_write(
	long machine_index,
	short player_index,
	struct distributed_unit_state const *state,
	boolean predicted,
	byte *buffer)
{
	long now = game_time_get();
	long acked = distributed_unit_acked_times[machine_index];
	long base_time = NONE;
	struct distributed_unit_state written;
	struct distributed_unit_state base;
	word parts = 0;
	byte *cursor = buffer + 5;
	short index;
	boolean placed;

	distributed_unit_state_as_written(state, predicted, &written);
	placed = TEST_FLAG(written.flags, _distributed_unit_alive_bit) && TEST_FLAG(written.flags, _distributed_unit_placed_bit);
	if (acked != NONE && !written.fine)
	{
		for (index = 0; index < UNIT_SENT_TICKS; index++)
		{
			long sent = distributed_unit_sent_times[machine_index][player_index][index];

			if (sent != NONE && sent <= acked && now - sent < UNIT_BASE_TICKS && now - sent > 0 &&
				distributed_tick_state_times[player_index][sent & (UNIT_BASE_TICKS - 1)] == sent &&
				(base_time == NONE || sent > base_time))
			{
				base_time = sent;
			}
		}
	}
	if (base_time != NONE)
	{
		distributed_unit_state_as_written(&distributed_tick_states[player_index][base_time & (UNIT_BASE_TICKS - 1)],
			predicted, &base);
		/* (packed, where it comes to fewer bytes than the whole state) */
		if (!distributed_tick_states_unpacked)
		{
			byte whole[DISTRIBUTED_UNIT_STATE_MAXIMUM_SIZE];
			word size = distributed_unit_packed_write(&written, &base, (byte)(now - base_time), placed, buffer,
				(word)(1 + distributed_unit_state_write(state, predicted, whole)));

			if (size)
				return size;
			buffer[0] = _unit_difference_form_whole;
			return (word)(1 + distributed_unit_state_write(state, predicted, buffer + 1));
		}
		if (written.flags != base.flags)
		{
			SET_FLAG(parts, _unit_difference_flags_bit, TRUE);
			*cursor++ = written.flags;
		}
		if (written.killing_player_index != base.killing_player_index)
		{
			SET_FLAG(parts, _unit_difference_killer_bit, TRUE);
			*cursor++ = written.killing_player_index;
		}
		if (written.unit_index != base.unit_index)
		{
			SET_FLAG(parts, _unit_difference_unit_bit, TRUE);
			cursor = distributed_put(cursor, &written.unit_index, sizeof(written.unit_index));
		}
		if (written.vehicle_index != base.vehicle_index || written.seat_index != base.seat_index)
		{
			SET_FLAG(parts, _unit_difference_riding_bit, TRUE);
			cursor = distributed_put(cursor, &written.vehicle_index, sizeof(written.vehicle_index));
			cursor = distributed_put(cursor, &written.seat_index, sizeof(written.seat_index));
		}
		/* (the parts of a unit on foot: a dead one's or a rider's go at their
		defaults, the client's whole state's as written) */
		if (placed && (written.position.x != base.position.x || written.position.y != base.position.y ||
			written.position.z != base.position.z))
		{
			short steps[3];
			short axis;

			for (axis = 0; axis < 3; axis++)
			{
				long difference = distributed_grid_steps((&written.position.x)[axis]) -
					distributed_grid_steps((&base.position.x)[axis]);

				/* (on the grid, both: else, or too far, whole) */
				if (difference < -32767 || difference > 32767 ||
					(real)distributed_grid_steps((&written.position.x)[axis]) / SUBSTEP_POSITION_SCALE !=
						(&written.position.x)[axis] ||
					(real)distributed_grid_steps((&base.position.x)[axis]) / SUBSTEP_POSITION_SCALE !=
						(&base.position.x)[axis])
				{
					base_time = NONE;
					break;
				}
				steps[axis] = (short)difference;
			}
			SET_FLAG(parts, _unit_difference_position_bit, TRUE);
			cursor = distributed_put(cursor, steps, sizeof(steps));
		}
	}
	if (base_time != NONE)
	{
		signed char small[3];
		long predicted_difference = (long)(short)(word)((word)written.predicted_time - (word)base.predicted_time);

		if (placed && (written.velocity.i != base.velocity.i || written.velocity.j != base.velocity.j ||
			written.velocity.k != base.velocity.k))
		{
			if (distributed_vector_difference(&written.velocity, &base.velocity, small))
			{
				SET_FLAG(parts, _unit_difference_velocity_small_bit, TRUE);
				cursor = distributed_put(cursor, small, sizeof(small));
			}
			else
			{
				SET_FLAG(parts, _unit_difference_velocity_bit, TRUE);
				cursor = distributed_put(cursor, &written.velocity, sizeof(written.velocity));
			}
		}
		if (placed && (written.forward.i != base.forward.i || written.forward.j != base.forward.j ||
			written.forward.k != base.forward.k))
		{
			if (distributed_vector_difference(&written.forward, &base.forward, small))
			{
				SET_FLAG(parts, _unit_difference_forward_small_bit, TRUE);
				cursor = distributed_put(cursor, small, sizeof(small));
			}
			else
			{
				SET_FLAG(parts, _unit_difference_forward_bit, TRUE);
				cursor = distributed_put(cursor, &written.forward, sizeof(written.forward));
			}
		}
		if (placed && (written.up.i != base.up.i || written.up.j != base.up.j || written.up.k != base.up.k))
		{
			SET_FLAG(parts, _unit_difference_up_bit, TRUE);
			cursor = distributed_put(cursor, &written.up, sizeof(written.up));
		}
		if (predicted_difference)
		{
			if (predicted_difference >= -128 && predicted_difference <= 127)
			{
				SET_FLAG(parts, _unit_difference_predicted_small_bit, TRUE);
				*cursor++ = (byte)(signed char)predicted_difference;
			}
			else
			{
				SET_FLAG(parts, _unit_difference_predicted_bit, TRUE);
				cursor = distributed_put(cursor, &written.predicted_time, sizeof(written.predicted_time));
			}
		}
		if (written.body_vitality != base.body_vitality || written.shield_vitality != base.shield_vitality)
		{
			SET_FLAG(parts, _unit_difference_vitality_bit, TRUE);
			cursor = distributed_put(cursor, &written.body_vitality, sizeof(written.body_vitality));
			cursor = distributed_put(cursor, &written.shield_vitality, sizeof(written.shield_vitality));
		}
		if (written.current_body_damage != base.current_body_damage ||
			written.recent_body_damage != base.recent_body_damage ||
			written.current_shield_damage != base.current_shield_damage ||
			written.recent_shield_damage != base.recent_shield_damage)
		{
			SET_FLAG(parts, _unit_difference_damage_bit, TRUE);
			cursor = distributed_put(cursor, &written.current_body_damage, sizeof(written.current_body_damage));
			cursor = distributed_put(cursor, &written.recent_body_damage, sizeof(written.recent_body_damage));
			cursor = distributed_put(cursor, &written.current_shield_damage, sizeof(written.current_shield_damage));
			cursor = distributed_put(cursor, &written.recent_shield_damage, sizeof(written.recent_shield_damage));
		}
		if (csmemcmp(written.powerup_durations, base.powerup_durations, sizeof(written.powerup_durations)))
		{
			SET_FLAG(parts, _unit_difference_powerups_bit, TRUE);
			cursor = distributed_put(cursor, written.powerup_durations, sizeof(written.powerup_durations));
		}
		if (written.unit_flags != base.unit_flags || written.active_camouflage != base.active_camouflage)
		{
			SET_FLAG(parts, _unit_difference_camouflage_bit, TRUE);
			*cursor++ = written.unit_flags;
			*cursor++ = written.active_camouflage;
		}
		buffer[0] = _unit_difference_form_difference;
		/* (the deck part, where it is not the state's it is from: a rider's
		place on its deck, its window's ticks and verdicts) */
		if (written.deck_present || base.deck_present)
		{
			byte written_deck[DISTRIBUTED_DECK_SIZE];
			byte base_deck[DISTRIBUTED_DECK_SIZE];

			if (written.deck_present)
				distributed_deck_put(written_deck, &written.deck);
			if (base.deck_present)
				distributed_deck_put(base_deck, &base.deck);
			if (written.deck_present != base.deck_present ||
				csmemcmp(written_deck, base_deck, DISTRIBUTED_DECK_SIZE))
			{
				buffer[0] = _unit_difference_form_deck;
				*cursor++ = written.deck_present ? 1 : 0;
				if (written.deck_present)
					cursor = distributed_deck_put(cursor, &written.deck);
			}
		}
		buffer[1] = written.player_index;
		buffer[2] = (byte)(now - base_time);
		csmemcpy(buffer + 3, &parts, sizeof(parts));
		return (word)(cursor - buffer);
	}
	buffer[0] = _unit_difference_form_whole;
	return (word)(1 + distributed_unit_state_write(state, predicted, buffer + 1));
}

/* (a client) a tick state from its bytes on the wire, no further than end,
of the host's tick time (its message's): the bytes it took, 0 for none that
make one; *known FALSE for a difference from a state this machine has not
(lost, or older than it keeps), which is passed over */
static word distributed_unit_difference_read(
	byte const *buffer,
	byte const *end,
	long time,
	struct distributed_unit_state *state,
	boolean *known)
{
	byte const *cursor = buffer;
	byte form;
	byte player_index;
	byte age;
	word parts;
	struct distributed_unit_state const *base;
	struct distributed_unit_state read;

	*known = TRUE;
	if (!distributed_take(&cursor, end, &form, sizeof(form)))
		return 0;
	if (TEST_FLAG(form, UNIT_PACKED_FORM_BIT))
		return distributed_unit_packed_read(buffer, end, time, state, known);
	if (form == _unit_difference_form_whole)
	{
		word size = distributed_unit_state_read(cursor, end, state);

		return size ? (word)(1 + size) : 0;
	}
	if ((form != _unit_difference_form_difference && form != _unit_difference_form_deck) ||
		!distributed_take(&cursor, end, &player_index, sizeof(player_index)) ||
		!distributed_take(&cursor, end, &age, sizeof(age)) || !distributed_take(&cursor, end, &parts, sizeof(parts)))
	{
		return 0;
	}
	base = distributed_unit_base_of(player_index, age, time);
	if (base)
		read = *base;
	else
		csmemset(&read, 0, sizeof(read));
	read.player_index = player_index;
	if ((TEST_FLAG(parts, _unit_difference_flags_bit) && !distributed_take(&cursor, end, &read.flags, sizeof(read.flags))) ||
		(TEST_FLAG(parts, _unit_difference_killer_bit) &&
			!distributed_take(&cursor, end, &read.killing_player_index, sizeof(read.killing_player_index))) ||
		(TEST_FLAG(parts, _unit_difference_unit_bit) &&
			!distributed_take(&cursor, end, &read.unit_index, sizeof(read.unit_index))) ||
		(TEST_FLAG(parts, _unit_difference_riding_bit) &&
			(!distributed_take(&cursor, end, &read.vehicle_index, sizeof(read.vehicle_index)) ||
				!distributed_take(&cursor, end, &read.seat_index, sizeof(read.seat_index)))))
	{
		return 0;
	}
	if (TEST_FLAG(parts, _unit_difference_position_bit))
	{
		short steps[3];
		short axis;

		if (!distributed_take(&cursor, end, steps, sizeof(steps)))
			return 0;
		for (axis = 0; axis < 3; axis++)
		{
			(&read.position.x)[axis] = (real)(distributed_grid_steps((&read.position.x)[axis]) + steps[axis]) /
				SUBSTEP_POSITION_SCALE;
		}
	}
	{
		struct
		{
			short small_bit;
			short whole_bit;
			struct distributed_vector *vector;
		} vectors[2];
		short vector_index;

		vectors[0].small_bit = _unit_difference_velocity_small_bit;
		vectors[0].whole_bit = _unit_difference_velocity_bit;
		vectors[0].vector = &read.velocity;
		vectors[1].small_bit = _unit_difference_forward_small_bit;
		vectors[1].whole_bit = _unit_difference_forward_bit;
		vectors[1].vector = &read.forward;
		for (vector_index = 0; vector_index < 2; vector_index++)
		{
			if (TEST_FLAG(parts, vectors[vector_index].small_bit))
			{
				signed char small[3];

				if (!distributed_take(&cursor, end, small, sizeof(small)))
					return 0;
				vectors[vector_index].vector->i = (short)(vectors[vector_index].vector->i + small[0]);
				vectors[vector_index].vector->j = (short)(vectors[vector_index].vector->j + small[1]);
				vectors[vector_index].vector->k = (short)(vectors[vector_index].vector->k + small[2]);
			}
			else if (TEST_FLAG(parts, vectors[vector_index].whole_bit) &&
				!distributed_take(&cursor, end, vectors[vector_index].vector, sizeof(*vectors[vector_index].vector)))
			{
				return 0;
			}
		}
	}
	if (TEST_FLAG(parts, _unit_difference_up_bit) && !distributed_take(&cursor, end, &read.up, sizeof(read.up)))
		return 0;
	if (TEST_FLAG(parts, _unit_difference_predicted_small_bit))
	{
		signed char small;

		if (!distributed_take(&cursor, end, &small, sizeof(small)))
			return 0;
		read.predicted_time = (short)(word)((word)read.predicted_time + (word)(short)small);
	}
	else if (TEST_FLAG(parts, _unit_difference_predicted_bit) &&
		!distributed_take(&cursor, end, &read.predicted_time, sizeof(read.predicted_time)))
	{
		return 0;
	}
	if ((TEST_FLAG(parts, _unit_difference_vitality_bit) &&
			(!distributed_take(&cursor, end, &read.body_vitality, sizeof(read.body_vitality)) ||
				!distributed_take(&cursor, end, &read.shield_vitality, sizeof(read.shield_vitality)))) ||
		(TEST_FLAG(parts, _unit_difference_damage_bit) &&
			(!distributed_take(&cursor, end, &read.current_body_damage, sizeof(read.current_body_damage)) ||
				!distributed_take(&cursor, end, &read.recent_body_damage, sizeof(read.recent_body_damage)) ||
				!distributed_take(&cursor, end, &read.current_shield_damage, sizeof(read.current_shield_damage)) ||
				!distributed_take(&cursor, end, &read.recent_shield_damage, sizeof(read.recent_shield_damage)))) ||
		(TEST_FLAG(parts, _unit_difference_powerups_bit) &&
			!distributed_take(&cursor, end, read.powerup_durations, sizeof(read.powerup_durations))) ||
		(TEST_FLAG(parts, _unit_difference_camouflage_bit) &&
			(!distributed_take(&cursor, end, &read.unit_flags, sizeof(read.unit_flags)) ||
				!distributed_take(&cursor, end, &read.active_camouflage, sizeof(read.active_camouflage)))))
	{
		return 0;
	}
	/* (the deck part: present, whole and of a vehicle this machine has, or
	none; else no state) */
	if (form == _unit_difference_form_deck && !distributed_unit_deck_take(&cursor, end, &read))
		return 0;
	if (!base)
	{
		*known = FALSE;
		return (word)(cursor - buffer);
	}
	/* (as the whole state would have come: the parts its flags leave out at
	their defaults, every value as a whole state's checks have it) */
	distributed_unit_state_as_written(&read, TEST_FLAG(read.flags, _distributed_unit_predicted_bit), state);
	return (word)(cursor - buffer);
}

/* ---------- the tick states' entries joined
To an OpenH1 client, unless debug.network_forms_before
(_distributed_message_unit_state_differences_joined): the entries of a
_distributed_message_unit_state_differences message one after another in
bits, no byte left part empty between them, each head written against the
entry's before it in the message. A packed difference: 1, its player (1:
the one after the entry before's, else 0 and its 8 bits), the host's ticks
since its base (1: the packed entry before's, else 0 and its 5 bits), its
deck bit, its parts (1: the packed entry before's, else 0 and its 8 bits and
the next 8 where its more bit says), the rest of its bits as they were, and
its deck part (where its deck bit says: 1 and its bytes for a deck, 0 for
none). A whole state: 0, its bytes' count in 8 bits and its bytes. The
client makes the message of the entries back, every byte as it was, and
takes it as it would have come (distributed_unit_differences_unjoin) */
struct distributed_unit_joining
{
	short player_index;
	byte age;
	boolean parts_valid;
	word parts;
};

typedef char unit_joined_whole_assert[DISTRIBUTED_UNIT_STATE_MAXIMUM_SIZE <= 255 ? 1 : -1];

static void distributed_unit_joining_begin(
	struct distributed_unit_joining *joining)
{
	joining->player_index = NONE;
	joining->age = 0;
	joining->parts_valid = FALSE;
	joining->parts = 0;
}

/* a packed difference's parts past its parts' flags, taken and passed over
as distributed_unit_packed_read takes them: FALSE where they run past */
static boolean distributed_unit_packed_skip(
	struct network_bits *bits,
	word parts)
{
	long values[4];
	short axis;

	if (TEST_FLAG(parts, _unit_packed_flags_bit))
		network_bits_take(bits, 8);
	if (TEST_FLAG(parts, _unit_packed_killer_bit))
		network_bits_take(bits, 8);
	if (TEST_FLAG(parts, _unit_packed_unit_bit))
		network_bits_take(bits, 32);
	if (TEST_FLAG(parts, _unit_packed_riding_bit))
	{
		network_bits_take(bits, 32);
		network_bits_take(bits, 16);
	}
	if (TEST_FLAG(parts, _unit_packed_position_bit))
		network_bits_take_group(bits, values, 3);
	if (TEST_FLAG(parts, _unit_packed_velocity_bit))
		network_bits_take_group(bits, values, 3);
	if (TEST_FLAG(parts, _unit_packed_forward_bit))
	{
		/* (network_bits_take_unit_vector's, its parts separate) */
		short largest = (short)network_bits_take(bits, 2);

		if (largest != NETWORK_BITS_UNIT_WHOLE)
		{
			network_bits_take(bits, 1);
			network_bits_take(bits, NETWORK_BITS_UNIT_REST_BITS);
		}
		for (axis = 0; axis < (largest == NETWORK_BITS_UNIT_WHOLE ? 3 : 2); axis++)
			network_bits_take_group(bits, values, 1);
	}
	if (TEST_FLAG(parts, _unit_packed_up_bit))
	{
		for (axis = 0; axis < 3; axis++)
			network_bits_take(bits, 16);
	}
	if (TEST_FLAG(parts, _unit_packed_predicted_bit))
		network_bits_take_group(bits, values, 1);
	if (TEST_FLAG(parts, _unit_packed_vitality_bit))
		network_bits_take_group(bits, values, 2);
	if (TEST_FLAG(parts, _unit_packed_damage_bit))
		network_bits_take_group(bits, values, 4);
	if (TEST_FLAG(parts, _unit_packed_powerups_bit))
	{
		for (axis = 0; axis < NUMBER_OF_PLAYER_POWERUPS; axis++)
			network_bits_take(bits, 16);
	}
	if (TEST_FLAG(parts, _unit_packed_camouflage_bit))
		network_bits_take(bits, 16);
	return !bits->failed;
}

/* count bits from one to the other */
static void distributed_bits_copy(
	struct network_bits *to,
	struct network_bits *from,
	long count)
{
	while (count > 0 && !from->failed && !to->failed)
	{
		short chunk = (short)MIN(count, 32);

		network_bits_put(to, network_bits_take(from, chunk), chunk);
		count -= chunk;
	}
}

/* (the host) a tick state's entry (distributed_unit_difference_write's
bytes) after the one before, joined: FALSE where it does not fit the bits
(or is none of the entries the writer makes) */
static boolean distributed_unit_entry_join(
	struct distributed_unit_joining *joining,
	byte const *entry,
	word size,
	struct network_bits *bits)
{
	struct network_bits body;
	byte age;
	boolean deck;
	byte player_index;
	word parts;
	long start;
	long length;
	byte const *cursor;
	byte const *end = entry + size;
	short index;

	if (size < 2)
		return FALSE;
	if (!TEST_FLAG(entry[0], UNIT_PACKED_FORM_BIT))
	{
		if (entry[0] != _unit_difference_form_whole || size - 1 > 255)
			return FALSE;
		network_bits_put(bits, 0, 1);
		network_bits_put(bits, (unsigned long)(size - 1), 8);
		for (index = 1; index < (short)size; index++)
			network_bits_put(bits, entry[index], 8);
		joining->player_index = entry[1];
		return !bits->failed;
	}
	age = (byte)(entry[0] & UNIT_PACKED_AGE_MASK);
	deck = TEST_FLAG(entry[0], UNIT_PACKED_DECK_BIT);
	player_index = entry[1];
	if (size < 3 || (entry[0] & ~(FLAG(UNIT_PACKED_FORM_BIT) | FLAG(UNIT_PACKED_DECK_BIT) | UNIT_PACKED_AGE_MASK)) ||
		age == 0)
	{
		return FALSE;
	}
	network_bits_begin_read(&body, entry + 2, size - 2);
	parts = (word)network_bits_take(&body, 8);
	if (TEST_FLAG(parts, _unit_packed_more_bit))
		parts |= (word)(network_bits_take(&body, 8) << 8);
	start = body.position;
	if (!distributed_unit_packed_skip(&body, parts))
		return FALSE;
	length = body.position - start;
	cursor = entry + 2 + network_bits_bytes(&body);
	/* (its deck part, as the bytes after its bits have it, and nothing past) */
	if (deck)
	{
		if (cursor >= end || *cursor > 1 || end - cursor != 1 + (*cursor ? DISTRIBUTED_DECK_SIZE : 0))
			return FALSE;
	}
	else if (cursor != end)
		return FALSE;
	network_bits_put(bits, 1, 1);
	if (player_index == joining->player_index + 1)
		network_bits_put(bits, 1, 1);
	else
	{
		network_bits_put(bits, 0, 1);
		network_bits_put(bits, player_index, 8);
	}
	if (age == joining->age)
		network_bits_put(bits, 1, 1);
	else
	{
		network_bits_put(bits, 0, 1);
		network_bits_put(bits, age, 5);
	}
	network_bits_put(bits, deck ? 1 : 0, 1);
	if (joining->parts_valid && parts == joining->parts)
		network_bits_put(bits, 1, 1);
	else
	{
		network_bits_put(bits, 0, 1);
		network_bits_put(bits, parts & 0xFF, 8);
		if (TEST_FLAG(parts, _unit_packed_more_bit))
			network_bits_put(bits, parts >> 8, 8);
	}
	network_bits_begin_read(&body, entry + 2, size - 2);
	body.position = start;
	distributed_bits_copy(bits, &body, length);
	if (deck)
	{
		network_bits_put(bits, *cursor, 1);
		for (index = 1; index < (short)(end - cursor); index++)
			network_bits_put(bits, cursor[index], 8);
	}
	joining->player_index = player_index;
	joining->age = age;
	joining->parts = parts;
	joining->parts_valid = TRUE;
	return !bits->failed && !body.failed;
}

/* (a client) the entry after the one before, from its joined bits, as its
bytes were (no more than room): their count, 0 for none that make one */
static word distributed_unit_entry_unjoin(
	struct distributed_unit_joining *joining,
	struct network_bits *bits,
	byte *entry,
	word room)
{
	struct network_bits body;
	long player_index;
	byte age;
	boolean deck;
	word parts;
	long start;
	byte *cursor;
	short index;

	if (!network_bits_take(bits, 1))
	{
		word length = (word)network_bits_take(bits, 8);

		if (bits->failed || length < 1 || 1 + length > room)
			return 0;
		entry[0] = _unit_difference_form_whole;
		for (index = 1; index <= (short)length; index++)
			entry[index] = (byte)network_bits_take(bits, 8);
		joining->player_index = entry[1];
		return bits->failed ? 0 : (word)(1 + length);
	}
	player_index = network_bits_take(bits, 1) ? joining->player_index + 1 : (long)network_bits_take(bits, 8);
	age = network_bits_take(bits, 1) ? joining->age : (byte)network_bits_take(bits, 5);
	deck = network_bits_take(bits, 1) != 0;
	if (network_bits_take(bits, 1))
	{
		if (!joining->parts_valid)
			return 0;
		parts = joining->parts;
	}
	else
	{
		parts = (word)network_bits_take(bits, 8);
		if (TEST_FLAG(parts, _unit_packed_more_bit))
			parts |= (word)(network_bits_take(bits, 8) << 8);
	}
	if (bits->failed || player_index < 0 || player_index > 255 || age == 0 || room < 3)
		return 0;
	entry[0] = (byte)(FLAG(UNIT_PACKED_FORM_BIT) | (deck ? FLAG(UNIT_PACKED_DECK_BIT) : 0) | age);
	entry[1] = (byte)player_index;
	network_bits_begin_write(&body, entry + 2, room - 2);
	network_bits_put(&body, parts & 0xFF, 8);
	if (TEST_FLAG(parts, _unit_packed_more_bit))
		network_bits_put(&body, parts >> 8, 8);
	/* (its bits' end found as they are read, then copied) */
	start = bits->position;
	if (!distributed_unit_packed_skip(bits, parts))
		return 0;
	{
		long length = bits->position - start;

		bits->position = start;
		distributed_bits_copy(&body, bits, length);
	}
	if (body.failed || bits->failed)
		return 0;
	cursor = entry + 2 + network_bits_bytes(&body);
	if (deck)
	{
		byte present = (byte)network_bits_take(bits, 1);
		short count = (short)(1 + (present ? DISTRIBUTED_DECK_SIZE : 0));

		if (cursor + count > entry + room)
			return 0;
		*cursor++ = present;
		for (index = 1; index < count; index++)
			*cursor++ = (byte)network_bits_take(bits, 8);
	}
	joining->player_index = (short)player_index;
	joining->age = age;
	joining->parts = parts;
	joining->parts_valid = TRUE;
	return bits->failed ? 0 : (word)(cursor - entry);
}

/* (a client) a joined message made the message of its entries back, into
unjoined (maximum bytes): its size, 0 for none that make one */
static word distributed_unit_differences_unjoin(
	void const *message,
	word size,
	void *unjoined,
	word maximum)
{
	struct distributed_message_header header;
	struct distributed_unit_joining joining;
	struct network_bits bits;
	word used = sizeof(header);
	short index;

	if (size < sizeof(header) || maximum < sizeof(header))
		return 0;
	csmemcpy(&header, message, sizeof(header));
	network_bits_begin_read(&bits, (byte const *)message + sizeof(header), size - sizeof(header));
	distributed_unit_joining_begin(&joining);
	for (index = 0; index < header.count; index++)
	{
		word entry_size = distributed_unit_entry_unjoin(&joining, &bits, (byte *)unjoined + used,
			(word)(maximum - used));

		if (!entry_size)
			return 0;
		used = (word)(used + entry_size);
	}
	header.type = _distributed_message_unit_state_differences;
	csmemcpy(unjoined, &header, sizeof(header));
	return used;
}

/* moves the unit toward the state (at position) if it is further than
tolerance from it: within blend_distance part of the way, further all of it,
no faster than maximum_speed across and up and maximum_fall_speed down (0
for any); a negative tolerance always reconciles; FALSE for a state that cannot be */
static boolean distributed_apply_state(
	long unit_index,
	struct distributed_unit_state const *state,
	real_point3d const *position,
	real_vector3d const *velocity,
	real tolerance,
	real blend_distance,
	real maximum_speed,
	real maximum_fall_speed)
{
	struct object_datum *object = object_get(unit_index);
	real_vector3d error;
	real_vector3d taken_velocity;
	real_vector3d forward;
	real_vector3d up;

	if (velocity)
		taken_velocity = *velocity;
	else if (state->fine)
		taken_velocity = state->fine_velocity;
	else
		distributed_vector_unpack(&state->velocity, DISTRIBUTED_VELOCITY_SCALE, &taken_velocity);
	distributed_vector_unpack(&state->forward, DISTRIBUTED_UNIT_SCALE, &forward);
	distributed_vector_unpack(&state->up, DISTRIBUTED_UNIT_SCALE, &up);
	if (!distributed_point_valid(position, UNIT_WORLD_BOUND) || !distributed_axes_make_valid(&forward, &up))
		return FALSE;
	if (maximum_speed > 0.0f)
	{
		real rise = taken_velocity.k > 0.0f ? taken_velocity.k : 0.0f;
		real speed = (real)sqrt(taken_velocity.i * taken_velocity.i + taken_velocity.j * taken_velocity.j + rise * rise);

		if (speed > maximum_speed)
		{
			taken_velocity.i *= maximum_speed / speed;
			taken_velocity.j *= maximum_speed / speed;
			if (taken_velocity.k > 0.0f)
				taken_velocity.k *= maximum_speed / speed;
		}
		if (maximum_fall_speed > 0.0f && taken_velocity.k < -maximum_fall_speed)
			taken_velocity.k = -maximum_fall_speed;
	}
	/* (a deck-frame take also commits velocity when the position is exact) */
	if (velocity)
		object->object.translational_velocity = *velocity;
	error.i = position->x - object->object.position.x;
	error.j = position->y - object->object.position.y;
	error.k = position->z - object->object.position.z;
	/* A scripted player can turn without moving. Input prediction cannot
	recover that orientation, even when position already agrees. */
	if (tolerance >= 0.0f && !state->scripted_pose && error.i * error.i + error.j * error.j + error.k * error.k <= tolerance * tolerance)
		return TRUE;
	if (network_objects_reconcile(unit_index, position, &forward, &up, &taken_velocity, NULL, blend_distance, _network_vehicle_write_state))
		distributed_statistics.corrections++;
	return TRUE;
}

/* the elevator a unit stands on this tick, or NONE. A remembered elevator
lasts after a jump. Only a current floor contact allows ignoring a height
difference caused by the platforms' different phases. biped_update_moving
(bipeds.c) sets elevator_ticks to 60 each tick the biped's physics finds it
on an elevator (among what it collides with), and counts it down from then
on; on the ground (not airborne) with it found this tick, it stands on it.
(Not by its support surface: that is a structure BSP's surface, and NONE on
a machine's floor, bipeds.c's physics.) */
static long distributed_supported_elevator(
	long unit_index)
{
	struct biped_datum *biped = (struct biped_datum *)object_try_and_get_and_verify_type(unit_index,
		_object_mask_biped);
	struct device_datum *elevator;

	if (!biped || TEST_FLAG(biped->biped.flags, _biped_airborne_bit) || biped->biped.elevator_ticks != 60)
		return NONE;
	elevator = (struct device_datum *)object_try_and_get_and_verify_type(biped->biped.elevator_object_index,
		_object_mask_machine);
	return elevator ? biped->biped.elevator_object_index : NONE;
}

/* (a client) another player's unit standing on an elevator here, and the
host's word on it no further than its platform's phase lag up or down: the
height left to this machine's floor, as its own player's is
(distributed_correct_own_unit). The host's word has it on the host's
elevator, which is apart from this machine's by what the platform travels in
the trip between them; put there, the unit is pulled into the floor or off
it each tick, and drawn gliding from where it was, those glides adding up
(a rider drawn up to half a world unit off the platform, jumping when the
floor puts it back). TRUE when the height is kept (error.k made 0) */
static boolean distributed_remote_rider_height_kept(
	long unit_index,
	real_vector3d *error)
{
	if (distributed_supported_elevator(unit_index) == NONE ||
		error->i * error->i + error->j * error->j > REMOTE_BLEND_DISTANCE * REMOTE_BLEND_DISTANCE ||
		!(error->k >= -ELEVATOR_PHASE_TOLERANCE && error->k <= ELEVATOR_PHASE_TOLERANCE))
	{
		return FALSE;
	}
	error->k = 0.0f;
	return TRUE;
}

/* whether a state's deck part is whole here: its vehicle one this machine has, its node one of that vehicle's */
static boolean distributed_deck_whole(
	struct distributed_unit_state const *state)
{
	return state->deck_present &&
		vehicle_riding_deck_valid(&state->deck, biped_riding_vehicle_node_count(state->deck.vehicle_index));
}

/* a remote rider's place belongs to this machine's copy of its deck */
static void distributed_apply_remote_unit(
	long unit_index,
	struct distributed_unit_state const *state)
{
	struct vehicle_riding_deck const *deck = &state->deck;
	real_point3d target;
	real_point3d base;
	real_point3d target_base;
	real_vector3d frame;
	real_vector3d velocity;
	real height;
	real width;

	/* (the host's cabin verdict is taken before any branch below can return: a rider within tolerance carries it too) */
	biped_riding_cabin_host(unit_index, distributed_deck_whole(state) ? deck : NULL, TRUE);
	if (state->deck_present && deck->ticks == RIDING_TICKS &&
		vehicle_riding_deck_valid(deck, biped_riding_vehicle_node_count(deck->vehicle_index)) &&
		biped_riding_deck_position(unit_index, deck, &target))
	{
		biped_get_physics_pill(unit_index, &base, &height, &width);
		/* (the frame speed is measured at the target pill base, not the object origin) */
		target_base.x = target.x + base.x - object_get(unit_index)->object.position.x;
		target_base.y = target.y + base.y - object_get(unit_index)->object.position.y;
		target_base.z = target.z + base.z - object_get(unit_index)->object.position.z;
		if (biped_riding_frame_velocity(unit_index, deck, &target_base, &frame))
		{
			struct vehicle_riding_state riding;
			real_point3d before = object_get(unit_index)->object.position;
			real tolerance = REMOTE_CORRECTION_TOLERANCE;
			boolean same_window = biped_riding_get_state(unit_index, &riding) && riding.ticks > 0 &&
				riding.object_index == deck->vehicle_index && riding.node_index == deck->node_index;

			if (same_window)
			{
				real_point3d place;

				/* (only the saved-frame error decides a correction in this window) */
				tolerance = -1.0f;
				/* (the base has not yet taken the motion since this snapshot) */
				vehicle_riding_point_to_local(&riding.vehicle_position, &riding.vehicle_forward,
					&riding.vehicle_up, &base, &place);
				if (distance_squared3d(&place, &deck->place) <=
					REMOTE_CORRECTION_TOLERANCE * REMOTE_CORRECTION_TOLERANCE)
				{
					target = before;
					tolerance = 0.0f;
				}
			}
			add_vectors3d(&deck->velocity, &frame, &velocity);
			/* (an unchanged unit keeps the carry its current window has not taken yet) */
			if (distributed_apply_state(unit_index, state, &target, &velocity, tolerance,
				REMOTE_BLEND_DISTANCE, 0.0f, 0.0f) &&
				(!same_window || tolerance < 0.0f))
			{
				biped_riding_take_deck(unit_index, deck);
				/* (a window this word opened has no cabin yet: the verdict seeds it) */
				biped_riding_cabin_host(unit_index, deck, TRUE);
			}
			return;
		}
	}
	else if (state->deck_present && deck->ticks < RIDING_TICKS &&
		vehicle_riding_deck_valid(deck, biped_riding_vehicle_node_count(deck->vehicle_index)))
	{
		/* (in the air the host's own place stands: the window's anchor is the body's, taken after) */
		distributed_vector_unpack(&state->velocity, DISTRIBUTED_VELOCITY_SCALE, &velocity);
		distributed_apply_state(unit_index, state, &state->position, &velocity, REMOTE_CORRECTION_TOLERANCE,
			REMOTE_BLEND_DISTANCE, 0.0f, 0.0f);
		biped_riding_take_deck(unit_index, deck);
		biped_riding_cabin_host(unit_index, deck, TRUE);
		return;
	}
	biped_riding_drop(unit_index);
	distributed_apply_state(unit_index, state, &state->position, NULL, REMOTE_CORRECTION_TOLERANCE,
		REMOTE_BLEND_DISTANCE, 0.0f, 0.0f);
}

/* (a client) where its own players' units are this tick, noted */
static void distributed_note_own_positions(
	void)
{
	short local_player_index;

	for (local_player_index = 0; local_player_index < MAXIMUM_LOCAL_PLAYERS; local_player_index++)
	{
		long player_index = local_player_get_player_index(local_player_index);
		struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;
		long unit_index = distributed_living_unit(player);
		struct distributed_own_position *own =
			&distributed_own_positions[local_player_index][game_time_get() & (OWN_POSITION_TICKS - 1)];
		struct distributed_own_position const *previous =
			&distributed_own_positions[local_player_index][(game_time_get() - 1) & (OWN_POSITION_TICKS - 1)];
		boolean continued;

		/* (not riding: a rider's position is its seat's) */
		if (unit_index != NONE && object_get(unit_index)->object.parent_object_index != NONE)
			unit_index = NONE;
		own->time = game_time_get();
		own->unit_index = unit_index;
		own->elevator_index = unit_index != NONE ? distributed_supported_elevator(unit_index) : NONE;
		own->deck_present = unit_index != NONE && biped_riding_deck(unit_index, &own->deck);
		continued = previous->time == game_time_get() - 1 && previous->unit_index == unit_index &&
			previous->deck_present && own->deck_present && previous->deck.vehicle_index == own->deck.vehicle_index;
		if (own->deck_present && !continued)
			distributed_own_windows[local_player_index]++;
		if (own->deck_present && own->deck.ticks < RIDING_TICKS &&
			(!continued || previous->deck.ticks == RIDING_TICKS))
			distributed_own_air_episodes[local_player_index]++;
		own->window = distributed_own_windows[local_player_index];
		own->air_episode = distributed_own_air_episodes[local_player_index];
		own->air_baseline_valid = TRUE;
		if (unit_index != NONE)
			own->position = object_get(unit_index)->object.position;
	}
}

/* (a client) where its copies of the other clients' players are as this
tick ends (substep_index NONE) or as a sub-step of it but the last does,
noted by the input of their client's tick the tick runs (an OpenH1 game of
several sub-steps a tick, where the host's word on them names that tick and
sub-step: distributed_correct_remote_unit) */
static void distributed_note_remote_positions(
	short substep_index)
{
	short player_index;

	if (!network_substeps_active() || substep_index < NONE || substep_index >= MAXIMUM_SIM_SUBSTEPS - 1)
		return;
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		struct player_datum *player = distributed_player(player_index);
		long unit_index = distributed_living_unit(player);
		long key = network_substeps_forwarded_key(player_index);
		struct distributed_remote_position *noted;

		if (unit_index == NONE || player->local_player_index != NONE || key == NONE ||
			object_get(unit_index)->object.parent_object_index != NONE)
		{
			continue;
		}
		noted = substep_index == NONE ?
			&distributed_remote_positions[player_index][key & (REMOTE_POSITION_TICKS - 1)] :
			&distributed_remote_substep_positions[player_index][key & (REMOTE_POSITION_TICKS - 1)][substep_index];
		noted->key = key;
		noted->unit_index = unit_index;
		noted->position = object_get(unit_index)->object.position;
		noted->velocity = object_get(unit_index)->object.translational_velocity;
	}
}

/* (a client) another client's player's unit where the host has it, as its
own player's is (distributed_correct_own_unit): the host's word names the
end of their client's tick that its copy stands for, and this machine's
copy is compared with where it had it after running the input of that tick
(a forwarded input runs ahead of the host's word, which is not pulled back:
NETCODE.md, "Remote players against their history"); a word of one of the
host's sub-steps (substep_index, else NONE) with where it had it as that
sub-step of the tick ended. Further apart than REMOTE_CORRECTION_TOLERANCE,
moved by the difference, keeping what it has done since (and its facing);
FALSE where it has no such tick (another kind of input drives it, or none
noted), to be put where the host has it */
static boolean distributed_correct_remote_unit(
	short player_index,
	long unit_index,
	struct distributed_unit_state const *state,
	short substep_index)
{
	struct distributed_remote_position *noted;
	struct distributed_unit_state corrected;
	struct object_datum *object = object_get(unit_index);
	real_point3d position;
	real_vector3d error;
	long key;
	long time;
	short index;
	short substep;

	if (!TEST_FLAG(state->flags, _distributed_unit_predicted_bit) || !network_substeps_active() ||
		player_index < 0 || player_index >= MAXIMUM_TRACKED_PLAYERS || substep_index < NONE ||
		substep_index >= MAXIMUM_SIM_SUBSTEPS - 1)
	{
		return FALSE;
	}
	key = network_substeps_forwarded_key(player_index);
	if (key == NONE)
		return FALSE;
	/* (the tick named in 16 bits, near the input this machine runs: the
	input of the tick before it) */
	time = key + (short)(word)((word)state->predicted_time - (word)key) - 1;
	noted = substep_index == NONE ?
		&distributed_remote_positions[player_index][time & (REMOTE_POSITION_TICKS - 1)] :
		&distributed_remote_substep_positions[player_index][time & (REMOTE_POSITION_TICKS - 1)][substep_index];
	if (noted->key != time || noted->unit_index != unit_index)
		return FALSE;
	error.i = state->position.x - noted->position.x;
	error.j = state->position.y - noted->position.y;
	error.k = state->position.z - noted->position.z;
	distributed_remote_rider_height_kept(unit_index, &error);
	if (!(error.i * error.i + error.j * error.j + error.k * error.k >
		REMOTE_CORRECTION_TOLERANCE * REMOTE_CORRECTION_TOLERANCE))
	{
		/* (the tests' reports) */
		if (distance_squared3d(&state->position, &object->object.position) >
			REMOTE_CORRECTION_TOLERANCE * REMOTE_CORRECTION_TOLERANCE)
		{
			distributed_statistics.remote_history_kept++;
		}
		return TRUE;
	}
	distributed_statistics.remote_history_corrections++;
	distributed_statistics.remote_corrections++;
	/* (from where it is, by the difference; its speed by the host's
	difference of it, and its facing its own, which its latest input gave) */
	corrected = *state;
	position.x = object->object.position.x + error.i;
	position.y = object->object.position.y + error.j;
	position.z = object->object.position.z + error.k;
	{
		real_vector3d velocity;

		if (state->fine)
			velocity = state->fine_velocity;
		else
			distributed_vector_unpack(&state->velocity, DISTRIBUTED_VELOCITY_SCALE, &velocity);
		corrected.fine = TRUE;
		corrected.fine_velocity.i = object->object.translational_velocity.i + velocity.i - noted->velocity.i;
		corrected.fine_velocity.j = object->object.translational_velocity.j + velocity.j - noted->velocity.j;
		corrected.fine_velocity.k = object->object.translational_velocity.k + velocity.k - noted->velocity.k;
	}
	distributed_vector_pack(&object->object.forward, DISTRIBUTED_UNIT_SCALE, &corrected.forward);
	distributed_vector_pack(&object->object.up, DISTRIBUTED_UNIT_SCALE, &corrected.up);
	{
		real_point3d before = object->object.position;

		distributed_apply_state(unit_index, &corrected, &position, NULL, 0.0f, REMOTE_BLEND_DISTANCE, 0.0f, 0.0f);
		/* (the ticks noted since moved as it was, not corrected again) */
		error.i = object->object.position.x - before.x;
		error.j = object->object.position.y - before.y;
		error.k = object->object.position.z - before.z;
	}
	for (index = 0; index < REMOTE_POSITION_TICKS; index++)
	{
		struct distributed_remote_position *other = &distributed_remote_positions[player_index][index];

		if (other->unit_index == unit_index && other->key != NONE && other->key >= time)
		{
			other->position.x += error.i;
			other->position.y += error.j;
			other->position.z += error.k;
		}
		/* (and the sub-steps since: of the ticks after, and of this one from
		the sub-step named) */
		for (substep = 0; substep < MAXIMUM_SIM_SUBSTEPS - 1; substep++)
		{
			other = &distributed_remote_substep_positions[player_index][index][substep];
			if (other->unit_index == unit_index && other->key != NONE &&
				(other->key > time || (other->key == time && substep_index != NONE && substep >= substep_index)))
			{
				other->position.x += error.i;
				other->position.y += error.j;
				other->position.z += error.k;
			}
		}
	}
	return TRUE;
}

/* (a client) whether the tick a host's word of its own player answers (the
echoed one) was in the window the player is in now: a word of an older window
of the same vehicle says nothing of this one, nor does a jump's word of an
older air episode; none without an echoed tick */
static boolean distributed_own_window_current(
	struct player_datum const *player,
	long unit_index,
	struct distributed_unit_state const *state)
{
	short local_player_index = player->local_player_index;
	struct vehicle_riding_deck current_deck;
	struct distributed_own_position const *own;
	long now = game_time_get();
	long time;

	if (!TEST_FLAG(state->flags, _distributed_unit_predicted_bit) ||
		local_player_index < 0 || local_player_index >= MAXIMUM_LOCAL_PLAYERS)
		return FALSE;
	time = now - (long)(word)((word)now - (word)state->predicted_time);
	own = &distributed_own_positions[local_player_index][time & (OWN_POSITION_TICKS - 1)];
	if (own->time != time || own->unit_index != unit_index)
		return FALSE;
	return !own->deck_present || (own->window == distributed_own_windows[local_player_index] &&
		(state->deck.ticks >= RIDING_TICKS ||
		own->air_episode == distributed_own_air_episodes[local_player_index]) &&
		biped_riding_deck(unit_index, &current_deck) && current_deck.vehicle_index == own->deck.vehicle_index);
}

/* an airborne word needs an actual deck capture, never the pre-acquisition shortcut */
static boolean distributed_own_episode_current(
	struct player_datum const *player,
	long unit_index,
	struct distributed_unit_state const *state)
{
	short local_player_index = player->local_player_index;
	struct distributed_own_position const *own;
	long now = game_time_get();
	long time;

	if (!state->deck_present || !distributed_own_window_current(player, unit_index, state))
		return FALSE;
	time = now - (long)(word)((word)now - (word)state->predicted_time);
	own = &distributed_own_positions[local_player_index][time & (OWN_POSITION_TICKS - 1)];
	return own->deck_present && own->deck.vehicle_index == state->deck.vehicle_index;
}

/* (a client) its own riding player's unit, where the host has it on the deck
this machine has it riding too, when the state carries no tick of this
machine's own to compare with: judged by its place on the deck, never by the
world places of two copies of a moving vehicle, which a round trip's lag
holds apart by more than the tolerance. False when the unit or the state is
not of one deck (the world correction is then what is left) */
static boolean distributed_correct_own_unechoed_rider(
	long unit_index,
	struct distributed_unit_state const *state)
{
	struct vehicle_riding_state riding;
	struct vehicle_riding_deck current_deck;
	struct vehicle_riding_deck target_deck;
	struct object_datum *object = object_get(unit_index);
	real_vector3d deck_error;
	real_vector3d frame;
	real_vector3d velocity;
	real_point3d before = object->object.position;
	real_point3d position;
	real_point3d base;
	real height;
	real width;

	if (!distributed_deck_whole(state) || state->deck.ticks != RIDING_TICKS ||
		!biped_riding_get_state(unit_index, &riding) || !vehicle_riding_is_riding(&riding) ||
		!biped_riding_deck(unit_index, &current_deck) || current_deck.ticks != RIDING_TICKS ||
		current_deck.vehicle_index != state->deck.vehicle_index || current_deck.node_index != state->deck.node_index)
		return FALSE;
	vector_from_points3d(&current_deck.place, &state->deck.place, &deck_error);
	if (!(magnitude_squared3d(&deck_error) > LOCAL_CORRECTION_TOLERANCE * LOCAL_CORRECTION_TOLERANCE))
		return TRUE;
	target_deck = current_deck;
	target_deck.place.x += deck_error.i;
	target_deck.place.y += deck_error.j;
	target_deck.place.z += deck_error.k;
	if (!biped_riding_deck_position(unit_index, &target_deck, &position))
		return TRUE;
	biped_get_physics_pill(unit_index, &base, &height, &width);
	base.x += position.x - before.x;
	base.y += position.y - before.y;
	base.z += position.z - before.z;
	if (!biped_riding_frame_velocity(unit_index, &target_deck, &base, &frame))
		return TRUE;
	add_vectors3d(&state->deck.velocity, &frame, &velocity);
	if (!distributed_apply_state(unit_index, state, &position, &velocity, LOCAL_CORRECTION_TOLERANCE, 0.0f, 0.0f, 0.0f))
		return TRUE;
	biped_riding_rebase(unit_index);
	return TRUE;
}

/* (a client) its own player's unit where the host has it, if that is
further than a tolerance from where this machine had it at the tick the
host has it at (its own prediction come back): moved by the difference,
keeping what it has done since (no rubber band a round trip long); without
that tick, from where it is */
static void distributed_correct_own_unit(
	struct player_datum const *player,
	long unit_index,
	struct distributed_unit_state const *state)
{
	short local_player_index = player->local_player_index;
	real_point3d position = state->position;
	struct vehicle_riding_claim *claim = vehicle_riding_player_claim(state->player_index);
	long host_vehicle = state->deck_present ? state->deck.vehicle_index : NONE;
	short host_node = state->deck_present ? state->deck.node_index : NONE;
	boolean current_episode = distributed_own_episode_current(player, unit_index, state);

	/* (the host's cabin verdict is taken before any branch below can return: an echo within tolerance carries it too) */
	biped_riding_cabin_host(unit_index, distributed_deck_whole(state) ? &state->deck : NULL,
		state->deck_present && state->deck.ticks < RIDING_TICKS &&
		!TEST_FLAG(state->deck.flags, _vehicle_riding_deck_cabin_bit) ? current_episode :
		distributed_own_window_current(player, unit_index, state));
	biped_riding_air_verdict_host(unit_index, distributed_deck_whole(state) ? &state->deck : NULL, current_episode);
	/* (the host ended this claim, even when no standing-history branch will run) */
	if (claim && claim->taken && (claim->vehicle_index != host_vehicle || claim->node_index != host_node))
	{
		claim->taken = FALSE;
		claim->disagreement = 0;
	}

	/* (co-op: the host has its player in a BSP this machine hasn't loaded
	yet, the switch still on its way. Moved there, it would fall with no
	floor under it, so it stays on the floor it has until the BSP loads.
	Tested at the unit's middle, not its feet: a teleport can leave the feet
	a hair below the floor's plane, which is outside the BSP.) */
	if (network_coop_active())
	{
		struct object_datum *object = object_get(unit_index);
		real_point3d host_middle;

		host_middle.x = state->position.x + object->object.bounding_sphere_center.x - object->object.position.x;
		host_middle.y = state->position.y + object->object.bounding_sphere_center.y - object->object.position.y;
		host_middle.z = state->position.z + object->object.bounding_sphere_center.z - object->object.position.z;
		if (scenario_leaf_index_from_point(&host_middle) == NONE &&
			scenario_leaf_index_from_point(&object->object.bounding_sphere_center) != NONE)
		{
			return;
		}
	}
	if (!state->scripted_pose && TEST_FLAG(state->flags, _distributed_unit_predicted_bit) &&
		local_player_index >= 0 && local_player_index < MAXIMUM_LOCAL_PLAYERS)
	{
		long now = game_time_get();
		long time = now - (long)(word)((word)now - (word)state->predicted_time);
		struct distributed_own_position *own;

		/* (a tick this machine has not ended yet: the host, taking its input
		as its own tick begins, ran it as this machine runs it, which on a
		network quicker than the sub-steps ends first. Where this machine
		had the player last, PREDICTION_ECHO_LEAD_TICKS at most) */
		if ((short)(word)((word)state->predicted_time - (word)now) > 0 &&
			(short)(word)((word)state->predicted_time - (word)now) <= PREDICTION_ECHO_LEAD_TICKS)
		{
			time = now;
		}
		own = &distributed_own_positions[local_player_index][time & (OWN_POSITION_TICKS - 1)];
		if (own->time == time && own->unit_index == unit_index)
		{
			struct object_datum *object = object_get(unit_index);
			real_vector3d error;
			short index;
			struct vehicle_riding_deck current_deck;
			boolean current_present = biped_riding_deck(unit_index, &current_deck);
			boolean own_riding = own->deck_present && own->deck.ticks == RIDING_TICKS;
			boolean host_riding = state->deck_present && state->deck.ticks == RIDING_TICKS;
			boolean host_air = state->deck_present && state->deck.ticks > 0 && state->deck.ticks < RIDING_TICKS &&
				vehicle_riding_deck_valid(&state->deck, biped_riding_vehicle_node_count(host_vehicle));
			boolean dropping = FALSE;
			boolean air_claim = FALSE;
			boolean stale_window = own->deck_present && (own->window != distributed_own_windows[local_player_index] ||
				!current_present || current_deck.vehicle_index != own->deck.vehicle_index);

			/* (how long the host takes to have this machine's players, as
			the round trip is smoothed on the host) */
			if (distributed_own_round_trip <= 0.0f)
				distributed_own_round_trip = (real)(now - time);
			else
				distributed_own_round_trip += ((real)(now - time) - distributed_own_round_trip) / 8.0f;
			distributed_note_own_round_trip(time);
			if (host_air && current_present && current_deck.ticks == RIDING_TICKS &&
				current_episode && current_deck.vehicle_index == host_vehicle && claim && !claim->taken)
			{
				short grace = (short)MAX(SEAT_DISAGREEMENT_TICKS,
					(short)ceil(distributed_own_round_trip) + SEAT_DISAGREEMENT_SLACK_TICKS);
				struct vehicle_riding_claim pending;

				pending = *claim;
				/* (standing is not an air claim, even on the same vehicle and body node) */
				air_claim = vehicle_riding_claim_grace(&pending, NONE, NONE, host_vehicle, host_node, grace);
				if (air_claim)
				{
					pending.taken = FALSE;
					pending.disagreement = grace;
				}
				*claim = pending;
				if (!air_claim)
					return;
			}
			if ((own_riding || host_riding) && !host_air)
			{
				struct vehicle_riding_state riding;
				long own_vehicle = own->deck_present ? own->deck.vehicle_index : NONE;
				short own_node = own->deck_present ? own->deck.node_index : NONE;
				short grace = (short)MAX(SEAT_DISAGREEMENT_TICKS,
					(short)ceil(distributed_own_round_trip) + SEAT_DISAGREEMENT_SLACK_TICKS);

				/* (dead or seated units take no deck transaction) */
				if (!biped_riding_get_state(unit_index, &riding))
					return;
				/* (an old window can judge only the claim held now, never its historical place) */
				if (stale_window)
				{
					own_vehicle = current_present ? current_deck.vehicle_index : NONE;
					own_node = current_present ? current_deck.node_index : NONE;
					if (own_vehicle == host_vehicle && own_node == host_node)
						vehicle_riding_claim_grace(claim, own_vehicle, own_node, host_vehicle, host_node, grace);
				}
				if (host_riding && (host_vehicle != own_vehicle || host_node != own_node))
				{
					real_point3d target;
					real_point3d base;
					real_vector3d frame;
					real_vector3d velocity;
					real height;
					real width;
					struct vehicle_riding_claim pending;
					boolean taking;

					/* (crossing claims are never distances between two world frames) */
					if (!claim)
						return;
					pending = *claim;
					taking = vehicle_riding_claim_grace(&pending, own_vehicle, own_node, host_vehicle, host_node, grace);
					if (taking)
					{
						/* (expiry stays pending until both the position and riding state take) */
						pending.taken = FALSE;
						pending.disagreement = grace;
					}
					*claim = pending;
					if (taking &&
						vehicle_riding_deck_valid(&state->deck, biped_riding_vehicle_node_count(host_vehicle)) &&
						biped_riding_deck_position(unit_index, &state->deck, &target))
					{
						biped_get_physics_pill(unit_index, &base, &height, &width);
						base.x += target.x - object->object.position.x;
						base.y += target.y - object->object.position.y;
						base.z += target.z - object->object.position.z;
						if (biped_riding_frame_velocity(unit_index, &state->deck, &base, &frame))
						{
							add_vectors3d(&state->deck.velocity, &frame, &velocity);
							if (distributed_apply_state(unit_index, state, &target, &velocity, 0.0f, 0.0f, 0.0f, 0.0f) &&
								biped_riding_take_deck(unit_index, &state->deck))
							{
								pending.taken = TRUE;
								pending.disagreement = 0;
								*claim = pending;
							}
						}
					}
					return;
				}
				/* (an old acquisition cannot move or seed the current window) */
				if (stale_window)
					return;
				if (own_riding && host_riding && own_node == host_node)
				{
					struct vehicle_riding_deck target_deck = current_deck;
					real_vector3d deck_error;
					real_vector3d frame;
					real_vector3d velocity;
					real_point3d before = object->object.position;
					real_point3d base;
					real height;
					real width;

					vehicle_riding_claim_grace(claim, own_vehicle, own_node, host_vehicle, host_node, grace);
					if (current_deck.ticks != RIDING_TICKS || current_deck.node_index != own_node)
						return;
					vector_from_points3d(&own->deck.place, &state->deck.place, &deck_error);
					if (!(magnitude_squared3d(&deck_error) > LOCAL_CORRECTION_TOLERANCE * LOCAL_CORRECTION_TOLERANCE))
						return;
					target_deck.place.x += deck_error.i;
					target_deck.place.y += deck_error.j;
					target_deck.place.z += deck_error.k;
					if (!biped_riding_deck_position(unit_index, &target_deck, &position))
						return;
					biped_get_physics_pill(unit_index, &base, &height, &width);
					base.x += position.x - before.x;
					base.y += position.y - before.y;
					base.z += position.z - before.z;
					if (!biped_riding_frame_velocity(unit_index, &target_deck, &base, &frame))
						return;
					add_vectors3d(&state->deck.velocity, &frame, &velocity);
					if (!distributed_apply_state(unit_index, state, &position, &velocity, LOCAL_CORRECTION_TOLERANCE, 0.0f, 0.0f, 0.0f))
						return;
					biped_riding_rebase(unit_index);
					vector_from_points3d(&before, &object->object.position, &error);
					/* (both histories moved by this take, including ticks echoed later) */
					for (index = 0; index < OWN_POSITION_TICKS; index++)
					{
						struct distributed_own_position *noted = &distributed_own_positions[local_player_index][index];
						if (noted->unit_index != unit_index)
							continue;
						noted->position.x += error.i;
						noted->position.y += error.j;
						noted->position.z += error.k;
						if (noted->deck_present && noted->window == own->window && noted->deck.vehicle_index == own_vehicle)
						{
							noted->deck.place.x += deck_error.i;
							noted->deck.place.y += deck_error.j;
							noted->deck.place.z += deck_error.k;
						}
					}
					return;
				}
				if (own_riding && !state->deck_present)
				{
					biped_riding_drop(unit_index);
					dropping = TRUE;
				}
			}
			error.i = state->position.x - own->position.x;
			error.j = state->position.y - own->position.y;
			error.k = state->position.z - own->position.z;
			/* The host echoes our prediction on its own elevator's floor. If
			we still stand on that platform, a small height error is its phase
			lag, not player motion. Keep local floor contact; teleports across,
			a height error past the lag, a jump, a different platform and
			unpredicted states correct normally. */
			if (!dropping && !air_claim && own->elevator_index != NONE &&
				own->elevator_index == distributed_supported_elevator(unit_index) &&
				error.i * error.i + error.j * error.j <=
					LOCAL_CORRECTION_TOLERANCE * LOCAL_CORRECTION_TOLERANCE &&
				error.k >= -ELEVATOR_PHASE_TOLERANCE && error.k <= ELEVATOR_PHASE_TOLERANCE)
				error.k = 0.0f;
			if (!dropping && !air_claim && !(error.i * error.i + error.j * error.j + error.k * error.k >
				LOCAL_CORRECTION_TOLERANCE * LOCAL_CORRECTION_TOLERANCE))
			{
				return;
			}
			{
				real_point3d before = object->object.position;
				real_vector3d air_difference;
				real_vector3d world_velocity = object->object.translational_velocity;
				boolean air_rebased = FALSE;
				boolean air_taken = FALSE;

				position.x = before.x + error.i;
				position.y = before.y + error.j;
				position.z = before.z + error.k;
				if (dropping && current_present)
				{
					struct vehicle_riding_vehicle vehicle;
					real_point3d base;
					real height;
					real width;
					struct vehicle_riding_deck target_deck = current_deck;

					if (biped_riding_vehicle(current_deck.vehicle_index, current_deck.node_index, &vehicle))
					{
						biped_get_physics_pill(unit_index, &base, &height, &width);
						base.x += position.x - before.x;
						base.y += position.y - before.y;
						base.z += position.z - before.z;
						vehicle_riding_point_to_local(&vehicle.position, &vehicle.forward, &vehicle.up, &base, &target_deck.place);
						/* (a late drop cannot put the pill through a rising floor) */
						if (target_deck.place.z < current_deck.place.z)
							target_deck.place.z = current_deck.place.z;
						biped_riding_deck_position(unit_index, &target_deck, &position);
					}
				}
				if (!distributed_apply_state(unit_index, state, &position, host_air ? &world_velocity : NULL,
					(dropping || air_claim) ? 0.0f : LOCAL_CORRECTION_TOLERANCE, 0.0f, 0.0f, 0.0f))
					return;
				if (air_claim)
				{
					/* (the host ends standing and supplies the whole air frame in one take) */
					if (!biped_riding_air_take(unit_index, &state->deck))
						return;
					biped_riding_drop(unit_index);
					if (!biped_riding_take_deck(unit_index, &state->deck))
						return;
					air_taken = TRUE;
					claim->taken = TRUE;
					claim->disagreement = 0;
				}
				else if (host_air)
				{
					/* (only one jump's airborne echo is a frame velocity, never a standing relative velocity) */
					if (own->deck_present && own->deck.ticks > 0 && own->deck.ticks < RIDING_TICKS &&
						own->air_baseline_valid &&
						!stale_window && own->air_episode == distributed_own_air_episodes[local_player_index] &&
						own->deck.vehicle_index == host_vehicle)
					{
						subtract_vectors3d(&state->deck.velocity, &own->deck.velocity, &air_difference);
						air_rebased = biped_riding_air_correct(unit_index, &air_difference, state->deck.peak,
							(short)((state->deck.flags >> VEHICLE_RIDING_DECK_VERDICT_SHIFT) & VEHICLE_RIDING_DECK_VERDICT_MASK));
					}
					else
						air_taken = biped_riding_air_take(unit_index, &state->deck);
				}
				/* (the ticks noted since moved as it was, not corrected again) */
				error.i = object->object.position.x - before.x;
				error.j = object->object.position.y - before.y;
				error.k = object->object.position.z - before.z;
				for (index = 0; index < OWN_POSITION_TICKS; index++)
				{
					struct distributed_own_position *noted = &distributed_own_positions[local_player_index][index];

					if (noted->unit_index == unit_index)
					{
						noted->position.x += error.i;
						noted->position.y += error.j;
						noted->position.z += error.k;
						if (air_rebased && noted->deck_present && noted->deck.ticks > 0 && noted->deck.ticks < RIDING_TICKS &&
							noted->window == own->window && noted->air_episode == own->air_episode &&
							noted->deck.vehicle_index == host_vehicle)
							add_vectors3d(&noted->deck.velocity, &air_difference, &noted->deck.velocity);
						/* (a whole take supersedes this jump's old differences, not its stored frame values) */
						if (air_taken && current_present && noted->deck_present &&
							(air_claim || (noted->deck.ticks > 0 && noted->deck.ticks < RIDING_TICKS)) &&
							noted->window == distributed_own_windows[local_player_index] &&
							noted->air_episode == distributed_own_air_episodes[local_player_index] &&
							noted->deck.vehicle_index == current_deck.vehicle_index)
							noted->air_baseline_valid = FALSE;
					}
				}
				if (air_claim)
					distributed_own_windows[local_player_index]++;
				return;
			}
		}
	}
	/* (no echoed tick to judge by: a rider is judged on its deck all the same) */
	if (distributed_correct_own_unechoed_rider(unit_index, state))
		return;
	distributed_apply_state(unit_index, state, &position, NULL, LOCAL_CORRECTION_TOLERANCE, 0.0f, 0.0f, 0.0f);
}

static unsigned long distributed_checksum(void const *data, long size);
static unsigned long distributed_input_checksum(struct distributed_player_input const *input);

/* (a client) whether what it sends of a player this tick (its checksum) can
go held: the same as it last sent whole (sent), which went whole
INPUT_HELD_REPEATS ticks running, and less than INPUT_HELD_REFRESH_TICKS
ago; else (FALSE) it goes whole, noted */
static boolean distributed_input_held(
	struct distributed_held_sent *sent,
	unsigned long checksum,
	long now)
{
	if (!sent->valid || sent->checksum != checksum)
	{
		sent->valid = TRUE;
		sent->checksum = checksum;
		sent->repeats = 1;
		sent->whole_time = now;
		return FALSE;
	}
	if (sent->repeats < INPUT_HELD_REPEATS || now - sent->whole_time >= INPUT_HELD_REFRESH_TICKS ||
		now - sent->whole_time < 0)
	{
		if (sent->repeats < INPUT_HELD_REPEATS)
			sent->repeats++;
		sent->whole_time = now;
		return FALSE;
	}
	return TRUE;
}

/* a client's prediction's bytes' checksum (its 32 bits) */
static unsigned long distributed_prediction_checksum(
	byte const *entry,
	word size)
{
	return distributed_checksum(entry, size) & 0xFFFFFFFFUL;
}

/* (a client of an OpenH1 game, of an ordered world) whether its input and
prediction may go held: the host takes them (distributed_handle_held) */
static boolean distributed_client_holds(
	void)
{
	return network_standard_agreed_rate() != 0 && distributed_checkpoint_synchronized;
}

/* (a client of an OpenH1 game) its prediction without the parts the host
does not read, and its velocity's parts at rest as none (PREDICTION_REST_SPEED) */
static void distributed_prediction_trim(
	struct distributed_unit_state *state)
{
	state->flags &= (byte)~(FLAG(_distributed_unit_shield_depleted_bit) | FLAG(_distributed_unit_shield_charging_bit) |
		FLAG(_distributed_unit_shield_over_charging_bit));
	state->unit_flags &= (byte)FLAG(_distributed_unit_suspended_bit);
	state->active_camouflage = 0;
	state->body_vitality = 0;
	state->shield_vitality = 0;
	state->current_body_damage = 0;
	state->recent_body_damage = 0;
	state->current_shield_damage = 0;
	state->recent_shield_damage = 0;
	csmemset(state->powerup_durations, 0, sizeof(state->powerup_durations));
	csmemset(&state->velocity, 0, sizeof(state->velocity));
	/* (a part of the whole velocity at rest, as none) */
	if (fabs(state->fine_velocity.i) < PREDICTION_REST_SPEED)
		state->fine_velocity.i = 0.0f;
	if (fabs(state->fine_velocity.j) < PREDICTION_REST_SPEED)
		state->fine_velocity.j = 0.0f;
	if (fabs(state->fine_velocity.k) < PREDICTION_REST_SPEED)
		state->fine_velocity.k = 0.0f;
}

/* (a client) its own players' units, to the host: one the same as the last
it sent whole held (distributed_input_held) */
static void distributed_client_send_predictions(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	struct
	{
		struct distributed_message_header header;
		struct distributed_player_held entries[MAXIMUM_LOCAL_PLAYERS];
	} held;
	short held_count = 0;
	boolean holds = distributed_client_holds();

	distributed_packer_begin(&distributed_packer, HOST_SENDER, _distributed_message_player_prediction, NULL, 0);
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		long unit_index = distributed_living_unit(player);
		struct distributed_unit_state state;
		byte entry[DISTRIBUTED_PREDICTION_MAXIMUM_SIZE];

		/* a client speaks for its own players only, where they are */
		if (player->local_player_index == NONE || unit_index == NONE ||
			object_get(unit_index)->object.parent_object_index != NONE)
		{
			continue;
		}
		distributed_state_from_player((short)DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index), game_time_get(),
			&state);
		/* (an OpenH1 game's: its velocity at full precision too) */
		state.fine = network_standard_agreed_rate() != 0;
		state.fine_velocity = object_get(unit_index)->object.translational_velocity;
		/* (and none of what the host has its own word on, which it reads not
		(distributed_handle_predictions, distributed_take_prediction): the
		vitality, damage, powerups and camouflage, and the velocity of 16
		bits a part in place of the whole one; the parts left at their
		defaults are left out, and a prediction changed only in them goes
		held. The suspension and the whole velocity's flag it reads; a unit
		at rest's velocity goes as none, so a player standing still goes held) */
		if (state.fine && !halo_network_forms_before())
			distributed_prediction_trim(&state);
		{
			word size = distributed_unit_state_write(&state, TRUE, entry);
			unsigned long checksum = distributed_prediction_checksum(entry, size);
			short local = player->local_player_index;

			if (holds && local >= 0 && local < MAXIMUM_LOCAL_PLAYERS && held_count < MAXIMUM_LOCAL_PLAYERS &&
				distributed_input_held(&distributed_predictions_held_sent[local], checksum, game_time_get()))
			{
				struct distributed_player_held *entry_held = &held.entries[held_count++];

				csmemset(entry_held, 0, sizeof(*entry_held));
				entry_held->player_index = state.player_index;
				entry_held->tick = game_time_get();
				entry_held->host_time = NONE;
				entry_held->checksum = checksum;
				continue;
			}
			if (!holds && local >= 0 && local < MAXIMUM_LOCAL_PLAYERS)
				distributed_predictions_held_sent[local].valid = FALSE;
			distributed_packer_add(&distributed_packer, entry, size);
		}
	}
	distributed_packer_flush(&distributed_packer);
	if (held_count)
	{
		distributed_send(&held, _distributed_message_player_prediction_held, held_count,
			(word)(sizeof(held.header) + held_count * sizeof(struct distributed_player_held)), _distributed_to_host);
	}
}

/* (the host) a client's own players: the latest of each, taken at the next
tick */
static void distributed_handle_predictions(
	long machine_index,
	long time,
	byte const *data,
	byte const *end,
	short count)
{
	short index;

	for (index = 0; index < count; index++)
	{
		struct distributed_unit_state state;
		word size = distributed_unit_state_read(data, end, &state);

		if (!size)
			break;
		/* (what a held one repeats: distributed_handle_held; not a held one's
		own, which is that already) */
		if (state.player_index < MAXIMUM_TRACKED_PLAYERS && size <= DISTRIBUTED_PREDICTION_MAXIMUM_SIZE &&
			data != distributed_held_predictions[state.player_index].bytes &&
			distributed_machine_has_player(machine_index, state.player_index))
		{
			distributed_held_predictions[state.player_index].valid = TRUE;
			distributed_held_predictions[state.player_index].checksum = distributed_prediction_checksum(data, size);
			distributed_held_predictions[state.player_index].size = size;
			csmemcpy(distributed_held_predictions[state.player_index].bytes, data, size);
		}
		data += size;
		/* Scripted poses and suspension belong to the host, never predictions. */
		if (state.player_index >= MAXIMUM_TRACKED_PLAYERS ||
			!distributed_machine_has_player(machine_index, state.player_index) ||
			state.scripted_pose ||
			TEST_FLAG(state.unit_flags, _distributed_unit_suspended_bit) ||
			!TEST_FLAG(state.flags, _distributed_unit_alive_bit) ||
			!TEST_FLAG(state.flags, _distributed_unit_placed_bit))
		{
			continue;
		}
		/* (one not taken yet, kept: distributed_apply_predictions) */
		if (distributed_predictions_heard[state.player_index].valid &&
			distributed_predictions_heard[state.player_index].time < time)
		{
			distributed_predictions_earlier[state.player_index].valid = TRUE;
			distributed_predictions_earlier[state.player_index].time =
				distributed_predictions_heard[state.player_index].time;
			distributed_predictions_earlier[state.player_index].state =
				distributed_predictions_heard[state.player_index].state;
		}
		distributed_predictions_heard[state.player_index].valid = TRUE;
		distributed_predictions_heard[state.player_index].time = time;
		distributed_predictions_heard[state.player_index].state = state;
	}
}

/* (the host) how fast a client's player's unit on foot may go, a tick, and
how high (distributed_on_foot_bound) */
struct distributed_on_foot_bound
{
	/* across and up (world units a tick) */
	real speed;
	real frame_speed;
	/* the highest the host has had it since it last had it on the ground,
	and how far above where it had it then it may be (world units) */
	real top_height;
	real rise;
	/* ... in the air, the speed up it may have left the ground at and the
	height it may have had then, and the ticks the host's copy has been in
	the air (none on the ground): as high as a thing thrown up so, falling
	since (distributed_on_foot_ceiling) */
	real rise_speed;
	real rise_base;
	long airborne_ticks;
};

/* (the host) how fast a client's player's unit on foot may go, a tick, and
how high: across and up twice as fast as the player runs and jumps (their
speed in the game, double speed), or as fast as the host's own ticks sent
its copy lately (an explosion's throw, which the client learns of a round
trip late), whichever is more, no more than MAXIMUM_PREDICTED_SPEED; down
as fast as that and a fall from the highest it has had it since it was on
the ground (distributed_on_foot_fall_speed); up no higher above where it
last had it on the ground than a jump takes it (or a run up a slope, and
the legs drawn up) and what its ticks threw it up. What its ticks sent it
is its speed less as much as the velocity it took of the client was faster
than the player goes of their own, and up what its tick added to that, but
a jump's: a client that says it goes faster than that gains nothing by it
(its gravity on a copy said to hover and fall, its turn at a wall), nor
any height. */
static void distributed_riding_transition(short player_index, long unit_index, struct vehicle_riding_state const *host);

static void distributed_on_foot_bound(
	short player_index,
	long unit_index,
	real_vector3d const *frame_velocity,
	struct distributed_on_foot_bound *bound)
{
	struct distributed_host_speed *noted = &distributed_host_speeds[player_index];
	struct object_datum *object = object_get(unit_index);
	struct biped_datum *biped = (struct biped_datum *)object_try_and_get_and_verify_type(unit_index,
		_object_mask_biped);
	struct player_datum *player = distributed_player(player_index);
	struct game_globals *globals = scenario_get_game_globals();
	long now = game_time_get();
	real_vector3d const *velocity = &object->object.translational_velocity;
	real_vector3d relative;
	real_vector3d taken_relative;
	struct vehicle_riding_state riding;
	boolean riding_applies = biped_riding_get_state(unit_index, &riding);
	boolean window = riding_applies && riding.ticks > 0;
	long vehicle_index = window ? riding.object_index : NONE;
	real host_speed;
	real taken_speed;
	struct game_globals_player_information *information = NULL;
	real run_speed;
	real jump_speed = 0.0f;
	real crouch_rise = 0.0f;
	real base_speed;
	real added_rise;
	real rise_speed;

	/* (the host's transitions count even when a client's words stop) */
	if (riding_applies)
		distributed_riding_transition(player_index, unit_index, &riding);
	subtract_vectors3d(velocity, frame_velocity, &relative);
	subtract_vectors3d(&noted->velocity, &noted->frame_velocity, &taken_relative);
	host_speed = magnitude3d(&relative);
	taken_speed = magnitude3d(&taken_relative);
	/* (a unit new on foot, a new life or a ride's end: all its speed its
	ticks', from where it is) */
	if (noted->unit_index != unit_index)
	{
		noted->unit_index = unit_index;
		noted->velocity.i = 0.0f;
		noted->velocity.j = 0.0f;
		noted->velocity.k = 0.0f;
		noted->frame_velocity.i = 0.0f;
		noted->frame_velocity.j = 0.0f;
		noted->frame_velocity.k = 0.0f;
		taken_relative = noted->velocity;
		noted->window = FALSE;
		noted->vehicle_index = NONE;
		noted->grounded = FALSE;
		noted->flight_speed = 0.0f;
		noted->flight_rise = 0.0f;
		noted->ground_height = object->object.position.z;
		noted->ground_frame_k = frame_velocity->k;
		noted->top_height = object->object.position.z;
		noted->ground_time = now;
		taken_speed = 0.0f;
	}
	/* (a boarding or a window's end is not a throw in either frame) */
	if (noted->window != window || (window && noted->vehicle_index != vehicle_index))
	{
		noted->velocity = *velocity;
		noted->frame_velocity = *frame_velocity;
		taken_relative = relative;
		taken_speed = host_speed;
	}
	noted->window = window;
	noted->vehicle_index = vehicle_index;
	/* (the most of each span) */
	if (now < noted->time || now - noted->time >= 2 * PREDICTION_SPEED_TICKS)
	{
		noted->time = now;
		noted->speeds[0] = 0.0f;
		noted->speeds[1] = 0.0f;
		noted->rises[0] = 0.0f;
		noted->rises[1] = 0.0f;
	}
	else if (now - noted->time >= PREDICTION_SPEED_TICKS)
	{
		noted->time = now;
		noted->speeds[1] = noted->speeds[0];
		noted->speeds[0] = 0.0f;
		noted->rises[1] = noted->rises[0];
		noted->rises[0] = 0.0f;
	}
	if (globals && globals->player_information.count > 0)
	{
		information = TAG_BLOCK_GET_ELEMENT(&globals->player_information, 0,
			struct game_globals_player_information);
	}
	if (biped)
	{
		struct biped_definition *definition = biped_definition_get(biped->definition_index);

		jump_speed = definition->biped.jump_velocity;
		crouch_rise = definition->biped.collision_height_standing - definition->biped.collision_height_crouching;
	}
	/* (the run alone is also the rise allowed up a slope) */
	run_speed = vehicle_riding_run_jump_speed(information != NULL,
		information ? information->run_forward_speed : 0.f, information ? information->run_backward_speed : 0.f,
		information ? information->run_sideways_speed : 0.f, game_players_are_double_speed(),
		information ? information->double_speed_multiplier : 1.f, player ? player->speed_multiplier : 1.f, 0.f);
	base_speed = PREDICTED_ON_FOOT_SPEED_SCALE * vehicle_riding_run_jump_speed(information != NULL,
		information ? information->run_forward_speed : 0.f, information ? information->run_backward_speed : 0.f,
		information ? information->run_sideways_speed : 0.f, game_players_are_double_speed(),
		information ? information->double_speed_multiplier : 1.f, player ? player->speed_multiplier : 1.f, jump_speed);
	/* (so written that a tag's speed not a number is none) */
	if (!(base_speed >= 0.0f))
		base_speed = 0.0f;
	if (!(jump_speed >= 0.0f))
		jump_speed = 0.0f;
	if (!(crouch_rise >= 0.0f))
		crouch_rise = 0.0f;
	/* (what its tick sent it, noted; so written that a speed not a number
	is none) */
	if (taken_speed > base_speed)
		host_speed -= taken_speed - base_speed;
	added_rise = MAX(relative.k, 0.0f) - MAX(taken_relative.k, 0.0f);
	if (noted->grounded)
		added_rise -= jump_speed;
	if (host_speed > noted->speeds[0])
		noted->speeds[0] = host_speed;
	if (added_rise > noted->rises[0])
		noted->rises[0] = added_rise;
	/* (how high: where it is on the ground, or the highest since; and in
	the air, a throw's speeds kept till it lands, a few seconds at most) */
	noted->grounded = !biped || !TEST_FLAG(biped->biped.flags, _biped_airborne_bit);
	if (noted->grounded)
	{
		noted->ground_height = object->object.position.z;
		/* (the falling frame can change in flight; the takeoff ground cannot) */
		noted->ground_frame_k = frame_velocity->k;
		noted->ground_time = now;
		if (window && vehicle_riding_is_riding(&riding))
		{
			real_point3d base, place;
			real height, width;

			biped_get_physics_pill(unit_index, &base, &height, &width);
			vehicle_riding_point_to_local(&riding.body_position, &riding.body_forward, &riding.body_up, &base, &place);
			noted->ground_place_height = place.z;
		}
	}
	if (noted->grounded || object->object.position.z > noted->top_height)
		noted->top_height = object->object.position.z;
	if (noted->grounded || biped->biped.airborne_ticks >= SCHAR_MAX)
	{
		noted->flight_speed = 0.0f;
		noted->flight_rise = 0.0f;
	}
	else
	{
		noted->flight_speed = MAX(noted->flight_speed, MAX(noted->speeds[0], noted->speeds[1]));
		noted->flight_rise = MAX(noted->flight_rise, MAX(noted->rises[0], noted->rises[1]));
	}
	bound->speed = MAX(base_speed, MAX(MAX(noted->speeds[0], noted->speeds[1]), noted->flight_speed));
	/* (some: none is no bound, distributed_apply_state) */
	bound->speed = MAX(bound->speed, PREDICTED_ON_FOOT_SPEED_MARGIN);
	bound->speed = MIN(bound->speed, MAXIMUM_PREDICTED_SPEED);
	/* (only flight uses a world bound; a deck still measures relative motion) */
	bound->frame_speed = window && !vehicle_riding_is_riding(&riding) ? magnitude3d(&riding.velocity) : 0.f;
	bound->speed += bound->frame_speed;
	bound->top_height = noted->top_height;
	/* (a jump's rise, as fast up as it or a run up a slope is: its speed
	squared over twice gravity) */
	rise_speed = MAX(MAX(noted->rises[0], noted->rises[1]), noted->flight_rise);
	/* (a throw of it on the ground was noted less a jump, which its own
	client may have made as it came: a jump's again on top) */
	if (rise_speed > 0.0f)
		rise_speed += jump_speed;
	rise_speed += MAX(jump_speed, run_speed);
	bound->rise = UNIT_WORLD_BOUND;
	if (biped && global_gravity > 0.0f)
		bound->rise = rise_speed * rise_speed / (2.0f * global_gravity) + crouch_rise + PREDICTED_RISE_TOLERANCE;
	bound->rise_speed = rise_speed;
	bound->rise_base = crouch_rise + PREDICTED_RISE_TOLERANCE;
	bound->airborne_ticks = noted->grounded ? 0 : now - noted->ground_time;
	if (!(bound->rise >= 0.0f))
		bound->rise = UNIT_WORLD_BOUND;
}

/* (the host) how fast a client's player's unit on foot may fall at a
height (world units a tick): as fast as it goes across, and as fast as a
fall from the highest the host has had it since it was on the ground, no
more than MAXIMUM_PREDICTED_SPEED */
static real distributed_on_foot_fall_speed(
	struct distributed_on_foot_bound const *bound,
	real height)
{
	real drop = bound->top_height - height;
	real speed = bound->speed;

	if (drop > 0.0f && global_gravity > 0.0f)
		speed += (real)sqrt(2.0f * global_gravity * drop);
	return MIN(speed, MAXIMUM_PREDICTED_SPEED + bound->frame_speed);
}

/* (the host) how far above where the host last had a client's player's
unit on the ground it may be: a jump's height (or a throw's), and in the
air no higher than a thing thrown up at that speed falls to since (the
ticks its copy has been in the air, less the client's round trip and
jitter, which are the client's ahead): no hovering in the air, nor coming
down slowly */
static real distributed_on_foot_ceiling(
	short player_index,
	struct distributed_on_foot_bound const *bound)
{
	real rise = bound->rise;
	/* (a round trip a client makes long gains it no more than this) */
	real ticks = (real)bound->airborne_ticks -
		MIN(distributed_machine_round_trip_ticks(distributed_player_machine(player_index)),
			(real)PREDICTION_CEILING_LEAD_TICKS) -
		(real)PREDICTION_JITTER_TICKS;

	if (bound->airborne_ticks > 0 && ticks > 0.0f && global_gravity > 0.0f)
	{
		real ceiling = bound->rise_base + bound->rise_speed * ticks - 0.5f * global_gravity * ticks * ticks;

		if (ceiling < rise)
			rise = ceiling;
	}
	return rise;
}

/* (the host) whether a client's player's unit on foot goes from one point
to the other in the ticks: across and up no further than at its speed, down
no further than it falls to there, a little more a tick (and a blend) */
static boolean distributed_on_foot_move_valid(
	struct distributed_on_foot_bound const *bound,
	real_point3d const *from,
	real_point3d const *to,
	long ticks)
{
	real dx = to->x - from->x;
	real dy = to->y - from->y;
	real dz = to->z - from->z;
	real rise = dz > 0.0f ? dz : 0.0f;
	real reach = MIN(bound->speed + PREDICTED_ON_FOOT_SPEED_MARGIN, MAXIMUM_PREDICTED_SPEED + bound->frame_speed) * (real)ticks +
		HOST_BLEND_DISTANCE;
	real fall_reach = MIN(distributed_on_foot_fall_speed(bound, to->z) + PREDICTED_ON_FOOT_SPEED_MARGIN,
		MAXIMUM_PREDICTED_SPEED + bound->frame_speed) * (real)ticks + HOST_BLEND_DISTANCE;

	/* (so written that a position not a number is not within) */
	return dx * dx + dy * dy + rise * rise <= reach * reach && -dz <= fall_reach;
}

/* (the host) whether a unit rides an elevator: one that is moving (bipeds.c's
elevator, kept a moment after the unit leaves its floor, as in a jump), or
one at rest whose floor it stands on, since a stop or reversal must not
admit a delayed height under the floor. The remembered elevator alone, after
leaving a stopped one, is not riding it. */
static boolean distributed_riding_elevator(
	long unit_index)
{
	struct biped_datum *biped = (struct biped_datum *)object_try_and_get_and_verify_type(unit_index,
		_object_mask_biped);
	struct device_datum *elevator;

	if (!biped || biped->biped.elevator_object_index == NONE)
		return FALSE;
	elevator = (struct device_datum *)object_try_and_get_and_verify_type(biped->biped.elevator_object_index,
		_object_mask_machine);
	return elevator && (elevator->device.position_velocity != 0.0f ||
		distributed_supported_elevator(unit_index) != NONE);
}

/* the vehicle a word's deck part has its rider airborne on (a jump's ticks, never
the riding or standing ones), or NONE */
static long distributed_air_part_vehicle(
	struct distributed_unit_state const *state)
{
	return state->deck_present && state->deck.ticks > 0 && state->deck.ticks < RIDING_TICKS ?
		state->deck.vehicle_index : NONE;
}

/* the host's transaction for a unit its copy has riding a vehicle: the word
is checked in the body's frame and no accepted state changes until every
check passes. A word with no deck part (or one that is not of this vehicle's
deck) is checked and kept the same way, so a client's part coming and going
changes nothing about the anchor it is held to */
static boolean distributed_take_riding(
	short player_index,
	long unit_index,
	struct distributed_on_foot_bound const *bound,
	boolean deck_part)
{
	struct distributed_unit_state const *state = &distributed_predictions[player_index].state;
	struct vehicle_riding_deck const *deck = &state->deck;
	struct object_datum *object = object_get(unit_index);
	struct vehicle_riding_state host;
	struct vehicle_riding_vehicle node, body, host_node;
	struct distributed_accepted_state accepted = distributed_accepted[player_index];
	long now = game_time_get();
	real_point3d base, host_place, place, host_now, anchor, taken_host;
	real_point3d target;
	real_vector3d world_velocity;
	real height, width;
	real ground_place_height = distributed_host_speeds[player_index].ground_place_height;
	boolean reset = FALSE;
	boolean leash;
	boolean landing;
	boolean keep_air;
	boolean client_node;
	short path;

	if (!biped_riding_get_state(unit_index, &host) || !biped_riding_vehicle(host.object_index, NONE, &body))
		return FALSE;
	biped_get_physics_pill(unit_index, &base, &height, &width);
	/* (the unit's last tick used this snapshot, before the vehicle pass) */
	vehicle_riding_point_to_local(&host.body_position, &host.body_forward, &host.body_up, &base, &host_place);
	vehicle_riding_point_to_world(&body.position, &body.forward, &body.up, &host_place, &host_now);
	/* (the word names the unit's position; the deck's names a pill base) */
	target = state->position;
	target.x += base.x - object->object.position.x;
	target.y += base.y - object->object.position.y;
	target.z += base.z - object->object.position.z;
	/* (a deck word of this vehicle is held to the host's own deck, never to the world: the leash
	would put the copy where the client's copy of the vehicle stood, off its support) */
	leash = now < accepted.transition_until && !deck_part &&
		vehicle_riding_host_leash(&target, &host_now, vehicle_riding_transition_leash());
	landing = deck_part && !leash && accepted.taken_air_unit_index == unit_index &&
		accepted.taken_air_vehicle == host.object_index;
	/* (the leash puts the copy at the word with no blend as well, so the riding word it takes is part of the same landing: the
	record waits for the deck take) */
	keep_air = leash && accepted.taken_air_unit_index == unit_index && accepted.taken_air_vehicle != NONE &&
		state->deck_present && state->deck.ticks == RIDING_TICKS && state->deck.vehicle_index == accepted.taken_air_vehicle;
	path = vehicle_riding_host_path(&host, state->deck_present, deck, leash);
	client_node = state->deck_present &&
		vehicle_riding_deck_valid(deck, biped_riding_vehicle_node_count(deck->vehicle_index)) &&
		biped_riding_vehicle(deck->vehicle_index, deck->node_index, &node);
	if (!biped_riding_vehicle(host.object_index, host.node_index, &host_node))
		return FALSE;
	vehicle_riding_host_target(path, client_node && !leash ? &node : NULL, &host_node,
		&host_now, deck, &target, &target);
	/* (a word without a part, or with an airborne part of another vehicle, names no place above the host's: the client's
	copy of the vehicle or its fall is behind the host's, so it would raise the rider off the deck. A riding part of another
	vehicle is a rider that stepped up onto it, and is followed) */
	if (vehicle_riding_is_riding(&host) && (!state->deck_present ||
		(deck->vehicle_index != host.object_index && deck->ticks != RIDING_TICKS)))
		vehicle_riding_host_unlifted(&host_node, &host_now, &target);
	vehicle_riding_point_to_local(&body.position, &body.forward, &body.up, &target, &place);
	if (!(distance_squared3d(&place, &host_place) <= HOST_ACCEPT_TOLERANCE * HOST_ACCEPT_TOLERANCE))
		return FALSE;
	if (accepted.valid && (accepted.unit_index != unit_index || accepted.vehicle_index != host.object_index))
	{
		accepted.valid = FALSE;
		ground_place_height = host_place.z;
		reset = TRUE;
	}
	if (accepted.valid)
	{
		long ticks = MIN(distributed_predictions[player_index].time - accepted.time,
			now - accepted.host_time + PREDICTION_JITTER_TICKS);

		/* (both ends carried by the same body now, never its world travel) */
		vehicle_riding_point_to_world(&body.position, &body.forward, &body.up, &accepted.taken_host_place, &taken_host);
		vehicle_riding_point_to_world(&body.position, &body.forward, &body.up, &accepted.place, &anchor);
		/* (in its window the host copy goes its own way in the world, never
		with the vehicle: a vehicle that brakes or snaps is no reason to
		start the anchor again, or a client could climb by each reset) */
		if (!vehicle_riding_is_riding(&host))
		{
			taken_host = accepted.taken_host_position;
			host_now = object->object.position;
		}
		if (!distributed_on_foot_move_valid(bound, &taken_host, &host_now, now - accepted.taken_host_time))
		{
			accepted.valid = FALSE;
			ground_place_height = host_place.z;
			reset = TRUE;
		}
		else if (ticks <= 0 || !distributed_on_foot_move_valid(bound, &anchor, &target, ticks))
		{
			return FALSE;
		}
	}
	/* (the part names a pill base; reconcile takes the object's position) */
	target.x -= base.x - object->object.position.x;
	target.y -= base.y - object->object.position.y;
	target.z -= base.z - object->object.position.z;
	if (leash)
	{
		/* (a position allowance never takes the client's velocity) */
		world_velocity = object->object.translational_velocity;
	}
	else if (deck_part)
	{
		vehicle_riding_host_velocity(&deck->velocity, &host.velocity, bound->speed,
			distributed_on_foot_fall_speed(bound, target.z), &world_velocity);
	}
	/* (in the air its ground travels at the host's kept takeoff velocity,
	not the deck's later motion. The bound's elapsed ticks carry that ground;
	the ceiling alone allows the client's lead and jitter in the jump) */
	if (!((vehicle_riding_is_riding(&host) ? place.z - ground_place_height :
		target.z - distributed_host_speeds[player_index].ground_height -
		distributed_host_speeds[player_index].ground_frame_k * (real)MAX(bound->airborne_ticks, 0)) <=
		distributed_on_foot_ceiling(player_index, bound)))
	{
		return FALSE;
	}
	if (deck_part || leash)
	{
		/* (the word's place passed every check, while the copy was put in the air by an aim at the client's world place (a world take, a leash take or an along route) off it by the two
		vehicle copies' offset: half of that would be the state this tick sends, and a word further than the blend
		would be put there in full anyway) */
		if (!distributed_apply_state(unit_index, state, &target, &world_velocity, 0.0f,
			leash || landing ? 0.f : HOST_BLEND_DISTANCE, 0.0f, 0.0f))
			return FALSE;
		if (leash)
			accepted.transition_leash_time = now;
		biped_riding_rebase(unit_index);
	}
	else if (!distributed_apply_state(unit_index, state, &target, NULL, 0.0f, HOST_BLEND_DISTANCE, bound->speed,
		distributed_on_foot_fall_speed(bound, target.z)))
	{
		return FALSE;
	}
	distributed_predictions[player_index].taken_time = distributed_predictions[player_index].time;
	distributed_predictions[player_index].taken_host_time = now;
	accepted.taken_air_unit_index = unit_index;
	if (!keep_air)
		accepted.taken_air_vehicle = distributed_air_part_vehicle(state);
	if (!accepted.valid || now - accepted.host_time >= PREDICTION_ANCHOR_TICKS)
	{
		accepted.valid = TRUE;
		accepted.unit_index = unit_index;
		accepted.time = distributed_predictions[player_index].time;
		accepted.host_time = now;
		accepted.position = target;
		accepted.vehicle_index = host.object_index;
		accepted.place = place;
	}
	accepted.taken_host_time = now;
	accepted.taken_host_position = object->object.position;
	biped_get_physics_pill(unit_index, &base, &height, &width);
	vehicle_riding_point_to_local(&body.position, &body.forward, &body.up, &base, &accepted.taken_host_place);
	distributed_accepted[player_index] = accepted;
	if (reset)
	{
		distributed_host_speeds[player_index].ground_place_height = ground_place_height;
		distributed_host_speeds[player_index].ground_height = object->object.position.z;
		distributed_host_speeds[player_index].top_height = object->object.position.z;
		distributed_host_speeds[player_index].ground_time = now;
	}
	return TRUE;
}

/* a client can ease one disagreement, but only the host can grant another */
static void distributed_riding_transition(
	short player_index,
	long unit_index,
	struct vehicle_riding_state const *host)
{
	struct distributed_accepted_state *accepted = &distributed_accepted[player_index];
	struct distributed_unit_state const *state = &distributed_predictions[player_index].state;
	short host_ticks = host->ticks;
	short client_ticks = state->deck_present ? state->deck.ticks : 0;
	long host_vehicle = host_ticks > 0 ? host->object_index : NONE;
	long client_vehicle = client_ticks > 0 ? state->deck.vehicle_index : NONE;
	long now = game_time_get();
	long length = (long)distributed_machine_round_trip_ticks(distributed_player_machine(player_index)) + PREDICTION_JITTER_TICKS;
	boolean host_changed, client_changed, acknowledged;

	if (!accepted->transition_sampled || accepted->transition_unit_index != unit_index)
	{
		accepted->transition_sampled = TRUE;
		accepted->transition_unit_index = unit_index;
		accepted->transition_until = 0;
		accepted->transition_client_spent = FALSE;
		accepted->transition_leash_time = NONE;
		accepted->transition_board_vehicle = NONE;
		accepted->transition_board_until = 0;
	}
	else
	{
		/* (the air countdown is not a new takeoff each tick) */
		host_changed = (host_ticks > 0) != (accepted->transition_host_ticks > 0) ||
			(host_ticks == RIDING_TICKS) != (accepted->transition_host_ticks == RIDING_TICKS) ||
			host_vehicle != accepted->transition_host_vehicle;
		client_changed = (client_ticks > 0) != (accepted->transition_client_ticks > 0) ||
			(client_ticks == RIDING_TICKS) != (accepted->transition_client_ticks == RIDING_TICKS) ||
			client_vehicle != accepted->transition_client_vehicle;
		/* (the word taken is read from the accepted state: the prediction's own stamp is cleared before each take) */
		if (host_changed && vehicle_riding_transition_agreed(accepted->transition_host_ticks, accepted->transition_host_vehicle,
			host_ticks, host_vehicle, client_ticks, client_vehicle, state->deck_present,
			accepted->taken_host_time != NONE && accepted->taken_host_time >= now - length))
		{
			/* (both ends make this change themselves: nothing to leash, and the client's entitlement for a later one stays whole) */
			accepted->transition_until = 0;
			accepted->transition_client_spent = FALSE;
			accepted->transition_board_vehicle = NONE;
			accepted->transition_board_until = 0;
			if (host_ticks == RIDING_TICKS && !state->deck_present)
			{
				/* (the client's word has not boarded yet: it will, and that is no change of its own to leash) */
				accepted->transition_board_vehicle = host_vehicle;
				accepted->transition_board_until = now + length;
			}
		}
		else
		{
			/* (the host's flip right after the leash wrote the copy to the client's place is that write's doing, not a new change) */
			if (host_changed && accepted->transition_host_ticks == RIDING_TICKS && host_ticks > 0 && host_ticks < RIDING_TICKS &&
				host_vehicle == accepted->transition_host_vehicle && accepted->transition_leash_time != NONE &&
				now == accepted->transition_leash_time + 1)
			{
				host_changed = FALSE;
			}
			acknowledged = !host_changed && client_changed && accepted->transition_board_vehicle != NONE &&
				client_ticks == RIDING_TICKS && client_vehicle == accepted->transition_board_vehicle &&
				now <= accepted->transition_board_until &&
				host_ticks == RIDING_TICKS && host_vehicle == accepted->transition_board_vehicle;
			if (host_changed)
				accepted->transition_client_spent = FALSE;
			if (acknowledged)
			{
				/* (the boarding the host agreed to, arriving: used up, with the entitlement as it was) */
				accepted->transition_board_vehicle = NONE;
			}
			else if (!host_changed && client_changed &&
				vehicle_riding_word_on_air_deck(host_ticks, host_vehicle, client_ticks, client_vehicle))
			{
				/* (the word rides the deck the copy is over: the copy's take puts it on its own deck, so nothing to leash and a leash already running is ended, with the client's entitlement for a later change as it was) */
				accepted->transition_until = 0;
			}
			else if (host_changed || (client_changed && !accepted->transition_client_spent))
			{
				accepted->transition_until = now + length;
				accepted->transition_board_vehicle = NONE;
				if (!host_changed)
					accepted->transition_client_spent = TRUE;
			}
		}
	}
	accepted->transition_host_ticks = host_ticks;
	accepted->transition_client_ticks = client_ticks;
	accepted->transition_host_vehicle = host_vehicle;
	accepted->transition_client_vehicle = client_vehicle;
}

/* (the host) a client's player's prediction of its unit on foot, taken
where it says within a tolerance (distributed_apply_predictions). Riding an
elevator (distributed_riding_elevator), only across: a client's elevator
follows the host's (network_coop.c), behind it by the time the host's word
takes to come, and the client's prediction a round trip behind the host's
elevator when it comes. Taken up and down too, it would put the host's unit
under its own elevator's floor going up, to fall through it, and the
client's after it (distributed_correct_own_unit); each machine's elevator
carries its own unit up and down as it moves, and they meet where it
stops. */
static void distributed_take_prediction(
	short player_index,
	long unit_index,
	struct distributed_on_foot_bound const *bound)
{
	struct distributed_unit_state const *state = &distributed_predictions[player_index].state;
	struct object_datum *object = object_get(unit_index);
	long now = game_time_get();
	real_point3d position = state->position;
	real dx, dy, dz;
	struct vehicle_riding_state host;
	struct vehicle_riding_vehicle vehicle;
	real_point3d base;
	real height, width;
	boolean leash;
	boolean riding_applies;
	real_vector3d kept_velocity = object->object.translational_velocity;

	/* MCC movement effects stay host-simulated, rather than widening the
	 * security bounds on client-supplied positions and velocities. */
	if (mcc_script_effects_host_movement())
		return;
	csmemset(&host, 0, sizeof(host));
	riding_applies = biped_riding_get_state(unit_index, &host);
	if (riding_applies)
		distributed_riding_transition(player_index, unit_index, &host);
	leash = riding_applies && now < distributed_accepted[player_index].transition_until &&
		vehicle_riding_host_leash(&position, &object->object.position, vehicle_riding_transition_leash());

	/* (re-resolve after the vehicle pass: a deleted salt takes the world path.
	A copy in the air of the vehicle its anchor is of is held to that anchor
	too, or each switch between riding and that air would restart it) */
	if (biped_riding_get_state(unit_index, &host) &&
		(vehicle_riding_is_riding(&host) ||
		(host.ticks > 0 && distributed_accepted[player_index].valid &&
		distributed_accepted[player_index].unit_index == unit_index &&
		distributed_accepted[player_index].vehicle_index == host.object_index)) &&
		biped_riding_vehicle(host.object_index, NONE, &vehicle) && !distributed_riding_elevator(unit_index))
	{
		distributed_take_riding(player_index, unit_index, bound,
			vehicle_riding_host_path(&host, state->deck_present, &state->deck, FALSE) == _vehicle_riding_host_deck &&
			vehicle_riding_deck_valid(&state->deck, biped_riding_vehicle_node_count(state->deck.vehicle_index)) &&
			biped_riding_vehicle(state->deck.vehicle_index, state->deck.node_index, &vehicle));
		return;
	}
	if (distributed_accepted[player_index].valid && distributed_accepted[player_index].vehicle_index != NONE)
		distributed_accepted[player_index].valid = FALSE;
	if (riding_applies && !leash && state->deck_present && state->deck.ticks == RIDING_TICKS &&
		vehicle_riding_deck_valid(&state->deck, biped_riding_vehicle_node_count(state->deck.vehicle_index)) &&
		biped_riding_vehicle(state->deck.vehicle_index, state->deck.node_index, &vehicle))
	{
		biped_get_physics_pill(unit_index, &base, &height, &width);
		vehicle_riding_host_target(_vehicle_riding_host_world, &vehicle, NULL, &base, &state->deck, &base, &position);
		position.x -= base.x - object->object.position.x;
		position.y -= base.y - object->object.position.y;
		position.z -= base.z - object->object.position.z;
	}

	if (distributed_riding_elevator(unit_index))
		position.z = object->object.position.z;
	dx = position.x - object->object.position.x;
	dy = position.y - object->object.position.y;
	dz = position.z - object->object.position.z;
	/* (for the tests' reports: a tick on from the last taken, on both, with
	the input the client's tick ran: an input's tick is the client's time
	before it ran, a prediction's after; the prediction's time is the
	client's word, kept from overflowing. Taken as the tick begins, the
	host's tick before ran the input of the client's tick after the last
	prediction taken, from it) */
	if (distributed_divergence.taken_host_time[player_index] == now - 1 &&
		distributed_predictions[player_index].time != LONG_MIN &&
		distributed_divergence.taken_time[player_index] == distributed_predictions[player_index].time - 1 &&
		(distributed_prediction_at_tick_start(player_index) ?
			distributed_divergence.ran_time[player_index] == distributed_predictions[player_index].time - 1 :
			distributed_divergence.input_time[player_index] == distributed_predictions[player_index].time - 1))
	{
		real_point3d const *client_from = &distributed_divergence.taken_position[player_index];
		real_point3d const *host_from = &distributed_divergence.taken_host_position[player_index];
		real mx = (position.x - client_from->x) - (object->object.position.x - host_from->x);
		real my = (position.y - client_from->y) - (object->object.position.y - host_from->y);
		real mz = (position.z - client_from->z) - (object->object.position.z - host_from->z);
		real distance = (real)sqrt(mx * mx + my * my + mz * mz);

		distributed_divergence.samples++;
		distributed_divergence.player_samples[player_index]++;
		if (distance > DIVERGENCE_APART_DISTANCE)
		{
			distributed_divergence.apart++;
			distributed_divergence.player_apart[player_index]++;
		}
		distributed_divergence.total += distance;
		if (distance > distributed_divergence.largest)
			distributed_divergence.largest = distance;
	}
	distributed_divergence.taken_host_time[player_index] = NONE;
	if (!(dx * dx + dy * dy + dz * dz <= HOST_ACCEPT_TOLERANCE * HOST_ACCEPT_TOLERANCE))
		return;
	if (distributed_accepted[player_index].valid)
	{
		long ticks = MIN(distributed_predictions[player_index].time - distributed_accepted[player_index].time,
			now - distributed_accepted[player_index].host_time + PREDICTION_JITTER_TICKS);

		/* (the host's own unit moved further than a unit moves since the
		last taken, which only the host moves it by: taken from where it
		is, a new anchor, and its height where it starts) */
		if (!distributed_on_foot_move_valid(bound, &distributed_accepted[player_index].taken_host_position,
			&object->object.position, now - distributed_accepted[player_index].taken_host_time))
		{
			distributed_accepted[player_index].valid = FALSE;
			distributed_host_speeds[player_index].ground_height = object->object.position.z;
			distributed_host_speeds[player_index].top_height = object->object.position.z;
			distributed_host_speeds[player_index].ground_time = now;
		}
		else if (ticks <= 0 || !distributed_on_foot_move_valid(bound, &distributed_accepted[player_index].position,
			&position, ticks))
		{
			return;
		}
	}
	/* (no higher above where the host last had it on the ground than a
	jump, or a throw its ticks gave it, takes it, and in the air falling:
	past that the host's copy falls as its ticks have it) */
	if (!(position.z - distributed_host_speeds[player_index].ground_height <=
		distributed_on_foot_ceiling(player_index, bound)))
	{
		return;
	}
	/* (the client told which of its ticks the host has it at) */
	if (distributed_apply_state(unit_index, state, &position, leash ? &kept_velocity : NULL, 0.0f,
		leash ? 0.f : HOST_BLEND_DISTANCE, leash ? 0.f : bound->speed,
		leash ? 0.f : distributed_on_foot_fall_speed(bound, position.z)))
	{
		distributed_predictions[player_index].taken_time = distributed_predictions[player_index].time;
		distributed_predictions[player_index].taken_host_time = now;
		distributed_divergence.taken_time[player_index] = distributed_predictions[player_index].time;
		distributed_divergence.taken_host_time[player_index] = now;
		distributed_divergence.taken_position[player_index] = position;
		distributed_divergence.taken_host_position[player_index] = object->object.position;
		if (leash)
			distributed_accepted[player_index].transition_leash_time = now;
		/* (a new anchor: the first, one a second on, or after a jump) */
		if (!distributed_accepted[player_index].valid ||
			now - distributed_accepted[player_index].host_time >= PREDICTION_ANCHOR_TICKS)
		{
			distributed_accepted[player_index].valid = TRUE;
			distributed_accepted[player_index].unit_index = unit_index;
			distributed_accepted[player_index].time = distributed_predictions[player_index].time;
			distributed_accepted[player_index].host_time = now;
			distributed_accepted[player_index].position = position;
			distributed_accepted[player_index].vehicle_index = NONE;
		}
		distributed_accepted[player_index].taken_host_time = now;
		distributed_accepted[player_index].taken_host_position = object->object.position;
		distributed_accepted[player_index].taken_air_unit_index = unit_index;
		distributed_accepted[player_index].taken_air_vehicle = distributed_air_part_vehicle(state);
	}
}

/* (the host) the clients' players where they say, within a tolerance: a
little off closed by half, more put there. Each accepted moves the host's
unit, and the next is measured from there, so a client could take its
player HOST_ACCEPT_TOLERANCE further each tick: a prediction is also no
further from the anchor (one taken, a newer once a second) than the player
moves in the client's ticks since (distributed_on_foot_bound, and a little
more), those no more than the host's since and a little jitter, no higher
than it climbs or jumps; its velocity is no faster. A teleporter moves the
host's own unit too, further than it moves since the last taken: it is
measured from where the host has it only, a new anchor (as it is after a
new life, or a ride). At the tick's end, or (at_tick_start) as it begins,
for the players distributed_prediction_at_tick_start names: the latest
prediction heard then whose next tick's input has come too, or else the one
before it (distributed_predictions_earlier) if that one's has, or else the
latest; the host's tick runs the client's tick after the one it took
(distributed_host_run_time). */
static boolean distributed_prediction_rides(
	short player_index,
	long unit_index)
{
	struct vehicle_riding_state host;

	return (unit_index != NONE && biped_riding_get_state(unit_index, &host) && host.ticks > 0) ||
		distributed_predictions[player_index].state.deck_present;
}

/* (the host) which of the two passes of distributed_apply_predictions takes
each player's prediction: a rider's after the vehicles' (theirs, carrying it,
taken between) */
static void distributed_note_rider_passes(
	void)
{
	short player_index;

	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		distributed_rider_pass[player_index] = distributed_prediction_rides(player_index,
			distributed_living_unit(distributed_player(player_index)));
	}
}

static void distributed_apply_predictions(
	boolean at_tick_start,
	boolean riders)
{
	short player_index;

	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		struct distributed_unit_state const *state = &distributed_predictions[player_index].state;
		struct distributed_on_foot_bound bound;
		long unit_index;
		struct vehicle_riding_state host;
		real_vector3d frame_velocity = { 0.0f, 0.0f, 0.0f };

		if (distributed_prediction_at_tick_start(player_index) != at_tick_start)
			continue;
		if (distributed_rider_pass[player_index] != riders)
			continue;
		if (at_tick_start)
		{
			short take = _distributed_take_none;

			/* (the drift sample this tick takes measures the tick before's
			move, from its take) */
			distributed_host_takes.sampled_take[player_index] = distributed_host_takes.take[player_index];
			if (distributed_predictions_heard[player_index].valid)
			{
				long key = update_queues_distributed_input_key(player_index);
				long time = distributed_predictions_heard[player_index].time;

				/* (distributed_host_take_choice. Earlier: the input of the tick
				after the latest not come yet, the one before it, whose input
				has: the tick runs that input from it as the client did, the
				latest kept for the next. Taking the latest, it would run a
				tick whose sub-steps' controls come just after the host's own
				sub-steps ran without them) */
				take = distributed_host_take_choice(player_index, key, time,
					distributed_predictions_earlier[player_index].valid,
					distributed_predictions_earlier[player_index].time);
				if (take == _distributed_take_earlier)
				{
					distributed_predictions[player_index].valid = TRUE;
					distributed_predictions[player_index].time = distributed_predictions_earlier[player_index].time;
					distributed_predictions[player_index].state = distributed_predictions_earlier[player_index].state;
					distributed_host_run_times[player_index] = distributed_predictions[player_index].time;
				}
				else if (take == _distributed_take_lost)
				{
					/* (none taken: the input heard runs from the host's copy,
					the latest kept for the next) */
					distributed_host_run_times[player_index] = key;
				}
				else if (take != _distributed_take_hold)
				{
					distributed_predictions[player_index].valid = TRUE;
					distributed_predictions[player_index].time = time;
					distributed_predictions[player_index].state = distributed_predictions_heard[player_index].state;
					distributed_predictions_heard[player_index].valid = FALSE;
					distributed_host_run_times[player_index] = distributed_predictions[player_index].time;
				}
				distributed_predictions_earlier[player_index].valid = FALSE;
			}
			distributed_host_takes.take[player_index] = take;
			distributed_host_takes.ticks[take]++;
		}
		unit_index = distributed_living_unit(distributed_player(player_index));
		if (unit_index != NONE && object_get(unit_index)->object.parent_object_index != NONE)
			unit_index = NONE;
		if (!distributed_predictions[player_index].valid && !distributed_accepted[player_index].valid &&
			distributed_host_speeds[player_index].unit_index == NONE)
		{
			continue;
		}
		if (distributed_accepted[player_index].valid && distributed_accepted[player_index].unit_index != unit_index)
			distributed_accepted[player_index].valid = FALSE;
		/* (how fast it may go, a tick, what the host's tick did to its own
		copy noted before the client's word is taken; riding or dead, noted
		afresh on foot) */
		if (unit_index != NONE)
		{
			if (biped_riding_get_state(unit_index, &host) && host.ticks > 0)
				frame_velocity = host.velocity;
			distributed_on_foot_bound(player_index, unit_index, &frame_velocity, &bound);
		}
		else
			distributed_host_speeds[player_index].unit_index = NONE;
		if (distributed_predictions[player_index].valid)
		{
			/* (of the unit it has now: not one of a life before; and not
			from a co-op client still loading the host's BSP, whose player
			falls there with no floor under it) */
			boolean eligible = unit_index != NONE && unit_index == state->unit_index &&
				unit_get(unit_index)->unit.player_index != NONE &&
				network_coop_player_has_structure_bsp(unit_get(unit_index)->unit.player_index);

			distributed_predictions[player_index].valid = FALSE;
			distributed_predictions[player_index].taken_host_time = NONE;
			if (eligible)
			{
				long samples = distributed_divergence.player_samples[player_index];
				long apart = distributed_divergence.player_apart[player_index];

				distributed_take_prediction(player_index, unit_index, &bound);
				/* (the tests' reports: the drift sample by the take of the
				tick before, whose move it measures) */
				if (at_tick_start)
				{
					short take = distributed_host_takes.sampled_take[player_index];

					distributed_host_takes.samples[take] += distributed_divergence.player_samples[player_index] - samples;
					distributed_host_takes.apart[take] += distributed_divergence.player_apart[player_index] - apart;
				}
			}
		}
		/* (what the host's next tick starts from) */
		if (unit_index != NONE)
		{
			struct object_datum *object = object_get(unit_index);

			distributed_host_speeds[player_index].velocity = object->object.translational_velocity;
			distributed_host_speeds[player_index].frame_velocity = frame_velocity;
			if (object->object.position.z > distributed_host_speeds[player_index].top_height)
				distributed_host_speeds[player_index].top_height = object->object.position.z;
		}
	}
}

/* (a client) the host's word on a player's unit */
/* (a client) another player's unit (on foot, not its own) where the host
has it: against its history (distributed_correct_remote_unit), else moved
toward the host's word as before; of a tick's end, or of a sub-step of the
host's (substep_index, else NONE) */
static void distributed_place_remote_unit(
	struct player_datum *player,
	long unit_index,
	struct distributed_unit_state const *state,
	short substep_index)
{
	real_point3d before = object_get(unit_index)->object.position;
	short kind = bots_machine_is_bot(player->network_player_data.machine_index) ? _remote_kind_bot :
		network_substeps_forwarded_key(state->player_index) != NONE ? _remote_kind_forwarded :
		network_substeps_host_live_heard(state->player_index) ? _remote_kind_host : _remote_kind_relayed;
	long corrections = distributed_statistics.remote_corrections;
	long history_corrections = distributed_statistics.remote_history_corrections;
	long history_kept = distributed_statistics.remote_history_kept;

	/* (a rider on a vehicle's deck: where on this machine's copy of the deck,
	theirs, distributed_apply_remote_unit) */
	if (state->deck_present)
		distributed_apply_remote_unit(unit_index, state);
	else
	{
		/* (on no deck: off any this machine had it on, as
		distributed_apply_remote_unit's word of none is) */
		biped_riding_cabin_host(unit_index, NULL, TRUE);
		biped_riding_drop(unit_index);
	}
	if (!state->deck_present &&
		!distributed_correct_remote_unit(state->player_index, unit_index, state, substep_index))
	{
		real_point3d position = state->position;
		real_vector3d error;

		/* (on an elevator here: its height this machine's floor's) */
		error.i = position.x - before.x;
		error.j = position.y - before.y;
		error.k = position.z - before.z;
		if (distributed_remote_rider_height_kept(unit_index, &error))
			position.z = before.z;
		/* (the tests' reports) */
		if (distance_squared3d(&position, &before) > REMOTE_CORRECTION_TOLERANCE * REMOTE_CORRECTION_TOLERANCE)
			distributed_statistics.remote_corrections++;
		distributed_apply_state(unit_index, state, &position, NULL, REMOTE_CORRECTION_TOLERANCE,
			REMOTE_BLEND_DISTANCE, 0.0f, 0.0f);
	}
	/* (its copy wrong: the host's states of its sub-steps asked for,
	distributed_client_send_substep_requests) */
	if (!state->deck_present && state->player_index < MAXIMUM_TRACKED_PLAYERS &&
		distance_squared3d(&before, &object_get(unit_index)->object.position) >
			REMOTE_CORRECTION_TOLERANCE * REMOTE_CORRECTION_TOLERANCE)
	{
		distributed_substep_wants[state->player_index].wrong = TRUE;
		distributed_substep_request_counts.corrected++;
		distributed_remote_kinds[kind].wrong++;
	}
	/* (the tests' reports, by kind) */
	distributed_remote_kinds[kind].corrections += distributed_statistics.remote_corrections - corrections;
	distributed_remote_kinds[kind].history_corrections +=
		distributed_statistics.remote_history_corrections - history_corrections;
	distributed_remote_kinds[kind].history_kept += distributed_statistics.remote_history_kept - history_kept;
	/* moved further than a step at once (the host's teleporter sent it): on
	the teleporter it lands on, as a teleporter leaves the player it sends,
	so that this machine's does not send it back each time the host's word
	puts it there until it steps off (game_engine_update_teleporter) */
	if (distance_squared3d(&before, &object_get(unit_index)->object.position) > 1.0f)
	{
		player->teleporter_index = find_netgame_flag(&object_get(unit_index)->object.position, 1.0f, 0.0f,
			_netgame_flag_teleporter_source, NONE);
	}
}

/* (a client) the host's word on a player's unit, of its tick that ended
before time (its message's) */
static void distributed_handle_unit_state(
	struct distributed_unit_state const *state,
	long time)
{
	struct player_datum *player = distributed_player(state->player_index);
	long player_index;
	long unit_index;
	boolean alive = TEST_FLAG(state->flags, _distributed_unit_alive_bit);
	boolean local;

	if (!player)
		return;
	player_index = DATUM_INDEX_NEW(state->player_index, player->identifier);
	local = player->local_player_index != NONE;
	/* how it died, for when this machine's copy dies
	(network_distributed_player_killed) */
	if (state->player_index < MAXIMUM_TRACKED_PLAYERS)
	{
		struct distributed_death *death = &distributed_deaths[state->player_index];

		death->valid = !alive;
		death->killing_player_index = state->killing_player_index != NO_PLAYER ?
			state->killing_player_index : NONE;
		death->friendly_fire = TEST_FLAG(state->flags, _distributed_unit_friendly_fire_bit);
		death->killed_by_vehicle = TEST_FLAG(state->flags, _distributed_unit_killed_by_vehicle_bit);
	}
	unit_index = distributed_living_unit(player);
	if (!alive)
	{
		/* died on the host, who counts it. Its killing blow (network_damage.c)
		kills it here with the death the host's had, so it is given a while
		to come before the unit dies without one, as it falls. */
		if (unit_index != NONE && state->player_index < MAXIMUM_TRACKED_PLAYERS)
		{
			long *dead_since = &distributed_deaths[state->player_index].dead_since;

			if (*dead_since == NONE)
				*dead_since = game_time_get();
			else if (game_time_get() - *dead_since >= DEATH_BLOW_WAIT_TICKS)
				unit_kill_no_statistics(unit_index);
		}
		return;
	}
	if (state->player_index < MAXIMUM_TRACKED_PLAYERS)
		distributed_deaths[state->player_index].dead_since = NONE;
	network_objects_expect_live_unit(state->unit_index);
	/* spawned on the host: the host's unit is the player's here too, once
	this machine has it (network_objects.c) */
	if (state->unit_index == NONE || !network_objects_client_has(state->unit_index) ||
		!object_try_and_get_and_verify_type(state->unit_index, _object_mask_unit) ||
		TEST_FLAG(object_get(state->unit_index)->object.damage_flags, _object_dead_bit))
	{
		return;
	}
	if (player->unit_index != state->unit_index)
	{
		if (player->unit_index != NONE)
			network_player_detach_unit(player_index);
		network_player_attach_unit(player_index, state->unit_index);
		/* (a unit of a life this machine missed the end of, no player's
		now: unit_kill_no_statistics is for players' units only) */
		if (unit_index != NONE && unit_index != state->unit_index && !mcc_script_effects_preserve_body())
			unit_kill(unit_index);
	}
	unit_index = state->unit_index;
	distributed_scripted_pose_apply(unit_get(unit_index), state);
	/* the seat it rides: a client's own player's, once it has ridden
	otherwise for longer than its prediction takes to reach the host and
	come back (a player within the tracked ones, as players.c's datums are) */
	if (state->player_index < MAXIMUM_TRACKED_PLAYERS)
	{
		struct unit_datum *unit = unit_get(unit_index);
		long vehicle_index = unit->object.parent_object_index != NONE && unit->unit.parent_seat_index != NONE ?
			unit->object.parent_object_index : NONE;
		boolean same = vehicle_index == state->vehicle_index &&
			(vehicle_index == NONE || unit->unit.parent_seat_index == state->seat_index);
		short *disagreement = &distributed_seat_disagreements[state->player_index];

		if (same)
			*disagreement = 0;
		else if (!local || ++*disagreement > MAX(SEAT_DISAGREEMENT_TICKS,
			(short)ceil(distributed_own_round_trip) + SEAT_DISAGREEMENT_SLACK_TICKS))
		{
			network_objects_set_seat(unit_index, state->vehicle_index, state->seat_index);
			*disagreement = 0;
		}
	}
	{
		struct damage_network_state damage;

		damage.shield_depleted = TEST_FLAG(state->flags, _distributed_unit_shield_depleted_bit);
		damage.shield_charging = TEST_FLAG(state->flags, _distributed_unit_shield_charging_bit);
		damage.shield_over_charging = TEST_FLAG(state->flags, _distributed_unit_shield_over_charging_bit);
		damage.body_vitality = distributed_vitality_unpack(state->body_vitality);
		damage.shield_vitality = distributed_vitality_unpack(state->shield_vitality);
		damage.current_body_damage = distributed_vitality_unpack(state->current_body_damage);
		damage.recent_body_damage = distributed_vitality_unpack(state->recent_body_damage);
		damage.current_shield_damage = distributed_vitality_unpack(state->current_shield_damage);
		damage.recent_shield_damage = distributed_vitality_unpack(state->recent_shield_damage);
		damage_set_network_state(unit_index, &damage);
	}
	/* the host's powerups (the host decides pickups) */
	{
		struct unit_datum *unit = unit_get(unit_index);

		csmemcpy(player->powerup_durations, state->powerup_durations, sizeof(player->powerup_durations));
		SET_FLAG(unit->unit.flags, _unit_active_camouflaged_bit,
			TEST_FLAG(state->unit_flags, _distributed_unit_camouflaged_bit));
		SET_FLAG(unit->unit.flags, _unit_super_camouflaged_bit,
			TEST_FLAG(state->unit_flags, _distributed_unit_super_camouflaged_bit));
		unit->unit.active_camouflage = (real)state->active_camouflage / 255.0f;
	}
	if (TEST_FLAG(state->flags, _distributed_unit_placed_bit) &&
		object_get(unit_index)->object.parent_object_index == NONE)
	{
		if (local)
		{
			real_point3d before = object_get(unit_index)->object.position;

			distributed_correct_own_unit(player, unit_index, state);
			/* (as distributed_place_remote_unit's) */
			if (distance_squared3d(&before, &object_get(unit_index)->object.position) > 1.0f)
			{
				player->teleporter_index = find_netgame_flag(&object_get(unit_index)->object.position, 1.0f, 0.0f,
					_netgame_flag_teleporter_source, NONE);
			}
		}
		/* (not where a state of a sub-step of the host's after this tick put
		it: the datagrams came out of order) */
		else if (state->player_index >= MAXIMUM_TRACKED_PLAYERS ||
			distributed_substep_states_taken[state->player_index].time == NONE ||
			distributed_substep_states_taken[state->player_index].time < time)
		{
			distributed_place_remote_unit(player, unit_index, state, NONE);
		}
	}
}

/* (a client of an OpenH1 game of several sub-steps a tick) the host's word
on the players near its own, or aimed at, as each of its sub-steps but a
tick's last ended (_distributed_message_substep_states): the sub-step and
the count, then the states; of the host's tick time (its message's). Only
where they stand on foot, of the unit they have here, and not this
machine's own; the rest (a death, a spawn, a seat, the shields) waits for
the tick's states */
static void distributed_handle_substep_states(
	long time,
	byte const *data,
	byte const *end,
	short count)
{
	byte substep_index;
	byte substep_count;
	long latest = MAX(distributed_received_times[HOST_SENDER][_distributed_message_unit_states],
		distributed_received_times[HOST_SENDER][_distributed_message_unit_state_differences]);
	short index;

	if (!distributed_take(&data, end, &substep_index, sizeof(substep_index)) ||
		!distributed_take(&data, end, &substep_count, sizeof(substep_count)))
	{
		return;
	}
	/* (the game's count of sub-steps, and not its last, whose word is the
	tick's; none older than the tick's states had) */
	if (!network_substeps_active() || substep_count != sim_rate_get() / SIM_RATE_CLASSIC ||
		substep_count > MAXIMUM_SIM_SUBSTEPS || substep_index >= substep_count - 1 ||
		(latest != NONE && time < latest))
	{
		return;
	}
	for (index = 0; index < count; index++)
	{
		struct distributed_unit_state state;
		struct player_datum *player;
		long unit_index;
		boolean known;
		word size = distributed_substep_state_read(data, end, time, &state, &known);

		if (!size)
			break;
		data += size;
		if (!known || state.player_index >= MAXIMUM_TRACKED_PLAYERS)
			continue;
		/* (none older than one taken, of a later sub-step or tick) */
		if (distributed_substep_states_taken[state.player_index].time != NONE &&
			(time < distributed_substep_states_taken[state.player_index].time ||
				(time == distributed_substep_states_taken[state.player_index].time &&
					substep_index <= distributed_substep_states_taken[state.player_index].substep_index)))
		{
			continue;
		}
		player = distributed_player(state.player_index);
		unit_index = distributed_living_unit(player);
		if (!player || player->local_player_index != NONE || unit_index == NONE ||
			unit_index != state.unit_index || !TEST_FLAG(state.flags, _distributed_unit_alive_bit) ||
			!TEST_FLAG(state.flags, _distributed_unit_placed_bit) ||
			object_get(unit_index)->object.parent_object_index != NONE)
		{
			continue;
		}
		/* (a rider on a vehicle's deck waits for the tick's state, whose deck
		part a sub-step's state has not) */
		{
			struct vehicle_riding_state riding;

			if (biped_riding_get_state(unit_index, &riding) && riding.ticks > 0)
				continue;
		}
		distributed_substep_states_taken[state.player_index].time = time;
		distributed_substep_states_taken[state.player_index].substep_index = substep_index;
		distributed_place_remote_unit(player, unit_index, &state, substep_index);
	}
}

/* (a client) the host's word on every player's unit */
static void distributed_handle_unit_states(
	long time,
	byte const *data,
	byte const *end,
	short count)
{
	short index;

	for (index = 0; index < count; index++)
	{
		struct distributed_unit_state state;
		word size = distributed_unit_state_read(data, end, &state);

		if (!size)
			break;
		data += size;
		/* (what the host's states of its sub-steps until the next tick are
		written against: distributed_substep_state_read) */
		if (state.player_index < MAXIMUM_TRACKED_PLAYERS)
		{
			distributed_substep_base_from_state(&state, TRUE, time,
				&distributed_taken_substep_bases[state.player_index][time & (SUBSTEP_BASE_TICKS - 1)]);
		}
		distributed_handle_unit_state(&state, time);
	}
}

/* (a client of an OpenH1 game, of a message of the host's tick time) whether
a player whose difference it passed over has had no state taken since. A
player sent seldom (dead, or far off and out of sight) is in few of the
host's messages, and those between, all of them known, must not end the
asking before theirs comes whole. Each counts for UNIT_BASE_TICKS of the
host's ticks from their latest passed over, no more: the host sends every
player whole while asked, and in that long sends whole any it still sends
(every sixth tick, or the budget's stretch of it, at the least); one it
sends no more (gone, out of the game, or a slot reused) does not keep the
states whole for good, and one passed over again counts again */
static boolean distributed_unit_players_missing(
	long time)
{
	boolean missing = FALSE;
	short player_index;

	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		if (distributed_unit_missing_times[player_index] == NONE)
			continue;
		if (time - distributed_unit_missing_times[player_index] >= UNIT_BASE_TICKS)
			distributed_unit_missing_times[player_index] = NONE;
		else
			missing = TRUE;
	}
	return missing;
}

/* (a client of an OpenH1 game) the host's word on every player's unit, each
the difference from a state of it this machine said it took, or whole
(distributed_unit_difference_read); one from a state it has not passed over,
and the host asked for them whole until it has */
static void distributed_handle_unit_state_differences(
	long time,
	byte const *data,
	byte const *end,
	short count)
{
	boolean missing = FALSE;
	short index;

	for (index = 0; index < count; index++)
	{
		struct distributed_unit_state state;
		boolean known;
		byte const *entry = data;
		word size = distributed_unit_difference_read(data, end, time, &state, &known);

		if (!size)
			break;
		data += size;
		if (!known)
		{
			/* (whose: a difference's second byte, in either form) */
			if (entry[1] < MAXIMUM_TRACKED_PLAYERS)
				distributed_unit_missing_times[entry[1]] = time;
			missing = TRUE;
			continue;
		}
		if (state.player_index < MAXIMUM_TRACKED_PLAYERS)
		{
			short slot = (short)(time & (UNIT_BASE_TICKS - 1));

			distributed_unit_missing_times[state.player_index] = NONE;
			distributed_unit_bases[state.player_index][slot] = state;
			distributed_unit_base_times[state.player_index][slot] = time;
			distributed_substep_base_from_state(&state, TRUE, time,
				&distributed_taken_substep_bases[state.player_index][time & (SUBSTEP_BASE_TICKS - 1)]);
		}
		distributed_handle_unit_state(&state, time);
	}
	if (distributed_unit_taken_time == NONE || time > distributed_unit_taken_time)
		distributed_unit_taken_time = time;
	/* (asked for whole until a message of a later tick, all of it known, and
	a state taken of each player passed over) */
	if (missing)
	{
		distributed_unit_bases_missing = TRUE;
		distributed_unit_missing_time = time;
	}
	else if (distributed_unit_bases_missing && time > distributed_unit_missing_time &&
		!distributed_unit_players_missing(time))
	{
		distributed_unit_bases_missing = FALSE;
	}
}

/* (a client of an OpenH1 game of several sub-steps a tick, as each tick
ends) each other player whose forwarded input its tick ran not the one
after the last it ran (missed, or late: its copy ran on without it) noted
as gone wrong; then the host asked for the states at its sub-steps of each
player gone wrong since the last ask, for SUBSTEP_REQUEST_TICKS, at most
once in SUBSTEP_REQUEST_RENEW_TICKS a player (the host's window outlasts
that: it runs on while the copy keeps going wrong, and ends
SUBSTEP_REQUEST_TICKS after the last ask) */
static void distributed_client_send_substep_requests(
	void)
{
	struct
	{
		struct distributed_message_header header;
		struct distributed_substep_request entries[MAXIMUM_TRACKED_PLAYERS];
	} message;
	long now = game_time_get();
	short count = 0;
	short player_index;

	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		long key = network_substeps_forwarded_key(player_index);
		long last_key = distributed_substep_wants[player_index].last_key;
		long asked_time = distributed_substep_wants[player_index].asked_time;

		distributed_substep_wants[player_index].last_key = key;
		if (last_key != NONE && key != last_key + 1)
		{
			distributed_substep_wants[player_index].wrong = TRUE;
			distributed_substep_request_counts.missed++;
		}
		if (!distributed_substep_wants[player_index].wrong)
			continue;
		if (asked_time != NONE && now - asked_time >= 0 && now - asked_time < SUBSTEP_REQUEST_RENEW_TICKS)
			continue;
		distributed_substep_wants[player_index].wrong = FALSE;
		distributed_substep_wants[player_index].asked_time = now;
		message.entries[count].player_index = (byte)player_index;
		message.entries[count].ticks = SUBSTEP_REQUEST_TICKS;
		count++;
	}
	if (!count || !network_substeps_active())
		return;
	distributed_substep_request_counts.asked += count;
	distributed_send(&message, _distributed_message_substep_state_requests, count,
		(word)(sizeof(message.header) + count * sizeof(struct distributed_substep_request)), _distributed_to_host);
}

/* ---------- input */

/* (a client) its own players' input of the tick just run, with the buttons
of the ticks before it, to the host: one the same as the last it sent whole
held (distributed_input_held), its tick and its word on the host's ticks
all the same */
static void distributed_client_send_inputs(
	void)
{
	struct
	{
		struct distributed_message_header header;
		struct distributed_player_input inputs[MAXIMUM_LOCAL_PLAYERS];
	} message;
	struct
	{
		struct distributed_message_header header;
		struct distributed_player_held entries[MAXIMUM_LOCAL_PLAYERS];
	} held;
	short count = 0;
	short held_count = 0;
	boolean holds = distributed_client_holds();
	short local_player_index;

	for (local_player_index = 0; local_player_index < MAXIMUM_LOCAL_PLAYERS; local_player_index++)
	{
		long player_index = local_player_get_player_index(local_player_index);
		struct distributed_player_input *input = &message.inputs[count];

		if (player_index == NONE)
			continue;
		csmemset(input, 0, sizeof(*input));
		if (!update_client_distributed_input(local_player_index, &input->tick, &input->action, input->control_flags))
			continue;
		input->player_index = distributed_player_to_byte(player_index);
		input->structure_bsp_index = (byte)global_structure_bsp_index_get();
		input->coop_no_friendly_fire = network_coop_active() && !network_coop_own_friendly_fire();
		input->host_time = distributed_host_time;
		/* (an OpenH1 game's: the host's ticks from the latest whose states
		this machine took to host_time, the states' differences written
		against them; UNIT_STATES_WHOLE for none, or one missed, to have
		them whole. A Legacy game's byte as before) */
		if (network_standard_agreed_rate() != 0)
		{
			input->pad = UNIT_STATES_WHOLE;
			if (!distributed_unit_bases_missing && distributed_unit_taken_time != NONE && distributed_host_time != NONE &&
				distributed_host_time >= distributed_unit_taken_time)
			{
				input->pad = (byte)MIN(distributed_host_time - distributed_unit_taken_time, UNIT_STATES_WHOLE - 1);
			}
		}
		if (!holds)
			distributed_inputs_held_sent[local_player_index].valid = FALSE;
		else
		{
			unsigned long checksum = distributed_input_checksum(input);

			if (distributed_input_held(&distributed_inputs_held_sent[local_player_index], checksum, game_time_get()))
			{
				struct distributed_player_held *entry = &held.entries[held_count++];

				csmemset(entry, 0, sizeof(*entry));
				entry->player_index = input->player_index;
				entry->pad = input->pad;
				entry->tick = input->tick;
				entry->host_time = input->host_time;
				entry->checksum = checksum;
				continue;
			}
		}
		NETWORK_LATENCY_TRACE(
			network_latency_trace_sample('I', input->player_index, input->tick, 0);
			network_latency_trace_queued('I', input->player_index, input->tick, 0, -1));
		count++;
	}
	if (count)
	{
		distributed_send(&message, _distributed_message_player_inputs, count,
			(word)(sizeof(message.header) + count * sizeof(struct distributed_player_input)), _distributed_to_host);
	}
	if (held_count)
	{
		distributed_send(&held, _distributed_message_player_inputs_held, held_count,
			(word)(sizeof(held.header) + held_count * sizeof(struct distributed_player_held)), _distributed_to_host);
	}
}

static void distributed_forward_note(short player_index, long tick, struct player_action const *action,
	unsigned short const *control_flags);

/* (the host, in co-op) where each client player's input last faced, by
absolute index: how far it turns between inputs is its looking around */
static struct
{
	boolean valid;
	real_euler_angles2d facing;
} distributed_input_facings[MAXIMUM_TRACKED_PLAYERS];

/* (the host, in co-op) a client player's input counted in the scripts'
action tests, as a local player's is (player_control_action_test_note) */
static void distributed_note_input_actions(
	short player_index,
	struct player_action const *action)
{
	real_euler_angles2d turn = { 0.0f, 0.0f };

	if (distributed_input_facings[player_index].valid)
	{
		turn.yaw = action->desired_facing.yaw - distributed_input_facings[player_index].facing.yaw;
		turn.pitch = action->desired_facing.pitch - distributed_input_facings[player_index].facing.pitch;
		/* (the short way round) */
		if (turn.yaw > _pi)
			turn.yaw -= 2.0f * _pi;
		else if (turn.yaw < -_pi)
			turn.yaw += 2.0f * _pi;
	}
	distributed_input_facings[player_index].valid = TRUE;
	distributed_input_facings[player_index].facing = action->desired_facing;
	player_control_action_test_note(action->control_flags, &turn, &action->throttle, action->primary_trigger);
}

/* (the host) a client's input's word on the host's tick it has had, and its
own tick: the latest of a message's (host_time, heard_tick) */
static void distributed_input_echo(
	long machine_index,
	struct distributed_player_input const *input,
	long *host_time,
	long *heard_tick)
{
	if (input->host_time != NONE && (*host_time == NONE || input->host_time > *host_time))
	{
		*host_time = input->host_time;
		/* (an OpenH1 client's word on the states it took: their
		differences go from the latest of them, distributed_unit_difference_write;
		none, or one ahead of this machine's clock, whole) */
		if (network_standard_hosting() && machine_index >= 0 && machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES)
		{
			distributed_unit_acked_times[machine_index] = input->pad == UNIT_STATES_WHOLE ||
				input->host_time > game_time_get() ? NONE : input->host_time - input->pad;
		}
	}
	if (*heard_tick == NONE || input->tick > *heard_tick)
		*heard_tick = input->tick;
}

/* a client's input's checksum (its 32 bits), as one held repeats it: all of
it but its tick and its word on the host's (tick, host_time, pad) */
static unsigned long distributed_input_checksum(
	struct distributed_player_input const *input)
{
	struct distributed_player_input copy;

	csmemcpy(&copy, input, sizeof(copy));
	copy.tick = 0;
	copy.host_time = 0;
	copy.pad = 0;
	return distributed_checksum(&copy, sizeof(copy)) & 0xFFFFFFFFUL;
}

/* (the host) a client's players' input, and from it (once a message) how
long a message takes that client and back; the inputs past taken (of held
ones the host has not whole: distributed_handle_held) for that alone */
static void distributed_handle_inputs(
	long machine_index,
	struct distributed_player_input const *inputs,
	short count,
	short taken)
{
	long host_time = NONE;
	long heard_tick = NONE;
	short index;

	for (index = 0; index < count; index++)
	{
		struct distributed_player_input const *input = &inputs[index];
		struct player_datum *player;
		struct player_action action;

		if (input->player_index >= MAXIMUM_TRACKED_PLAYERS ||
			!distributed_machine_has_player(machine_index, input->player_index))
		{
			continue;
		}
		player = distributed_player(input->player_index);
		if (!player)
			continue;
		if (index >= taken)
		{
			distributed_input_echo(machine_index, input, &host_time, &heard_tick);
			continue;
		}
		NETWORK_LATENCY_TRACE(network_latency_trace_received('I', input->player_index, input->tick, 0, game_time_get()));
		/* (what a held one repeats: distributed_handle_held) */
		distributed_held_inputs[input->player_index].valid = TRUE;
		distributed_held_inputs[input->player_index].checksum = distributed_input_checksum(input);
		csmemcpy(&distributed_held_inputs[input->player_index].input, input, sizeof(*input));
		/* (the sticks and the trigger no further than a controller's) */
		action = input->action;
		/* Only the defined input bits are accepted; forced-off wins. */
		action.control_flags &= 0x1FFFFUL;
		action.throttle.i = PIN(action.throttle.i, -1.0f, 1.0f);
		action.throttle.j = PIN(action.throttle.j, -1.0f, 1.0f);
		action.primary_trigger = PIN(action.primary_trigger, 0.0f, 1.0f);
		/* (a spectator's buttons pick whom it watches: not counted) */
		if (network_coop_active() && player->unit_index != NONE)
			distributed_note_input_actions(input->player_index, &action);
		network_coop_note_player_structure_bsp(input->player_index, input->structure_bsp_index);
		network_coop_note_player_friendly_fire(DATUM_INDEX_NEW(input->player_index, player->identifier),
			!input->coop_no_friendly_fire);
		/* (an OpenH1 game's: sent on to the other clients as it came, the
		latest of the frame's, network_distributed_frame_received) */
		if (update_server_handle_distributed_input(DATUM_INDEX_NEW(input->player_index, player->identifier),
			input->tick, &action, input->control_flags, DISTRIBUTED_INPUT_HISTORY,
			distributed_sender_clock(machine_index)))
		{
			distributed_forward_note(input->player_index, input->tick, &action, input->control_flags);
		}
		/* (for the tests' reports: the newest, as the input taken is, or one
		a second or more older, the client's clock set back; the subtraction
		kept from overflowing, as the tick is the client's word; the next tick
		to begin takes it) */
		{
			long newest = distributed_divergence.input_heard_time[input->player_index];

			if (newest == NONE || input->tick > newest ||
				(newest >= LONG_MIN + TICKS_PER_SECOND && input->tick < newest - TICKS_PER_SECOND))
			{
				distributed_divergence.input_heard_time[input->player_index] = input->tick;
			}
		}
		distributed_input_echo(machine_index, input, &host_time, &heard_tick);
	}
	/* (an OpenH1 client's: how long before the host's tick of its number its
	input came, network_clock.c) */
	if (heard_tick != NONE)
		network_clock_input_heard(machine_index, heard_tick);
	if (host_time != NONE && machine_index >= 0 && machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES)
	{
		long sample = game_time_get() - host_time;

		/* (a longer one as the longest taken) */
		if (sample >= 0)
		{
			sample = MIN(sample, MAXIMUM_ROUND_TRIP_TICKS);
			/* (as TCP smooths its own: an eighth, a quarter) */
			if (!distributed_round_trips[machine_index].valid)
			{
				distributed_round_trips[machine_index].valid = TRUE;
				distributed_round_trips[machine_index].average = (real)sample;
				distributed_round_trips[machine_index].deviation = (real)sample / 2.0f;
			}
			else
			{
				real difference = (real)sample - distributed_round_trips[machine_index].average;

				distributed_round_trips[machine_index].average += difference / 8.0f;
				distributed_round_trips[machine_index].deviation +=
					((real)fabs(difference) - distributed_round_trips[machine_index].deviation) / 4.0f;
			}
		}
		/* (the same timed in milliseconds, for the latency meter: by when
		this machine sent that tick) */
		{
			long milliseconds = distributed_milliseconds_since_tick(host_time);

			if (milliseconds != NONE)
			{
				distributed_smooth_ping(&distributed_round_trips[machine_index].milliseconds_valid,
					&distributed_round_trips[machine_index].milliseconds, milliseconds);
			}
		}
	}
}

/* (the host of an OpenH1 game) a client's players' input, or predictions,
held (distributed_player_held): each the last it had whole of the player
again, of this tick, where its checksum is the same; an input not had
whole still the client's word on the host's tick and its own (the round
trip and the clock are measured by it as by a whole one) */
static void distributed_handle_held(
	long machine_index,
	byte type,
	long time,
	struct distributed_player_held const *entries,
	short count)
{
	struct distributed_player_input inputs[MAXIMUM_LOCAL_PLAYERS];
	struct distributed_player_input echoes[MAXIMUM_LOCAL_PLAYERS];
	short taken = 0;
	short echo_count = 0;
	short index;

	if (!network_standard_hosting())
		return;
	for (index = 0; index < count && index < MAXIMUM_LOCAL_PLAYERS; index++)
	{
		struct distributed_player_held held;
		short player_index;

		csmemcpy(&held, &entries[index], sizeof(held));
		player_index = held.player_index;
		if (player_index >= MAXIMUM_TRACKED_PLAYERS || !distributed_machine_has_player(machine_index, player_index))
			continue;
		if (type == _distributed_message_player_prediction_held)
		{
			if (distributed_held_predictions[player_index].valid &&
				distributed_held_predictions[player_index].checksum == held.checksum)
			{
				distributed_handle_predictions(machine_index, time, distributed_held_predictions[player_index].bytes,
					distributed_held_predictions[player_index].bytes + distributed_held_predictions[player_index].size,
					1);
			}
			continue;
		}
		if (distributed_held_inputs[player_index].valid && distributed_held_inputs[player_index].checksum == held.checksum)
		{
			csmemcpy(&inputs[taken], &distributed_held_inputs[player_index].input, sizeof(inputs[taken]));
			inputs[taken].tick = held.tick;
			inputs[taken].host_time = held.host_time;
			inputs[taken].pad = held.pad;
			taken++;
		}
		else
		{
			csmemset(&echoes[echo_count], 0, sizeof(echoes[echo_count]));
			echoes[echo_count].player_index = (byte)player_index;
			echoes[echo_count].tick = held.tick;
			echoes[echo_count].host_time = held.host_time;
			echoes[echo_count].pad = held.pad;
			echo_count++;
		}
	}
	/* (the held ones' word on the ticks with the inputs taken, else alone:
	once a message, as a whole input's) */
	if (taken)
		distributed_handle_inputs(machine_index, inputs, taken, taken);
	else if (echo_count)
		distributed_handle_inputs(machine_index, echoes, echo_count, 0);
}

/* the cluster the object (or what it rides) is in, NONE for none */
static short distributed_object_cluster(
	long object_index)
{
	struct object_datum *object = object_get(object_index);

	while (object->object.parent_object_index != NONE)
		object = object_get(object->object.parent_object_index);
	return object->object.location.cluster_index;
}

/* whether a viewer whose cluster's row of the map's potentially visible set
is pvs (NULL: none, outside the map's clusters) could see the cluster: one
outside the map's clusters is in sight, to be safe */
static boolean distributed_pvs_sees(
	unsigned long const *pvs,
	short cluster_index,
	short cluster_count)
{
	return !pvs || cluster_index < 0 || cluster_index >= cluster_count || BIT_VECTOR_TEST_FLAG(pvs, cluster_index);
}

boolean distributed_machine_sees_cluster(
	long machine_index,
	short cluster_index)
{
	struct structure_bsp *structure_bsp = global_structure_bsp_get();
	short cluster_count = structure_bsp ? (short)structure_bsp->clusters.count : 0;
	boolean viewers = FALSE;
	short index;

	if (machine_index < 0 || machine_index >= HALO_PORT_MAXIMUM_NETWORK_MACHINES)
		return TRUE;
	/* (the viewers the player plan last found: distributed_host_plan_players) */
	for (index = 0; index < MAXIMUM_LOCAL_PLAYERS; index++)
	{
		struct distributed_viewer const *viewer = &distributed_viewers[machine_index][index];

		if (!viewer->valid)
			continue;
		viewers = TRUE;
		if (distributed_pvs_sees(viewer->cluster_index >= 0 && viewer->cluster_index < cluster_count ?
			structure_bsp_get_cluster_pvs(structure_bsp, viewer->cluster_index) : NULL, cluster_index, cluster_count))
		{
			return TRUE;
		}
	}
	/* (a client that has had no player alive watches anyone) */
	return !viewers;
}

/* whether a client can react to a player where they are: in sight of its
players (the plan's potentially visible set), or within
MIDDLE_PLAYER_DISTANCE of one of them, as the plan last had them, or with
none of them yet (it watches anyone). What the plan forwards a client at
once is of these (distributed_forward_immediate) */
static boolean distributed_reacts_at(
	long machine_index,
	real_point3d const *origin,
	short cluster_index)
{
	short index;

	if (distributed_machine_sees_cluster(machine_index, cluster_index))
		return TRUE;
	for (index = 0; index < MAXIMUM_LOCAL_PLAYERS; index++)
	{
		struct distributed_viewer const *viewer = &distributed_viewers[machine_index][index];
		real dx, dy, dz;

		if (!viewer->valid)
			continue;
		dx = origin->x - viewer->position.x;
		dy = origin->y - viewer->position.y;
		dz = origin->z - viewer->position.z;
		if (dx * dx + dy * dy + dz * dz < MIDDLE_PLAYER_DISTANCE * MIDDLE_PLAYER_DISTANCE)
			return TRUE;
	}
	return FALSE;
}

/* (the host) whether what a player's sub-steps ran goes to a client at
once: as the last plan found (distributed_forward_immediate), or, since it,
come where the client can react to them (distributed_reacts_at, now: at
once, from this sub-step on) */
static boolean distributed_forward_reacts(
	long machine_index,
	short player_index)
{
	struct player_datum *player;
	long unit_index;
	real_point3d origin;

	if (distributed_forward_immediate[machine_index][player_index])
		return TRUE;
	player = distributed_player(player_index);
	unit_index = player ? distributed_living_unit(player) : NONE;
	if (unit_index == NONE)
		return FALSE;
	object_get_origin(unit_index, &origin);
	if (!distributed_reacts_at(machine_index, &origin, distributed_object_cluster(unit_index)))
		return FALSE;
	distributed_forward_immediate[machine_index][player_index] = TRUE;
	return TRUE;
}

/* the player's input as the host's tick ran it, in fewer bytes; whether
their buttons or choices changed in the ticks it carries */
static boolean distributed_relayed_action_from(
	short player_index,
	struct player_action const **recent,
	short const *recent_counts,
	struct distributed_relayed_action *relayed)
{
	struct player_action const *action = &recent[0][player_index];
	real throttle_i = action->throttle.i > 1.0f ? 1.0f : action->throttle.i < -1.0f ? -1.0f : action->throttle.i;
	real throttle_j = action->throttle.j > 1.0f ? 1.0f : action->throttle.j < -1.0f ? -1.0f : action->throttle.j;
	real trigger = action->primary_trigger > 1.0f ? 1.0f : action->primary_trigger < 0.0f ? 0.0f :
		action->primary_trigger;
	boolean changed = FALSE;
	short history;

	csmemset(relayed, 0, sizeof(*relayed));
	relayed->player_index = (byte)player_index;
	relayed->desired_weapon_index = (signed char)action->desired_weapon_index;
	relayed->desired_grenade_index = (signed char)action->desired_grenade_index;
	relayed->desired_zoom_level = (signed char)MIN(action->desired_zoom_level, 127);
	for (history = 0; history < DISTRIBUTED_INPUT_HISTORY; history++)
	{
		struct player_action const *past = recent[history] && player_index < recent_counts[history] ?
			&recent[history][player_index] : NULL;

		relayed->control_flags[history] = past ? (unsigned short)past->control_flags : 0;
		if (history > 0 && (!past || relayed->control_flags[history] != relayed->control_flags[history - 1] ||
			past->desired_weapon_index != action->desired_weapon_index ||
			past->desired_grenade_index != action->desired_grenade_index ||
			past->desired_zoom_level != action->desired_zoom_level))
		{
			changed = TRUE;
		}
	}
	relayed->yaw = distributed_angle_pack(action->desired_facing.yaw);
	relayed->pitch = distributed_angle_pack(action->desired_facing.pitch);
	relayed->throttle_i = (signed char)(long)floor(throttle_i * 127.0f + 0.5f);
	relayed->throttle_j = (signed char)(long)floor(throttle_j * 127.0f + 0.5f);
	relayed->primary_trigger = (byte)(long)floor(trigger * 255.0f + 0.5f);
	return changed;
}

/* the action's bytes on the wire (at most
DISTRIBUTED_RELAYED_ACTION_MAXIMUM_SIZE): its player and parts, the
choices, facing, sticks and trigger, the latest tick's buttons, and those of
the ticks before only where they differ from the tick after's
(distributed_relayed_action_read) */
static word distributed_relayed_action_write(
	struct distributed_relayed_action const *relayed,
	byte *buffer)
{
	byte parts = 0;
	byte *cursor = buffer + 2;
	short history;

	cursor = distributed_put(cursor, &relayed->desired_weapon_index, sizeof(relayed->desired_weapon_index));
	cursor = distributed_put(cursor, &relayed->desired_grenade_index, sizeof(relayed->desired_grenade_index));
	cursor = distributed_put(cursor, &relayed->desired_zoom_level, sizeof(relayed->desired_zoom_level));
	cursor = distributed_put(cursor, &relayed->yaw, sizeof(relayed->yaw));
	cursor = distributed_put(cursor, &relayed->pitch, sizeof(relayed->pitch));
	cursor = distributed_put(cursor, &relayed->throttle_i, sizeof(relayed->throttle_i));
	cursor = distributed_put(cursor, &relayed->throttle_j, sizeof(relayed->throttle_j));
	cursor = distributed_put(cursor, &relayed->primary_trigger, sizeof(relayed->primary_trigger));
	cursor = distributed_put(cursor, &relayed->control_flags[0], sizeof(relayed->control_flags[0]));
	for (history = 1; history < DISTRIBUTED_INPUT_HISTORY; history++)
	{
		if (relayed->control_flags[history] != relayed->control_flags[history - 1])
		{
			SET_FLAG(parts, history - 1, TRUE);
			cursor = distributed_put(cursor, &relayed->control_flags[history], sizeof(relayed->control_flags[history]));
		}
	}
	buffer[0] = relayed->player_index;
	buffer[1] = parts;
	return (word)(cursor - buffer);
}

/* an action from its bytes on the wire, no further than end: the bytes it
took, 0 for none that make one */
static word distributed_relayed_action_read(
	byte const *buffer,
	byte const *end,
	struct distributed_relayed_action *relayed)
{
	byte const *cursor = buffer;
	byte parts;
	short history;

	csmemset(relayed, 0, sizeof(*relayed));
	if (!distributed_take(&cursor, end, &relayed->player_index, sizeof(relayed->player_index)) ||
		!distributed_take(&cursor, end, &parts, sizeof(parts)) ||
		!distributed_take(&cursor, end, &relayed->desired_weapon_index, sizeof(relayed->desired_weapon_index)) ||
		!distributed_take(&cursor, end, &relayed->desired_grenade_index, sizeof(relayed->desired_grenade_index)) ||
		!distributed_take(&cursor, end, &relayed->desired_zoom_level, sizeof(relayed->desired_zoom_level)) ||
		!distributed_take(&cursor, end, &relayed->yaw, sizeof(relayed->yaw)) ||
		!distributed_take(&cursor, end, &relayed->pitch, sizeof(relayed->pitch)) ||
		!distributed_take(&cursor, end, &relayed->throttle_i, sizeof(relayed->throttle_i)) ||
		!distributed_take(&cursor, end, &relayed->throttle_j, sizeof(relayed->throttle_j)) ||
		!distributed_take(&cursor, end, &relayed->primary_trigger, sizeof(relayed->primary_trigger)) ||
		!distributed_take(&cursor, end, &relayed->control_flags[0], sizeof(relayed->control_flags[0])))
	{
		return 0;
	}
	for (history = 1; history < DISTRIBUTED_INPUT_HISTORY; history++)
	{
		if (!TEST_FLAG(parts, history - 1))
			relayed->control_flags[history] = relayed->control_flags[history - 1];
		else if (!distributed_take(&cursor, end, &relayed->control_flags[history],
			sizeof(relayed->control_flags[history])))
		{
			return 0;
		}
	}
	return (word)(cursor - buffer);
}

/* ---------- relayed actions packed
To an OpenH1 client, unless debug.network_forms_before
(_distributed_message_relayed_actions_packed): the entries of a
_distributed_message_relayed_actions message, each without what is at its
usual value, which most of a bot's are (no choice, no trigger, no buttons):
its parts byte first, with the buttons' history bits as before and a bit
each for its choices, sticks, trigger and latest buttons, there only where
not none (NONE for a choice, 0 else), and one for its player being the one
after the entry before's in the message (else its byte); then the choices,
the facing, the sticks, the trigger, the latest buttons and the ticks'
before as before. Every value exact: the client makes the message of the
entries back, every byte as it was (distributed_relayed_actions_unpack),
and takes it as before. 7 or 8 bytes a bot's, not 14 */
enum
{
	_relayed_packed_choices_bit = DISTRIBUTED_INPUT_HISTORY - 1,
	_relayed_packed_sticks_bit,
	_relayed_packed_trigger_bit,
	_relayed_packed_buttons_bit,
	_relayed_packed_next_player_bit,
};

typedef char relayed_packed_parts_assert[_relayed_packed_next_player_bit <= 7 ? 1 : -1];

/* the action's bytes packed (at most DISTRIBUTED_RELAYED_ACTION_MAXIMUM_SIZE),
before the player of the entry before it in the message (NONE for none) */
static word distributed_relayed_action_pack(
	struct distributed_relayed_action const *relayed,
	short before,
	byte *buffer)
{
	byte parts = 0;
	byte *cursor = buffer + 1;
	short history;

	if (before != NONE && relayed->player_index == before + 1)
		SET_FLAG(parts, _relayed_packed_next_player_bit, TRUE);
	else
		cursor = distributed_put(cursor, &relayed->player_index, sizeof(relayed->player_index));
	if (relayed->desired_weapon_index != NONE || relayed->desired_grenade_index != NONE ||
		relayed->desired_zoom_level != NONE)
	{
		SET_FLAG(parts, _relayed_packed_choices_bit, TRUE);
		cursor = distributed_put(cursor, &relayed->desired_weapon_index, sizeof(relayed->desired_weapon_index));
		cursor = distributed_put(cursor, &relayed->desired_grenade_index, sizeof(relayed->desired_grenade_index));
		cursor = distributed_put(cursor, &relayed->desired_zoom_level, sizeof(relayed->desired_zoom_level));
	}
	cursor = distributed_put(cursor, &relayed->yaw, sizeof(relayed->yaw));
	cursor = distributed_put(cursor, &relayed->pitch, sizeof(relayed->pitch));
	if (relayed->throttle_i || relayed->throttle_j)
	{
		SET_FLAG(parts, _relayed_packed_sticks_bit, TRUE);
		cursor = distributed_put(cursor, &relayed->throttle_i, sizeof(relayed->throttle_i));
		cursor = distributed_put(cursor, &relayed->throttle_j, sizeof(relayed->throttle_j));
	}
	if (relayed->primary_trigger)
	{
		SET_FLAG(parts, _relayed_packed_trigger_bit, TRUE);
		cursor = distributed_put(cursor, &relayed->primary_trigger, sizeof(relayed->primary_trigger));
	}
	if (relayed->control_flags[0])
	{
		SET_FLAG(parts, _relayed_packed_buttons_bit, TRUE);
		cursor = distributed_put(cursor, &relayed->control_flags[0], sizeof(relayed->control_flags[0]));
	}
	for (history = 1; history < DISTRIBUTED_INPUT_HISTORY; history++)
	{
		if (relayed->control_flags[history] != relayed->control_flags[history - 1])
		{
			SET_FLAG(parts, history - 1, TRUE);
			cursor = distributed_put(cursor, &relayed->control_flags[history], sizeof(relayed->control_flags[history]));
		}
	}
	buffer[0] = parts;
	return (word)(cursor - buffer);
}

/* a packed action from its bytes, no further than end, after the entry of
the player before (NONE for none): the bytes it took, 0 for none that make one */
static word distributed_relayed_action_unpack(
	byte const *buffer,
	byte const *end,
	short before,
	struct distributed_relayed_action *relayed)
{
	byte const *cursor = buffer;
	byte parts;
	short history;

	csmemset(relayed, 0, sizeof(*relayed));
	relayed->desired_weapon_index = NONE;
	relayed->desired_grenade_index = NONE;
	relayed->desired_zoom_level = NONE;
	if (!distributed_take(&cursor, end, &parts, sizeof(parts)))
		return 0;
	if (TEST_FLAG(parts, _relayed_packed_next_player_bit))
	{
		if (before == NONE || before + 1 > 0xFF)
			return 0;
		relayed->player_index = (byte)(before + 1);
	}
	else if (!distributed_take(&cursor, end, &relayed->player_index, sizeof(relayed->player_index)))
		return 0;
	if (TEST_FLAG(parts, _relayed_packed_choices_bit) &&
		(!distributed_take(&cursor, end, &relayed->desired_weapon_index, sizeof(relayed->desired_weapon_index)) ||
		!distributed_take(&cursor, end, &relayed->desired_grenade_index, sizeof(relayed->desired_grenade_index)) ||
		!distributed_take(&cursor, end, &relayed->desired_zoom_level, sizeof(relayed->desired_zoom_level))))
	{
		return 0;
	}
	if (!distributed_take(&cursor, end, &relayed->yaw, sizeof(relayed->yaw)) ||
		!distributed_take(&cursor, end, &relayed->pitch, sizeof(relayed->pitch)))
	{
		return 0;
	}
	if (TEST_FLAG(parts, _relayed_packed_sticks_bit) &&
		(!distributed_take(&cursor, end, &relayed->throttle_i, sizeof(relayed->throttle_i)) ||
		!distributed_take(&cursor, end, &relayed->throttle_j, sizeof(relayed->throttle_j))))
	{
		return 0;
	}
	if (TEST_FLAG(parts, _relayed_packed_trigger_bit) &&
		!distributed_take(&cursor, end, &relayed->primary_trigger, sizeof(relayed->primary_trigger)))
	{
		return 0;
	}
	if (TEST_FLAG(parts, _relayed_packed_buttons_bit) &&
		!distributed_take(&cursor, end, &relayed->control_flags[0], sizeof(relayed->control_flags[0])))
	{
		return 0;
	}
	for (history = 1; history < DISTRIBUTED_INPUT_HISTORY; history++)
	{
		if (!TEST_FLAG(parts, history - 1))
			relayed->control_flags[history] = relayed->control_flags[history - 1];
		else if (!distributed_take(&cursor, end, &relayed->control_flags[history],
			sizeof(relayed->control_flags[history])))
		{
			return 0;
		}
	}
	return (word)(cursor - buffer);
}

/* (the host) an action into the packer's message of them, packed or (not
packed) whole; before is the player of the entry before it in the message
(NONE for none), the action's after */
static void distributed_relayed_action_add(
	struct distributed_packer *packer,
	struct distributed_relayed_action const *action,
	boolean packed,
	short *before)
{
	byte entry[DISTRIBUTED_RELAYED_ACTION_MAXIMUM_SIZE];
	word size;

	if (!packed)
		size = distributed_relayed_action_write(action, entry);
	else
	{
		size = distributed_relayed_action_pack(action, *before, entry);
		/* (the first of another message: its player whole) */
		if (*before != NONE && !distributed_packer_joins(packer, size))
			size = distributed_relayed_action_pack(action, NONE, entry);
	}
	distributed_packer_add(packer, entry, size);
	*before = packer->count ? (short)action->player_index : NONE;
}

/* (a client) a packed message of the relayed actions made back into the
message of them (_distributed_message_relayed_actions) at unpacked, of at
most maximum bytes: its size, 0 for one that makes none */
static word distributed_relayed_actions_unpack(
	void const *message,
	word size,
	void *unpacked,
	word maximum)
{
	struct distributed_message_header header;
	byte const *cursor = (byte const *)message + sizeof(header);
	byte const *end = (byte const *)message + size;
	long update_number;
	word used = (word)(sizeof(header) + sizeof(update_number));
	short before = NONE;
	short index;

	if (size < sizeof(header) || maximum < used)
		return 0;
	csmemcpy(&header, message, sizeof(header));
	if (!distributed_take(&cursor, end, &update_number, sizeof(update_number)))
		return 0;
	csmemcpy((byte *)unpacked + sizeof(header), &update_number, sizeof(update_number));
	for (index = 0; index < header.count; index++)
	{
		struct distributed_relayed_action relayed;
		word taken = distributed_relayed_action_unpack(cursor, end, before, &relayed);

		if (!taken || maximum - used < DISTRIBUTED_RELAYED_ACTION_MAXIMUM_SIZE)
			return 0;
		cursor += taken;
		used = (word)(used + distributed_relayed_action_write(&relayed, (byte *)unpacked + used));
		before = relayed.player_index;
	}
	header.type = _distributed_message_relayed_actions;
	csmemcpy(unpacked, &header, sizeof(header));
	return used;
}

/* ---------- forwarded input
An OpenH1 game's host sends a client's players' input on to its other OpenH1
clients as it comes (NETCODE.md, "Forwarded input"), not at its next tick:
the frame's inputs heard, after its datagrams are read
(network_distributed_frame_received), each the latest of its player's, with
its sub-steps, in one datagram a client. A client drives the player from them
while they come (player_queues_new.c's forwarded actions). Only to clients
its last tick's plan sends the player every tick or every second tick (near,
or aimed at), every second of the player's ticks, and at once whose buttons
or choices changed; the host's tick relays the input to the others as before,
and to these too once none has been forwarded for a while (its client gone
silent). The host's own simulation takes the input at its tick, as before. */

/* (the host) a client's player's input taken as it came: to send on */
static void distributed_forward_note(
	short player_index,
	long tick,
	struct player_action const *action,
	unsigned short const *control_flags)
{
	struct player_action const *recent[DISTRIBUTED_INPUT_HISTORY];
	struct player_action history[DISTRIBUTED_INPUT_HISTORY];
	short counts[DISTRIBUTED_INPUT_HISTORY];
	short index;

	if (!network_standard_hosting() || player_index < 0 || player_index >= MAXIMUM_TRACKED_PLAYERS)
		return;
	/* (the relayed action as distributed_relayed_action_from makes it from
	each tick's actions, from this input and its ticks' buttons: the
	player's alone, at index 0 of each) */
	for (index = 0; index < DISTRIBUTED_INPUT_HISTORY; index++)
	{
		history[index] = *action;
		history[index].control_flags = control_flags[index];
		recent[index] = &history[index];
		counts[index] = 1;
	}
	{
		struct distributed_relayed_action relayed;
		boolean changed = distributed_relayed_action_from(0, recent, counts, &relayed);

		relayed.player_index = (byte)player_index;
		/* (a choice changed since the last forwarded) */
		if (distributed_forwards[player_index].valid &&
			(distributed_forwards[player_index].action.desired_weapon_index != relayed.desired_weapon_index ||
			distributed_forwards[player_index].action.desired_grenade_index != relayed.desired_grenade_index ||
			distributed_forwards[player_index].action.desired_zoom_level != relayed.desired_zoom_level))
		{
			changed = TRUE;
		}
		/* (several in a frame: their changes kept for the one sent) */
		if (distributed_forwards[player_index].pending)
			changed |= distributed_forwards[player_index].changed;
		distributed_forwards[player_index].pending = TRUE;
		distributed_forwards[player_index].valid = TRUE;
		distributed_forwards[player_index].tick = tick;
		distributed_forwards[player_index].action = relayed;
		distributed_forwards[player_index].changed = changed;
	}
}

/* whether the host's tick has forwarded the player's input it ran to the
client lately (then it relays it none) */
static boolean distributed_forward_covers(
	long machine_index,
	short player_index)
{
	long input_time = distributed_divergence.input_time[player_index];

	return input_time != NONE && distributed_forwarded_times[machine_index][player_index] != NONE &&
		game_time_get() - distributed_forwarded_times[machine_index][player_index] <= FORWARDED_INPUT_RELAY_TICKS &&
		distributed_forwarded_ticks[machine_index][player_index] >= input_time;
}

/* (the host) whether a player's input its tick ran is relayed to an OpenH1
client this tick, not forwarded to it lately: on a change only, at the rate
the player plan sends the player (planned: its ticks), as it went before
for a player that changes. At once: a change of its buttons (in the ticks it
carries, pressed, or since last relayed) or choices, and the tick its
forwards stop. On the plan's ticks: a change of its facing, sticks or
trigger since last relayed, or sub-steps that changed anything (their record
goes with it), and once more after any change (one lost datagram healed
within the plan's period; and the input after a sub-steps' record, which the
client replays until it has a later input, goes when it went before).
Unchanged, RELAYED_ACTION_REFRESH_TICKS after it last went. A relayed input
is the input of the tick it is sent at, the latest: a refresh is never older
than a change sent before it */
static boolean distributed_relayed_action_due(
	long machine_index,
	short player_index,
	boolean pressed,
	boolean substeps,
	boolean planned,
	long now)
{
	struct distributed_relayed_sent *sent = &distributed_relayed_sent[machine_index][player_index];
	struct distributed_relayed_action const *action = &distributed_host_actions[player_index];
	boolean at_once = pressed || !sent->valid || sent->covered ||
		action->desired_weapon_index != sent->action.desired_weapon_index ||
		action->desired_grenade_index != sent->action.desired_grenade_index ||
		action->desired_zoom_level != sent->action.desired_zoom_level ||
		action->control_flags[0] != sent->action.control_flags[0];
	boolean moved = action->yaw != sent->action.yaw || action->pitch != sent->action.pitch ||
		action->throttle_i != sent->action.throttle_i || action->throttle_j != sent->action.throttle_j ||
		action->primary_trigger != sent->action.primary_trigger || substeps;

	sent->covered = FALSE;
	if (at_once || (planned && moved))
		sent->repeat = TRUE;
	else if (planned && sent->repeat)
		sent->repeat = FALSE;
	else if (now - sent->time < RELAYED_ACTION_REFRESH_TICKS)
		return FALSE;
	sent->valid = TRUE;
	sent->time = now;
	sent->action = *action;
	return TRUE;
}

/* (the host) whether any client is owed a press (distributed_far_owed) */
static boolean distributed_far_owed_any(
	void)
{
	long machine_index;
	short player_index;

	for (machine_index = 0; machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES; machine_index++)
	{
		for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
		{
			if (distributed_far_owed[machine_index][player_index])
				return TRUE;
		}
	}
	return FALSE;
}

/* (the host, as its plan begins for the client) the client's byte budget
refilled with the tick's share, and what it cannot react to sent it twice
as seldom where the last tick took it past its balance (up to
CLIENT_BUDGET_MAXIMUM_STRETCH), twice as often again once half its balance
is back. Nothing it can react to is ever sent it less often
(distributed_host_plan_players, network_objects.c's moving objects) */
static void distributed_budget_tick(
	long machine_index)
{
	long budget = config_integer("network.client_budget") * 1024;
	long *balance = &distributed_budget_balances[machine_index];
	short *stretch = &distributed_budget_stretches[machine_index];
	long capacity;

	if (budget <= 0)
	{
		*balance = 0;
		*stretch = 1;
		return;
	}
	capacity = budget / 4;
	if (*stretch < 1)
		*stretch = 1;
	if (*balance < 0 && *stretch < CLIENT_BUDGET_MAXIMUM_STRETCH)
		*stretch = (short)(*stretch * 2);
	else if (*balance > capacity / 2 && *stretch > 1)
		*stretch = (short)(*stretch / 2);
	*balance = MIN(*balance + budget / TICKS_PER_SECOND, capacity);
}

short distributed_budget_stretch(
	long machine_index)
{
	if (machine_index < 0 || machine_index >= HALO_PORT_MAXIMUM_NETWORK_MACHINES ||
		distributed_budget_stretches[machine_index] < 1)
	{
		return 1;
	}
	return distributed_budget_stretches[machine_index];
}

/* when the host sends on what it heard (distributed_forward_flush) */
enum
{
	/* as its datagrams are read (a frame's, or a dedicated server's wait):
	in a datagram of their own at once, no sooner than the interval after
	the last */
	_forward_at_read,
	/* as a sub-step but a tick's last ends: in the datagram of the
	sub-step's states, which goes then, whatever the interval */
	_forward_at_substep,
	/* as a tick's last sub-step ends: in the tick's datagram, which its
	messages fill and send at once (network_distributed_tick) */
	_forward_at_tick_end,
};

/* (the host, as it reads, not a dedicated server) whether what it read goes
on with its step's datagram, at the step's end: its step due (in
step_milliseconds; negative, overdue) within interval_milliseconds (the
forwarding interval of its reads: as they come, the server's, so that a
press waits for a step only as long as a dedicated server's would between
two datagrams; once a frame, the frame's). In a frame's wait for the display
(display_wait: network_receive.c's thread reads) its step runs once the wait
ends, not as it falls due: with it only where the wait is likely to end
within the interval too (wait_left_milliseconds, by the last wait's length);
not known how soon, at once */
static boolean distributed_forward_waits_for_step(
	real step_milliseconds,
	boolean display_wait,
	real wait_left_milliseconds,
	real interval_milliseconds)
{
	if (display_wait)
	{
		if (wait_left_milliseconds < 0.0f)
			return FALSE;
		if (step_milliseconds < wait_left_milliseconds)
			step_milliseconds = wait_left_milliseconds;
	}
	return step_milliseconds >= 0.0f && step_milliseconds < interval_milliseconds;
}

/* (network_distributed_server_receive) its reads, as the datagrams come */
static boolean distributed_reading_as_they_come;

/* (the host) the inputs heard since last sent on (and the live controls of
the sub-steps, network_substeps.c's), to each OpenH1 client in one datagram:
at a sub-step's end the sub-step's own (one per sub-step and machine, the
messages bound for it together, split only where a datagram is full) */
static void distributed_forward_flush(
	short occasion)
{
	long machine_indices[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
	short machine_count;
	short machine_number;
	short player_index;
	boolean inputs = FALSE;
	boolean live = network_substeps_live_pending() || distributed_far_owed_any();
	static unsigned long long last_sent;
	long interval;
	/* (not system_milliseconds, which the determinism log notes in a tick:
	the host's own players' controls are sent on from a sub-step) */
	unsigned long long now = platform_shared_clock_microseconds() / 1000ull;

	if (game_connection() != _game_connection_network_server || !game_in_progress() || !network_standard_hosting())
		return;
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS && !inputs; player_index++)
		inputs = distributed_forwards[player_index].pending;
	/* (the interval is between datagrams of their own: at a sub-step's end
	one goes anyway, with what is due then) */
	if (!inputs && !live)
		return;
	/* (read as they come, the server's interval: debug.network_timing_before
	keeps the frame's for a host's wait) */
	interval = halo_server_mode() || (distributed_reading_as_they_come &&
		!config_boolean("debug.network_timing_before")) ? FORWARDED_INPUT_SERVER_INTERVAL_MILLISECONDS :
		FORWARDED_INPUT_INTERVAL_MILLISECONDS;
	if (occasion == _forward_at_read && now - last_sent < (unsigned long long)interval)
		return;
	/* (a host's own step due within the interval: with its datagram, at the
	step's end, not in one of their own just before it; a dedicated server,
	and debug.network_timing_before, at once) */
	if (occasion == _forward_at_read && !halo_server_mode() && !config_boolean("debug.network_timing_before"))
	{
		real left;
		boolean display_wait = network_receive_in_wait(&left);

		if (distributed_forward_waits_for_step(game_time_seconds_to_next_step() * 1000.0f, display_wait, left,
			(real)interval))
		{
			return;
		}
	}
	machine_count = distributed_client_machines(machine_indices, HALO_PORT_MAXIMUM_NETWORK_MACHINES);
	for (machine_number = 0; machine_number < machine_count; machine_number++)
	{
		long machine_index = machine_indices[machine_number];
		boolean any = FALSE;

		if (!network_standard_machine_is_openh1(machine_index))
			continue;
		NETWORK_LATENCY_TRACE(network_latency_trace_destination((short)machine_index));
		if (inputs)
		{
			distributed_packer_begin(&distributed_packer, (short)machine_index, _distributed_message_forwarded_inputs,
				NULL, 0);
			for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
			{
				byte entry[DISTRIBUTED_FORWARDED_INPUT_MAXIMUM_SIZE];
				byte period = distributed_forward_periods[machine_index][player_index];
				word size;
				long tick = distributed_forwards[player_index].tick;

				if (!distributed_forwards[player_index].pending || !period || period > 2 ||
					distributed_machine_has_player(machine_index, player_index) ||
					!(period == 1 || distributed_forwards[player_index].changed || ((tick + player_index) & 1) == 0))
				{
					continue;
				}
				size = distributed_relayed_action_write(&distributed_forwards[player_index].action, entry);
				NETWORK_LATENCY_TRACE(network_latency_trace_queued('I', player_index, tick, 0, (short)machine_index));
				csmemcpy(entry + size, &tick, sizeof(tick));
				size += sizeof(tick);
				size += network_substeps_forward_write(player_index, tick, entry + size);
				distributed_packer_add(&distributed_packer, entry, size);
				distributed_forwarded_ticks[machine_index][player_index] = tick;
				distributed_forwarded_times[machine_index][player_index] = game_time_get();
				any = TRUE;
			}
			distributed_packer_flush(&distributed_packer);
		}
		/* (each sub-step's controls of the players near, or aimed at; of
		those further, a press as the host's sub-step ran it) */
		if (live)
		{
			distributed_packer_begin(&distributed_packer, (short)machine_index,
				_distributed_message_forwarded_live_controls, NULL, 0);
			for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
			{
				byte entry[LIVE_CONTROL_FORWARD_MAXIMUM_SIZE];
				byte period = distributed_forward_periods[machine_index][player_index];
				word size;

				if (!period || distributed_machine_has_player(machine_index, player_index))
				{
					distributed_far_owed[machine_index][player_index] = FALSE;
					continue;
				}
				/* (a player near of no controls sent of their own, a bot: their
				presses as the host's sub-steps ran them, as a far one's) */
				if (period <= 2 && network_substeps_live_own(player_index))
					size = network_substeps_live_forward_write(player_index, entry);
				else
				{
					boolean *owed = &distributed_far_owed[machine_index][player_index];

					size = 0;
					if (network_substeps_live_far_due(player_index, &distributed_far_live[machine_index][player_index]))
						*owed = TRUE;
					/* (at once where the client can react to the player; else
					the latest with the tick's own messages, at its end) */
					if (*owed && (occasion == _forward_at_tick_end ||
						distributed_forward_reacts(machine_index, player_index)))
					{
						size = network_substeps_live_far_write(player_index, entry);
						*owed = FALSE;
					}
				}
				if (size)
				{
					distributed_packer_add(&distributed_packer, entry, size);
					any = TRUE;
				}
			}
			distributed_packer_flush(&distributed_packer);
		}
		/* (at once: not with the next tick's; the next no sooner than the
		interval after, where one went: a far player's controls that made
		no press went nowhere. A tick's last sub-step's go with the tick's
		messages, sent as soon as they are written, in one datagram) */
		if (any)
		{
			if (occasion == _forward_at_tick_end)
				distributed_forward_held = TRUE;
			else
				distributed_batch_flush((short)machine_index);
			last_sent = now;
		}
	}
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
		distributed_forwards[player_index].pending = FALSE;
	if (live)
		network_substeps_live_forwarded();
}

/* (the host, each frame after reading its datagrams: main.c) */
void network_distributed_frame_received(
	void)
{
	/* (the frame its clients' inputs were read in: network_clock.c) */
	network_clock_frame_read();
	distributed_forward_flush(_forward_at_read);
	/* (a tick's last sub-step's, whose tick sent nothing after) */
	if (distributed_forward_held)
		distributed_batches_flush();
}

/* (a dedicated server of an OpenH1 game, waiting for its frame's time:
server_mode_pace_frame_receiving, from main.c; a host whose frames
nobody sees, waiting for its step: unseen_frame_wait_receiving; and a host
whose frames are seen, on a thread of its own while its frame waits for the
display: network_receive.c) waits up to
milliseconds for datagrams, reads those that come as its frame's read does
and sends the input in them on at once, as the frame does after its read: a
client's press goes on to the others as it comes, not at the server's next
frame (at most 120 a second; a host's, within its interval, with its step:
distributed_forward_flush). With debug.network_latency, what is held back is
read as it comes due, a millisecond's wait at a time (xnet.c). FALSE when it
cannot wait so (no game in progress): the frame sleeps */
int network_distributed_server_receive(
	long milliseconds)
{
	long socket = network_game_server_port_datagram_socket();
	boolean held = FALSE;
	short player_index;
	int ready;

	if (socket == NONE)
		return FALSE;
	/* (what came and the interval held back, sent once the interval is up) */
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS && !held; player_index++)
		held = distributed_forwards[player_index].pending;
	if ((held || network_substeps_live_pending()) && milliseconds > FORWARDED_INPUT_SERVER_INTERVAL_MILLISECONDS)
		milliseconds = FORWARDED_INPUT_SERVER_INTERVAL_MILLISECONDS;
	ready = xnet_socket_wait_readable(socket, milliseconds);
	if (ready < 0)
		return FALSE;
	distributed_reading_as_they_come = TRUE;
	if (ready)
	{
		network_game_server_port_read_datagrams();
		/* (the clock's frames count the reads: an input read in this wait is
		timed from when it came, not taken for one read just before its
		tick: network_clock.c) */
		network_distributed_frame_received();
	}
	else
	{
		distributed_forward_flush(_forward_at_read);
	}
	distributed_reading_as_they_come = FALSE;
	return TRUE;
}

/* ---------- states at the sub-steps
An OpenH1 game's host of several sub-steps a tick sends each OpenH1 client,
as each of its sub-steps but a tick's last ends, the states of the players
whose forwarded input and live controls it sends the client (near its
players, or aimed at: distributed_host_plan_players), not only the tick's
(_distributed_message_substep_states; NETCODE.md, "States at the
sub-steps"). Its copy of a client's player runs that client's sub-steps as
they come, so a client corrects its own copy of the player a sub-step after
the host's run, not at the tick's end: against where it had it as the same
sub-step of the same tick of theirs ended (distributed_correct_remote_unit);
the host's own players and bots, toward the host's word as before. */

/* a tick's state of a player on foot as a sub-step's is written against it
(the predicted tick as written: of a client's player to every OpenH1 client,
distributed_host_send_players), of the host's tick time; time NONE for a
state of no player on foot */
static void distributed_substep_base_from_state(
	struct distributed_unit_state const *state,
	boolean predicted,
	long time,
	struct distributed_substep_base *base)
{
	base->time = NONE;
	if (!TEST_FLAG(state->flags, _distributed_unit_alive_bit) || !TEST_FLAG(state->flags, _distributed_unit_placed_bit) ||
		state->vehicle_index != NONE)
	{
		return;
	}
	base->time = time;
	base->unit_index = state->unit_index;
	base->position = state->position;
	base->velocity = state->velocity;
	base->forward = state->forward;
	base->up = state->up;
	base->flags = (byte)(predicted ? state->flags : state->flags & ~FLAG(_distributed_unit_predicted_bit));
	base->predicted_time = state->predicted_time;
}

/* a vector's difference from another's in a byte a part, where each fits */
static boolean distributed_vector_difference(
	struct distributed_vector const *vector,
	struct distributed_vector const *from,
	signed char *difference)
{
	long i = (long)vector->i - from->i;
	long j = (long)vector->j - from->j;
	long k = (long)vector->k - from->k;

	if (i < -128 || i > 127 || j < -128 || j > 127 || k < -128 || k > 127)
		return FALSE;
	difference[0] = (signed char)i;
	difference[1] = (signed char)j;
	difference[2] = (signed char)k;
	return TRUE;
}

/* (the host) a sub-step's state of a player on foot to a client (at most
1 + DISTRIBUTED_UNIT_STATE_MAXIMUM_SIZE bytes): its difference from the
tick's state the client was last sent of the player, the same unit's on foot
within SUBSTEP_BASE_TICKS of the host's ticks, where each part fits; else
the full state. The position comes within an 8192th of a world unit, the
rest as the full state has it */
static word distributed_substep_state_write(
	long machine_index,
	struct distributed_unit_state const *state,
	byte *buffer)
{
	struct distributed_substep_base const *base = &distributed_sent_substep_bases[machine_index][state->player_index];
	long age = game_time_get() - base->time;
	boolean predicted = TEST_FLAG(state->flags, _distributed_unit_predicted_bit);
	short position[3];
	signed char velocity[3];
	signed char forward[3];
	byte flags = FLAG(_substep_state_difference_bit);
	byte *cursor;
	long predicted_difference = 0;
	short axis;

	if (base->time == NONE || age < 0 || age >= SUBSTEP_BASE_TICKS || base->unit_index != state->unit_index ||
		state->vehicle_index != NONE || predicted != TEST_FLAG(base->flags, _distributed_unit_predicted_bit))
	{
		buffer[0] = 0;
		return (word)(1 + distributed_unit_state_write(state, TRUE, buffer + 1));
	}
	if (predicted)
	{
		predicted_difference = (long)(short)(word)((word)state->predicted_time - (word)base->predicted_time);
		if (predicted_difference < -128 || predicted_difference > 127)
		{
			buffer[0] = 0;
			return (word)(1 + distributed_unit_state_write(state, TRUE, buffer + 1));
		}
		SET_FLAG(flags, _substep_state_predicted_bit, TRUE);
	}
	for (axis = 0; axis < 3; axis++)
	{
		real difference = ((&state->position.x)[axis] - (&base->position.x)[axis]) * SUBSTEP_POSITION_SCALE;

		if (!(difference > -32767.0f && difference < 32767.0f))
		{
			buffer[0] = 0;
			return (word)(1 + distributed_unit_state_write(state, TRUE, buffer + 1));
		}
		position[axis] = (short)(difference >= 0.0f ? difference + 0.5f : difference - 0.5f);
	}
	if (!distributed_vector_difference(&state->velocity, &base->velocity, velocity))
		SET_FLAG(flags, _substep_state_velocity_full_bit, TRUE);
	if (!distributed_vector_difference(&state->forward, &base->forward, forward))
		SET_FLAG(flags, _substep_state_forward_full_bit, TRUE);
	if (state->up.i != base->up.i || state->up.j != base->up.j || state->up.k != base->up.k)
		SET_FLAG(flags, _substep_state_up_bit, TRUE);
	buffer[0] = flags;
	buffer[1] = state->player_index;
	buffer[2] = (byte)age;
	cursor = buffer + 3;
	if (predicted)
		*cursor++ = (byte)(signed char)predicted_difference;
	cursor = distributed_put(cursor, position, sizeof(position));
	if (TEST_FLAG(flags, _substep_state_velocity_full_bit))
		cursor = distributed_put(cursor, &state->velocity, sizeof(state->velocity));
	else
		cursor = distributed_put(cursor, velocity, sizeof(velocity));
	if (TEST_FLAG(flags, _substep_state_forward_full_bit))
		cursor = distributed_put(cursor, &state->forward, sizeof(state->forward));
	else
		cursor = distributed_put(cursor, forward, sizeof(forward));
	if (TEST_FLAG(flags, _substep_state_up_bit))
		cursor = distributed_put(cursor, &state->up, sizeof(state->up));
	return (word)(cursor - buffer);
}

/* (a client) a sub-step's state from its bytes on the wire, no further than
end, of the host's tick time (its message's): the bytes it took, 0 for none
that make one; *known FALSE for a difference from a tick's state this
machine has not (lost, or older than it keeps), which is passed over */
static word distributed_substep_state_read(
	byte const *buffer,
	byte const *end,
	long time,
	struct distributed_unit_state *state,
	boolean *known)
{
	byte const *cursor = buffer;
	byte flags;
	byte age;
	signed char predicted_difference = 0;
	short position[3];
	struct distributed_vector velocity;
	struct distributed_vector forward;
	struct distributed_vector up;
	struct distributed_substep_base const *base;
	short axis;

	*known = TRUE;
	if (!distributed_take(&cursor, end, &flags, sizeof(flags)))
		return 0;
	if (!TEST_FLAG(flags, _substep_state_difference_bit))
	{
		word size = distributed_unit_state_read(cursor, end, state);

		return size ? (word)(1 + size) : 0;
	}
	csmemset(state, 0, sizeof(*state));
	if (!distributed_take(&cursor, end, &state->player_index, sizeof(state->player_index)) ||
		!distributed_take(&cursor, end, &age, sizeof(age)) ||
		(TEST_FLAG(flags, _substep_state_predicted_bit) &&
			!distributed_take(&cursor, end, &predicted_difference, sizeof(predicted_difference))) ||
		!distributed_take(&cursor, end, position, sizeof(position)))
	{
		return 0;
	}
	if (TEST_FLAG(flags, _substep_state_velocity_full_bit))
	{
		if (!distributed_take(&cursor, end, &velocity, sizeof(velocity)))
			return 0;
	}
	else
	{
		signed char difference[3];

		if (!distributed_take(&cursor, end, difference, sizeof(difference)))
			return 0;
		velocity.i = difference[0];
		velocity.j = difference[1];
		velocity.k = difference[2];
	}
	if (TEST_FLAG(flags, _substep_state_forward_full_bit))
	{
		if (!distributed_take(&cursor, end, &forward, sizeof(forward)))
			return 0;
	}
	else
	{
		signed char difference[3];

		if (!distributed_take(&cursor, end, difference, sizeof(difference)))
			return 0;
		forward.i = difference[0];
		forward.j = difference[1];
		forward.k = difference[2];
	}
	if (TEST_FLAG(flags, _substep_state_up_bit) && !distributed_take(&cursor, end, &up, sizeof(up)))
		return 0;
	/* (the tick's state it is a difference from, as this machine took it) */
	base = state->player_index < MAXIMUM_TRACKED_PLAYERS && age < SUBSTEP_BASE_TICKS ?
		&distributed_taken_substep_bases[state->player_index][(time - age) & (SUBSTEP_BASE_TICKS - 1)] : NULL;
	if (!base || base->time != time - age ||
		TEST_FLAG(flags, _substep_state_predicted_bit) != TEST_FLAG(base->flags, _distributed_unit_predicted_bit))
	{
		*known = FALSE;
		return (word)(cursor - buffer);
	}
	state->flags = (byte)(FLAG(_distributed_unit_alive_bit) | FLAG(_distributed_unit_placed_bit) |
		(TEST_FLAG(flags, _substep_state_predicted_bit) ? FLAG(_distributed_unit_predicted_bit) : 0));
	state->killing_player_index = NO_PLAYER;
	state->unit_index = base->unit_index;
	state->vehicle_index = NONE;
	state->seat_index = NONE;
	for (axis = 0; axis < 3; axis++)
		(&state->position.x)[axis] = (&base->position.x)[axis] + (real)position[axis] / SUBSTEP_POSITION_SCALE;
	if (TEST_FLAG(flags, _substep_state_velocity_full_bit))
		state->velocity = velocity;
	else
	{
		state->velocity.i = (short)(base->velocity.i + velocity.i);
		state->velocity.j = (short)(base->velocity.j + velocity.j);
		state->velocity.k = (short)(base->velocity.k + velocity.k);
	}
	if (TEST_FLAG(flags, _substep_state_forward_full_bit))
		state->forward = forward;
	else
	{
		state->forward.i = (short)(base->forward.i + forward.i);
		state->forward.j = (short)(base->forward.j + forward.j);
		state->forward.k = (short)(base->forward.k + forward.k);
	}
	state->up = TEST_FLAG(flags, _substep_state_up_bit) ? up : base->up;
	state->predicted_time = (short)(word)((word)base->predicted_time + (word)(short)predicted_difference);
	return (word)(cursor - buffer);
}

/* (the host) whether a player is a bot the host plays (bots.c): its
controls hold through its tick's sub-steps, which every OpenH1 machine
steps alike from the tick's input, so its state of a sub-step tells a
client nothing its tick's state does not (NETCODE.md's "Bots in network
games"); a game of many bots near a client spent most of its bytes on them.
Royale's games alone for now, the big ones (royale.c), every other game's
bots sent as they were */
static boolean distributed_player_is_bot(
	short player_index)
{
	struct player_datum const *player = distributed_player(player_index);

	return royale_active() && player && player->local_player_index == NONE &&
		bots_machine_is_bot(player->network_player_data.machine_index);
}

/* (the host) whether a player's state of a sub-step goes to a client: one
its last tick's plan sends the client every tick or every second tick (not
its own), alive and on foot, whose sub-steps the host runs from their
client's as they come (an OpenH1 client's: distributed_prediction_at_tick_start)
or its own (the host's players, bots) */
static boolean distributed_substep_state_due(
	long machine_index,
	short player_index,
	struct distributed_unit_state const *state)
{
	byte period = distributed_forward_periods[machine_index][player_index];
	long player_machine = distributed_player_machines[player_index];

	return period != 0 && period <= 2 && player_machine != machine_index &&
		TEST_FLAG(state->flags, _distributed_unit_alive_bit) && TEST_FLAG(state->flags, _distributed_unit_placed_bit) &&
		/* (not a rider in a vehicle's window, which moves in its tick, as
		at 30: vehicle_riding_bipeds.c's biped_riding_holds_lane; its deck
		part goes with the tick's state) */
		!state->deck_present &&
		(player_machine == NONE || distributed_prediction_at_tick_start(player_index));
}

/* (the host) whether a player's state of a sub-step tells a client no more
than the last it was sent of the player (sent), within
SUBSTEP_STATE_REFRESH_TICKS of it: the same unit, place, speed, facing and
up, and (predicted) the same tick of their client's; else (FALSE) it goes,
and is noted as the last sent */
static boolean distributed_substep_state_unchanged(
	struct distributed_substep_sent *sent,
	struct distributed_unit_state const *state,
	long now)
{
	boolean predicted = TEST_FLAG(state->flags, _distributed_unit_predicted_bit);

	if (sent->time != NONE && now - sent->time >= 0 && now - sent->time < SUBSTEP_STATE_REFRESH_TICKS &&
		sent->unit_index == state->unit_index && sent->predicted == predicted &&
		(!predicted || sent->predicted_time == state->predicted_time) &&
		!csmemcmp(&sent->position, &state->position, sizeof(sent->position)) &&
		!csmemcmp(&sent->velocity, &state->velocity, sizeof(sent->velocity)) &&
		!csmemcmp(&sent->forward, &state->forward, sizeof(sent->forward)) &&
		!csmemcmp(&sent->up, &state->up, sizeof(sent->up)) && sent->fine == state->fine &&
		(!state->fine || !csmemcmp(&sent->fine_velocity, &state->fine_velocity, sizeof(sent->fine_velocity))))
	{
		return TRUE;
	}
	sent->time = now;
	sent->unit_index = state->unit_index;
	sent->position = state->position;
	sent->velocity = state->velocity;
	sent->forward = state->forward;
	sent->up = state->up;
	sent->fine_velocity = state->fine_velocity;
	sent->predicted_time = state->predicted_time;
	sent->predicted = predicted;
	sent->fine = state->fine;
	return FALSE;
}

/* (the host) whether a client asked for a player's states at the host's
sub-steps within its window (or debug.network_forms_before: always) */
static boolean distributed_substep_states_wanted(
	boolean always,
	long machine_index,
	short player_index)
{
	long until = distributed_substep_requested_until[machine_index][player_index];

	return always || (until != NONE && game_time_get() - until < 0);
}

/* (the host) a client's asks for the states of players at its sub-steps
(_distributed_message_substep_state_requests): each sent it from now for
the ticks asked (at least one, at most SUBSTEP_REQUEST_MAXIMUM_TICKS), a
window already longer kept */
static void distributed_handle_substep_requests(
	long machine_index,
	struct distributed_substep_request const *requests,
	short count)
{
	short index;

	if (machine_index < 0 || machine_index >= HALO_PORT_MAXIMUM_NETWORK_MACHINES)
		return;
	for (index = 0; index < count; index++)
	{
		struct distributed_substep_request const *request = &requests[index];
		long *until;
		long ticks;

		if (request->player_index >= MAXIMUM_TRACKED_PLAYERS || !request->ticks)
			continue;
		ticks = MIN((long)request->ticks, (long)SUBSTEP_REQUEST_MAXIMUM_TICKS);
		until = &distributed_substep_requested_until[machine_index][request->player_index];
		if (*until == NONE || game_time_get() + ticks - *until > 0)
			*until = game_time_get() + ticks;
		distributed_substep_request_counts.taken++;
	}
}

void network_distributed_host_substep_ended(
	short substep_index,
	short substep_count)
{
	boolean sent[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
	short machine_count = 0;
	long machine_indices[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
	short machine_number;

	csmemset(sent, 0, sizeof(sent));
	if (game_connection() == _game_connection_network_server && game_in_progress() && network_standard_hosting() &&
		network_substeps_active() && substep_index >= 0 && substep_index < substep_count - 1 &&
		substep_count <= MAXIMUM_SIM_SUBSTEPS)
	{
		static struct distributed_unit_state states[MAXIMUM_TRACKED_PLAYERS];
		boolean made[MAXIMUM_TRACKED_PLAYERS];
		boolean always = halo_network_forms_before();
		byte prefix[2];

		csmemset(made, 0, sizeof(made));
		prefix[0] = (byte)substep_index;
		prefix[1] = (byte)substep_count;
		machine_count = distributed_client_machines(machine_indices, HALO_PORT_MAXIMUM_NETWORK_MACHINES);
		for (machine_number = 0; machine_number < machine_count; machine_number++)
		{
			long machine_index = machine_indices[machine_number];
			short player_index;

			if (!network_standard_machine_is_openh1(machine_index))
				continue;
			distributed_packer_begin(&distributed_packer, (short)machine_index, _distributed_message_substep_states,
				prefix, sizeof(prefix));
			for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
			{
				byte entry[1 + DISTRIBUTED_UNIT_STATE_MAXIMUM_SIZE];
				byte period = distributed_forward_periods[machine_index][player_index];

				if (!period || period > 2 || !distributed_player(player_index) ||
					!distributed_substep_states_wanted(always, machine_index, player_index) ||
					distributed_player_is_bot(player_index))
				{
					continue;
				}
				/* (as of the end of the tick it is in: the client's tick it
				runs of a client's player, as the tick's own state names) */
				if (!made[player_index])
				{
					distributed_state_from_player(player_index, game_time_get() + 1, &states[player_index]);
					made[player_index] = TRUE;
				}
				if (!distributed_substep_state_due(machine_index, player_index, &states[player_index]))
					continue;
				/* (none the same as the last it was sent: the client keeps it,
				and the tick's states go as before) */
				if (distributed_substep_state_unchanged(&distributed_substep_sents[machine_index][player_index],
					&states[player_index], game_time_get()))
				{
					continue;
				}
				distributed_packer_add(&distributed_packer, entry,
					distributed_substep_state_write(machine_index, &states[player_index], entry));
				sent[machine_index] = TRUE;
			}
			distributed_packer_flush(&distributed_packer);
		}
	}
	/* (with the controls of the sub-step, in one datagram to each machine:
	at once, but for the tick's last sub-step's, which go with the tick's
	messages, written and sent as it ends, network_distributed_tick) */
	if (substep_index == substep_count - 1)
	{
		distributed_forward_flush(_forward_at_tick_end);
		return;
	}
	distributed_forward_flush(_forward_at_substep);
	for (machine_number = 0; machine_number < machine_count; machine_number++)
	{
		if (sent[machine_indices[machine_number]])
			distributed_batch_flush((short)machine_indices[machine_number]);
	}
}

void network_distributed_client_substep_ended(
	short substep_index,
	short substep_count)
{
	if (game_connection() == _game_connection_network_client && substep_index >= 0 &&
		substep_index < substep_count - 1)
	{
		distributed_note_remote_positions(substep_index);
	}
}

void distributed_flush_to_host(
	void)
{
	if (game_connection() == _game_connection_network_client)
		distributed_batch_flush(HOST_SENDER);
}

/* (a client) the other clients' players' input the host sent on as it came */
static void distributed_handle_forwards(
	byte const *data,
	byte const *end,
	short count)
{
	short index;

	for (index = 0; index < count; index++)
	{
		struct distributed_relayed_action relayed;
		struct player_action action;
		word size = distributed_relayed_action_read(data, end, &relayed);
		long tick;

		if (!size)
			break;
		data += size;
		if (!distributed_take(&data, end, &tick, sizeof(tick)))
			break;
		size = network_substeps_forward_read(relayed.player_index, tick, data, end);
		if (!size)
			break;
		data += size;
		/* (never this machine's own: it has its own input) */
		if (distributed_player(relayed.player_index) &&
			distributed_player(relayed.player_index)->local_player_index != NONE)
		{
			continue;
		}
		NETWORK_LATENCY_TRACE(network_latency_trace_received('I', relayed.player_index, tick, 0,
			game_time_initialized() ? game_time_get() : NONE));
		csmemset(&action, 0, sizeof(action));
		action.control_flags = relayed.control_flags[0];
		action.desired_facing.yaw = distributed_angle_unpack(relayed.yaw, FALSE);
		action.desired_facing.pitch = distributed_angle_unpack(relayed.pitch, TRUE);
		action.throttle.i = PIN((real)relayed.throttle_i / 127.0f, -1.0f, 1.0f);
		action.throttle.j = PIN((real)relayed.throttle_j / 127.0f, -1.0f, 1.0f);
		action.primary_trigger = (real)relayed.primary_trigger / 255.0f;
		action.desired_weapon_index = relayed.desired_weapon_index;
		action.desired_grenade_index = relayed.desired_grenade_index;
		action.desired_zoom_level = relayed.desired_zoom_level;
		update_client_handle_forwarded_action(relayed.player_index, tick, &action, relayed.control_flags,
			DISTRIBUTED_INPUT_HISTORY);
	}
}

/* (the host) how often a player a client's players aim near is sent to it:
every tick through a scope within SCOPED_AT_COSINE, every second tick within
AIMED_AT_COSINE, else HIDDEN_PLAYER_PERIOD_TICKS (aimed at by none). Only a
viewer that sees the player's cluster counts; the cosine of the angle off
the aim is compared squared (along / distance >= cosine) */
static short distributed_aimed_period(
	real_point3d const *origin,
	short viewer_count,
	real_point3d const *viewers,
	real_vector3d const *aims,
	boolean const *scoped,
	boolean const *sees,
	real const *distances_squared)
{
	short aimed_period = HIDDEN_PLAYER_PERIOD_TICKS;
	short index;

	for (index = 0; index < viewer_count; index++)
	{
		real along;

		if (!sees[index])
			continue;
		along = (origin->x - viewers[index].x) * aims[index].i +
			(origin->y - viewers[index].y) * aims[index].j +
			(origin->z - viewers[index].z) * aims[index].k;
		if (along > 0.0f && scoped[index] &&
			along * along >= SCOPED_AT_COSINE * SCOPED_AT_COSINE * distances_squared[index])
		{
			aimed_period = 1;
		}
		else if (along > 0.0f && along * along >= AIMED_AT_COSINE * AIMED_AT_COSINE * distances_squared[index])
		{
			aimed_period = MIN(aimed_period, 2);
		}
	}
	return aimed_period;
}

/* (the host) what each client is sent this tick of every player: their unit,
and their input as its last tick ran it (with the buttons of the ticks
before it). Those near the client's own players every tick, those further,
or out of their sight, less often (NEAR_PLAYER_DISTANCE), and those dead or
not yet spawned as those out of sight; whose life, seat or shields' state
changed, or who came into sight, at once; whose buttons changed lately,
their input every tick; one who has left the game, only a change. A
client's own players' units every tick, their input never (it has its own),
and no dead player's input (it drives nothing). A client whose players are
dead watches from where they last were alive. Decided before the damage is
sent (network_damage.c), which goes where the players it hurt do; sent
after it (distributed_host_send_players). */
static void distributed_host_plan_players(
	void)
{
	static boolean present[MAXIMUM_TRACKED_PLAYERS];
	static boolean changed[MAXIMUM_TRACKED_PLAYERS];
	static boolean has_action[MAXIMUM_TRACKED_PLAYERS];
	static boolean action_changed[MAXIMUM_TRACKED_PLAYERS];
	static boolean quit[MAXIMUM_TRACKED_PLAYERS];
	static real_point3d origins[MAXIMUM_TRACKED_PLAYERS];
	static short clusters[MAXIMUM_TRACKED_PLAYERS];
	static boolean placed[MAXIMUM_TRACKED_PLAYERS];
	long machine_indices[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
	short machine_count = distributed_client_machines(machine_indices, HALO_PORT_MAXIMUM_NETWORK_MACHINES);
	struct structure_bsp *structure_bsp = global_structure_bsp_get();
	short cluster_count = structure_bsp ? (short)structure_bsp->clusters.count : 0;
	long now = game_time_get();
	struct player_action const *recent[DISTRIBUTED_INPUT_HISTORY];
	short recent_counts[DISTRIBUTED_INPUT_HISTORY];
	short player_index;
	short machine_number;
	short history;

	distributed_host_update_number = update_server_ticked_update_number();
	for (history = 0; history < DISTRIBUTED_INPUT_HISTORY; history++)
	{
		recent[history] = distributed_host_update_number != NONE ?
			update_server_update_actions(distributed_host_update_number - history, &recent_counts[history]) : NULL;
	}
	csmemset(distributed_sends, 0, sizeof(distributed_sends));
	/* (the client each player is on) */
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
		distributed_player_machines[player_index] = NONE;
	for (machine_number = 0; machine_number < machine_count; machine_number++)
	{
		long *player_list = machine_get_player_list(machine_indices[machine_number]);
		short local_player_index;

		for (local_player_index = 0; local_player_index < MAXIMUM_LOCAL_PLAYERS; local_player_index++)
		{
			short index = player_list[local_player_index] != NONE ?
				(short)DATUM_INDEX_TO_ABSOLUTE_INDEX(player_list[local_player_index]) : NONE;

			if (index >= 0 && index < MAXIMUM_TRACKED_PLAYERS)
				distributed_player_machines[index] = machine_indices[machine_number];
		}
	}
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		struct player_datum *player = distributed_player(player_index);
		struct distributed_unit_state *state = &distributed_host_states[player_index];
		long unit_index;

		present[player_index] = player != NULL;
		placed[player_index] = FALSE;
		has_action[player_index] = FALSE;
		if (!player)
			continue;
		quit[player_index] = player->quit_out_of_game;
		distributed_state_from_player(player_index, game_time_get(), state);
		unit_index = distributed_living_unit(player);
		if (unit_index != NONE)
		{
			object_get_origin(unit_index, &origins[player_index]);
			clusters[player_index] = distributed_object_cluster(unit_index);
			placed[player_index] = TRUE;
		}
		changed[player_index] =
			/* (the predicted bit is its own client's alone) */
			distributed_sent_units[player_index].flags != (byte)(state->flags & ~FLAG(_distributed_unit_predicted_bit)) ||
			distributed_sent_units[player_index].unit_index != state->unit_index ||
			distributed_sent_units[player_index].vehicle_index != state->vehicle_index ||
			distributed_sent_units[player_index].seat_index != state->seat_index;
		distributed_sent_units[player_index].flags = (byte)(state->flags & ~FLAG(_distributed_unit_predicted_bit));
		distributed_sent_units[player_index].unit_index = state->unit_index;
		distributed_sent_units[player_index].vehicle_index = state->vehicle_index;
		distributed_sent_units[player_index].seat_index = state->seat_index;
		if (placed[player_index] && recent[0] && player_index < recent_counts[0])
		{
			has_action[player_index] = TRUE;
			action_changed[player_index] = distributed_relayed_action_from(player_index, recent, recent_counts,
				&distributed_host_actions[player_index]);
		}
	}
	for (machine_number = 0; machine_number < machine_count; machine_number++)
	{
		long machine_index = machine_indices[machine_number];
		long *player_list = machine_get_player_list(machine_index);
		real_point3d viewers[MAXIMUM_LOCAL_PLAYERS];
		unsigned long *viewer_pvs[MAXIMUM_LOCAL_PLAYERS];
		real_vector3d viewer_aims[MAXIMUM_LOCAL_PLAYERS];
		boolean viewer_scoped[MAXIMUM_LOCAL_PLAYERS];
		short viewer_count = 0;
		short index;
		short stretch;

		distributed_budget_tick(machine_index);
		stretch = distributed_budget_stretch(machine_index);

		/* its players where they are, or were when last alive (each viewer's
		row of the map's potentially visible set) */
		for (index = 0; index < MAXIMUM_LOCAL_PLAYERS; index++)
		{
			short viewer_index = player_list[index] != NONE ?
				(short)DATUM_INDEX_TO_ABSOLUTE_INDEX(player_list[index]) : NONE;
			struct distributed_viewer *viewer = &distributed_viewers[machine_index][index];
			boolean scoped = FALSE;

			if (viewer_index < 0 || viewer_index >= MAXIMUM_TRACKED_PLAYERS)
				viewer->valid = FALSE;
			else if (placed[viewer_index])
			{
				struct unit_datum *unit = unit_get(distributed_living_unit(distributed_player(viewer_index)));

				viewer->valid = TRUE;
				viewer->cluster_index = clusters[viewer_index];
				viewer->position = origins[viewer_index];
				viewer->aim = unit->unit.aiming_vector;
				/* (NONE unzoomed: a char, which is unsigned on ARM) */
				scoped = (signed char)unit->unit.current_zoom_level >= 0;
			}
			if (!viewer->valid)
				continue;
			viewers[viewer_count] = viewer->position;
			viewer_pvs[viewer_count] = viewer->cluster_index >= 0 && viewer->cluster_index < cluster_count ?
				structure_bsp_get_cluster_pvs(structure_bsp, viewer->cluster_index) : NULL;
			viewer_aims[viewer_count] = viewer->aim;
			viewer_scoped[viewer_count++] = scoped;
		}
		for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
		{
			boolean own = distributed_player_machines[player_index] == machine_index;
			byte *sends = &distributed_sends[machine_index][player_index];
			boolean send = FALSE;
			boolean seen = TRUE;
			short period = 1;
			short aimed_period = NONE;
			/* (whether the client can react to the player: distributed_reacts_at's
			tests, by the same viewers) */
			boolean reacts = TRUE;

			distributed_forward_periods[machine_index][player_index] = 0;
			distributed_forward_immediate[machine_index][player_index] = FALSE;
			if (!present[player_index] || (quit[player_index] && !own && !changed[player_index]))
				continue;
			if (!own && !placed[player_index])
			{
				/* (dead, or not yet spawned: a spawn is a change, sent at once) */
				period = HIDDEN_PLAYER_PERIOD_TICKS;
				distributed_seen[machine_index][player_index] = TRUE;
			}
			/* (a client that has had no player alive watches anyone) */
			else if (!own && viewer_count)
			{
				real distances_squared[MAXIMUM_LOCAL_PLAYERS];
				boolean sees[MAXIMUM_LOCAL_PLAYERS];
				short to = clusters[player_index];
				real nearest = -1.0f;
				boolean visible = FALSE;

				for (index = 0; index < viewer_count; index++)
				{
					real dx = origins[player_index].x - viewers[index].x;
					real dy = origins[player_index].y - viewers[index].y;
					real dz = origins[player_index].z - viewers[index].z;

					distances_squared[index] = dx * dx + dy * dy + dz * dz;
					if (nearest < 0.0f || distances_squared[index] < nearest)
						nearest = distances_squared[index];
					sees[index] = distributed_pvs_sees(viewer_pvs[index], to, cluster_count);
					visible |= sees[index];
				}
				reacts = visible || nearest < MIDDLE_PLAYER_DISTANCE * MIDDLE_PLAYER_DISTANCE;
				period = !visible ? HIDDEN_PLAYER_PERIOD_TICKS :
					nearest < NEAR_PLAYER_DISTANCE * NEAR_PLAYER_DISTANCE ? 1 :
					nearest < MIDDLE_PLAYER_DISTANCE * MIDDLE_PLAYER_DISTANCE ? 2 :
					nearest < FAR_PLAYER_DISTANCE * FAR_PLAYER_DISTANCE ? 3 : 4;
				/* (came into sight: at once) */
				if (visible && !distributed_seen[machine_index][player_index])
					send = TRUE;
				distributed_seen[machine_index][player_index] = visible;
				seen = visible;
				/* aimed near: sent on the aim's ticks too. Its period is taken
				on every tick of the aim, as it also says which clients the
				player's forwarded input and live controls go to (taken only on
				the ticks the player was not sent otherwise, the player aimed
				at was forwarded on some ticks and not others) */
				if (period > 1)
				{
					aimed_period = MIN(period, distributed_aimed_period(&origins[player_index], viewer_count,
						viewers, viewer_aims, viewer_scoped, sees, distances_squared));
				}
			}
			else
			{
				distributed_seen[machine_index][player_index] = TRUE;
			}
			if (aimed_period == NONE)
				aimed_period = period;
			/* (far and unseen, over the client's budget: less often, as its
			plan's period times the stretch; none of its players aim at one
			they cannot see) */
			if (!own && placed[player_index] && !reacts && stretch > 1)
			{
				period = (short)(period * stretch);
				aimed_period = period;
			}
			send |= changed[player_index] || (now + player_index) % period == 0 ||
				(now + player_index) % aimed_period == 0;
			if (seen || own)
				SET_FLAG(*sends, _distributed_send_sees_bit, TRUE);
			if (send || own)
				SET_FLAG(*sends, _distributed_send_state_bit, TRUE);
			/* (an OpenH1 game's: a near player's input, or one aimed at, sent
			on as it comes, and to the others its presses as the host's
			sub-steps ran them; what the tick ran of it relayed only when not
			forwarded lately) */
			if (!own && placed[player_index])
			{
				distributed_forward_periods[machine_index][player_index] = (byte)aimed_period;
				distributed_forward_immediate[machine_index][player_index] = reacts;
			}
			if (own || !has_action[player_index])
				continue;
			if (distributed_forward_covers(machine_index, player_index))
			{
				/* (an OpenH1 client takes the relayed again when the forwards stop) */
				distributed_relayed_sent[machine_index][player_index].covered = TRUE;
				continue;
			}
			/* (to an OpenH1 client on a change only; to an OpenCE client on
			each of its ticks of the plan, as it always went) */
			if (network_legacy_machine(machine_index) ? send || action_changed[player_index] :
				distributed_relayed_action_due(machine_index, player_index, action_changed[player_index],
					network_substeps_host_relays(player_index), send, now))
			{
				SET_FLAG(*sends, _distributed_send_action_bit, TRUE);
			}
		}
	}
}

/* ---------- the players' tick states to a client
In the encoding the client takes (network_legacy_machine, the one place
that decides): to an OpenH1 client of an OpenH1 game each state's
difference from one the client took (_distributed_message_unit_state_differences,
distributed_unit_difference_write), on the grid; to any other, the whole
states as a Legacy host sends them (_distributed_message_unit_states,
network_legacy.c's distributed_unit_state_write). */

/* whether the client being sent (distributed_tick_states_begin) takes the
Legacy encoding, or the entries joined */
static boolean distributed_tick_states_legacy;
static boolean distributed_tick_states_joined;

/* (the host) the joined message being written to a client
(_distributed_message_unit_state_differences_joined) */
static struct
{
	short sender;
	short count;
	struct network_bits bits;
	struct distributed_unit_joining joining;
	struct
	{
		struct distributed_message_header header;
		byte data[DATAGRAM_MAXIMUM_SIZE];
	} message;
} distributed_unit_joiner;

static void distributed_unit_joiner_flush(
	void)
{
	word size = (word)(sizeof(distributed_unit_joiner.message.header) +
		network_bits_bytes(&distributed_unit_joiner.bits));

	if (!distributed_unit_joiner.count)
		return;
	if (distributed_fill_header(&distributed_unit_joiner.message, _distributed_message_unit_state_differences_joined,
		distributed_unit_joiner.count, size))
	{
		distributed_batch_add(distributed_unit_joiner.sender, &distributed_unit_joiner.message, size, 0);
	}
	distributed_unit_joiner.count = 0;
}

/* an entry joined to the message, which goes into the batch first where the
entry does not fit it (its bits written back to where they were) */
static void distributed_unit_joiner_add(
	byte const *entry,
	word size)
{
	short attempt;

	if (distributed_unit_joiner.count >= 255)
		distributed_unit_joiner_flush();
	for (attempt = 0; attempt < 2; attempt++)
	{
		struct distributed_unit_joining joining;
		long position;

		if (!distributed_unit_joiner.count)
		{
			word room = MIN(distributed_batch_room(distributed_unit_joiner.sender, (word)(size + 1)),
				(word)sizeof(distributed_unit_joiner.message.data));

			network_bits_begin_write(&distributed_unit_joiner.bits, distributed_unit_joiner.message.data, room);
			distributed_unit_joining_begin(&distributed_unit_joiner.joining);
		}
		joining = distributed_unit_joiner.joining;
		position = distributed_unit_joiner.bits.position;
		if (distributed_unit_entry_join(&distributed_unit_joiner.joining, entry, size, &distributed_unit_joiner.bits))
		{
			distributed_unit_joiner.count++;
			return;
		}
		distributed_unit_joiner.joining = joining;
		distributed_unit_joiner.bits.position = position;
		distributed_unit_joiner.bits.failed = FALSE;
		if (position & 7)
			distributed_unit_joiner.message.data[position >> 3] &= (byte)((1 << (position & 7)) - 1);
		if (!distributed_unit_joiner.count)
			return;
		distributed_unit_joiner_flush();
	}
}

/* (the host) the tick's states to a client begun, in distributed_packer */
static void distributed_tick_states_begin(
	long machine_index)
{
	distributed_tick_states_legacy = network_legacy_machine(machine_index);
	distributed_tick_states_unpacked = halo_network_forms_before();
	/* (an OpenH1 client's entries joined, as it reads them: not the forms
	before, nor the unpacked ones, whose entries are not the packed ones) */
	distributed_tick_states_joined = !distributed_tick_states_legacy && !distributed_tick_states_unpacked &&
		!halo_network_forms_before();
	distributed_unit_joiner.sender = (short)machine_index;
	distributed_unit_joiner.count = 0;
	distributed_packer_begin(&distributed_packer, (short)machine_index, distributed_tick_states_legacy ?
		_distributed_message_unit_states : _distributed_message_unit_state_differences, NULL, 0);
}

/* (the host) a player's state of the tick to the client begun, with
(predicted) which of its client's ticks the host has the player at */
static void distributed_tick_state_add(
	long machine_index,
	short player_index,
	boolean predicted,
	long now)
{
	byte entry[1 + DISTRIBUTED_UNIT_STATE_MAXIMUM_SIZE];
	struct distributed_unit_state const *state;
	word size;

	if (distributed_tick_states_legacy)
	{
		state = &distributed_host_states[player_index];
		size = distributed_unit_state_write(state, predicted, entry);
	}
	else
	{
		long *sent = distributed_unit_sent_times[machine_index][player_index];
		short index;
		short oldest = 0;

		state = &distributed_tick_states[player_index][now & (UNIT_BASE_TICKS - 1)];
		size = distributed_unit_difference_write(machine_index, player_index, state, predicted, entry);
		/* (the tick it went, in place of the oldest remembered) */
		for (index = 1; index < UNIT_SENT_TICKS; index++)
		{
			if (sent[index] == NONE || (sent[oldest] != NONE && sent[index] < sent[oldest]))
				oldest = index;
		}
		sent[oldest] = now;
	}
	/* (what the client's states of the sub-steps until the next are written
	against: distributed_substep_state_write) */
	distributed_substep_base_from_state(state, predicted, now,
		&distributed_sent_substep_bases[machine_index][player_index]);
	if (distributed_tick_states_joined)
		distributed_unit_joiner_add(entry, size);
	else
		distributed_packer_add(&distributed_packer, entry, size);
}

/* (the host) to each client what distributed_host_plan_players decided, the
input before the units, as the host's tick had them */
static void distributed_host_send_players(
	void)
{
	long machine_indices[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
	short machine_count = distributed_client_machines(machine_indices, HALO_PORT_MAXIMUM_NETWORK_MACHINES);
	short machine_number;
	long now = game_time_get();
	boolean differences = network_standard_hosting();

	/* (an OpenH1 game's: the tick's states on the grid, as its OpenH1
	clients are sent them, kept to write the next against) */
	if (differences)
	{
		short player_index;

		for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
		{
			short slot = (short)(now & (UNIT_BASE_TICKS - 1));

			if (!distributed_player(player_index))
			{
				distributed_tick_state_times[player_index][slot] = NONE;
				continue;
			}
			distributed_tick_states[player_index][slot] = distributed_host_states[player_index];
			distributed_unit_state_snap(&distributed_tick_states[player_index][slot]);
			distributed_tick_state_times[player_index][slot] = now;
		}
	}
	for (machine_number = 0; machine_number < machine_count; machine_number++)
	{
		long machine_index = machine_indices[machine_number];
		short player_index;

		/* (to an OpenH1 client packed, each entry against the one before it
		in its message: distributed_relayed_action_pack) */
		{
			boolean packed = !network_legacy_machine(machine_index) && !halo_network_forms_before();
			short before = NONE;

			distributed_packer_begin(&distributed_packer, (short)machine_index,
				packed ? _distributed_message_relayed_actions_packed : _distributed_message_relayed_actions,
				&distributed_host_update_number, sizeof(distributed_host_update_number));
			for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
			{
				if (TEST_FLAG(distributed_sends[machine_index][player_index], _distributed_send_action_bit))
					distributed_relayed_action_add(&distributed_packer, &distributed_host_actions[player_index], packed, &before);
			}
			distributed_packer_flush(&distributed_packer);
		}
		/* (an OpenH1 game's: the sub-steps the tick ran for the same players,
		network_substeps.c) */
		{
			short relayed[MAXIMUM_TRACKED_PLAYERS];
			short relayed_count = 0;

			for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
			{
				if (TEST_FLAG(distributed_sends[machine_index][player_index], _distributed_send_action_bit))
					relayed[relayed_count++] = player_index;
			}
			network_substeps_host_send(machine_index, distributed_host_update_number, relayed, relayed_count);
		}
		distributed_tick_states_begin(machine_index);
		for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
		{
			if (TEST_FLAG(distributed_sends[machine_index][player_index], _distributed_send_state_bit))
			{
				/* (which of its client's ticks the host has a client's player
				at: to its own client, and in an OpenH1 game of several
				sub-steps a tick to its other OpenH1 clients too, which drive
				the player ahead by its forwarded input:
				distributed_correct_remote_unit) */
				boolean predicted = distributed_player_machines[player_index] == machine_index ||
					(network_substeps_active() && network_standard_machine_is_openh1(machine_index));

				distributed_tick_state_add(machine_index, player_index, predicted, now);
			}
		}
		distributed_packer_flush(&distributed_packer);
		distributed_unit_joiner_flush();
	}
}

/* (a client) the host's input for its players, for the others it drives:
the host's update, then each player's */
static void distributed_handle_actions(
	byte const *data,
	byte const *end,
	short count)
{
	long update_number;
	short index;

	if (!distributed_take(&data, end, &update_number, sizeof(update_number)))
		return;
	for (index = 0; index < count; index++)
	{
		struct distributed_relayed_action relayed;
		struct player_action action;
		word size = distributed_relayed_action_read(data, end, &relayed);

		if (!size)
			break;
		data += size;
		csmemset(&action, 0, sizeof(action));
		action.control_flags = relayed.control_flags[0];
		action.desired_facing.yaw = distributed_angle_unpack(relayed.yaw, FALSE);
		action.desired_facing.pitch = distributed_angle_unpack(relayed.pitch, TRUE);
		action.throttle.i = PIN((real)relayed.throttle_i / 127.0f, -1.0f, 1.0f);
		action.throttle.j = PIN((real)relayed.throttle_j / 127.0f, -1.0f, 1.0f);
		action.primary_trigger = (real)relayed.primary_trigger / 255.0f;
		action.desired_weapon_index = relayed.desired_weapon_index;
		action.desired_grenade_index = relayed.desired_grenade_index;
		action.desired_zoom_level = relayed.desired_zoom_level;
		update_client_handle_relayed_action(relayed.player_index, update_number, &action,
			relayed.control_flags, DISTRIBUTED_INPUT_HISTORY);
	}
}

/* ---------- deaths */

/* a player died (game_engine_player_killed, before it announces who killed
whom): the host notes who killed them for its clients; on a client, whose
copy of the death knows nothing of the killer, the host's killer, as this
machine has them */
void network_distributed_player_killed(
	long *killing_player_index,
	long *killing_object_index,
	long dead_player_index,
	boolean *friendly_fire)
{
	short dead_absolute_index = (short)DATUM_INDEX_TO_ABSOLUTE_INDEX(dead_player_index);
	struct distributed_death *death;

	if (dead_absolute_index < 0 || dead_absolute_index >= MAXIMUM_TRACKED_PLAYERS)
		return;
	death = &distributed_deaths[dead_absolute_index];
	if (game_connection() == _game_connection_network_server)
	{
		struct object_datum *killing_object = *killing_object_index != NONE ?
			object_try_and_get(*killing_object_index) : NULL;

		death->valid = TRUE;
		death->killing_player_index = *killing_player_index != NONE ?
			(short)DATUM_INDEX_TO_ABSOLUTE_INDEX(*killing_player_index) : NONE;
		death->friendly_fire = *friendly_fire;
		death->killed_by_vehicle = *killing_player_index == NONE && killing_object &&
			killing_object->object.type == _object_type_vehicle;
		distributed_statistics_due = TRUE;
		server_event_player_killed(*killing_player_index, *killing_object_index, dead_player_index, *friendly_fire);
		/* port: the bots' watch (bots_command.c) */
		bots_command_note_kill(*killing_player_index, *killing_object_index, dead_player_index);
	}
	else if (game_connection() == _game_connection_network_client && death->valid)
	{
		struct player_datum *killing_player = death->killing_player_index != NONE ?
			distributed_player(death->killing_player_index) : NULL;

		*friendly_fire = death->friendly_fire;
		*killing_player_index = NONE;
		if (killing_player)
		{
			*killing_player_index = DATUM_INDEX_NEW(death->killing_player_index, killing_player->identifier);
			*killing_object_index = killing_player->unit_index;
		}
		/* (an empty vehicle's: the one that did it, the same object here) */
		else if (!death->killed_by_vehicle || *killing_object_index == NONE ||
			!object_try_and_get(*killing_object_index) ||
			object_get(*killing_object_index)->object.type != _object_type_vehicle)
		{
			*killing_object_index = NONE;
		}
	}
}

/* (a client) the host's word on how a player died, with the damage that
killed them (network_damage.c), before this machine's copy dies */
void distributed_set_death(
	short dead_player_index,
	byte killing_player_index,
	boolean friendly_fire,
	boolean killed_by_vehicle)
{
	struct distributed_death *death;

	if (dead_player_index < 0 || dead_player_index >= MAXIMUM_TRACKED_PLAYERS)
		return;
	death = &distributed_deaths[dead_player_index];
	death->valid = TRUE;
	death->killing_player_index = killing_player_index != NO_PLAYER ? killing_player_index : NONE;
	death->friendly_fire = friendly_fire;
	death->killed_by_vehicle = killed_by_vehicle;
}

/* (the host) how a player died, for the damage that killed them */
boolean distributed_get_death(
	short dead_player_index,
	byte *killing_player_index,
	boolean *friendly_fire,
	boolean *killed_by_vehicle)
{
	struct distributed_death const *death;

	if (dead_player_index < 0 || dead_player_index >= MAXIMUM_TRACKED_PLAYERS)
		return FALSE;
	death = &distributed_deaths[dead_player_index];
	*killing_player_index = death->killing_player_index != NONE ? (byte)death->killing_player_index : NO_PLAYER;
	*friendly_fire = death->friendly_fire;
	*killed_by_vehicle = death->killed_by_vehicle;
	return death->valid;
}

/* ---------- pickups */

/* (the host) a player on another machine picked something up (players.c),
for that machine to show */
void network_distributed_player_picked_up(
	long player_index,
	short kind,
	long definition_index,
	short count)
{
	struct distributed_pickup *pickup;

	if (game_connection() != _game_connection_network_server ||
		distributed_pickup_count >= MAXIMUM_PICKUPS_PER_TICK)
	{
		return;
	}
	pickup = &distributed_pickups[distributed_pickup_count++];
	pickup->player_index = distributed_player_to_byte(player_index);
	pickup->kind = (byte)kind;
	pickup->count = count;
	pickup->definition_index = definition_index;
}

/* (the host) each machine what its players picked up (no other machine
shows it) */
static void distributed_send_pickups(
	void)
{
	struct
	{
		struct distributed_message_header header;
		struct distributed_pickup pickups[MAXIMUM_PICKUPS_PER_TICK];
	} message;
	short index;

	for (index = 0; index < distributed_pickup_count; index++)
	{
		long machine_index = distributed_player_machine(distributed_pickups[index].player_index);
		short other;
		short count = 0;

		/* (each machine once, with all of its players') */
		for (other = 0; other < index; other++)
		{
			if (distributed_player_machine(distributed_pickups[other].player_index) == machine_index)
				break;
		}
		if (machine_index == NONE || other < index)
			continue;
		for (other = index; other < distributed_pickup_count; other++)
		{
			if (distributed_player_machine(distributed_pickups[other].player_index) == machine_index)
				message.pickups[count++] = distributed_pickups[other];
		}
		distributed_send_to_machine_reliably(machine_index, &message, _distributed_message_pickups, count,
			(word)(sizeof(message.header) + count * sizeof(struct distributed_pickup)));
	}
	distributed_pickup_count = 0;
}

/* ---------- statistics */

/* the bytes' checksum (FNV-1a) */
static unsigned long distributed_checksum(
	void const *data,
	long size)
{
	byte const *bytes = (byte const *)data;
	unsigned long checksum = 2166136261UL;
	long index;

	for (index = 0; index < size; index++)
		checksum = (checksum ^ bytes[index]) * 16777619UL;
	return checksum;
}

/* (the host) every player's ping (distributed_player_ping), for the
clients' scoreboards */
static void distributed_send_pings(
	void)
{
	struct distributed_pings_message message;
	short limit = MIN(MAXIMUM_PINGS_PER_MESSAGE, RELIABLE_ENTRIES(struct distributed_player_ping));
	short count = 0;
	short player_index;

	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		long ping = distributed_player_ping(player_index);

		if (!distributed_player(player_index))
			continue;
		message.players[count].player_index = (byte)player_index;
		message.players[count].pad = 0;
		message.players[count].milliseconds = ping == NONE ? UNKNOWN_PING : (word)MIN(ping, UNKNOWN_PING - 1);
		count++;
		if (count == limit)
		{
			distributed_send(&message, _distributed_message_pings, count,
				(word)(sizeof(message.header) + count * sizeof(struct distributed_player_ping)),
				_distributed_to_clients);
			count = 0;
		}
	}
	if (count)
	{
		distributed_send(&message, _distributed_message_pings, count,
			(word)(sizeof(message.header) + count * sizeof(struct distributed_player_ping)),
			_distributed_to_clients);
	}
}

/* Co-op: the host's structure BSP. Clients switch BSP only when told
(their own trigger volumes don't, players.c). A switch is sent at once and
reliably; it is also resent regularly so a client that joined late catches
up. */
#define STRUCTURE_BSP_INTERVAL_TICKS (TICKS_PER_SECOND / 2)

static short distributed_sent_structure_bsp_index = NONE;

struct distributed_structure_bsp
{
	short structure_bsp_index;
	short pad;
};

struct distributed_structure_bsp_message
{
	struct distributed_message_header header;
	struct distributed_structure_bsp structure_bsp;
};

static void distributed_send_structure_bsp(
	void)
{
	struct distributed_structure_bsp_message message;
	short index = global_structure_bsp_index_get();
	boolean switched = index != distributed_sent_structure_bsp_index;

	message.structure_bsp.structure_bsp_index = index;
	message.structure_bsp.pad = 0;
	distributed_send(&message, _distributed_message_structure_bsp, 1, (word)sizeof(message),
		switched ? _distributed_to_clients_reliably : _distributed_to_clients);
	distributed_sent_structure_bsp_index = index;
}

static void distributed_handle_structure_bsp(
	struct distributed_structure_bsp const *structure_bsp)
{
	short index = structure_bsp->structure_bsp_index;

	if (network_coop_active() && index >= 0 && index < global_scenario_get()->structure_bsp_references.count &&
		index != global_structure_bsp_index_get())
	{
		main_switch_structure_bsp(index);
	}
}

/* the players' statistics to each client: those that changed since they
were last sent, and when refreshing, more whatever they are, round them all
(STATISTICS_REFRESH_PLAYERS to an OpenCE machine, and every machine where
debug.network_forms_before, as before; STATISTICS_OPENH1_REFRESH_PLAYERS to
an OpenH1 one, which has each change again on the next look at them not of
its tick: a client that lost a change, or counted a kill it replayed after
the host's word on it, has the host's again within half a second) */
static void distributed_send_statistics(
	boolean refresh)
{
	struct distributed_statistics_message message;
	short limit = MIN(MAXIMUM_STATISTICS_PER_MESSAGE, RELIABLE_ENTRIES(struct distributed_player_statistics));
	long machine_indices[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
	short machine_count = distributed_client_machines(machine_indices, HALO_PORT_MAXIMUM_NETWORK_MACHINES);
	boolean before = halo_network_forms_before();
	long now = game_time_get();
	/* each player's: changed, refreshed to the OpenCE machines, to the
	OpenH1 ones, or its change again to the OpenH1 ones */
	boolean changed[MAXIMUM_TRACKED_PLAYERS];
	boolean refreshed[MAXIMUM_TRACKED_PLAYERS];
	boolean openh1_refreshed[MAXIMUM_TRACKED_PLAYERS];
	boolean repeated[MAXIMUM_TRACKED_PLAYERS];
	short machine_number;
	short player_index;

	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		struct player_datum *player = distributed_player(player_index);
		unsigned long checksum;

		changed[player_index] = refreshed[player_index] = openh1_refreshed[player_index] =
			repeated[player_index] = FALSE;
		if (!player)
		{
			distributed_statistics_repeat_times[player_index] = NONE;
			continue;
		}
		checksum = distributed_checksum(&player->statistics, sizeof(player->statistics));
		if (checksum != distributed_sent_statistics[player_index])
		{
			changed[player_index] = TRUE;
			distributed_sent_statistics[player_index] = checksum;
			distributed_statistics_repeat_times[player_index] = now;
		}
		/* (a change again on the next look not of its tick, and then no more) */
		else if (distributed_statistics_repeat_times[player_index] != NONE &&
			distributed_statistics_repeat_times[player_index] != now && now % STATISTICS_INTERVAL_TICKS == 0)
		{
			repeated[player_index] = TRUE;
			distributed_statistics_repeat_times[player_index] = NONE;
		}
	}
	/* (the refreshes: each round the players from where it came to, those
	that went changed this time passed over) */
	if (refresh)
	{
		short rounds;

		for (rounds = 0; rounds < 2; rounds++)
		{
			short *cursor = rounds ? &distributed_statistics_openh1_cursor : &distributed_statistics_cursor;
			boolean *marks = rounds ? openh1_refreshed : refreshed;
			short most = rounds ? STATISTICS_OPENH1_REFRESH_PLAYERS : STATISTICS_REFRESH_PLAYERS;
			short first = *cursor;
			short count = 0;
			short step;

			for (step = 0; step < MAXIMUM_TRACKED_PLAYERS && count < most; step++)
			{
				player_index = (short)((first + step) % MAXIMUM_TRACKED_PLAYERS);
				if (!distributed_player(player_index) || changed[player_index])
					continue;
				marks[player_index] = TRUE;
				count++;
				*cursor = (short)((player_index + 1) % MAXIMUM_TRACKED_PLAYERS);
			}
		}
	}
	for (machine_number = 0; machine_number < machine_count; machine_number++)
	{
		long machine_index = machine_indices[machine_number];
		boolean openh1 = !before && !network_legacy_machine(machine_index);
		short count = 0;

		for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
		{
			struct player_datum *player = distributed_player(player_index);

			if (!player || !(changed[player_index] ||
				(openh1 ? openh1_refreshed[player_index] || repeated[player_index] : refreshed[player_index])))
			{
				continue;
			}
			message.players[count].player_index = player_index;
			message.players[count].pad = 0;
			message.players[count].statistics = player->statistics;
			count++;
			if (count == limit)
			{
				distributed_send_to_machine(machine_index, &message, _distributed_message_player_statistics, count,
					(word)(sizeof(message.header) + count * sizeof(struct distributed_player_statistics)));
				count = 0;
			}
		}
		if (count)
		{
			distributed_send_to_machine(machine_index, &message, _distributed_message_player_statistics, count,
				(word)(sizeof(message.header) + count * sizeof(struct distributed_player_statistics)));
		}
	}
}

/* every player's statistics, to a machine that has loaded (the others', and
what was last sent them, as they are) */
static void distributed_send_all_statistics(
	long machine_index)
{
	struct distributed_statistics_message message;
	short limit = MIN(MAXIMUM_STATISTICS_PER_MESSAGE, RELIABLE_ENTRIES(struct distributed_player_statistics));
	short count = 0;
	short player_index;

	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		struct player_datum *player = distributed_player(player_index);

		if (!player)
			continue;
		message.players[count].player_index = player_index;
		message.players[count].pad = 0;
		message.players[count].statistics = player->statistics;
		count++;
		if (count == limit)
		{
			distributed_send_to_machine(machine_index, &message, _distributed_message_player_statistics, count,
				(word)(sizeof(message.header) + count * sizeof(struct distributed_player_statistics)));
			count = 0;
		}
	}
	if (count)
	{
		distributed_send_to_machine(machine_index, &message, _distributed_message_player_statistics, count,
			(word)(sizeof(message.header) + count * sizeof(struct distributed_player_statistics)));
	}
}

/* ---------- the game type's state */

/* the changes from base (base_size bytes) to state (size) as a message's
entries: the state's size and the checksum of the state they make, then
each run of changed bytes, its offset, length and bytes; 0 where they are
not fewer bytes than the whole state, or the sizes differ */
static long distributed_game_state_changes_write(
	byte const *base,
	long base_size,
	byte const *state,
	long size,
	byte *buffer,
	long maximum)
{
	unsigned long checksum;
	word size_word = (word)size;
	long written = GAME_STATE_CHANGES_HEADER_SIZE;
	long offset = 0;

	if (base_size != size || size <= written || size > 0xFFFF || maximum < size)
		return 0;
	checksum = distributed_checksum(state, size);
	csmemcpy(buffer, &size_word, sizeof(size_word));
	/* (its 32 bits, low first) */
	buffer[2] = (byte)checksum;
	buffer[3] = (byte)(checksum >> 8);
	buffer[4] = (byte)(checksum >> 16);
	buffer[5] = (byte)(checksum >> 24);
	while (offset < size)
	{
		long end;
		long same;
		word offset_word;

		if (base[offset] == state[offset])
		{
			offset++;
			continue;
		}
		/* (the run to its last changed byte, over same bytes no more than a
		run's header) */
		end = offset + 1;
		same = 0;
		while (end + same < size && end + same - offset < GAME_STATE_MAXIMUM_RUN)
		{
			if (base[end + same] != state[end + same])
			{
				end += same + 1;
				same = 0;
			}
			else if (++same > GAME_STATE_RUN_HEADER_SIZE)
				break;
		}
		if (written + GAME_STATE_RUN_HEADER_SIZE + (end - offset) >= size)
			return 0;
		offset_word = (word)offset;
		csmemcpy(buffer + written, &offset_word, sizeof(offset_word));
		buffer[written + sizeof(offset_word)] = (byte)(end - offset);
		csmemcpy(buffer + written + GAME_STATE_RUN_HEADER_SIZE, state + offset, end - offset);
		written += GAME_STATE_RUN_HEADER_SIZE + (end - offset);
		offset = end;
	}
	return written;
}

/* (a client) the host's changes (distributed_game_state_changes_write) to
the state it had (*state_size bytes, 0 for none): TRUE, the state they make
in its place, where they make the state the host sent (its size and
checksum); else FALSE and the state none, until a whole one comes */
static boolean distributed_game_state_changes_read(
	byte *state,
	long *state_size,
	byte const *changes,
	long changes_size)
{
	byte made[MAXIMUM_GAME_STATE_SIZE];
	unsigned long checksum;
	word size;
	long cursor = GAME_STATE_CHANGES_HEADER_SIZE;

	if (*state_size <= 0 || *state_size > (long)sizeof(made) || changes_size < GAME_STATE_CHANGES_HEADER_SIZE)
	{
		*state_size = 0;
		return FALSE;
	}
	csmemcpy(&size, changes, sizeof(size));
	checksum = (unsigned long)changes[2] | ((unsigned long)changes[3] << 8) | ((unsigned long)changes[4] << 16) |
		((unsigned long)changes[5] << 24);
	if ((long)size != *state_size)
	{
		*state_size = 0;
		return FALSE;
	}
	csmemcpy(made, state, size);
	while (cursor + GAME_STATE_RUN_HEADER_SIZE <= changes_size)
	{
		word offset;
		byte length;

		csmemcpy(&offset, changes + cursor, sizeof(offset));
		length = changes[cursor + sizeof(offset)];
		if (!length || cursor + GAME_STATE_RUN_HEADER_SIZE + length > changes_size ||
			(long)offset + length > (long)size)
		{
			break;
		}
		cursor += GAME_STATE_RUN_HEADER_SIZE;
		csmemcpy(made + offset, changes + cursor, length);
		cursor += length;
	}
	if (cursor != changes_size || (distributed_checksum(made, size) & 0xFFFFFFFFUL) != checksum)
	{
		*state_size = 0;
		return FALSE;
	}
	csmemcpy(state, made, size);
	return TRUE;
}

enum
{
	_game_state_send_none = 0,
	_game_state_send_whole,
	_game_state_send_changes,
};

/* (the host) what a client is sent of the game type's state at a look:
the whole state again GAME_STATE_REFRESH_TICKS after its last whole one
where changes went since (changed or not: a king's score changes at every
look); else, when it changed (changed), its changes where it has the state
last sent (shared) and they were written (changes), else the whole state;
else nothing */
static short distributed_game_state_due(
	struct distributed_game_state_machine const *machine,
	boolean changed,
	boolean changes,
	long now)
{
	if (machine->changed_since_whole && now - machine->whole_time >= GAME_STATE_REFRESH_TICKS)
		return _game_state_send_whole;
	if (changed)
		return machine->shared && changes ? _game_state_send_changes : _game_state_send_whole;
	return _game_state_send_none;
}

/* the game type's state (larger than a datagram: reliably) to a machine
that has loaded, or (NONE) to every client when it changed (at most every
other look, unless the game ended): to an OpenH1 client of an OpenH1 game
that has the state last sent, its changes alone (distributed_game_state_due) */
static void distributed_send_game_state(
	long machine_index)
{
	struct
	{
		struct distributed_message_header header;
		byte data[MAXIMUM_GAME_STATE_SIZE];
	} message;
	static struct
	{
		struct distributed_message_header header;
		byte data[MAXIMUM_GAME_STATE_SIZE];
	} changes;
	long size = game_engine_write_network_state(message.data, sizeof(message.data));
	long clock_size = game_engine_network_state_clock_size();
	long now = game_time_get();
	long machine_indices[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
	short machine_count;
	short machine_number;
	unsigned long checksum;
	boolean clock_due;
	boolean changed;
	boolean same_as_sent;
	long changes_size = 0;

	if (size <= 0)
		return;
	same_as_sent = size == distributed_game_state_sent_size &&
		!csmemcmp(message.data, distributed_game_state_sent, size);
	if (machine_index != NONE)
	{
		distributed_send_to_machine_reliably(machine_index, &message, _distributed_message_game_state, 0,
			(word)(sizeof(message.header) + size));
		/* (what it has now: the state last sent, whose changes it takes) */
		if (machine_index >= 0 && machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES)
		{
			distributed_game_state_machines[machine_index].shared = same_as_sent;
			distributed_game_state_machines[machine_index].changed_since_whole = FALSE;
			distributed_game_state_machines[machine_index].whole_time = now;
		}
		return;
	}
	/* (a clock at the end is no change: it goes with the next change, or
	every GAME_STATE_CLOCK_REFRESH_TICKS) */
	clock_size = PIN(clock_size, 0, size);
	checksum = distributed_checksum(message.data, size - clock_size);
	clock_due = clock_size > 0 && distributed_game_state_time != NONE &&
		now - distributed_game_state_time >= GAME_STATE_CLOCK_REFRESH_TICKS;
	changed = clock_due || !(distributed_game_state_time != NONE &&
		(checksum == distributed_game_state_checksum ||
			(now - distributed_game_state_time < GAME_STATE_MINIMUM_TICKS &&
				(size < (long)sizeof(long) ||
					csmemcmp(message.data, &distributed_game_state_postgame, sizeof(long)) == 0))));
	if (changed)
	{
		if (size >= (long)sizeof(long))
			csmemcpy(&distributed_game_state_postgame, message.data, sizeof(long));
		distributed_game_state_checksum = checksum;
		distributed_game_state_time = now;
		changes_size = distributed_game_state_changes_write(distributed_game_state_sent,
			distributed_game_state_sent_size, message.data, size, changes.data, sizeof(changes.data));
		csmemcpy(distributed_game_state_sent, message.data, size);
		distributed_game_state_sent_size = size;
		same_as_sent = TRUE;
	}
	machine_count = distributed_client_machines(machine_indices, HALO_PORT_MAXIMUM_NETWORK_MACHINES);
	for (machine_number = 0; machine_number < machine_count; machine_number++)
	{
		long index = machine_indices[machine_number];
		struct distributed_game_state_machine *machine = &distributed_game_state_machines[index];
		/* (an OpenCE machine, or a Legacy game's: the whole state, as the
		original game sends it) */
		boolean openh1 = network_standard_hosting() && network_standard_machine_is_openh1(index);

		/* (one not in the game the host plays, loading it again: the state
		whole when it changes once it is) */
		if (!openh1 || network_game_server_machine_phase(global_network_game_server_get(), index) !=
			_network_machine_phase_loaded)
		{
			machine->shared = FALSE;
			machine->changed_since_whole = FALSE;
		}
		switch (distributed_game_state_due(machine, changed, openh1 && changes_size > 0, now))
		{
		case _game_state_send_whole:
			distributed_send_to_machine_reliably(index, &message, _distributed_message_game_state, 0,
				(word)(sizeof(message.header) + size));
			machine->shared = openh1 && same_as_sent;
			machine->changed_since_whole = FALSE;
			machine->whole_time = now;
			break;
		case _game_state_send_changes:
			distributed_send_to_machine_reliably(index, &changes, _distributed_message_game_state,
				GAME_STATE_CHANGES, (word)(sizeof(changes.header) + changes_size));
			machine->changed_since_whole = TRUE;
			break;
		}
	}
}

/* (a client) the host's game type's state: whole (count 0), or its changes
since the last it sent (GAME_STATE_CHANGES, over the stream alone), taken
where they make the state the host has (else none taken until a whole one) */
static void distributed_handle_game_state(
	byte const *data,
	long size,
	short count,
	boolean from_stream)
{
	if (count == 0)
	{
		distributed_game_state_had_size = 0;
		if (size > 0 && size <= (long)sizeof(distributed_game_state_had))
		{
			csmemcpy(distributed_game_state_had, data, size);
			distributed_game_state_had_size = size;
		}
		game_engine_read_network_state(data, size);
		return;
	}
	if (count != GAME_STATE_CHANGES || !from_stream ||
		!distributed_game_state_changes_read(distributed_game_state_had, &distributed_game_state_had_size, data, size))
	{
		return;
	}
	game_engine_read_network_state(distributed_game_state_had, distributed_game_state_had_size);
}

/* ---------- the game */

/* every keyed kind's thing's latest tick forgotten (distributed_keyed_times) */
static void distributed_keyed_reset(void)
{
	short kind;
	short slot;

	for (kind = 0; kind < (short)NUMBEROF(distributed_keyed_kinds); kind++)
	{
		for (slot = 0; slot < KEYED_FRESHNESS_SLOTS; slot++)
		{
			distributed_keyed_times[kind][slot].key = NONE;
			distributed_keyed_times[kind][slot].time = NONE;
		}
	}
}

/* Predictions, delayed effects and send caches belong to one world, even
when a checkpoint restores the same object handles. Connection identity,
permissions, round trips and the host's current roster do not. */
static void distributed_reset_checkpoint_state(boolean reset_received_times)
{
	short sender, type, player_index;

	distributed_last_sent_time = NONE;
	csmemset(distributed_deaths, 0, sizeof(distributed_deaths));
	csmemset(distributed_seat_disagreements, 0, sizeof(distributed_seat_disagreements));
	csmemset(distributed_predictions, 0, sizeof(distributed_predictions));
	csmemset(distributed_predictions_heard, 0, sizeof(distributed_predictions_heard));
	csmemset(distributed_predictions_earlier, 0, sizeof(distributed_predictions_earlier));
	csmemset(distributed_accepted, 0, sizeof(distributed_accepted));
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		distributed_accepted[player_index].taken_air_unit_index = NONE;
		distributed_accepted[player_index].taken_air_vehicle = NONE;
	}
	csmemset(distributed_host_speeds, 0, sizeof(distributed_host_speeds));
	csmemset(distributed_input_facings, 0, sizeof(distributed_input_facings));
	csmemset(distributed_seen, 0, sizeof(distributed_seen));
	csmemset(distributed_viewers, 0, sizeof(distributed_viewers));
	csmemset(distributed_sends, 0, sizeof(distributed_sends));
	csmemset(distributed_forwards, 0, sizeof(distributed_forwards));
	csmemset(distributed_forward_periods, 0, sizeof(distributed_forward_periods));
	csmemset(distributed_far_live, 0, sizeof(distributed_far_live));
	csmemset(distributed_forward_immediate, 0, sizeof(distributed_forward_immediate));
	csmemset(distributed_far_owed, 0, sizeof(distributed_far_owed));
	csmemset(distributed_budget_balances, 0, sizeof(distributed_budget_balances));
	csmemset(distributed_budget_stretches, 0, sizeof(distributed_budget_stretches));
	csmemset(distributed_relayed_sent, 0, sizeof(distributed_relayed_sent));
	csmemset(distributed_forwarded_ticks, 0xFF, sizeof(distributed_forwarded_ticks));
	csmemset(distributed_forwarded_times, 0xFF, sizeof(distributed_forwarded_times));
	csmemset(distributed_host_states, 0, sizeof(distributed_host_states));
	csmemset(distributed_host_actions, 0, sizeof(distributed_host_actions));
	/* (none sent: every player's the first time) */
	csmemset(distributed_sent_statistics, 0, sizeof(distributed_sent_statistics));
	distributed_statistics_cursor = 0;
	distributed_statistics_openh1_cursor = 0;
	{
		short player_index;

		for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
			distributed_statistics_repeat_times[player_index] = NONE;
	}
	distributed_statistics_due = TRUE;
	distributed_game_state_checksum = 0;
	distributed_game_state_time = NONE;
	/* (the host's next state whole to every client) */
	distributed_game_state_sent_size = 0;
	csmemset(distributed_game_state_machines, 0, sizeof(distributed_game_state_machines));
	/* (a client's inputs and predictions whole again, and none held taken
	until they come) */
	csmemset(distributed_inputs_held_sent, 0, sizeof(distributed_inputs_held_sent));
	csmemset(distributed_predictions_held_sent, 0, sizeof(distributed_predictions_held_sent));
	csmemset(distributed_held_inputs, 0, sizeof(distributed_held_inputs));
	csmemset(distributed_held_predictions, 0, sizeof(distributed_held_predictions));
	distributed_host_update_number = NONE;
	distributed_sent_structure_bsp_index = NONE;
	distributed_pickup_count = 0;
	distributed_machines.valid = FALSE;
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		distributed_deaths[player_index].dead_since = NONE;
		distributed_sent_units[player_index].flags = 0;
		distributed_sent_units[player_index].unit_index = NONE;
		distributed_sent_units[player_index].vehicle_index = NONE;
		distributed_sent_units[player_index].seat_index = NONE;
		distributed_predictions[player_index].taken_host_time = NONE;
		distributed_host_speeds[player_index].unit_index = NONE;
		distributed_player_machines[player_index] = NONE;
		/* (the tests' drift figures: none taken, no input had, of this world) */
		distributed_divergence.taken_time[player_index] = NONE;
		distributed_divergence.taken_host_time[player_index] = NONE;
		distributed_divergence.input_heard_time[player_index] = NONE;
		distributed_divergence.input_time[player_index] = NONE;
		distributed_divergence.ran_time[player_index] = NONE;
		distributed_divergence.last_input_time[player_index] = NONE;
		distributed_host_run_times[player_index] = NONE;
	}
	csmemset(&distributed_host_takes, 0, sizeof(distributed_host_takes));
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
		distributed_host_takes.last_run[player_index] = NONE;
	for (sender = 0; sender < MAXIMUM_SENDERS; sender++)
	{
		distributed_batches[sender].size = 0;
		if (reset_received_times)
		{
			distributed_sender_offsets[sender] = 0;
			for (type = 0; type < NUMBER_OF_DISTRIBUTED_MESSAGES; type++)
				distributed_received_times[sender][type] = NONE;
		}
	}
	if (reset_received_times)
		distributed_keyed_reset();
	for (sender = 0; sender < MAXIMUM_LOCAL_PLAYERS; sender++)
	{
		for (type = 0; type < OWN_POSITION_TICKS; type++)
		{
			distributed_own_positions[sender][type].time = NONE;
			distributed_own_positions[sender][type].unit_index = NONE;
		}
	}
	/* (an OpenH1 game's: the other players' noted positions, and the
	states each machine keeps to read differences and sub-steps against) */
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
	{
		for (type = 0; type < REMOTE_POSITION_TICKS; type++)
		{
			short substep;

			distributed_remote_positions[player_index][type].key = NONE;
			distributed_remote_positions[player_index][type].unit_index = NONE;
			for (substep = 0; substep < MAXIMUM_SIM_SUBSTEPS - 1; substep++)
			{
				distributed_remote_substep_positions[player_index][type][substep].key = NONE;
				distributed_remote_substep_positions[player_index][type][substep].unit_index = NONE;
			}
		}
		distributed_substep_states_taken[player_index].time = NONE;
		distributed_substep_states_taken[player_index].substep_index = NONE;
		distributed_substep_wants[player_index].last_key = NONE;
		distributed_substep_wants[player_index].asked_time = NONE;
		distributed_substep_wants[player_index].wrong = FALSE;
		for (type = 0; type < SUBSTEP_BASE_TICKS; type++)
			distributed_taken_substep_bases[player_index][type].time = NONE;
		for (type = 0; type < UNIT_BASE_TICKS; type++)
		{
			distributed_tick_state_times[player_index][type] = NONE;
			distributed_unit_base_times[player_index][type] = NONE;
		}
		distributed_unit_missing_times[player_index] = NONE;
	}
	distributed_unit_taken_time = NONE;
	distributed_unit_bases_missing = FALSE;
	distributed_unit_missing_time = NONE;
	{
		long machine_index;

		for (machine_index = 0; machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES; machine_index++)
		{
			for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
			{
				distributed_sent_substep_bases[machine_index][player_index].time = NONE;
				distributed_substep_sents[machine_index][player_index].time = NONE;
				distributed_substep_requested_until[machine_index][player_index] = NONE;
				for (type = 0; type < UNIT_SENT_TICKS; type++)
					distributed_unit_sent_times[machine_index][player_index][type] = NONE;
			}
			distributed_unit_acked_times[machine_index] = NONE;
		}
	}
	/* (each player's latest input: player_queues_new.c) */
	update_queues_distributed_reset();
}

static void distributed_advance_checkpoint(void)
{
	/* Unsigned rollover is defined; zero remains the unbound client state. */
	if (++distributed_host_epoch == 0)
		++distributed_host_epoch;
	distributed_checkpoint_epoch = distributed_host_epoch;
}

static void distributed_restore_checkpoint(void)
{
	distributed_reset_checkpoint_state(TRUE);
	network_objects_discard_client_effects();
	network_objects_reverted();
	network_damage_new_game();
	network_actors_new_game();
	network_coop_reset_recovery();
	/* (sub-steps keyed by the ticks, and hijacks by the units, of the world
	reverted from) */
	network_substeps_reverted();
	vehicle_hijack_reset();
}

void network_distributed_reverted(void)
{
	long machines[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
	short count, index;

	if (game_connection() != _game_connection_network_server || !network_coop_active())
		return;
	distributed_advance_checkpoint();
	distributed_restore_checkpoint();
	count = distributed_client_machines(machines, NUMBEROF(machines));
	/* A snapshot may also broadcast creates/deletes. Every loaded client
	must receive the boundary before the first snapshot is constructed. */
	for (index = 0; index < count; index++)
		distributed_checkpoint_to_machine(machines[index]);
	network_objects_host_reverted();
}

/* a new map loading (game.c), before any of the new game's messages can
apply: nothing sent or had yet */
void network_distributed_new_game(
	void)
{
	short type;
	short player_index;

	if (game_connection() == _game_connection_network_server)
		distributed_advance_checkpoint();
	else
		distributed_checkpoint_epoch = 0;
	distributed_checkpoint_synchronized = FALSE;

	csmemset(&distributed_divergence, 0, sizeof(distributed_divergence));
	distributed_reset_checkpoint_state(TRUE);
	csmemset(distributed_round_trips, 0, sizeof(distributed_round_trips));
	csmemset(distributed_client_clocks, 0, sizeof(distributed_client_clocks));
	csmemset(distributed_client_identities, 0, sizeof(distributed_client_identities));
	distributed_identity_sent = FALSE;
	csmemset(distributed_client_builds, 0, sizeof(distributed_client_builds));
	csmemset(distributed_client_build_known, 0, sizeof(distributed_client_build_known));
	distributed_build_sent = FALSE;
	{
		short machine_index;

		for (machine_index = 0; machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES; machine_index++)
			distributed_client_clocks[machine_index].window_tick = NONE;
	}
	network_clock_new_game();
	distributed_game_state_postgame = 0;
	distributed_game_state_had_size = 0;
	distributed_own_round_trip = 0.0f;
	csmemset(distributed_player_pings, 0xFF, sizeof(distributed_player_pings));
	distributed_own_ping_valid = FALSE;
	distributed_own_ping_milliseconds = 0.0f;
	distributed_host_silent_since = 0;
	distributed_shown_own_ping = NONE;
	distributed_shown_slowest_ping = NONE;
	for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
		distributed_shown_pings[player_index] = NONE;
	for (type = 0; type < TICK_SENT_TIMES; type++)
		distributed_tick_sent_times[type].time = NONE;
	csmemset(distributed_machine_players, 0xFF, sizeof(distributed_machine_players));
	distributed_machines.in_tick = FALSE;
	distributed_host_time = NONE;
	distributed_statistics_due = FALSE;
	network_objects_new_game();
	network_damage_new_game();
	network_actors_new_game();
	network_coop_new_game();
	network_aim_assist_reset();
	network_shield_effects_reset();
	network_time_of_day_reset();
	network_riding_map_reset();
	network_votekick_new_game();
	network_welcome_new_game();
	network_substeps_new_game();
	network_standard_new_game();
	network_afk_new_game();
	network_map_vote_reset();
}

/* after each tick (game_time.c) */
void network_distributed_tick(
	void)
{
	short connection = game_connection();

	if (game_time_get() == distributed_last_sent_time)
		return;
	distributed_last_sent_time = game_time_get();
	distributed_machines.in_tick = TRUE;
	if (connection == _game_connection_network_server)
	{
		short player_index;

		/* (a living player's last death is behind them: a death the game
		does not note, one it does not score, has no killer) */
		for (player_index = 0; player_index < MAXIMUM_TRACKED_PLAYERS; player_index++)
		{
			if (distributed_deaths[player_index].valid &&
				distributed_living_unit(distributed_player(player_index)) != NONE)
			{
				distributed_deaths[player_index].valid = FALSE;
			}
		}
		/* the clients' players where they say they are, then the objects
		first (created before anything names them), the damage dealt this
		tick before the units it hurt and killed (but where the units go
		decided first: the damage goes where the players it hurt do), and a
		kill's statistics before the kill, so that a client announcing it
		counts it (a double kill, a killing spree) */
		/* (riders after the vehicles they ride: distributed_rider_pass) */
		distributed_note_rider_passes();
		/* (for the demo being recorded, what the predictions changed:
		demo.c) */
		profile_scope(distributed_tick_demo_netcode_section, demo_netcode_begin();)
		profile_scope(distributed_tick_apply_predictions_section, distributed_apply_predictions(FALSE, FALSE);)
		profile_scope(distributed_tick_apply_vehicle_predictions_section,
			network_objects_apply_vehicle_predictions(FALSE);)
		profile_scope(distributed_tick_apply_predictions_section, distributed_apply_predictions(FALSE, TRUE);)
		profile_scope(distributed_tick_demo_netcode_section, demo_netcode_end();)
		profile_scope(distributed_tick_objects_host_tick_section, network_objects_host_tick();)
		profile_scope(distributed_tick_plan_players_section, distributed_host_plan_players();)
		profile_scope(distributed_tick_damage_host_tick_section, network_damage_host_tick();)
		if (distributed_statistics_due || game_time_get() % STATISTICS_INTERVAL_TICKS == 0)
			profile_scope(distributed_tick_send_statistics_section,
				distributed_send_statistics(game_time_get() % STATISTICS_REFRESH_TICKS == 0);)
		distributed_statistics_due = FALSE;
		if (game_time_get() % PING_INTERVAL_TICKS == 0)
			profile_scope(distributed_tick_send_pings_section, distributed_send_pings();)
		if (game_time_get() % PING_REFRESH_TICKS == 0 && latency_meter_enabled())
			distributed_refresh_pings();
		/* (before the players, so clients load a new BSP before they hear
		where the host moved everyone into it) */
		if (network_coop_active() && (global_structure_bsp_index_get() != distributed_sent_structure_bsp_index ||
			game_time_get() % STRUCTURE_BSP_INTERVAL_TICKS == 0))
		{
			profile_scope(distributed_tick_send_structure_bsp_section, distributed_send_structure_bsp();)
		}
		profile_scope(distributed_tick_send_players_section, distributed_host_send_players();)
		profile_scope(distributed_tick_actors_host_tick_section, network_actors_host_tick();)
		profile_scope(distributed_tick_coop_host_tick_section, network_coop_host_tick();)
		profile_scope(distributed_tick_send_pickups_section, distributed_send_pickups();)
		if (game_time_get() % GAME_STATE_INTERVAL_TICKS == 0)
			profile_scope(distributed_tick_send_game_state_section, distributed_send_game_state(NONE);)
		network_votekick_host_tick();
		network_welcome_host_tick();
		/* (a mixed game's: its OpenCE players, to its OpenH1 clients) */
		network_standard_host_tick();
		network_afk_host_tick();
		/* (each OpenH1 client's word on its clock, once a second) */
		network_clock_host_tick();
	}
	else if (connection == _game_connection_network_client)
	{
		profile_scope(distributed_tick_note_own_positions_section, distributed_note_own_positions();)
		distributed_note_remote_positions(NONE);
		if (game_time_get() % PING_REFRESH_TICKS == 0 && latency_meter_enabled())
			distributed_refresh_pings();
		/* (an OpenH1 game's of several sub-steps went as the tick's first
		ended: network_distributed_client_substep_inputs) */
		if (!distributed_input_at_tick_start())
			profile_scope(distributed_tick_send_inputs_section, distributed_client_send_inputs();)
		/* (an OpenH1 game's sub-steps of the same tick, in the same datagram) */
		network_substeps_client_send();
		/* (and its asks for the host's states at its sub-steps of the
		players its copies of went wrong) */
		distributed_client_send_substep_requests();
		profile_scope(distributed_tick_send_predictions_section, distributed_client_send_predictions();)
		profile_scope(distributed_tick_objects_client_tick_section, network_objects_client_tick();)
		profile_scope(distributed_tick_damage_client_tick_section, network_damage_client_tick();)
		profile_scope(distributed_tick_coop_client_tick_section, network_coop_client_tick();)
	}
	/* (when this tick's messages were sent: the round trips that name it
	are timed by it; a client that sent its input as the tick's first
	sub-step ended, by that: the host's word names this tick for the input
	it ran, network_distributed_client_substep_inputs) */
	if (!(connection == _game_connection_network_client && distributed_input_at_tick_start()))
	{
		distributed_tick_sent_times[game_time_get() & (TICK_SENT_TIMES - 1)].time = game_time_get();
		distributed_tick_sent_times[game_time_get() & (TICK_SENT_TIMES - 1)].milliseconds = system_milliseconds();
	}
	profile_scope(distributed_tick_batches_flush_section, distributed_batches_flush();)
	distributed_machines.in_tick = FALSE;
	distributed_machines.valid = FALSE;
	/* (a client: the ticks its clock skips to lead the host's, once this
	tick's messages are sent: network_clock.c) */
	network_clock_tick_ended();
}

long distributed_sender_clock(
	long machine_index)
{
	short sender = machine_index == NONE ? HOST_SENDER : (short)machine_index;

	if (sender < 0 || sender >= MAXIMUM_SENDERS)
		return game_time_get();
	return game_time_get() + distributed_sender_offsets[sender];
}

/* whether a message's tick is near enough its sender's clock as this
machine has it to be taken (distributed_sender_offsets); from_stream: it
came over the sender's stream (or a client's connection to the host), not
in a datagram */
static boolean distributed_message_time_bounded(
	long machine_index,
	long game_time,
	boolean from_stream)
{
	short sender = machine_index == NONE ? HOST_SENDER : (short)machine_index;
	long clock;
	unsigned long distance;
	short type;

	if (sender < 0 || sender >= MAXIMUM_SENDERS)
		return FALSE;
	clock = distributed_sender_clock(machine_index);
	/* (unsigned: no tick, however far, overflows it) */
	distance = game_time > clock ?
		(unsigned long)game_time - (unsigned long)clock :
		(unsigned long)clock - (unsigned long)game_time;
	if (distance <= DISTRIBUTED_TIME_WINDOW_TICKS)
		return TRUE;
	if (!from_stream)
	{
		static unsigned long last_logged_time;
		static boolean logged;
		unsigned long now = system_milliseconds();

		if (!logged || now - last_logged_time >= 1000)
		{
			error(_error_silent, "distributed message stamped %ld ticks from its sender's clock in a datagram; dropped",
				game_time > clock ? (long)distance : -(long)distance);
			last_logged_time = now;
			logged = TRUE;
		}
		return FALSE;
	}
	/* (the sender's own word: its clock is where it says, and what was had
	of it at the old one is forgotten) */
	distributed_sender_offsets[sender] = game_time - game_time_get();
	for (type = 0; type < NUMBER_OF_DISTRIBUTED_MESSAGES; type++)
		distributed_received_times[sender][type] = NONE;
	if (sender == HOST_SENDER)
		distributed_keyed_reset();
	return TRUE;
}

/* the keyed kind's index of a kind of message (distributed_keyed_kinds),
NONE for one whose messages tell the whole of what they are of */
static short distributed_keyed_kind(
	byte type)
{
	short kind;

	for (kind = 0; kind < (short)NUMBEROF(distributed_keyed_kinds); kind++)
	{
		if (distributed_keyed_kinds[kind].type == type)
			return kind;
	}
	return NONE;
}

/* (a keyed kind's message from the host) its entries of things it has had
newer of left out, in order, and the rest noted as the latest of their
things: the count kept. A datagram's and the stream's alike: a stream's
snapshot overtaken by a newer datagram for some units is still the latest
of the others (G3) */
static short distributed_keyed_fresh(
	short kind,
	long time,
	byte *entries,
	short count,
	word entry_size)
{
	struct distributed_keyed_kind const *keyed = &distributed_keyed_kinds[kind];
	long clock = distributed_sender_clock(NONE);
	short kept = 0;
	short index;

	if (entry_size < keyed->offset + keyed->size)
		return count;
	for (index = 0; index < count; index++)
	{
		byte *entry = entries + index * entry_size;
		struct distributed_keyed_time *slot;
		long key = 0;

		switch (keyed->size)
		{
		case sizeof(byte): key = entry[keyed->offset]; break;
		case sizeof(short): { short value; csmemcpy(&value, entry + keyed->offset, sizeof(value)); key = value; break; }
		default: csmemcpy(&key, entry + keyed->offset, sizeof(key)); break;
		}
		slot = &distributed_keyed_times[kind][(unsigned long)key & (KEYED_FRESHNESS_SLOTS - 1)];
		if (slot->key == key && slot->time != NONE && time < slot->time &&
			!distributed_tick_stuck(slot->time, time, clock))
		{
			continue;
		}
		slot->key = key;
		slot->time = time;
		if (kept != index)
			csmemmove(entries + kept * entry_size, entry, entry_size);
		kept++;
	}
	return kept;
}

/* whether a datagram of a kind whose every message tells the whole of what
it is of is older than one had already (then it is dropped: the newer has
overtaken it). A message over the stream is never stale: it is the sender's
ordered word, and a datagram's tick does not stand for it */
static boolean distributed_message_stale(
	long machine_index,
	struct distributed_message_header const *header,
	boolean from_stream)
{
	short sender = machine_index == NONE ? HOST_SENDER : (short)machine_index;
	long *latest;

	if (from_stream)
		return FALSE;
	switch (header->type)
	{
	case _distributed_message_player_prediction:
	case _distributed_message_unit_states:
	case _distributed_message_unit_state_differences:
	case _distributed_message_object_states:
	case _distributed_message_vehicle_prediction:
	case _distributed_message_player_inputs:
	case _distributed_message_player_inputs_held:
	case _distributed_message_player_prediction_held:
	case _distributed_message_relayed_actions:
	case _distributed_message_damage_events:
	case _distributed_message_actor_states:
	case _distributed_message_actor_states_compact:
	case _distributed_message_structure_bsp:
	case _distributed_message_coop_presentation:
	case _distributed_message_coop_device_groups:
	case _distributed_message_coop_object_names:
	case _distributed_message_coop_skip_vote:
	case _distributed_message_coop_events:
	case _distributed_message_actor_damage:
	case _distributed_message_damage_animations:
	case _distributed_message_coop_screen_effect:
	case _distributed_message_votekick_status:
	case _distributed_message_mcc_grenades:
	case _distributed_message_mcc_campaign:
	case _distributed_message_mcc_object_names:
		break;
	default:
		return FALSE;
	}
	/* (a client's object states, its vehicles' predictions' kind, and the
	host's, keyed: distributed_keyed_fresh) */
	if (sender == HOST_SENDER && distributed_keyed_kind(header->type) != NONE)
		return FALSE;
	if (sender < 0 || sender >= MAXIMUM_SENDERS)
		return TRUE;
	/* (a held input or prediction by the kind it repeats: none older than a
	whole one had, nor a whole one older than a held one) */
	latest = &distributed_received_times[sender][header->type == _distributed_message_player_inputs_held ?
		_distributed_message_player_inputs : header->type == _distributed_message_player_prediction_held ?
		_distributed_message_player_prediction : header->type];
	/* (a tick's several messages of a kind have its time alike; a latest no
	clock could have run gives way, as an input's does) */
	if (*latest != NONE && header->game_time < *latest &&
		!distributed_tick_stuck(*latest, header->game_time, distributed_sender_clock(machine_index)))
	{
		return TRUE;
	}
	*latest = header->game_time;
	return FALSE;
}

/* (the host) a text shown in red on every machine's console: its own, and
every client's (_distributed_message_notice) */
void distributed_send_notice(
	char const *text)
{
	struct
	{
		struct distributed_message_header header;
		char text[MAXIMUM_NOTICE_LENGTH];
	} message;
	long length = csstrlen(text);

	if (length > MAXIMUM_NOTICE_LENGTH - 1)
		length = MAXIMUM_NOTICE_LENGTH - 1;
	csmemset(&message, 0, sizeof(message));
	csmemcpy(message.text, text, length);
	/* (the host's own players see it as the clients' do: network_chat.c) */
	network_chat_show_host_notice(message.text);
	/* (marked, for a report to leave out with its names: report.c) */
	error(_error_log, "host notice: %s", message.text);
	distributed_send(&message, _distributed_message_notice, 0, (word)(sizeof(message.header) + length + 1),
		_distributed_to_clients_reliably);
}

/* (the host) ... on one client's console only, or (NONE) the host's own */
void distributed_send_notice_to_machine(
	long machine_index,
	char const *text)
{
	struct
	{
		struct distributed_message_header header;
		char text[MAXIMUM_NOTICE_LENGTH];
	} message;
	long length = csstrlen(text);

	if (length > MAXIMUM_NOTICE_LENGTH - 1)
		length = MAXIMUM_NOTICE_LENGTH - 1;
	csmemset(&message, 0, sizeof(message));
	csmemcpy(message.text, text, length);
	if (machine_index == NONE)
	{
		network_chat_show_host_notice(message.text);
		return;
	}
	distributed_send_to_machine_reliably(machine_index, &message, _distributed_message_notice, 0,
		(word)(sizeof(message.header) + length + 1));
}

/* (the host) the names of a client machine's players, in ASCII, for a
notice ("?" for what is not ASCII) */
void distributed_machine_player_names(
	long machine_index,
	char *names,
	long size)
{
	struct data_iterator iterator;
	struct player_datum *player;
	long length = 0;

	names[0] = 0;
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		short index;

		if (distributed_player_machine((short)DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index)) != machine_index)
			continue;
		if (length && length + 2 < size)
		{
			names[length++] = ',';
			names[length++] = ' ';
		}
		for (index = 0; index < (short)NUMBEROF(player->name) && player->name[index] && length + 1 < size; index++)
			names[length++] = player->name[index] >= 32 && player->name[index] < 127 ? (char)player->name[index] : '?';
		names[length] = 0;
	}
	if (!length)
		snprintf(names, size, "machine #%ld", machine_index);
}

/* (a client) its Discord user, as its Discord told it (none without one:
not running, or internet play off), to the host: once it is a machine the
host takes messages of (its ready sent: network_objects_client_tick), and
again when it changes (Discord connecting later), looked at once a second */
void distributed_client_send_identity(
	void)
{
	struct
	{
		struct distributed_message_header header;
		struct distributed_client_identity identity;
	} message;

	if (distributed_identity_sent && game_time_get() % TICKS_PER_SECOND != 0)
		return;
	csmemset(&message, 0, sizeof(message));
	p2p_discord_identity(message.identity.discord_id, sizeof(message.identity.discord_id),
		message.identity.discord_name, sizeof(message.identity.discord_name));
	if (distributed_identity_sent &&
		!csmemcmp(&message.identity, &distributed_sent_identity, sizeof(distributed_sent_identity)))
	{
		return;
	}
	distributed_sent_identity = message.identity;
	distributed_identity_sent = TRUE;
	distributed_send(&message, _distributed_message_client_identity, 1, (word)sizeof(message),
		_distributed_to_host_reliably);
}

/* keeps of text what a build's field may hold: printable ASCII, and line
ends where lines says; ended, and its trailing spaces and line ends left
out (another machine's text is untrusted) */
static void distributed_build_text(
	char *destination,
	size_t size,
	char const *source,
	boolean lines)
{
	size_t length = 0;
	size_t index;

	for (index = 0; source[index] && length < size - 1; index++)
	{
		char character = source[index];

		if ((character >= ' ' && character <= '~') || (lines && character == '\n'))
			destination[length++] = character;
	}
	while (length > 0 && (destination[length - 1] == ' ' || destination[length - 1] == '\n'))
		length--;
	destination[length] = 0;
}

/* the mods of a client's build (its lines, "folder version [what it
replaces]": port_mods_list) that a Pro 2v2 game refuses, those that replace
sounds, bitmaps or models (text alone, a translation, is played), or that
the list could not hold ("... [unlisted]"), or a line that does not say what
it replaces: their folders, ", " between them, into names (cut short with
"..." where they do not fit); how many. What a client says is all a host
knows of its mods: a client that says less than it plays is not caught */
static short distributed_pro_refused_mods(char const *mods, char *names, size_t size)
{
	short count = 0;
	char const *line = mods;

	if (size)
		names[0] = 0;
	while (line && *line)
	{
		char const *end = strchr(line, '\n');
		size_t length = end ? (size_t)(end - line) : strlen(line);
		char text[DISTRIBUTED_CLIENT_BUILD_MODS_SIZE];
		char *open, *close;
		size_t folder;

		snprintf(text, sizeof(text), "%.*s", (int)length, line);
		line = end ? end + 1 : NULL;
		open = strrchr(text, '[');
		close = open ? strchr(open, ']') : NULL;
		if (open && close)
		{
			*close = 0;
			if (!strstr(open, "sounds") && !strstr(open, "bitmaps") && !strstr(open, "models") &&
				!strstr(open, "unlisted"))
			{
				continue;
			}
		}
		count++;
		folder = strcspn(text, " ");
		if (size && strlen(names) + folder + 2 < size)
			snprintf(names + strlen(names), size - strlen(names), "%s%.*s", names[0] ? ", " : "", (int)folder, text);
		else if (size > 4 && !strstr(names, "..."))
			snprintf(names + (strlen(names) < size - 4 ? strlen(names) : size - 4), 4, "...");
	}
	return count;
}

/* (a client) its build, to the host: once a machine the host takes
messages of (its ready sent), once a game */
void distributed_client_send_build(
	void)
{
	struct
	{
		struct distributed_message_header header;
		struct distributed_client_build build;
	} message;
	char flavor[DISTRIBUTED_CLIENT_BUILD_FLAVOR_SIZE];
	char repository[DISTRIBUTED_CLIENT_BUILD_REPOSITORY_SIZE];
	char version[DISTRIBUTED_CLIENT_BUILD_VERSION_SIZE];
	char mods[DISTRIBUTED_CLIENT_BUILD_MODS_SIZE];
	long number;

	if (distributed_build_sent)
		return;
	csmemset(&message, 0, sizeof(message));
	main_build_identity(&number, flavor, sizeof(flavor), repository, sizeof(repository), version, sizeof(version));
	port_mods_list(mods, sizeof(mods));
	snprintf(message.build.number, sizeof(message.build.number), "%ld", number);
	distributed_build_text(message.build.flavor, sizeof(message.build.flavor), flavor, FALSE);
	distributed_build_text(message.build.repository, sizeof(message.build.repository), repository, FALSE);
	distributed_build_text(message.build.version, sizeof(message.build.version), version, FALSE);
	distributed_build_text(message.build.mods, sizeof(message.build.mods), mods, TRUE);
	distributed_build_sent = TRUE;
	distributed_send(&message, _distributed_message_client_build, 1, (word)sizeof(message),
		_distributed_to_host_reliably);
}

boolean distributed_machine_client_build(
	long machine_index,
	struct distributed_client_build *build)
{
	if (machine_index < 0 || machine_index >= HALO_PORT_MAXIMUM_NETWORK_MACHINES ||
		!distributed_client_build_known[machine_index])
	{
		return FALSE;
	}
	*build = distributed_client_builds[machine_index];
	return TRUE;
}

/* (the host) a client machine's address (host byte order) as it really is:
an internet play peer's endpoint for its stand-in in 100.64.0.0/10 (p2p.c,
which numbers the stand-in from the peer's identifier: a peer makes a new
one at will), 0 if that is not known */
unsigned long distributed_real_address(
	unsigned long address)
{
	if ((address & 0xFFC00000) == 0x64400000)
	{
		/* (p2p.c's in network byte order: the first number the lowest byte) */
		unsigned long network = (address >> 24) | ((address >> 8) & 0xFF00) | ((address << 8) & 0xFF0000) |
			(address << 24);
		unsigned long real = p2p_peer_endpoint_address(network);

		return (real >> 24) | ((real >> 8) & 0xFF00) | ((real << 8) & 0xFF0000) | (real << 24);
	}
	return address;
}

unsigned long distributed_machine_real_address(
	long machine_index)
{
	return distributed_real_address(network_game_server_machine_address(machine_index));
}

/* (the host) a client machine's address as text: its real one, for an
internet play peer's stand-in (p2p.c). Whole, for the host's own CHEATERS_FILE
and BANS_FILE, which match on it: never for the log (log_address.h) */
static void distributed_address_text(
	unsigned long address,
	char *text,
	long size)
{
	/* 100.64.0.0/10: an internet play peer's, by its real address */
	if ((address & 0xFFC00000) == 0x64400000 && distributed_real_address(address))
		address = distributed_real_address(address);
	if (address)
	{
		snprintf(text, size, "%lu.%lu.%lu.%lu", (address >> 24) & 255, (address >> 16) & 255, (address >> 8) & 255,
			address & 255);
	}
	else
	{
		snprintf(text, size, "unknown");
	}
}

/* (the host) a client machine's address as text (distributed_address_text) */
static void distributed_machine_address_text(
	long machine_index,
	char *text,
	long size)
{
	distributed_address_text(network_game_server_machine_address(machine_index), text, size);
}

/* text of a player's (their names) kept to printable ASCII, no longer
than the size: no line of theirs breaks or runs on */
static void distributed_printable(
	char *destination,
	long size,
	char const *source)
{
	long length = 0;

	for (; source && *source && length < size - 1; source++)
		destination[length++] = *source >= 32 && *source < 127 ? *source : '?';
	destination[length] = 0;
}

/* (the host) a client machine's Discord account: a verified one's (it showed
a pass that checked: network_link.c), else the one it told (only of a
machine in a game, unless any_time), kept to what is allowed; TRUE if it is
verified */
static boolean distributed_machine_discord(
	long machine_index,
	char *discord_id,
	long discord_id_size,
	char *discord_name,
	long discord_name_size,
	boolean any_time)
{
	discord_id[0] = 0;
	discord_name[0] = 0;
	if (machine_index < 0 || machine_index >= HALO_PORT_MAXIMUM_NETWORK_MACHINES)
		return FALSE;
	if (network_link_machine_verified(machine_index, discord_id, discord_id_size, discord_name, discord_name_size))
		return TRUE;
	if (any_time || game_in_progress())
	{
		p2p_discord_sanitize(discord_id, (int)discord_id_size, distributed_client_identities[machine_index].discord_id,
			0);
		p2p_discord_sanitize(discord_name, (int)discord_name_size,
			distributed_client_identities[machine_index].discord_name, 1);
	}
	return FALSE;
}

boolean network_distributed_machine_discord(
	long machine_index,
	char *discord_id,
	long discord_id_size,
	char *discord_name,
	long discord_name_size)
{
	return distributed_machine_discord(machine_index, discord_id, discord_id_size, discord_name, discord_name_size,
		TRUE);
}

/* (the host) a line in a list of players (CHEATERS_FILE, BANS_FILE): when,
their address, Discord user and names, and why; separated by tabs, each
part kept to the characters allowed and their lengths (what a player could
tell: their Discord user and names). The Discord user of the machine at
the index, if it is one in the game (NONE: none) */
static boolean distributed_write_record(
	char const *file_name,
	char const *address,
	char const *hardware_id,
	char const *discord_id,
	char const *discord_name,
	boolean discord_verified,
	char const *names,
	char const *reason,
	unsigned long until);

static void distributed_write_player_record(
	char const *file_name,
	char const *address,
	long machine_index,
	char const *names,
	char const *reason,
	unsigned long until)
{
	char discord_id[DISCORD_ID_SIZE] = "";
	char discord_name[DISCORD_NAME_SIZE] = "";
	char hardware_id[40] = "";
	boolean verified = distributed_machine_discord(machine_index, discord_id, sizeof(discord_id), discord_name,
		sizeof(discord_name), FALSE);

	if (machine_index >= 0 && machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES)
		p2p_hardware_id_sanitize(hardware_id, 33, network_game_server_machine_hardware_id(machine_index));
	distributed_write_record(file_name, address, hardware_id, discord_id, discord_name, verified, names, reason, until);
}

/* (the host) the line itself: its parts as distributed_write_player_record
says (a hardware id, a Discord id or name empty for none; the Discord
account a verified one, or as the machine told it); TRUE if it was written */
static boolean distributed_write_record(
	char const *file_name,
	char const *address,
	char const *hardware_id,
	char const *discord_id,
	char const *discord_name,
	boolean discord_verified,
	char const *names,
	char const *reason,
	unsigned long until)
{
	char kept_names[96];
	char kept_reason[96];
	char kept_address[32];
	char when[32] = "";
	time_t now = time(NULL);
	struct tm *local = localtime(&now);
	FILE *file;
	boolean written;

	distributed_printable(kept_names, sizeof(kept_names), names);
	distributed_printable(kept_reason, sizeof(kept_reason), reason);
	distributed_printable(kept_address, sizeof(kept_address), address);
	if (local)
		strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", local);
	file = fopen(file_name, "a");
	if (!file)
	{
		error(_error_log, "could not open %s to add a player to it", file_name);
		return FALSE;
	}
	/* (the Discord user as the machine told it, which it may say is anyone's,
	marked so; a verified one's, a pass that checked, not: network_distributed_banned
	matches it) */
	fprintf(file, "%s\tip=%s\thwid=%s\tdiscord_username=%s%s\tdiscord_id=%s%s\tplayers=%s\treason=%s", when,
		kept_address, hardware_id[0] ? hardware_id : "none",
		discord_name[0] ? discord_name : "none", discord_name[0] && !discord_verified ? " (self-reported)" : "",
		discord_id[0] ? discord_id : "none", discord_id[0] && !discord_verified ? " (self-reported)" : "",
		kept_names, kept_reason);
	/* (a ban for a while: its end, in seconds since 1970; a line without one
	is for ever) */
	if (until)
		fprintf(file, "\tuntil=%lu", until);
	fputc('\n', file);
	written = !ferror(file);
	written = fclose(file) == 0 && written;
	return written;
}

/* (the host) a player dropped for cheating: in CHEATERS_FILE, and banned
(BANS_FILE) */
static void distributed_log_cheater(
	long machine_index,
	char const *names,
	char const *reason)
{
	char address[32];

	distributed_machine_address_text(machine_index, address, sizeof(address));
	distributed_write_player_record(CHEATERS_FILE, address, machine_index, names, reason, 0);
	distributed_write_player_record(BANS_FILE, address, machine_index, names, reason, 0);
}

/* (the host: a dedicated server's ban command, server_commands.c) the next
ban's reason and end (seconds since 1970; 0: for ever), for its line */
static char distributed_next_ban_reason[96];
static unsigned long distributed_next_ban_until;
/* (sv_ban_address's: the next ban's line written already) */
static boolean distributed_next_ban_unrecorded;

void network_distributed_ban_details(
	char const *reason,
	unsigned long until)
{
	snprintf(distributed_next_ban_reason, sizeof(distributed_next_ban_reason), "%s", reason ? reason : "");
	distributed_next_ban_until = until;
}

void network_distributed_ban_unrecorded(
	boolean unrecorded)
{
	distributed_next_ban_unrecorded = unrecorded;
}

boolean network_distributed_ban_record(
	char const *address,
	char const *hardware_id,
	char const *discord_id,
	char const *names,
	char const *reason,
	unsigned long until)
{
	char kept_hardware_id[40];
	char kept_discord_id[DISCORD_ID_SIZE];

	p2p_hardware_id_sanitize(kept_hardware_id, 33, hardware_id);
	p2p_discord_sanitize(kept_discord_id, sizeof(kept_discord_id), discord_id ? discord_id : "", 0);
	return distributed_write_record(BANS_FILE, address, kept_hardware_id, kept_discord_id, "", kept_discord_id[0] != 0,
		names, reason, until);
}

/* (the host: network_server_manager.c) whether a machine of this address
(host byte order; an internet play peer's by its real one), hardware id or
verified Discord account (its id; empty: none) is banned: its address one
of BANS_FILE's (each line's "ip=", which a host may add or take out by
hand), its hardware id, or its account a line's verified one (a
"discord_id=" without "(self-reported)" after it) */
boolean network_distributed_banned(
	unsigned long address,
	char const *hardware_id,
	char const *discord_id)
{
	char text[32];
	char line[512];
	char kept_hardware_id[40];
	char kept_discord_id[DISCORD_ID_SIZE];
	FILE *file;
	boolean banned = FALSE;
	size_t length, hardware_id_length, discord_id_length;

	p2p_hardware_id_sanitize(kept_hardware_id, 33, hardware_id);
	p2p_discord_sanitize(kept_discord_id, sizeof(kept_discord_id), discord_id ? discord_id : "", 0);
	discord_id_length = csstrlen(kept_discord_id);
	if (address)
		distributed_address_text(address, text, sizeof(text));
	else
		text[0] = 0;
	length = csstrlen(text);
	hardware_id_length = csstrlen(kept_hardware_id);
	file = fopen(BANS_FILE, "r");
	if (!file)
		return FALSE;
	while (!banned && fgets(line, sizeof(line), file))
	{
		char const *ip = strstr(line, "\tip=");
		char const *hwid = strstr(line, "hwid=");
		char const *until = strstr(line, "\tuntil=");

		/* (a ban for a while that has ended) */
		if (until && strtoul(until + 7, NULL, 10) <= (unsigned long)time(NULL))
			continue;
		ip = ip ? ip + 1 : strstr(line, "ip=");

		/* (the whole address: 1.2.3.4 is not 1.2.3.45) */
		if (length && ip && !strncmp(ip + 3, text, length) &&
			(ip[3 + length] == '\t' || ip[3 + length] == '\n' || ip[3 + length] == '\r' ||
				ip[3 + length] == ' ' || ip[3 + length] == 0))
		{
			banned = TRUE;
		}
		/* (or the whole hardware id) */
		if (hardware_id_length && hwid && !strncmp(hwid + 5, kept_hardware_id, hardware_id_length) &&
			(hwid[5 + hardware_id_length] == '\t' || hwid[5 + hardware_id_length] == '\n' ||
				hwid[5 + hardware_id_length] == '\r' || hwid[5 + hardware_id_length] == ' ' ||
				hwid[5 + hardware_id_length] == 0))
		{
			banned = TRUE;
		}
		/* (or the whole verified Discord id, which a line has without
		"(self-reported)": what a machine said of itself is never matched,
		since anyone could say it) */
		if (discord_id_length)
		{
			char const *discord = strstr(line, "\tdiscord_id=");

			if (discord && !strncmp(discord + 12, kept_discord_id, discord_id_length) &&
				(discord[12 + discord_id_length] == '\t' || discord[12 + discord_id_length] == '\n' ||
					discord[12 + discord_id_length] == '\r' || discord[12 + discord_id_length] == 0))
			{
				banned = TRUE;
			}
		}
	}
	fclose(file);
	return banned;
}

/* (the host: network_server_manager.c, its ban command) a machine banned
by the host: its line in BANS_FILE, and every machine told (the Discord
user of the machine at the index, if it is one in the game; its address,
host byte order). The ban's end (network_distributed_ban_details: 0, for
ever) */
unsigned long network_distributed_ban(
	long machine_index,
	unsigned long address,
	char const *names)
{
	char text[32];
	char kept_names[64];
	char discord_id[DISCORD_ID_SIZE] = "";
	char discord_name[DISCORD_NAME_SIZE] = "";
	char discord[DISCORD_ID_SIZE + DISCORD_NAME_SIZE + 16] = "";
	char notice[MAXIMUM_NOTICE_LENGTH];
	unsigned long until = distributed_next_ban_until;

	distributed_address_text(address, text, sizeof(text));
	if (!distributed_next_ban_unrecorded)
	{
		distributed_write_player_record(BANS_FILE, text, machine_index, names,
			distributed_next_ban_reason[0] ? distributed_next_ban_reason : "banned by the host", until);
	}
	distributed_next_ban_reason[0] = 0;
	distributed_next_ban_until = 0;
	distributed_next_ban_unrecorded = FALSE;
	distributed_printable(kept_names, sizeof(kept_names), names);
	distributed_machine_discord(machine_index, discord_id, sizeof(discord_id), discord_name, sizeof(discord_name),
		FALSE);
	if (discord_id[0] || discord_name[0])
		snprintf(discord, sizeof(discord), " (Discord: %s, %s)", discord_name, discord_id);
	snprintf(notice, sizeof(notice), "%s%s banned by the host", kept_names, discord);
	/* (to every client in the game: in the lobby, the host's own) */
	if (game_in_progress())
		distributed_send_notice(notice);
	else
	{
		console_warning("%s", notice);
		error(_error_log, "host notice: %s", notice);
	}
	return until;
}

/* (the host: network_server_manager.c, its kick command) players kicked by
the host, which may join again: every machine told, nothing kept (no line
in BANS_FILE) */
void network_distributed_kick(
	char const *names)
{
	char kept_names[64];
	char notice[MAXIMUM_NOTICE_LENGTH];

	distributed_printable(kept_names, sizeof(kept_names), names);
	snprintf(notice, sizeof(notice), "%s kicked by the host", kept_names);
	/* (to every client in the game: in the lobby, the host's own) */
	if (game_in_progress())
		distributed_send_notice(notice);
	else
	{
		console_warning("%s", notice);
		error(_error_log, "host notice: %s", notice);
	}
}

/* (the host: Host Controls, network_host_controls.c) BANS_FILE's lines,
each as it is but for its end, at most maximum (a longer line cut); how many */
short network_distributed_ban_lines(
	char (*lines)[HOST_CONTROLS_BAN_LINE_SIZE],
	short maximum)
{
	FILE *file = fopen(BANS_FILE, "r");
	short count = 0;

	if (!file)
		return 0;
	while (count < maximum && fgets(lines[count], HOST_CONTROLS_BAN_LINE_SIZE, file))
	{
		size_t length = strlen(lines[count]);

		/* (the rest of a line too long for its place, passed over) */
		if (length && lines[count][length - 1] != '\n' && !feof(file))
		{
			int character;

			while ((character = fgetc(file)) != EOF && character != '\n')
				;
		}
		while (length && (lines[count][length - 1] == '\n' || lines[count][length - 1] == '\r'))
			lines[count][--length] = 0;
		if (length)
			count++;
	}
	fclose(file);
	return count;
}

/* ... the line that is `line` (as network_distributed_ban_lines gave it)
taken out of BANS_FILE, the others kept as they are (written anew, then put
in its place), and the server's keeping out of its address (the host's ban
of this game: network_server_manager.c) let go; FALSE if no line was */
boolean network_distributed_unban(
	char const *line)
{
	static char const new_file[] = BANS_FILE ".new";
	char read_line[HOST_CONTROLS_BAN_LINE_SIZE];
	char address[HOST_CONTROLS_BAN_ADDRESS_SIZE] = "";
	boolean found = FALSE;
	FILE *file = fopen(BANS_FILE, "r");
	FILE *rewritten;
	long index;

	if (!file || !line || !line[0])
	{
		if (file)
			fclose(file);
		return FALSE;
	}
	rewritten = fopen(new_file, "w");
	if (!rewritten)
	{
		fclose(file);
		error(_error_log, "could not write %s to take a ban out", new_file);
		return FALSE;
	}
	while (fgets(read_line, sizeof(read_line), file))
	{
		size_t length = strlen(read_line);
		size_t kept = length;

		while (kept && (read_line[kept - 1] == '\n' || read_line[kept - 1] == '\r'))
			kept--;
		/* (the one line, once) */
		if (!found && kept == strlen(line) && !strncmp(read_line, line, kept))
		{
			found = TRUE;
			continue;
		}
		fputs(read_line, rewritten);
		/* (a line longer than the buffer goes on as it is) */
		while (length && read_line[length - 1] != '\n' && fgets(read_line, sizeof(read_line), file))
		{
			fputs(read_line, rewritten);
			length = strlen(read_line);
		}
	}
	fclose(file);
	fclose(rewritten);
	if (!found)
	{
		remove(new_file);
		return FALSE;
	}
	if (remove(BANS_FILE) != 0 || rename(new_file, BANS_FILE) != 0)
	{
		error(_error_log, "could not put %s in the place of %s", new_file, BANS_FILE);
		return FALSE;
	}
	/* (its address no longer kept out of this server's games) */
	{
		char const *ip = strstr(line, "ip=");
		long length = 0;

		for (ip = ip ? ip + 3 : NULL; ip && *ip && *ip != '\t' && length < (long)sizeof(address) - 1; ip++)
			address[length++] = *ip;
		address[length] = 0;
	}
	for (index = 0; address[0] && index < network_game_server_port_kept_out_count(); index++)
	{
		unsigned long kept_out = network_game_server_port_kept_out_address(index);
		char text[32];

		if (!kept_out)
			continue;
		distributed_address_text(kept_out, text, sizeof(text));
		if (!strcmp(text, address))
			network_game_server_port_release_kept_out(index);
	}
	error(_error_log, "unbanned by the host: %s", address[0] ? address : "(no address)");
	return TRUE;
}

/* (the host) a client machine's tick, which one of its messages is
stamped with: its clock measured, each window, against the host's; one
whose game runs fast (distributed_client_clock) has its players'
predictions refused, and if it goes on, is dropped */
static void distributed_note_client_clock(
	long machine_index,
	long tick)
{
	struct distributed_client_clock *clock;
	unsigned long now = system_milliseconds();
	unsigned long elapsed;

	/* MCC clocks include only host-approved speed changes. Other maps use wall time. */
	now = mcc_game_speed_clock(now);
	if (machine_index < 0 || machine_index >= HALO_PORT_MAXIMUM_NETWORK_MACHINES)
		return;
	clock = &distributed_client_clocks[machine_index];
	if (distributed_handling_stream_message && tick - game_time_get() > CLIENT_CLOCK_AHEAD_TICKS)
		clock->ahead_on_stream = TRUE;
	if (clock->window_tick == NONE)
	{
		clock->latest_tick = tick;
		clock->window_tick = tick;
		clock->window_time = now;
		return;
	}
	if (tick > clock->latest_tick)
		clock->latest_tick = tick;
	elapsed = now - clock->window_time;
	if (elapsed < CLIENT_CLOCK_WINDOW_MILLISECONDS)
		return;
	{
		real rate = (real)(clock->latest_tick - clock->window_tick) /
			((real)elapsed * (real)TICKS_PER_SECOND / 1000.0f);
		long ahead = clock->latest_tick - game_time_get();

		clock->fast = rate > CLIENT_CLOCK_FAST_RATE && ahead > CLIENT_CLOCK_AHEAD_TICKS;
		if (!clock->fast)
		{
			clock->fast_windows = 0;
			clock->ahead_on_stream = FALSE;
			clock->logged_unverified = FALSE;
		}
		else if (++clock->fast_windows == 1)
		{
			error(_error_log, "machine #%ld's game runs %.2f times as fast as this host's (%ld ticks ahead): "
				"its players' predictions refused", machine_index, rate, ahead);
		}
		else if (clock->fast_windows >= CLIENT_CLOCK_FAST_WINDOWS && clock->ahead_on_stream)
		{
			error(_error_log, "machine #%ld's game ran %.2f times as fast as this host's for %d seconds "
				"(%ld ticks ahead): dropped", machine_index, rate,
				CLIENT_CLOCK_FAST_WINDOWS * CLIENT_CLOCK_WINDOW_MILLISECONDS / 1000, ahead);
			{
				char names[64];
				char discord_id[DISCORD_ID_SIZE];
				char discord_name[DISCORD_NAME_SIZE];
				char discord[DISCORD_ID_SIZE + DISCORD_NAME_SIZE + 16] = "";
				char reason[96];
				char text[MAXIMUM_NOTICE_LENGTH];

				distributed_machine_player_names(machine_index, names, sizeof(names));
				distributed_machine_discord(machine_index, discord_id, sizeof(discord_id), discord_name,
					sizeof(discord_name), TRUE);
				if (discord_id[0] || discord_name[0])
					snprintf(discord, sizeof(discord), " (Discord: %s, %s)", discord_name, discord_id);
				snprintf(reason, sizeof(reason), "speed hack (game ran %.2f times as fast)", rate);
				snprintf(text, sizeof(text), "%s%s kicked by the host: their game ran %.2f times as fast (a speed hack)",
					names, discord, rate);
				distributed_send_notice(text);
				distributed_log_cheater(machine_index, names, reason);
				server_event_speed_hack(machine_index, names, rate, ahead, "kicked");
			}
			network_game_server_kick_machine(machine_index, TRUE);
			clock->fast_windows = 0;
			clock->ahead_on_stream = FALSE;
		}
		/* dropped, banned and kept out only when its stream said so too; on
		its datagrams' word alone (which another machine could have sent as
		from its address, to have it dropped and logged as a cheater) it
		stays, its players' predictions refused while they say so, and is
		logged once, unverified (dropped as above if its stream says so later) */
		else if (clock->fast_windows >= CLIENT_CLOCK_FAST_WINDOWS)
		{
			clock->fast_windows = CLIENT_CLOCK_FAST_WINDOWS;
			if (!clock->logged_unverified)
			{
				char names[64];
				char reason[96];
				char address[32];

				error(_error_log, "machine #%ld's datagrams said its game ran %.2f times as fast as this host's "
					"for %d seconds (%ld ticks ahead), its stream not: not dropped (unverified)", machine_index, rate,
					CLIENT_CLOCK_FAST_WINDOWS * CLIENT_CLOCK_WINDOW_MILLISECONDS / 1000, ahead);
				distributed_machine_player_names(machine_index, names, sizeof(names));
				snprintf(reason, sizeof(reason), "unverified speed hack (its datagrams only, not dropped: "
					"game ran %.2f times as fast)", rate);
				distributed_machine_address_text(machine_index, address, sizeof(address));
				distributed_write_player_record(CHEATERS_FILE, address, machine_index, names, reason, 0);
				server_event_speed_hack(machine_index, names, rate, ahead, "unverified");
				clock->logged_unverified = TRUE;
			}
		}
	}
	clock->window_tick = clock->latest_tick;
	clock->window_time = now;
}

/* whether a client machine's game runs fast (distributed_note_client_clock):
its players' predictions not taken */
boolean distributed_machine_clock_fast(
	long machine_index)
{
	return machine_index >= 0 && machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES &&
		distributed_client_clocks[machine_index].fast;
}

/* whether the messages handled now came in a batch (the unreliable ones;
one sent reliably comes on its own): a killing blow sent again reliably is
not overtaken by the newer damage sent with the ticks since
(distributed_message_stale) */
static boolean distributed_handling_batch;

/* Only the host's ordered boundary can change worlds. A new datagram may
overtake it, and an old reliable kill may trail newer state in its old
world: neither is authority to adopt a different epoch. */
static boolean distributed_message_epoch_valid(
	long machine_index,
	struct distributed_message_header const *header,
	word size)
{
	if (header->type == _distributed_message_checkpoint)
	{
		if (machine_index != NONE || game_connection() != _game_connection_network_client ||
			network_connection_last_read_was_unreliable() || distributed_handling_batch ||
			size != sizeof(*header) || header->count != 0 || header->checkpoint_epoch == 0)
			return FALSE;
		if (distributed_checkpoint_epoch != 0 &&
			(long)(header->checkpoint_epoch - distributed_checkpoint_epoch) <= 0)
			return FALSE;
		distributed_checkpoint_epoch = header->checkpoint_epoch;
		distributed_checkpoint_synchronized = FALSE;
		distributed_restore_checkpoint();
		/* Initial ready can precede the boundary. Its identity/build may
		have gone with epoch zero and been refused by the host. */
		distributed_identity_sent = FALSE;
		distributed_build_sent = FALSE;
		return FALSE;
	}
	/* A late joiner does not yet know the epoch. Readiness may request the
	current boundary/snapshot, within the existing host resend rate limit;
	it cannot change the epoch or authorize predictions and hit reports. */
	if (header->type == _distributed_message_client_ready)
		return game_connection() == _game_connection_network_server &&
			machine_index >= 0 && machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES &&
			distributed_handling_stream_message && !distributed_handling_batch &&
			size == sizeof(*header) && header->count <= 1;
	if (distributed_checkpoint_epoch == 0 || header->checkpoint_epoch != distributed_checkpoint_epoch)
		return FALSE;
	if (game_connection() == _game_connection_network_client)
	{
		if (machine_index != NONE)
			return FALSE;
		if (header->type == _distributed_message_object_changes &&
			(network_connection_last_read_was_unreliable() || distributed_handling_batch))
			return FALSE;
		if (header->type == _distributed_message_objects_synchronized)
		{
			if (network_connection_last_read_was_unreliable() || distributed_handling_batch ||
				size != sizeof(*header) || header->count != 0)
				return FALSE;
			if (!distributed_checkpoint_synchronized)
			{
				/* The client still simulates during transfer. Retire hits,
				projectiles and delayed effects produced by those provisional
				replicas before gameplay resumes. Keep the ordered snapshot's
				receive times: older same-epoch datagrams must remain stale. */
				network_objects_discard_client_effects();
				network_damage_new_game();
				distributed_reset_checkpoint_state(FALSE);
				/* These producers remember a send before the common sender
				can suppress it during an incomplete snapshot. */
				distributed_identity_sent = FALSE;
				distributed_build_sent = FALSE;
			}
			distributed_checkpoint_synchronized = TRUE;
		}
		/* A current-world kill may overtake the live description in the
		initial snapshot. Apply gameplay only after its ordered end marker;
		otherwise that description could resurrect the newly killed copy. */
		if (!distributed_checkpoint_synchronized)
			return header->type == _distributed_message_object_changes ||
				(header->type == _distributed_message_inventories &&
					!network_connection_last_read_was_unreliable() && !distributed_handling_batch) ||
				/* (none of the world's objects in them: the host's word on
				this machine's clock, and its team moves) */
				header->type == _distributed_message_clock_phase || header->type == _distributed_message_host_team;
	}
	return TRUE;
}

/* OpenH1's own kinds of the game world handled in their own files (they
read their messages whole), which pass the world gate as the rest do */
static boolean distributed_world_side_kind(
	byte type)
{
	switch (type)
	{
	case _distributed_message_player_substeps:
	case _distributed_message_relayed_substeps:
	case _distributed_message_player_live_controls:
	case _distributed_message_forwarded_live_controls:
	case _distributed_message_player_live_controls_packed:
	case _distributed_message_player_substeps_packed:
	case _distributed_message_opence_players:
	case _distributed_message_host_team:
	case _distributed_message_host_teleport:
	case _distributed_message_vehicle_hijack:
	case _distributed_message_campaign_score:
	case _distributed_message_clock_phase:
	case _distributed_message_marker_up:
	case _distributed_message_marker_down:
		return TRUE;
	}
	return FALSE;
}

/* The one gate every message of the game world passes before it is
handled (the settings', the lobby's, chat's and the connection's own
kinds, handled before it, are of no world): FALSE, dropped. In order:
- the world (epoch) it is of: distributed_message_epoch_valid;
- its tick near its sender's clock as this machine has it, a datagram's
  (distributed_message_time_bounded: the stream sets the clock, a
  datagram never does);
- not older than what was had of the same things: the kinds whose messages
  tell the whole of what they are of, by the kind, of datagrams alone
  (distributed_message_stale); the host's kinds that tell of some things
  only, by each thing, the stream's too (distributed_keyed_fresh: entries
  and the header's count left with the fresh ones);
- (the host) the client's clock measured by it, and a client whose game
  runs fast not driving its players.
The ticks a message's entries state (inputs', sub-steps') are bounded by
the same clock where they are taken (distributed_sender_clock,
player_queues_new.c's distributed_tick_plausible) */
static boolean distributed_world_gate(
	long machine_index,
	struct distributed_message_header *header,
	word size,
	boolean from_stream,
	void const **entries,
	word entry_size)
{
	short kind;

	if (!distributed_message_epoch_valid(machine_index, header, size))
		return FALSE;
	/* Readiness can name an earlier world; it requests the current boundary
	but supplies no clock or simulation evidence for that world. */
	if (header->type != _distributed_message_client_ready &&
		!distributed_message_time_bounded(machine_index, header->game_time, from_stream))
	{
		return FALSE;
	}
	/* (a client: the host's latest tick, which its input messages tell it
	back; and when it came, the latency meter's. Not a forwarded input's,
	sent between the host's ticks, nor OpenH1's own kinds': the round trips
	are timed by when each tick's own messages went) */
	if (machine_index == NONE && header->type != _distributed_message_forwarded_inputs &&
		header->type != _distributed_message_substep_states && !distributed_world_side_kind(header->type) &&
		(distributed_host_time == NONE || header->game_time > distributed_host_time))
	{
		distributed_host_time = header->game_time;
		distributed_host_time_received = system_milliseconds();
	}
	if (distributed_message_stale(machine_index, header, from_stream))
		return FALSE;
	kind = machine_index == NONE ? distributed_keyed_kind(header->type) : NONE;
	if (kind != NONE && header->count > 0 && entry_size > 0)
	{
		/* (the fresh entries, in a copy, aligned as a message's: the message
		is the network's) */
		static union
		{
			long alignment;
			byte bytes[MAXIMUM_MESSAGE_SIZE];
		} fresh;

		if ((long)header->count * entry_size > (long)sizeof(fresh.bytes))
			return FALSE;
		csmemcpy(fresh.bytes, *entries, (long)header->count * entry_size);
		header->count = (byte)distributed_keyed_fresh(kind, header->game_time, fresh.bytes, header->count,
			entry_size);
		if (!header->count)
			return FALSE;
		*entries = fresh.bytes;
	}
	/* (the host: a client's clock, by its messages' ticks; and its players'
	predictions and sub-steps not taken while its game runs fast) */
	if (machine_index != NONE && header->type != _distributed_message_client_ready)
	{
		distributed_note_client_clock(machine_index, header->game_time);
		if ((header->type == _distributed_message_player_prediction ||
				header->type == _distributed_message_player_prediction_held ||
				header->type == _distributed_message_vehicle_prediction ||
				header->type == _distributed_message_player_substeps ||
				header->type == _distributed_message_player_live_controls ||
				header->type == _distributed_message_player_substeps_packed ||
				header->type == _distributed_message_player_live_controls_packed) &&
			distributed_machine_clock_fast(machine_index))
		{
			return FALSE;
		}
	}
	return TRUE;
}

/* a compact batch's messages (distributed_batch_append), each as if it came
alone with the whole header: the batch's world as this machine's where its
low byte is the same (else one this machine is not in, which no message of
a datagram changes: distributed_message_epoch_valid), its tick the one of
the sender's clock as this machine has it (distributed_sender_clock) that
has the low 16 bits sent, within 32767 ticks of it (a datagram's tick is
taken only within DISTRIBUTED_TIME_WINDOW_TICKS of the clock) */
void network_distributed_handle_message(long machine_index, word const *message, word size);

static void distributed_compact_batch_handle(
	long machine_index,
	word const *message,
	word size)
{
	byte const *data = (byte const *)message;
	long clock = distributed_sender_clock(machine_index);
	word low_time = (word)(data[sizeof(message_header) + 2] | data[sizeof(message_header) + 3] << 8);
	long game_time = clock + (short)(word)(low_time - (word)clock);
	unsigned long epoch = (distributed_checkpoint_epoch & ~0xFFUL) | data[sizeof(message_header) + 1];
	word offset = COMPACT_BATCH_HEADER_SIZE;

	while (offset < size)
	{
		union
		{
			struct distributed_message_header header;
			word words[(sizeof(struct distributed_message_header) + DATAGRAM_MAXIMUM_SIZE + 1) / sizeof(word)];
		} buffer;
		word value = data[offset++];
		word length;

		if (value & 0x80)
		{
			if (offset >= size)
				break;
			value = (word)((value & 0x7F) | data[offset++] << 7);
		}
		length = (word)(value >> 1);
		if (size - offset < 2 || length > size - offset - 2 ||
			sizeof(buffer.header) + length > sizeof(buffer))
		{
			break;
		}
		csmemcpy(&buffer.header.header, message, sizeof(message_header));
		buffer.header.type = data[offset];
		buffer.header.count = data[offset + 1];
		buffer.header.game_time = game_time + (value & 1);
		buffer.header.checkpoint_epoch = epoch;
		csmemcpy((byte *)&buffer + sizeof(buffer.header), data + offset + 2, length);
		offset += (word)(2 + length);
		/* (no batch in a batch) */
		if (buffer.header.type != _distributed_message_batch && buffer.header.type != _distributed_message_compact_batch)
		{
			distributed_handling_batch = TRUE;
			network_distributed_handle_message(machine_index, buffer.words,
				(word)(sizeof(buffer.header) + length));
			distributed_handling_batch = FALSE;
		}
	}
}

/* a message of the distributed kind; machine_index is the sender's on the
host, NONE on a client */
void network_distributed_handle_message(
	long machine_index,
	word const *message,
	word size)
{
	struct distributed_message_header header;
	void const *entries = (byte const *)message + sizeof(header);
	short index;
	word entry_size;
	boolean world_side;
	boolean from_stream;

	/* (voice chat's, in the lobby too: network_voice.c) */
	if (network_aim_assist_handles_message(message, size))
	{
		network_aim_assist_handle_message(machine_index, message, size);
		return;
	}
	if (network_riding_map_handles_message(message, size))
	{
		network_riding_map_handle_message(machine_index, message, size);
		return;
	}
	if (network_shield_effects_handles_message(message, size))
	{
		network_shield_effects_handle_message(machine_index, message, size);
		return;
	}
	if (network_time_of_day_handles_message(message, size))
	{
		network_time_of_day_handle_message(machine_index, message, size);
		return;
	}
	/* (a client that joined as OpenCE does hears none of OpenH1's own: the
	network test counts any, network_standard.c) */
	if (machine_index == NONE && size >= sizeof(header))
	{
		csmemcpy(&header, message, sizeof(header));
		network_standard_message_heard(header.type);
	}
	if (network_voice_handles_message(message, size))
	{
		network_voice_handle_message(machine_index, message, size);
		return;
	}
	/* (the lobby's text chat, apart from a game's, over the stream alone:
	network_chat.c) */
	if (network_chat_handles_lobby_message(message, size))
	{
		network_chat_handle_lobby_message(machine_index, message, size, machine_index != NONE ?
			distributed_handling_stream_message : !network_connection_last_read_was_unreliable());
		return;
	}
	if (mcc_load_network_handles_message(message, size))
	{
		mcc_load_network_handle_message(machine_index, message, size, machine_index != NONE ?
			distributed_handling_stream_message : !network_connection_last_read_was_unreliable());
		return;
	}
	/* MCC validation has its own bounded hold, independent of file sharing. */
	if (mcc_admission_handles_message(message, size))
	{
		mcc_admission_handle_message(machine_index, message, size, machine_index != NONE ?
			distributed_handling_stream_message : !network_connection_last_read_was_unreliable());
		return;
	}
	/* (MCC package sharing's, the same way: mcc_share.c) */
	if (mcc_share_game_handles_message(message, size))
	{
		mcc_share_game_handle_message(machine_index, message, size, machine_index != NONE ?
			distributed_handling_stream_message : !network_connection_last_read_was_unreliable());
		return;
	}
	/* (map sharing's, in the lobby too, over the host's connection alone:
	map_share.c) */
	if (map_share_handles_message(message, size))
	{
		map_share_handle_message(machine_index, message, size, machine_index != NONE ?
			distributed_handling_stream_message : !network_connection_last_read_was_unreliable());
		return;
	}
	/* (parties made in the game, in the lobby too: network_party.c) */
	if (network_party_handles_message(message, size))
	{
		network_party_handle_message(machine_index, message, size, machine_index != NONE ?
			distributed_handling_stream_message : !network_connection_last_read_was_unreliable());
		return;
	}
	/* (the host's rules of the game under way: network_host_rules.c) */
	if (network_host_rules_handles_message(message, size))
	{
		network_host_rules_handle_message(machine_index, message, size, machine_index != NONE ?
			distributed_handling_stream_message : !network_connection_last_read_was_unreliable());
		return;
	}
	/* (a dedicated server's admins', in the lobby too, over the host's
	connection alone: network_admin.c) */
	if (network_admin_handles_message(message, size))
	{
		network_admin_handle_message(machine_index, message, size, machine_index != NONE ?
			distributed_handling_stream_message : !network_connection_last_read_was_unreliable());
		return;
	}
	/* (a dedicated server's map vote's, in the lobby too, over the host's
	connection alone: network_map_vote.c) */
	if (network_map_vote_handles_message(message, size))
	{
		network_map_vote_handle_message(machine_index, message, size, machine_index != NONE ?
			distributed_handling_stream_message : !network_connection_last_read_was_unreliable());
		return;
	}
	/* (a compact batch's messages each as if it came alone, of no game
	between games: shorter than a message header may be) */
	if (size >= COMPACT_BATCH_HEADER_SIZE &&
		((byte const *)message)[sizeof(message_header)] == _distributed_message_compact_batch)
	{
		if (game_in_progress())
			distributed_compact_batch_handle(machine_index, message, size);
		return;
	}
	/* (none between games: loading, or in the menus) */
	if (size < sizeof(header) || !game_in_progress())
		return;
	csmemcpy(&header, message, sizeof(header));
	/* MCC messages never execute in an ordinary OpenCE session, even in a batch.
	(MCC's own ids alone, 97 to 106: the riding map's, 107, is handled before
	this, and OpenH1's own, from FIRST_OPENH1_DISTRIBUTED_MESSAGE, are not MCC's) */
	if (header.type >= _distributed_message_mcc_grenades && header.type <= _distributed_message_mcc_load_progress &&
		!mcc_cache_tags_loaded())
	{
		return;
	}
	/* a tick's messages in one: each as if it came alone */
	if (header.type == _distributed_message_batch)
	{
		word offset = sizeof(header);

		while (offset + sizeof(word) <= size)
		{
			word buffer[(sizeof(message_header) + DATAGRAM_MAXIMUM_SIZE + 1) / sizeof(word)];
			word length;

			csmemcpy(&length, (byte const *)message + offset, sizeof(word));
			offset += sizeof(word);
			if (length > size - offset || length < sizeof(header) - sizeof(message_header) ||
				sizeof(message_header) + length > sizeof(buffer))
			{
				break;
			}
			csmemcpy(buffer, message, sizeof(message_header));
			csmemcpy((byte *)buffer + sizeof(message_header), (byte const *)message + offset, length);
			offset += length;
			/* (no batch in a batch) */
			if (((struct distributed_message_header const *)buffer)->type != _distributed_message_batch &&
				((struct distributed_message_header const *)buffer)->type != _distributed_message_compact_batch)
			{
				distributed_handling_batch = TRUE;
				network_distributed_handle_message(machine_index, buffer, (word)(sizeof(message_header) + length));
				distributed_handling_batch = FALSE;
			}
		}
		return;
	}
	/* (an OpenH1 host's relayed actions packed: taken as the message of them
	they make) */
	if (header.type == _distributed_message_relayed_actions_packed)
	{
		static union
		{
			long alignment;
			byte bytes[sizeof(struct distributed_message_header) + sizeof(long) +
				255 * DISTRIBUTED_RELAYED_ACTION_MAXIMUM_SIZE];
		} unpacked;
		word unpacked_size = distributed_relayed_actions_unpack(message, size, unpacked.bytes,
			(word)sizeof(unpacked.bytes));

		if (unpacked_size)
			network_distributed_handle_message(machine_index, (word const *)unpacked.bytes, unpacked_size);
		return;
	}
	/* (an OpenH1 host's tick states' entries joined: taken as the message of
	them they make) */
	if (header.type == _distributed_message_unit_state_differences_joined)
	{
		static union
		{
			long alignment;
			byte bytes[sizeof(struct distributed_message_header) + 255 * (1 + DISTRIBUTED_UNIT_STATE_MAXIMUM_SIZE)];
		} unjoined;
		word unjoined_size = distributed_unit_differences_unjoin(message, size, unjoined.bytes,
			(word)sizeof(unjoined.bytes));

		if (unjoined_size)
			network_distributed_handle_message(machine_index, (word const *)unjoined.bytes, unjoined_size);
		return;
	}
	/* (an OpenH1 host's objects' states in bits: taken as the whole message
	they make) */
	if (header.type == _distributed_message_object_states_packed)
	{
		static union
		{
			long alignment;
			byte bytes[sizeof(struct distributed_message_header) + 255 * NETWORK_OBJECT_STATE_SIZE];
		} unpacked;
		word unpacked_size = network_objects_unpack_states(message, size, unpacked.bytes, sizeof(unpacked.bytes));

		if (unpacked_size)
			network_distributed_handle_message(machine_index, (word const *)unpacked.bytes, unpacked_size);
		return;
	}
	world_side = distributed_world_side_kind(header.type);
	from_stream = machine_index != NONE ? distributed_handling_stream_message :
		!network_connection_last_read_was_unreliable();
	/* (entries of a size of their own: their least here, and each read no
	further than the message's end; OpenH1's own kinds' read by their
	handlers, whole) */
	switch (world_side ? 0 : header.type)
	{
	case _distributed_message_player_prediction:
	case _distributed_message_unit_states: entry_size = DISTRIBUTED_UNIT_STATE_MINIMUM_SIZE; break;
	/* (a packed difference is shorter than a whole state: a message of them
	is not cut off by the whole state's least, UNIT_DIFFERENCE_MINIMUM_SIZE) */
	case _distributed_message_unit_state_differences: entry_size = UNIT_DIFFERENCE_MINIMUM_SIZE; break;
	case _distributed_message_substep_states: entry_size = 1 + DISTRIBUTED_UNIT_STATE_MINIMUM_SIZE; break;
	case _distributed_message_substep_state_requests: entry_size = sizeof(struct distributed_substep_request); break;
	case _distributed_message_player_statistics: entry_size = sizeof(struct distributed_player_statistics); break;
	case _distributed_message_pings: entry_size = sizeof(struct distributed_player_ping); break;
	case _distributed_message_mcc_grenades: entry_size = mcc_network_inventory_entry_size(); break;
	case _distributed_message_mcc_campaign: entry_size = mcc_network_campaign_entry_size(); break;
	case _distributed_message_mcc_game_speed:
		/* A clock command is host-only and ordered, never accepted from datagrams. */
		if (machine_index != NONE || network_connection_last_read_was_unreliable() ||
			header.count != 1 || size != sizeof(header) + sizeof(real)) return;
		entry_size = sizeof(real);
		break;
	case _distributed_message_mcc_object_names: entry_size = mcc_object_names_entry_size(); break;
	case _distributed_message_actor_states: entry_size = network_actors_entry_size(); break;
	case _distributed_message_actor_states_compact: entry_size = network_actors_compact_minimum_size(); break;
	case _distributed_message_structure_bsp: entry_size = sizeof(struct distributed_structure_bsp); break;
	case _distributed_message_coop_presentation: entry_size = network_coop_presentation_entry_size(); break;
	case _distributed_message_coop_events: entry_size = network_coop_event_entry_size(); break;
	case _distributed_message_coop_skip_vote: entry_size = network_coop_skip_vote_entry_size(); break;
	case _distributed_message_coop_device_groups: entry_size = network_coop_device_group_entry_size(); break;
	case _distributed_message_coop_object_names: entry_size = network_coop_object_names_entry_size(); break;
	case _distributed_message_coop_object_transforms: entry_size = network_coop_object_transform_entry_size(); break;
	case _distributed_message_actor_damage: entry_size = network_actors_damage_entry_size(); break;
	case _distributed_message_coop_object_looks: entry_size = network_coop_object_look_entry_size(); break;
	case _distributed_message_damage_animations: entry_size = network_objects_damage_animation_entry_size(); break;
	case _distributed_message_coop_screen_effect: entry_size = network_coop_screen_effect_entry_size(); break;
	case _distributed_message_coop_device_states: entry_size = network_coop_device_state_entry_size(); break;
	case _distributed_message_pickups: entry_size = sizeof(struct distributed_pickup); break;
	case _distributed_message_votekick: entry_size = network_votekick_request_entry_size(); break;
	case _distributed_message_votekick_status: entry_size = network_votekick_status_entry_size(); break;
	case _distributed_message_chat_up:
	case _distributed_message_chat_down: entry_size = network_chat_line_entry_size(); break;
	case _distributed_message_chat_config: entry_size = network_chat_config_entry_size(); break;
	case _distributed_message_player_inputs: entry_size = sizeof(struct distributed_player_input); break;
	case _distributed_message_player_inputs_held:
	case _distributed_message_player_prediction_held: entry_size = sizeof(struct distributed_player_held); break;
	case _distributed_message_relayed_actions: entry_size = DISTRIBUTED_RELAYED_ACTION_MINIMUM_SIZE; break;
	case _distributed_message_forwarded_inputs: entry_size = DISTRIBUTED_FORWARDED_INPUT_MINIMUM_SIZE; break;
	case _distributed_message_game_state:
	case _distributed_message_checkpoint:
	case _distributed_message_objects_synchronized:
	case _distributed_message_notice:
	case _distributed_message_client_ready: entry_size = 0; break;
	case _distributed_message_client_identity: entry_size = sizeof(struct distributed_client_identity); break;
	case _distributed_message_client_build: entry_size = sizeof(struct distributed_client_build); break;
	case _distributed_message_damage_events:
	case _distributed_message_hit_reports:
	case _distributed_message_fire_origins: entry_size = network_damage_entry_size(header.type); break;
	default: entry_size = network_objects_entry_size(header.type); break;
	}
	if (header.type == 0 || header.type >= NUMBER_OF_DISTRIBUTED_MESSAGES ||
		(!world_side && size < sizeof(header) + header.count * entry_size))
	{
		return;
	}
	/* (the kinds whose handlers read one entry: not without it) */
	switch (header.type)
	{
	case _distributed_message_structure_bsp:
	case _distributed_message_coop_presentation:
	case _distributed_message_coop_object_names:
	case _distributed_message_coop_skip_vote:
	case _distributed_message_votekick:
	case _distributed_message_votekick_status:
	case _distributed_message_chat_up:
	case _distributed_message_chat_down:
	case _distributed_message_chat_config:
		if (header.count < 1)
			return;
		break;
	default:
		break;
	}
	if (!world_side)
		distributed_statistics.received++;

	/* (the kinds a client sends only over its stream: in a datagram, which
	anyone can send as from it, they are not its) */
	if ((header.type == _distributed_message_client_ready ||
			header.type == _distributed_message_client_identity ||
			header.type == _distributed_message_client_build ||
			header.type == _distributed_message_hit_reports) &&
		!distributed_handling_stream_message)
	{
		return;
	}
	/* (each kind from the host, or from a client) */
	switch (header.type)
	{
	case _distributed_message_player_prediction:
	case _distributed_message_client_ready:
	case _distributed_message_client_identity:
	case _distributed_message_client_build:
	case _distributed_message_hit_reports:
	case _distributed_message_vehicle_prediction:
	case _distributed_message_player_inputs:
	case _distributed_message_player_inputs_held:
	case _distributed_message_player_prediction_held:
	case _distributed_message_coop_skip_vote:
	case _distributed_message_votekick:
	case _distributed_message_chat_up:
	case _distributed_message_fire_origins:
	case _distributed_message_player_substeps:
	case _distributed_message_player_live_controls:
	case _distributed_message_player_substeps_packed:
	case _distributed_message_player_live_controls_packed:
	case _distributed_message_marker_up:
	case _distributed_message_substep_state_requests:
		if (machine_index == NONE || game_connection() != _game_connection_network_server)
			return;
		/* (heard from: the latency meter's connection problem) */
		if (machine_index >= 0 && machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES)
			distributed_round_trips[machine_index].heard = system_milliseconds();
		break;
	default:
		if (game_connection() != _game_connection_network_client)
			return;
		break;
	}
	if (!distributed_world_gate(machine_index, &header, size, from_stream, &entries, entry_size))
		return;

	switch (header.type)
	{
	/* (OpenH1's own, read whole: network_substeps.c, network_standard.c,
	network_host_controls.c, network_hijack.c, network_clock.c,
	network_markers.c, network_campaign_score.c) */
	case _distributed_message_player_substeps:
	case _distributed_message_relayed_substeps:
	case _distributed_message_player_live_controls:
	case _distributed_message_forwarded_live_controls:
	case _distributed_message_player_live_controls_packed:
	case _distributed_message_player_substeps_packed:
		network_substeps_handle_message(machine_index, message, size);
		break;
	case _distributed_message_opence_players:
		network_standard_handle_message(machine_index, message, size);
		break;
	case _distributed_message_host_team:
	case _distributed_message_host_teleport:
		network_host_controls_handle_message(machine_index, message, size, from_stream);
		break;
	case _distributed_message_vehicle_hijack:
		network_hijack_handle_message(machine_index, message, size, from_stream);
		break;
	case _distributed_message_campaign_score:
		network_campaign_score_handle_message(machine_index, message, size, from_stream);
		break;
	case _distributed_message_clock_phase:
		network_clock_handle_message(machine_index, message, size, from_stream);
		break;
	case _distributed_message_marker_up:
	case _distributed_message_marker_down:
		network_markers_handle_message(machine_index, message, size, from_stream);
		break;
	case _distributed_message_player_prediction:
		distributed_handle_predictions(machine_index, header.game_time, (byte const *)entries,
			(byte const *)message + size, header.count);
		break;
	case _distributed_message_unit_states:
		distributed_handle_unit_states(header.game_time, (byte const *)entries, (byte const *)message + size,
			header.count);
		break;
	case _distributed_message_unit_state_differences:
		distributed_handle_unit_state_differences(header.game_time, (byte const *)entries,
			(byte const *)message + size, header.count);
		break;
	case _distributed_message_substep_states:
		distributed_handle_substep_states(header.game_time, (byte const *)entries, (byte const *)message + size,
			header.count);
		break;
	case _distributed_message_substep_state_requests:
		distributed_handle_substep_requests(machine_index, (struct distributed_substep_request const *)entries,
			header.count);
		break;
	case _distributed_message_actor_states:
		network_actors_handle_states(entries, header.count);
		break;
	case _distributed_message_actor_states_compact:
		network_actors_handle_compact_states(entries, (byte const *)message + size, header.count);
		break;
	case _distributed_message_structure_bsp:
		distributed_handle_structure_bsp((struct distributed_structure_bsp const *)entries);
		break;
	case _distributed_message_coop_presentation:
		network_coop_handle_presentation(entries, header.game_time);
		break;
	case _distributed_message_coop_events:
		network_coop_handle_events(entries, header.count, header.game_time);
		break;
	case _distributed_message_coop_skip_vote:
		network_coop_handle_skip_vote(machine_index, entries);
		break;
	case _distributed_message_votekick:
		network_votekick_handle_request(machine_index, entries, distributed_handling_stream_message);
		break;
	case _distributed_message_votekick_status:
		network_votekick_handle_status(entries);
		break;
	case _distributed_message_chat_up:
		network_chat_handle_up(machine_index, entries, distributed_handling_stream_message);
		break;
	/* (the host's, over its connection's stream alone: a datagram from its
	address could be anyone's) */
	case _distributed_message_chat_down:
		network_chat_handle_down(entries, !network_connection_last_read_was_unreliable());
		break;
	case _distributed_message_chat_config:
		network_chat_handle_config(entries, !network_connection_last_read_was_unreliable());
		break;
	case _distributed_message_coop_device_groups:
		network_coop_handle_device_groups(entries, header.count);
		break;
	case _distributed_message_coop_object_names:
		network_coop_handle_object_names(entries);
		break;
	case _distributed_message_coop_object_transforms:
		network_coop_handle_object_transforms(entries, header.count);
		break;
	case _distributed_message_actor_damage:
		network_actors_handle_damage(entries, header.count);
		break;
	case _distributed_message_coop_object_looks:
		network_coop_handle_object_looks(entries, header.count);
		break;
	case _distributed_message_damage_animations:
		network_objects_handle_damage_animations(entries, header.count);
		break;
	case _distributed_message_coop_screen_effect:
		network_coop_handle_screen_effect(entries, header.count);
		break;
	case _distributed_message_coop_device_states:
		network_coop_handle_device_states(entries, header.count);
		break;
	case _distributed_message_player_statistics:
	{
		/* the host's count of kills, deaths, ... */
		struct distributed_player_statistics const *players = (struct distributed_player_statistics const *)entries;

		for (index = 0; index < header.count; index++)
		{
			struct player_datum *player = distributed_player(players[index].player_index);

			if (player)
				player->statistics = players[index].statistics;
		}
		break;
	}
	case _distributed_message_pings:
	{
		/* the host's measure of each player's ping */
		struct distributed_player_ping ping;

		for (index = 0; index < header.count; index++)
		{
			csmemcpy(&ping, (byte const *)entries + index * sizeof(ping), sizeof(ping));
			if (ping.player_index < MAXIMUM_TRACKED_PLAYERS)
				distributed_player_pings[ping.player_index] = ping.milliseconds;
		}
		break;
	}
	case _distributed_message_inventories:
		network_objects_handle_inventories(entries, header.count);
		break;
	case _distributed_message_mcc_grenades:
		mcc_network_handle_inventories(entries, header.count);
		break;
	case _distributed_message_mcc_campaign:
		mcc_network_handle_campaign(entries, header.count);
		break;
	case _distributed_message_mcc_game_speed:
		mcc_game_speed_receive(entries, header.count);
		break;
	case _distributed_message_mcc_object_names:
		mcc_object_names_receive(entries, header.count, header.game_time);
		break;
	case _distributed_message_object_changes:
		network_objects_handle_changes(entries, header.count);
		break;
	case _distributed_message_object_states:
		network_objects_handle_states(entries, header.count, header.game_time);
		break;
	case _distributed_message_game_state:
		distributed_handle_game_state((byte const *)entries, size - sizeof(header), header.count, from_stream);
		break;
	case _distributed_message_objects_synchronized:
		network_objects_handle_synchronized();
		break;
	case _distributed_message_client_identity:
		/* (a client's Discord user, as it tells it: kept only of what is
		allowed, whatever it sent; a machine whose pass checked is its
		verified account's, and what it tells is not taken: network_link.c) */
		if (header.count >= 1 && machine_index >= 0 && machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES &&
			!network_link_machine_verified(machine_index, NULL, 0, NULL, 0))
		{
			struct distributed_client_identity identity;

			csmemcpy(&identity, entries, sizeof(identity));
			identity.discord_id[sizeof(identity.discord_id) - 1] = 0;
			identity.discord_name[sizeof(identity.discord_name) - 1] = 0;
			p2p_discord_sanitize(distributed_client_identities[machine_index].discord_id,
				sizeof(distributed_client_identities[machine_index].discord_id), identity.discord_id, 0);
			p2p_discord_sanitize(distributed_client_identities[machine_index].discord_name,
				sizeof(distributed_client_identities[machine_index].discord_name), identity.discord_name, 1);
		}
		break;
	case _distributed_message_client_build:
		/* (a client's build, as it tells it: its text kept printable, and
		said once in the log) */
		if (header.count >= 1 && machine_index >= 0 && machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES)
		{
			struct distributed_client_build told;
			struct distributed_client_build *kept = &distributed_client_builds[machine_index];
			char names[64];
			char mods[DISTRIBUTED_CLIENT_BUILD_MODS_SIZE];
			long index;

			csmemcpy(&told, entries, sizeof(told));
			told.number[sizeof(told.number) - 1] = 0;
			told.flavor[sizeof(told.flavor) - 1] = 0;
			told.repository[sizeof(told.repository) - 1] = 0;
			told.version[sizeof(told.version) - 1] = 0;
			told.mods[sizeof(told.mods) - 1] = 0;
			distributed_build_text(kept->number, sizeof(kept->number), told.number, FALSE);
			distributed_build_text(kept->flavor, sizeof(kept->flavor), told.flavor, FALSE);
			distributed_build_text(kept->repository, sizeof(kept->repository), told.repository, FALSE);
			distributed_build_text(kept->version, sizeof(kept->version), told.version, FALSE);
			distributed_build_text(kept->mods, sizeof(kept->mods), told.mods, TRUE);
			distributed_client_build_known[machine_index] = TRUE;
			distributed_machine_player_names(machine_index, names, sizeof(names));
			snprintf(mods, sizeof(mods), "%s", kept->mods);
			for (index = 0; mods[index]; index++)
			{
				if (mods[index] == '\n')
					mods[index] = ';';
			}
			platform_log("network: machine %ld (%s) plays %s, from %s; mods: %s", machine_index,
				names[0] ? names : "no player yet", kept->version[0] ? kept->version : "a build it does not name",
				kept->repository[0] ? kept->repository : "a repository it does not name", mods[0] ? mods : "none");
			/* (a Pro 2v2 game's: no machine whose mods replace what the
			players see or hear) */
			if (network_standard_pro_hosting())
			{
				char refused[80], notice[MAXIMUM_NOTICE_LENGTH];

				if (distributed_pro_refused_mods(kept->mods, refused, sizeof(refused)))
				{
					snprintf(notice, sizeof(notice), "Pro 2v2 doesn't allow mods that change what you see or hear: "
						"%s. Turn them off in Settings > Mods to join.", refused);
					platform_log("network: machine %ld (%s) refused for this Pro 2v2 game: its mods replace sounds, "
						"bitmaps or models (%s)", machine_index, names[0] ? names : "no player yet", refused);
					distributed_send_notice_to_machine(machine_index, notice);
					network_game_server_kick_machine(machine_index, FALSE);
				}
			}
		}
		break;
	case _distributed_message_notice:
	{
		/* the host's text, in red on the console: printable, and ended */
		char text[MAXIMUM_NOTICE_LENGTH];
		long length = size - sizeof(header);
		long index;

		if (length > MAXIMUM_NOTICE_LENGTH - 1)
			length = MAXIMUM_NOTICE_LENGTH - 1;
		csmemcpy(text, entries, length);
		text[length] = 0;
		for (index = 0; index < length && text[index]; index++)
		{
			if (text[index] < 32 || text[index] > 126)
				text[index] = '?';
		}
		/* (shown whatever game.console_log says, which keeps the console's
		own lines off the screen by default: the chat's notices) */
		network_chat_show_host_notice(text);
		error(_error_log, "the host: %s", text);
		break;
	}
	case _distributed_message_client_ready:
	{
		boolean loaded = distributed_machine_loaded(machine_index);

		/* (its count 1: the client asks again, having failed to make one of
		the host's objects) */
		network_aim_assist_send_policy(machine_index);
		network_shield_effects_send(machine_index);
		network_time_of_day_send(machine_index);
		network_riding_map_send(machine_index);
		network_objects_client_asked(machine_index, header.count != 0);
		/* (a machine new at its index, which may have joined the game in
		progress: every player's statistics and the game type's state, after
		the objects it names; one that asks again, the game type's state
		whole at its next change, whatever it had) */
		if (machine_index >= 0 && machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES)
			distributed_game_state_machines[machine_index].shared = FALSE;
		if (loaded)
		{
			distributed_send_all_statistics(machine_index);
			distributed_send_game_state(machine_index);
			/* (and, an OpenCE player's machine, the host's welcome) */
			network_welcome_machine_loaded(machine_index);
		}
		break;
	}
	case _distributed_message_damage_events:
		network_damage_handle_events(entries, header.count);
		break;
	case _distributed_message_hit_reports:
		network_damage_handle_reports(machine_index, entries, header.count);
		break;
	case _distributed_message_fire_origins:
		network_damage_handle_fire_origins(machine_index, entries, header.count);
		break;
	case _distributed_message_vehicle_prediction:
		network_objects_handle_vehicle_prediction(machine_index, entries, header.count);
		break;
	case _distributed_message_player_inputs:
		distributed_handle_inputs(machine_index, (struct distributed_player_input const *)entries, header.count,
			header.count);
		break;
	case _distributed_message_player_inputs_held:
	case _distributed_message_player_prediction_held:
		distributed_handle_held(machine_index, header.type, header.game_time,
			(struct distributed_player_held const *)entries, header.count);
		break;
	case _distributed_message_relayed_actions:
		distributed_handle_actions((byte const *)entries, (byte const *)message + size, header.count);
		break;
	case _distributed_message_forwarded_inputs:
		distributed_handle_forwards((byte const *)entries, (byte const *)message + size, header.count);
		break;
	case _distributed_message_pickups:
	{
		/* what the host says this machine's players picked up */
		struct distributed_pickup const *pickups = (struct distributed_pickup const *)entries;

		for (index = 0; index < header.count; index++)
		{
			long player_index = distributed_player_from_byte(pickups[index].player_index);

			if (distributed_player_is_local(player_index))
			{
				network_player_show_pickup(player_index, pickups[index].kind, pickups[index].definition_index,
					pickups[index].count);
			}
		}
		break;
	}
	}
}

/* (the host: network_server_message_handler.c) a client machine's message
of the distributed kind that came over its stream, which no other machine
can send as it: as network_distributed_handle_message */
void network_distributed_handle_stream_message(
	long machine_index,
	word const *message,
	word size)
{
	distributed_handling_stream_message = TRUE;
	network_distributed_handle_message(machine_index, message, size);
	distributed_handling_stream_message = FALSE;
}
