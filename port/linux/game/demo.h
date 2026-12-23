/*
DEMO.H

Demos (demo.c, docs/demos.md): every game of this machine recorded as it
plays, its ticks' input and what reached its game state from outside them,
and played again exactly.
*/

#ifndef __HALO_PORT_DEMO_H
#define __HALO_PORT_DEMO_H

struct player_action;

/* each game state allocation, as game_state.c makes it */
void demo_game_state_allocation(char const *name, void const *address, long size);

/* the game state rewritten as a whole outside the ticks: a saved game or a
core loaded, a checkpoint reverted to (game_state.c's after-load
procedures), the map started over (main.c), a new map (game.c) */
void demo_note_state_loaded(void);
void demo_note_new_map(void);

/* the clock's ticks (game_time.c): before a tick's first sub-step, and
once its last has run */
void demo_tick_begin(long tick);
void demo_tick_end(long tick);

/* a tick left open between two of its sub-steps, the frames meanwhile
(game_time.c: game.sim_rate's sub-steps spread over the frames), and the
next of them begun: what the frames put into the game state in between
(a host's netcode dealing a client's reported hits) */
void demo_tick_pause(void);
void demo_substep_resume(short substep_index);
/* a frame's steps all run (after game_time.c's loops of them): the open
tick's state, as its last sub-step left it, is copied now, before anything
else runs; a sub-step run straight after another needs none */
void demo_steps_end(void);

/* the tick's players' input (players.c): TRUE if a demo's playback gave it
(the bots then take no part); else, around the bots' turn, it is recorded */
boolean demo_playback_tick_actions(struct player_action *actions);
void demo_record_tick_actions_begin(void);
void demo_record_tick_actions(struct player_action const *actions);

/* a sub-step past the tick's first (player_control.c's slot): the players'
units' controls as it began and as it ended */
void demo_substep_begin(short substep_index);
void demo_substep_end(short substep_index, short substep_count);
/* in playback, a unit's controls that went down in the running sub-step */
unsigned long demo_playback_pressed_flags(long unit_index);

/* inside a tick, what the netcode puts into the game state from what other
machines sent (a host takes its clients' predictions of their units:
network_distributed.c): recorded as it changed the game state, and in
playback written as it did (the netcode then has nothing to put in) */
void demo_foreign_begin(void);
void demo_foreign_end(void);
/* inside a tick, a choice the netcode makes by what other machines are
there (a host leaves a client's hits to its reports: network_damage.c):
recorded, and in playback the recording's */
boolean demo_decide(boolean decision);
/* ... and a choice the frames' state makes for the tick (whether a
particle waits for a later frame, whose emitter's snapshots the frames
keep: render_interpolation.c), in any game: recorded, and in playback the
recording's */
boolean demo_decide_frames(boolean decision);
/* ... and numbers the tick takes from the frames' state (a unit's
illumination, the lights'): recorded, and in playback the recording's */
void demo_decide_reals(long object_index, real *values, short count);

/* outside the ticks, an event of the netcode's that its code applies to
the game state (a client's hit the host deals: network_damage.c), begun
and ended around that code: recorded as the event at its place among the
frames' differences, and in playback done again there by the same code
(network_damage_deal_recorded). TRUE if it was recorded */
boolean demo_event_begin(char type, void const *bytes, unsigned long size);
void demo_event_end(void);

/* (the host) after a tick, the netcode's work that puts what other machines
sent into the game state (network_distributed.c: the predictions of the
clients whose units it moves after the tick, an OpenCE machine's, or every
client's at 30 ticks a second), begun and ended around it: recorded as the
bytes it changed, an M record before the next tick, which a playback
writes in there, not as a whole game state for each unit it moved */
void demo_netcode_begin(void);
void demo_netcode_end(void);

/* whether a demo is playing (the input of the machine's players, its own
saved games, its recording left alone), and the rate its ticks run at (0
when none is: sim_rate.c) */
boolean demo_playing(void);
boolean demo_playback_saves_recorded(void);
long demo_playback_sim_rate(void);
/* the rules of the recorded game that this machine's settings would
otherwise give a game of its own (network_standard.c): TRUE in a demo's
playback, with the recording's in rules (its header's) */
enum
{
	_demo_rule_enhanced_animations_bit,
	_demo_rule_turns_with_aim_bit,
	_demo_rule_walk_over_pickup_bit,
	_demo_rule_simulation_fixes_bit,
	_demo_rule_vehicle_hijack_bit,
	_demo_rule_ally_weapon_swap_bit,
	/* game.mcc_breadcrumbs: an MCC map's scripts read it
	(mcc_campaign_breadcrumbs_setting) */
	_demo_rule_mcc_breadcrumbs_bit,
};
boolean demo_playback_rules(unsigned long *rules);
/* ... and the dead bodies its game kept (network_standard_max_bodies: the
header's) */
boolean demo_playback_max_bodies(long *bodies);
/* ... and in a host's recording's playback the network game its host had
at each tick (its record, which a rule changed during the game is in:
network_standard_vehicle_hijack); NULL otherwise */
struct network_game *demo_playback_recorded_game(void);
/* the connection the ticks of the demo playing run as (main.c's
game_connection): a co-op game this machine hosted plays its ticks as its
host's, whose code decides the game's co-op parts (network_coop.c, the
co-op files, players.c); FALSE otherwise (the machine's own: a local game) */
boolean demo_playback_connection(short *connection);
/* ... and the network game its ticks read then, the host's as the recording
had it (network_game_globals.c's network_game_get_game: its players, its
co-op switches); NULL otherwise */
struct network_game *demo_playback_network_game(void);

/* each frame (main.c): a demo asked for (demo.play, --demo) started, and
the playback's end */
void demo_frame(boolean main_menu_loaded, real seconds);

/* the clip key: the demo being recorded or played marked here (its last
demo.clip_seconds) */
void demo_bookmark(void);
/* a line of the host's to its bots, applied in the tick (bots_command.c):
recorded where it was, for demo_info.py and the playback's log */
void demo_record_bot_command(char const *line);

/* listeners told as a recording starts (started 1, the demo's file name,
its first tick) and stops (started 0, NULL, its last tick), on the game's
thread, each in the order added; none by default. They are only told:
nothing of the recording or the game changes with them */
typedef void (*demo_recording_listener)(int started, const char *name, long tick);
/* up to DEMO_RECORDING_LISTENERS; one added again (or NULL) is a no-op.
FALSE if the list is full */
#define DEMO_RECORDING_LISTENERS 4
boolean demo_add_recording_listener(demo_recording_listener listener);
void demo_remove_recording_listener(demo_recording_listener listener);
/* (demo_add_recording_listener's other name) */
void demo_set_recording_listener(demo_recording_listener listener);

/* ---------- Theater playback & metadata inspection (port/linux/game/theater.c) */

enum
{
	DEMO_MAXIMUM_BOOKMARKS = 64,
	DEMO_MAXIMUM_HIGHLIGHTS = 128,
	_demo_highlight_bookmark = 0,
	_demo_highlight_kill = 1,
	_demo_highlight_multikill = 2,
	_demo_highlight_death = 3,
	_demo_highlight_objective = 4,
	_demo_highlight_revert = 5,
};

struct demo_highlight
{
	long tick;
	short kind;
	char label[48];
};

struct demo_file_info
{
	char map_name[128];
	char variant_name[64];
	char build[64];
	char incompatible_reason[160];
	long connection;
	long difficulty;
	long rate;
	long local_players;
	long game_type;
	unsigned long length_ticks;
	unsigned long block_count;
	boolean compatible;
	boolean is_multiplayer;
	boolean has_variant;
};

struct demo_playback_status
{
	char path[512];
	char map_name[128];
	char variant_name[64];
	long ticks;
	unsigned long length_ticks;
	long rate;
	long difficulty;
	long connection;
	real speed;
	boolean started;
	boolean paused;
	boolean at_end;
	boolean diverged;
	boolean is_multiplayer;
	long bookmark_count;
	long bookmarks[DEMO_MAXIMUM_BOOKMARKS];
};

/* Inspect a demo's header and block headers for the Theater browser. */
boolean demo_inspect_file(char const *path, struct demo_file_info *info);
/* Start playing a demo from the Theater browser (returns FALSE if unreadable/incompatible). */
boolean demo_play_file(char const *path);
/* Restart the currently playing demo from tick 0. */
void demo_playback_restart(void);
/* Stop playback cleanly and return to the main menu (never quits the app). */
void demo_playback_cancel(void);
/* Re-read demo.record and retention settings after a UI toggle. */
void demo_settings_reload(void);
/* Query current playback state, timeline, bookmarks, and auto-detected highlights. */
boolean demo_playback_get_status(struct demo_playback_status *status);
long demo_playback_get_highlights(struct demo_highlight *out, long maximum);
/* Seek relative to current tick (seconds) or to an exact absolute tick. */
void demo_playback_seek_delta(long seconds);
void demo_playback_seek_to_tick(long target_tick);
void demo_playback_seek_exact(long target_tick);
/* TRUE while exact-tick fast-forward seeking is in progress. */
boolean demo_playback_seeking(void);
/* TRUE while a single-tick step (paused step or offline clip export) is pending. */
boolean demo_playback_stepping(void);
/* Number of simulation ticks to fast-forward immediately on this frame (up to 45), or 0. */
int demo_playback_fast_forward_ticks(void);
/* Set playback speed (clamped to 0.1..8.0) and paused state. */
void demo_playback_set_speed(real speed);
void demo_playback_set_paused(boolean paused);
/* Advance exactly one tick while paused (single-frame step). */
void demo_playback_step_tick(void);

#endif
