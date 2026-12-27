/* royale.h: Royale, GOAT H1's battle royale (port/linux/game/royale.c)

Squads of two drop onto a map from Pelicans, loot, and fight while a
glassing beam sweeps the map; no one respawns. A player killed is downed
first (a squadmate can revive them), then goes to the gulag once, else is
eliminated and spectates a squadmate. The last squad alive wins.

Core (royale.c) owns the rules, the phases, the squads, the player states,
the game type, the map config and the hooks; each lane is a module of its own
(royale_<lane>.c) that core starts, ticks and draws:

	royale_<lane>_start(config)  once, when a Royale game's map is loaded
	royale_<lane>_tick()         once per game tick, in the simulation (the
	                             same on host and clients, run to run)
	royale_<lane>_draw()         each rendered frame, after the HUD (drawing
	                             lanes only)

Every rule is simulation: random choices use the game's seeded random, never
a clock. With Royale off nothing here does anything. */
#ifndef HALO_ROYALE_H
#define HALO_ROYALE_H

#include "cseries.h"
#include "math/real_math.h"

/* ---- limits */

/* every player the port allows (halo_port_limits.h) */
#define ROYALE_MAXIMUM_PLAYERS HALO_PORT_MAXIMUM_NETWORK_PLAYERS
#define ROYALE_SQUAD_SIZE 2
#define ROYALE_MAXIMUM_SQUADS (ROYALE_MAXIMUM_PLAYERS / ROYALE_SQUAD_SIZE)

/* ---- the game */

/* the current game is a Royale game: Royale's, or Glassed's (a mode of its
own, played with Royale's parts) */
boolean royale_active(void);
/* the current game is a Glassed game: the parts ask it where the two modes
differ */
boolean royale_glassed(void);
/* (Glassed's) solos: each player a squad of their own, so the words speak of
players (the gametype's solos, but for more players than there are squads,
who play in twos) */
boolean royale_solos(void);

/* ---- phases */

enum royale_phase
{
	ROYALE_PHASE_NONE = -1, /* not a Royale game */
	ROYALE_PHASE_LOBBY = 0, /* players gather, squads assigned */
	ROYALE_PHASE_INSERTION, /* Pelicans fly, squads jump */
	ROYALE_PHASE_PLAY, /* the beam sweeps */
	ROYALE_PHASE_ENDGAME, /* the last stage: few squads left, the beam's last sweep */
	ROYALE_PHASE_RESULTS, /* the last squad alive has won: the results screen */
	NUMBER_OF_ROYALE_PHASES
};

enum royale_phase royale_phase(void);
/* the game ticks spent in the current phase */
long royale_phase_time(void);
/* the game ticks since the Royale game began (LOBBY's first tick). Every
machine counts them itself, tick by tick (a client's corrected now and then
by the host's): a lane times things from these, never from game_time_get,
which differs from machine to machine */
long royale_match_time(void);
/* the match time PLAY began at (ENDGAME's too when it came at once), NONE
before */
long royale_play_start_time(void);

/* ---- squads

A player is the player's datum index (players.h), as everywhere in the
game; a squad is 0 .. ROYALE_MAXIMUM_SQUADS - 1, NONE for none. */

short royale_squad_of(long player_index);
/* the squad has a player not eliminated (alive, downed, falling, in the
gulag ...) */
boolean royale_squad_alive(short squad);
/* the squad's players (NONE where a seat is empty) */
long royale_squad_member(short squad, short seat);
/* the other player of the player's squad, NONE if none */
long royale_squadmate_of(long player_index);
/* (Glassed's) two players of one squad: they share a vehicle's seats, and
neither hijacks the other (units.c, vehicle_hijack.c) */
boolean royale_glassed_mates(long player_index, long other_index);
/* squads with a player in the game, and those still alive */
short royale_squad_count(void);
short royale_squads_alive(void);

/* ---- player states */

enum royale_player_state
{
	ROYALE_PLAYER_NONE = -1, /* not in the Royale game */
	ROYALE_PLAYER_IN_PELICAN = 0,
	ROYALE_PLAYER_FALLING,
	ROYALE_PLAYER_ALIVE,
	ROYALE_PLAYER_DOWNED, /* crawling; a squadmate can revive them; bleeds out */
	ROYALE_PLAYER_GULAG,
	ROYALE_PLAYER_SPECTATING, /* eliminated, watching a living squadmate */
	ROYALE_PLAYER_ELIMINATED, /* eliminated, no squadmate left to watch */
	NUMBER_OF_ROYALE_PLAYER_STATES
};

enum royale_player_state royale_player_state(long player_index);
/* out of the fight or never in it, once the drop has begun: one who watches
(they may have no death to their name: a late joiner, or one put out before
their unit came). FALSE in every other game */
boolean royale_player_watching(long player_index);
/* lanes move players between their own states: insertion (IN_PELICAN ->
FALLING -> ALIVE), gulag (GULAG -> ALIVE on a win, ELIMINATED on a loss).
Core moves ALIVE -> DOWNED -> ALIVE / GULAG / ELIMINATED. */
void royale_set_player_state(long player_index, enum royale_player_state state);
/* a downed player's bleed-out left, in ticks (0 if not downed), and a
revive's progress 0..1 */
long royale_downed_ticks_left(long player_index);
real royale_revive_progress(long player_index);
/* the player watched by a spectating one, NONE if none */
long royale_spectate_target(long player_index);

/* how a player's gulag (the Reclaimer) ended: the host's rules, sent to every
machine with the state */
enum royale_reclaimer_result
{
	ROYALE_RECLAIMER_NONE = 0, /* never in the gulag, or still in it */
	ROYALE_RECLAIMER_WON, /* won it (or by default) and redeployed */
	ROYALE_RECLAIMER_LOST, /* lost the fight, the time up, or left the game from it */
	NUMBER_OF_ROYALE_RECLAIMER_RESULTS
};

enum royale_reclaimer_result royale_player_reclaimer(long player_index);

/* ---- the bots of a round (the server's: network_server_manager.c) */

/* a Royale round's bots are settled, none to leave or come: it has begun, or
begins before one told to leave now (quit_ticks) would be gone, and drawn
into a squad first. FALSE in every other game */
boolean royale_bots_settled(long quit_ticks);
/* which bot a full game gives up first, the lowest: one out for good, then one
out whose squadmate fights on, one in the fight whose squadmate is too, the
last of a squad, and after all of those a person's squadmates in the same
order. 0 in every other game */
long royale_bot_leave_rank(long player_index);

/* ---- placement and kills (the results screen) */

/* a squad's place: 1 for the winner, 0 while still alive */
short royale_squad_placement(short squad);
short royale_player_kills(long player_index);
/* the winning squad, NONE until RESULTS */
short royale_winning_squad(void);
/* (Glassed's) the round shared: how many squads drew (the last squads out on
the same tick), 0 when it is no draw; and whether a squad is one of them */
short royale_round_drawn(void);
boolean royale_squad_drew(short squad);
/* (Glassed's) the round ended with its only squad out, the fire taking
everything: no winner, no place to show */
boolean royale_round_none_left(void);

/* ---- the map config (port/assets/royale/<map>.toml) */

#define ROYALE_MAXIMUM_FLIGHT_PATHS 16
#define ROYALE_MAXIMUM_BEAM_STAGES 8
#define ROYALE_MAXIMUM_LOOT_SPOTS 512
#define ROYALE_MAXIMUM_POD_SPOTS 32
#define ROYALE_MAXIMUM_BLOCKED_ENTRANCES 64
/* (Glassed's) the beacons a file may place */
#define ROYALE_GLASSED_MAXIMUM_BEACONS 8
/* (Glassed's) the vehicles' spots a file may give, and so the most vehicles
a match has (a limit of the reader's and the lane's only) */
#define ROYALE_GLASSED_MAXIMUM_VEHICLES 16
/* (Glassed's) the Covenant's squads a file may list (a limit of the
reader's and the AI's only), and the most letters of an encounter's name
(the scenario's tag string's) */
#define ROYALE_GLASSED_MAXIMUM_COVENANT 16
#define ROYALE_GLASSED_ENCOUNTER_NAME_LENGTH 31
/* (Glassed's) the Marines' groups a file may list: one, as every Marine is on
the Marines' team (2) and a group that turns on a player turns as a team
(glassed_ai.c) */
#define ROYALE_GLASSED_MAXIMUM_MARINES 1
/* (Glassed's) the bosses a file may list: one */
#define ROYALE_GLASSED_MAXIMUM_BOSSES 1
/* (Glassed's) the blocked boxes a file may draw as a sealed door, and the
most letters of a door's line (the HUD's banner row) */
#define ROYALE_GLASSED_MAXIMUM_DOORS 4
#define ROYALE_GLASSED_DOOR_LINE_LENGTH 23
/* (Glassed's) a list of the gulag's waits: one per count of surges started */
#define ROYALE_GLASSED_MAXIMUM_GULAG_WAITS 8

enum royale_side
{
	ROYALE_SIDE_NORTH = 0, /* +y */
	ROYALE_SIDE_EAST, /* +x */
	ROYALE_SIDE_SOUTH, /* -y */
	ROYALE_SIDE_WEST, /* -x */
	NUMBER_OF_ROYALE_SIDES
};

/* the beam's shape: Royale's straight front from a side; Glassed's ring,
growing from a point off the map */
enum royale_beam_shape
{
	ROYALE_BEAM_LINE = 0,
	ROYALE_BEAM_RING,
	NUMBER_OF_ROYALE_BEAM_SHAPES
};

struct royale_bounds
{
	real_point3d minimum;
	real_point3d maximum;
};

/* a Pelican's flight: in at start, out at end, at this height */
struct royale_flight_path
{
	real_point3d start;
	real_point3d end;
	real speed; /* world units per second */
};

/* one stage of the beam's sweep, as fractions of the map's length from the
side it starts on: from start to end over duration seconds (after a wait of
delay seconds) */
struct royale_beam_stage
{
	real delay;
	real start;
	real end;
	real duration;
	real damage_per_second;
};

enum royale_loot_tier
{
	ROYALE_LOOT_COMMON = 0,
	ROYALE_LOOT_RARE,
	ROYALE_LOOT_EPIC,
	ROYALE_LOOT_LEGENDARY,
	NUMBER_OF_ROYALE_LOOT_TIERS
};

struct royale_loot_spot
{
	real_point3d position;
	short tier; /* enum royale_loot_tier */
};

/* an interior entrance closed off: an axis-aligned box no one passes */
struct royale_blocked_entrance
{
	struct royale_bounds bounds;
};

struct royale_gulag_arena
{
	struct royale_bounds bounds;
	real_point3d spawn[2];
	real spawn_facing[2]; /* radians */
};

struct royale_map_config
{
	char map_name[64]; /* the scenario's name, e.g. "b30" */
	short structure_bsp; /* the BSP played in (b30's exterior) */
	struct royale_bounds bounds; /* the play area: out of it is the beam's */
	real drop_height; /* the Pelicans' height (world z) */

	short flight_path_count;
	struct royale_flight_path flight_paths[ROYALE_MAXIMUM_FLIGHT_PATHS];

	/* the beam starts from a side drawn among these (flag per enum royale_side;
	all if 0) */
	long beam_sides;
	short beam_stage_count;
	struct royale_beam_stage beam_stages[ROYALE_MAXIMUM_BEAM_STAGES];

	short loot_spot_count;
	struct royale_loot_spot loot_spots[ROYALE_MAXIMUM_LOOT_SPOTS];

	short pod_spot_count;
	real_point3d pod_spots[ROYALE_MAXIMUM_POD_SPOTS];

	struct royale_gulag_arena gulag;

	short blocked_entrance_count;
	struct royale_blocked_entrance blocked_entrances[ROYALE_MAXIMUM_BLOCKED_ENTRANCES];
};

/* (Glassed's) the kinds of vehicle an island file may place: the campaign's,
whose tags b30 holds (royale_config.c reads them by name in this order) */
enum royale_glassed_vehicle_kind
{
	ROYALE_GLASSED_VEHICLE_WARTHOG = 0,
	ROYALE_GLASSED_VEHICLE_GHOST,
	NUMBER_OF_ROYALE_GLASSED_VEHICLE_KINDS
};

/* (Glassed's) a squad of the Covenant the island file lists: one of the
level's own encounters, by name, which the host places whole at its own
starting spots when the match's draw takes it (glassed_ai.c), and the loot
spot it guards (one of the file's) */
struct royale_glassed_covenant
{
	char encounter[ROYALE_GLASSED_ENCOUNTER_NAME_LENGTH + 1];
	real_point3d loot;
};

/* (Glassed's) a group of Marines the island file lists: one of the level's
own encounters, by name, which the host places whole at its own starting
spots at the drop when the gametype's MARINES is on (glassed_ai.c), and the
Covenant's squad (one of the file's) it fights, which every such match then
draws. The fight starts two seconds into the drop and is held until a player
on the ground (a person; a bot too in a match with no people) is within
start_radius of the two groups' middle; a hit by either side's AI on the
other's does ai_damage of its damage */
struct royale_glassed_marines
{
	char encounter[ROYALE_GLASSED_ENCOUNTER_NAME_LENGTH + 1];
	char covenant[ROYALE_GLASSED_ENCOUNTER_NAME_LENGTH + 1];
	real start_radius;
	real ai_damage;
};

/* (Glassed's) the boss the island file lists: one of the level's own
encounters, by name, which the host places whole at its own starting spots
at the drop beside the drawn squads when the gametype's COVENANT is on
(glassed_ai.c), on the Covenant's team; when all its units are dead the host
places one item of Glassed's loot of the prize's tier (enum royale_loot_tier)
at the last one's body */
struct royale_glassed_boss
{
	char encounter[ROYALE_GLASSED_ENCOUNTER_NAME_LENGTH + 1];
	short prize_tier;
};

/* (Glassed's) the fire on a player, the island file's [fire] table: the share
of the stage's damage it starts at, how it builds with the time inside, how
long it takes to cool, and the share for a while after a return */
struct royale_glassed_fire
{
	real start_share; /* at the first moment inside */
	real full_seconds; /* inside this long: all of the stage's damage */
	real rise_seconds; /* inside longer than this: more than all of it */
	real top_seconds; /* inside this long: the most */
	real top_share; /* the most */
	real cool_seconds; /* outside this long before it cools */
	real back_seconds; /* after a return: this long */
	real back_share; /* at this share */
};

/* (Glassed's) a blocked box drawn as a sealed door: its glow on the sides a
player can walk up to, and the line a player standing at one sees (none:
no line). Each machine draws and shows its own; nothing is sent */
struct royale_glassed_door
{
	short box; /* the [[blocked]] entry (from 0) */
	long sides; /* flag per enum royale_side */
	char line[ROYALE_GLASSED_DOOR_LINE_LENGTH + 1];
};

/* (Glassed's) a spot the island file gives a vehicle: the host draws the
match's vehicles' spots from them and makes each at INSERTION's start
(royale_vehicles.c) */
struct royale_glassed_vehicle
{
	short kinds; /* the kinds it may hold, a flag per enum royale_glassed_vehicle_kind */
	real_point3d position;
	real yaw; /* radians, -pi to pi */
};

/* Glassed's own keys in its map file (port/assets/glassed/<map>.toml), kept
apart from struct royale_map_config so that Royale's config, its parse and
its hash stay as they are: the beam's shape, a ring's point this far beyond
the play bounds (drawn round the island from the match's seed), the beam
stages that are surges, the surge whose start closes the gulag, the land
(a box round the island's shore with its corners cut: the ring's reach is
measured over it, and its safe points kept on it), and how long before a
surge its warning starts; the beacons, the places a squadmate out of the
fight may be called back to (royale_beacon_*); the vehicles'
spots, from which the host draws each match's (royale_vehicles.c); the
Covenant's squads, from which the host draws each match's (glassed_ai.c);
the Marines, with the squad they fight (glassed_ai.c); the boss, with its
prize (glassed_ai.c); the fire on a player; and the blocked boxes drawn as sealed doors
(royale_beam.c draws them, royale_map.c tells a player standing at one) */
struct royale_glassed_config
{
	short beam_shape; /* enum royale_beam_shape */
	real ring_distance; /* world units */
	long surge_stages; /* flag per beam stage (from 0) */
	short gulag_closes_at_surge; /* 1 for the first surge; 0 never */
	real land_minimum[2]; /* x, y; the box all zero: none (the play bounds) */
	real land_maximum[2];
	/* the cut corners: the most x + y (north-east), -x + y (north-west),
	-x - y (south-west) and x - y (south-east) reach on the land; all zero:
	none cut */
	real land_corners[4];
	real surge_warning_seconds; /* 0: Royale's */
	/* (after the keys: a file with none hashes as before they were read,
	royale_glassed_config_hash) */
	short beacon_count;
	real_point3d beacons[ROYALE_GLASSED_MAXIMUM_BEACONS];
	/* (straight after the beacons: a file with none hashes as before they
	were read) */
	short vehicle_count;
	struct royale_glassed_vehicle vehicles[ROYALE_GLASSED_MAXIMUM_VEHICLES];
	/* (straight after the vehicles: a file with none hashes as before they
	were read) */
	short covenant_count;
	struct royale_glassed_covenant covenant[ROYALE_GLASSED_MAXIMUM_COVENANT];
	/* (straight after the Covenant's: a file with none hashes as before they
	were read) */
	short marines_count;
	struct royale_glassed_marines marines[ROYALE_GLASSED_MAXIMUM_MARINES];
	/* (straight after the Marines: a file with none hashes as before it was
	read) */
	short boss_count;
	struct royale_glassed_boss boss[ROYALE_GLASSED_MAXIMUM_BOSSES];
	/* (straight after the boss and its padding: a file with no [fire] table
	hashes as before it was read. A long, so the boss's padding is as it was) */
	long fire_count;
	struct royale_glassed_fire fire;
	/* (each machine's own, as their drawing is, so left out of the hash: no
	file's hash moved with them) */
	long door_count;
	struct royale_glassed_door doors[ROYALE_GLASSED_MAXIMUM_DOORS];
	/* (the gulag's waits, seconds, for a player with nobody there to fight, by
	the surges already started: none, one, two, the last holding for any
	later; a count of 0 or 0 seconds: the file gives none. The host alone
	reads them, and no file's hash moved with them: left out of it, last) */
	short gulag_wait_count;
	real gulag_wait_seconds[ROYALE_GLASSED_MAXIMUM_GULAG_WAITS]; /* from coming in */
	short gulag_alone_count;
	real gulag_alone_seconds[ROYALE_GLASSED_MAXIMUM_GULAG_WAITS]; /* while nobody fights */
	real gulag_closed_wait_seconds; /* once the gulag is closed */
};

/* the config of the map being played (NULL when not a Royale game) */
struct royale_map_config const *royale_map_config_get(void);
/* Glassed's keys of the map being played (NULL when not a Glassed game) */
struct royale_glassed_config const *royale_glassed_config_get(void);
/* (Glassed's) the island file's beacons: how many (0 when not a Glassed
game), and the place of one (FALSE for none) */
short royale_glassed_beacon_count(void);
boolean royale_glassed_beacon(short index, real_point3d *position);

/* (Glassed's beacons) a squad's call for a Pelican: an ALIVE player on foot
within ROYALE_BEACON_REACH of a lit beacon (on the ground), whose squadmate
is out watching them and still in the game, holds action for
ROYALE_BEACON_CALL_SECONDS; let go, hit or killed, nothing is spent. Done,
the squad's one call of the match is spent and the mate rides back to that
beacon with the start kit. The host counts it and sends the squads' spent
calls and the calls held; a beacon is dark once the fire reaches it, which
every machine works out from the fire it models */
#define ROYALE_BEACON_REACH 2.0f
#define ROYALE_BEACON_CALL_SECONDS 4.0f
/* the beacon lit: the island file has it and the fire has not reached it */
boolean royale_beacon_lit(short index);
/* the squad's call of the match spent */
boolean royale_beacon_call_spent(short squad);
/* a call being held at the beacon, by any player */
boolean royale_beacon_called(short index);
/* the player could call: a Glassed game in play, ALIVE, their squad's call
not spent, their squadmate out watching them (SPECTATING) */
boolean royale_beacon_may_call(long player_index);
/* the player's call being held: its beacon (NONE when none), and how far
along it is (0 to 1) */
short royale_beacon_calling(long player_index, real *progress);
/* the lit beacon the player stands within reach of, on foot (NONE: none) */
short royale_beacon_in_reach(long player_index);
/* (Glassed's) a player brought back by a call: their ride's banner's
words, until they are down on the island */
boolean royale_beacon_returning(long player_index);
/* (Glassed's) the player is out, and their living squadmate may still call
them back: the squad's call not spent, a beacon still lit */
boolean royale_beacon_may_return(long player_index);
/* (glassed_screen.c's) the call held at an index of the calls: its caller's
slot, beacon and the match tick it began; FALSE (nothing set) for none */
boolean royale_beacon_call_get(short index, long *slot, short *beacon, long *start);
/* reads port/assets/royale/<map_name>.toml into config: FALSE (config at its
defaults) if there is none or it does not parse */
boolean royale_map_config_load(char const *map_name, struct royale_map_config *config);
/* the same, with Glassed's keys into glassed (a Glassed game's) */
boolean royale_map_config_load_glassed(char const *map_name, struct royale_map_config *config,
	struct royale_glassed_config *glassed);
/* the same from text (tests) */
boolean royale_map_config_parse(char const *text, struct royale_map_config *config);
boolean royale_map_config_parse_glassed(char const *text, struct royale_map_config *config,
	struct royale_glassed_config *glassed);
/* a hash of a config (as loaded: zeroed first, so its padding counts the
same on every machine): the host's goes in Royale's state, and a client
whose own differs knows its map config is not the host's. A Glassed game's
goes on through Glassed's keys (royale_glassed_config_hash, from the map
config's hash) */
unsigned long royale_map_config_hash(struct royale_map_config const *config);
unsigned long royale_glassed_config_hash(unsigned long hash, struct royale_glassed_config const *glassed);

/* ---- rules' timing (game ticks are at game.sim_rate: use these) */

/* seconds in game ticks at the current tick rate */
long royale_seconds_to_ticks(real seconds);

/* ---- the lanes (each in royale_<lane>.c; core calls them) */

void royale_loot_start(struct royale_map_config const *config);
void royale_loot_tick(void);
void royale_loot_draw(void);

void royale_beam_start(struct royale_map_config const *config);
void royale_beam_tick(void);
void royale_beam_draw(void);

void royale_insertion_start(struct royale_map_config const *config);
void royale_insertion_tick(void);
void royale_insertion_draw(void);

void royale_gulag_start(struct royale_map_config const *config);
/* the rules as they stand, for the match log's calls (glassed_events.h) */
struct royale_rules const *royale_rules_now(void);
/* (the host's) the player who holds a slot, NONE for none */
long royale_slot_player(long slot);
void royale_gulag_tick(void);
void royale_gulag_draw(void);
/* (gulag) the match has one: the gametype's GULAG on, and an arena in the
map's file. For what the screen says of it; closed by its surge or not
(royale_beam_gulag_closed) */
boolean royale_gulag_played(void);
/* (gulag) a player died for good (bled out or finished while downed, or
killed in the gulag): TRUE takes them to the gulag (core sets GULAG and
neither eliminates them nor has them spectate their squad); FALSE and core
eliminates them. Host/simulation, before core marks them ELIMINATED. */
boolean royale_gulag_player_died(long player_index, long killer_player_index);
/* (gulag) where a player spawns: TRUE and core spawns them there */
boolean royale_gulag_spawn_point(long player_index, real_point3d *position, real_vector3d *facing);
/* (gulag) after a player's unit spawns (core calls it for every spawn the
host makes; a client's units come from the network, so what a client must
see of a spawn (a fighter's view turned the arena's way) the gulag's tick
does on every machine) */
void royale_gulag_postspawn(long player_index);
/* (gulag) its line and fight in the host's state (royale_write_network_state):
the bytes written, 0 if size is too small; a client's read (the bytes, NONE
if not valid), taken once the whole state is (take) */
long royale_gulag_write_network_state(byte *buffer, long size);
long royale_gulag_read_network_state(byte const *buffer, long size);
void royale_gulag_take_network_state(void);
/* (Glassed's) the line's players with nobody to fight and when each goes back:
the host's bytes, and a client's read of them, held until the whole state is
taken */
long royale_gulag_write_waits(byte *buffer, long size);
long royale_gulag_read_waits(byte const *buffer, long size);
/* (gulag) the unit a GULAG player with no unit watches, NONE if none */
long royale_gulag_spectate_unit(long player_index);
/* (gulag, core's) spawn the player's unit at core's next tick, through the
normal spawn path */
void royale_request_spawn(long player_index);

void royale_map_start(struct royale_map_config const *config);
void royale_map_tick(void);
/* (Glassed's) the line of a sealed door a local player stands at, or was
pushed out of, within the last ROYALE_MAP_DOOR_LINE_SECONDS (each machine its
own players'): NULL when none */
#define ROYALE_MAP_DOOR_LINE_SECONDS 2
char const *royale_map_door_line(long player_index);

void royale_bots_start(struct royale_map_config const *config);
void royale_bots_tick(void);

void royale_scale_start(struct royale_map_config const *config);
void royale_scale_tick(void);

/* (Glassed's) its vehicles, drawn from the island file's spots, unless the
gametype's option (glassed_left_out's vehicles' flag) or a test's switch
(HALO_ROYALE_VEHICLES) says none (royale_vehicles.c) */
void royale_vehicles_start(struct royale_map_config const *config);
void royale_vehicles_tick(void);

/* a test's setting (HALO_ROYALE_*: an environment variable), NULL unless
set and the run is a network test's (network_test.c's network_test_hooks):
a player's game never takes one */
char const *royale_test_setting(char const *variable);

/* ---- every game's start and end, Royale or not (game_engine.c's
game_engine_initialize_for_new_map and game_engine_dispose_from_old_map):
core's and each lane's state of the last game cleared, so nothing of a
Royale match (the beam, its tags, the drop, the loot, the gulag's line, the
bots' tally) is left for the next game, of any game type, on any map */
void royale_reset(void);
void royale_map_reset(void);
void royale_loot_reset(void);
void royale_insertion_reset(void);
void royale_beam_reset(void);
void royale_gulag_reset(void);
void royale_bots_reset(void);
void royale_scale_reset(void);
void royale_vehicles_reset(void);

/* ---- hooks other lanes ask core for are added below, each with the lane
that asked */

/* (bots) Royale plays as a mode of Slayer: its game engine is Slayer's
(_game_engine_slayer), free for all, squads kept by core */

/* (bots) reviving: a squadmate holds the action button within this many
world units of a downed player for the gametype's revive time
(royale_revive_ticks; ROYALE_REVIVE_SECONDS by default); a downed player
bleeds out over royale_bleed_out_ticks */
#define ROYALE_REVIVE_RADIUS 0.6f
#define ROYALE_REVIVE_SECONDS 3.0f
#define ROYALE_BLEED_OUT_SECONDS 30.0f
long royale_revive_ticks(void);
long royale_bleed_out_ticks(void);

/* (bots) loot lane: a weapon/item on the ground's tier (enum
royale_loot_tier), NONE if it is not Royale loot */
short royale_loot_item_tier(long object_index);

/* (Glassed's boss, glassed_ai.c) the host places one item of the loot of a
tier (enum royale_loot_tier) at a point, drawn from a seed as a spot's is,
which from then on is loot as any other: the object (its kind's tag name in
name), NONE for none placed */
long royale_loot_place_prize(short tier, unsigned long seed, real_point3d const *position, char const **name);
/* (Glassed's drops, glassed_ai.c) a weapon's rounds as the loot places it
(loaded, then in reserve; a battery weapon's none): FALSE for a weapon that
is not one of the loot's */
boolean royale_loot_weapon_rounds(long definition_index, short *rounds_loaded, short *rounds_total);

/* (bots) beam lane: the side it sweeps from (enum royale_side, NONE before
it starts); the fraction of the map's length (bounds' x or y, from that
side) glassed now; the fraction the current stage ends at (while waiting,
the next stage's); ticks until the front next moves (0 while moving) */
short royale_beam_side(void);
real royale_beam_front(void);
real royale_beam_target(void);
long royale_beam_ticks_to_move(void);
/* (bots, insertion, fx, HUD) the beam's questions, whatever its shape: ask
these, not the side. On the ground, in world units: how far a point is ahead
of the fire (negative: behind it), now or at its target (a line's: where the
current stage ends; a ring's: where the next surge lands, the end of the one
running while one runs, the whole map after the last), a very large number
while no beam runs (bots_royale_rules.h's BOTS_ROYALE_NO_BEAM); the point
nearest (x, y) at least margin ahead of the fire (now or its target), kept
inside the play bounds (FALSE, unchanged, while no beam runs); the way toward
safety from a point (FALSE while none) */
real royale_beam_margin(real_point3d const *point, boolean target);
/* (insertion's beacon ride) the front's margin some ticks from now, as the
stages will have moved it; as royale_beam_margin's front now before PLAY */
real royale_beam_margin_ahead(real_point3d const *point, long ticks);
boolean royale_beam_refuge(boolean target, real margin, real *x, real *y);
boolean royale_beam_safe_way(real_point3d const *point, real_vector2d *way);
/* the beam's shape (enum royale_beam_shape: a line unless a Glassed game's
ring runs); a ring's point off the map, FALSE for a line */
short royale_beam_shape(void);
boolean royale_beam_ring_point(real_point2d *point);
/* (gulag) a ring's surge that closes the gulag (Glassed's
gulag_closes_at_surge) has started: FALSE for a line, or before it */
boolean royale_beam_gulag_closed(void);
/* (a ring's) how many of its surges have started: 0 before PLAY, or for a
line */
short royale_beam_surges_started(void);
/* (bots, Glassed's) the match tick of a player's last death by fire, NONE if
none (the host's: its damage is dealt there) */
long royale_beam_fire_death_tick(long player_index);
/* (royale.c's, the host's, for every hit with a player on both sides) the fire
on a player is told of their hits */
void royale_beam_player_hurt(long attacker, long victim);

/* (bots) insertion lane: an IN_PELICAN player's Pelican, FALSE if none */
boolean royale_insertion_pelican_position(long player_index, real_point3d *position, real_vector3d *velocity);
/* (bots) insertion lane, Glassed's: the spot of the ride back a player is
aboard or falling from (a ride's fallback's too), until they land; FALSE when
none */
boolean royale_insertion_ride_spot(long player_index, real *x, real *y);
/* (Glassed's AI) insertion lane: the player neither aboard a Pelican (the
drop's or a ride back) nor falling from one, by insertion's own state (the
rules' ALIVE comes while some still fall) */
boolean royale_insertion_on_ground(long player_index);
/* (the screens' words) insertion lane: a press of jump takes the player out
of the Pelican they ride now, as any machine sees it: it is over the play
area */
boolean royale_insertion_may_jump(long player_index);

/* the HUD's fixed rows at the top of a view, so the lanes' lines never
overlap: a row's top and bottom in the view's own coordinates (a split
screen's window's). Row 0 the banner (core's), 1 the beam's countdown, 2 the
beam's MOVE with its arrow in rows 3-4; a gulag player sees only the
gulag's lines, in rows 0-1 (Glassed's in 0-3). Nothing else (a floating name tag) draws above
the bottom of row ROYALE_HUD_ROWS - 1. */
#define ROYALE_HUD_ROW_BANNER 0
#define ROYALE_HUD_ROW_COUNTDOWN 1
#define ROYALE_HUD_ROW_MOVE 2
#define ROYALE_HUD_ROWS 5
void royale_hud_row(short row, short *top, short *bottom);

/* (bots) gulag lane: a player's opponent in the gulag, NONE if none */
long royale_gulag_opponent(long player_index);

/* (loot, beam) the game's seed: the same on every machine and from run to
run (the game options' random_seed); hash it, never draw from the game's
random in a lane's start */
unsigned long royale_match_seed(void);

/* (loot) after a player's unit spawns (the host's spawns: the kit is the
host's), after the game engine's loadout and before royale_gulag_postspawn */
void royale_loot_postspawn(long player_index);
/* (loot, Glassed's beacons) the player's next unit gets the start kit,
whatever the phase (a mate a call brings back: the host's) */
void royale_loot_owe_kit(long player_index);
/* (loot, Glassed's) the host gives each owed player with a living body their
kit, full health and shields; once a tick, before the rides seat them */
void royale_loot_give_owed(void);
/* (the host's) a player's body has their kit, with none owed them */
boolean royale_loot_has_kit(long player_index);

/* (insertion) the insertion lane is linked in (TRUE from its own
definition): without it INSERTION is skipped and everyone starts ALIVE where
they spawned in the lobby */
boolean royale_insertion_running(void);
/* (insertion, for gulag and bots) */
void royale_insertion_redeploy(long player_index);
boolean royale_insertion_jump(long player_index);

/* (insertion) TRUE while the insertion lane makes its own objects (its
Pelicans), or Glassed's vehicles lane makes its vehicles
(royale_vehicles_creating): the game engine's remap leaves them as they are */
boolean royale_insertion_creating(void);
/* (vehicles) TRUE while the vehicles lane makes the island file's vehicles */
boolean royale_vehicles_creating(void);
/* (vehicles, for the cinema's hook on the objects' lighting) a dead Warthog
of the lane drawn burnt, every machine's: its lighting darkened, drawing
alone */
struct render_lighting;
void royale_vehicles_object_lighting(long object_index, struct render_lighting *lighting);

/* (the game's scoreboard and carnage report, game_engine.c) a player's
place by their squad's, from 0 (the squads tie), NONE while their squad is
still in the fight; the winners' line ("A & B WIN"), FALSE if none */
long royale_player_place(long player_index);
boolean royale_winners_label(wchar_t *text, short count);

/* ---- core's hooks in the game (the game's code calls these) */

#define ROYALE_DEFAULT_BLEED_OUT 30
#define ROYALE_DEFAULT_REVIVE 3

struct game_engine;
struct unit_control_data;

/* Royale is offered here: game.royale, an experimental setting (off by
default), on. Off, no menu or gametype list has it */
boolean royale_enabled(void);
/* a Royale game may be played here: a GOAT H1 Standard game (or a game of
this machine alone) whose host has game.royale on (a client and a film take
the host's game as it is) */
boolean royale_game_allowed(void);
/* the same of Glassed, by game.glassed, its own experimental setting */
boolean royale_glassed_enabled(void);
boolean royale_glassed_allowed(void);
/* Slayer's engine with Royale's rules (game_modes_engine) */
struct game_engine *royale_engine_get(struct game_engine const *slayer);
/* a player's unit spawned (game_modes_postspawn) */
void royale_postspawn(long player_index);
/* whether the host spawns a player now (game_engine_should_spawn_player) */
boolean royale_should_spawn(long player_index);
/* the results shown: the game ends (game_engine_should_end_game) */
boolean royale_game_over(void);
/* the state the host sends its clients (game_engine_write_network_state):
Slayer's and Royale's */
long royale_write_network_state(byte *buffer, long size);
boolean royale_read_network_state(byte const *buffer, long size, boolean first);
/* the bytes at the end of the state last written that are the clock: not
part of what decides whether the state changed, and sent anyway every few
seconds (network_distributed.c); 0 when not a Royale game */
long royale_network_state_clock_size(void);
/* a lethal hit on an object (damage.c): TRUE if it downs a player instead,
their unit kept with a little health */
boolean royale_absorb_lethal_damage(long object_index, long attacker_player_index);
/* a player's control this tick (players.c, before unit_control): a downed
player crawls; a held action is seen for revives */
void royale_player_control(long player_index, struct unit_control_data *control);
/* each local player's HUD (hud.c): core's, then each lane's draw */
void royale_draw(short local_player_index);

#endif
