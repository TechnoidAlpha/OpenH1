/* glassed_screen.h: Glassed's screen, its data: the map's markers, the supply pods' call-out, the squad's tags and pings (port/linux/game/glassed_screen.c)

Nothing here draws a map. The map model is plain data a drawing can read:
each marker's place in map coordinates (0 to 1 over Glassed's land box: u
from its west edge to its east, v from its north edge to its south, so
that the north is up), built from state every machine has. The pods'
call-out (a warning line, then a line with the distance and the way, and
the waypoint arrow on the pod until a little after it lands) is worked out
on every machine from the loot's plan and the match clock: nothing is
sent. Every rule a test needs is a plain function of plain values
(tools/harness/tests/test_glassed_screen.py). Glassed alone: in any other
game all of it is off. */
#ifndef HALO_GLASSED_SCREEN_H
#define HALO_GLASSED_SCREEN_H

#include "cseries.h"
#include "math/real_math.h"

struct royale_map_config;

/* ---------- the map model */

enum glassed_screen_marker_kind
{
	GLASSED_SCREEN_MARKER_YOU = 0, /* the viewer, with their facing */
	GLASSED_SCREEN_MARKER_SQUAD, /* a squad member, never the viewer */
	GLASSED_SCREEN_MARKER_BEACON,
	GLASSED_SCREEN_MARKER_GULAG, /* the gulag's centre */
	GLASSED_SCREEN_MARKER_POD, /* a supply pod's spot */
	GLASSED_SCREEN_MARKER_HUNTERS, /* the boss's units while they live */
	GLASSED_SCREEN_MARKER_PRIZE, /* their prize, while it lies there */
	NUMBER_OF_GLASSED_SCREEN_MARKER_KINDS
};

/* a marker's flags (by its kind) */
enum
{
	GLASSED_SCREEN_BEACON_TAKEN_BIT = 0, /* the fire took it */
	GLASSED_SCREEN_BEACON_CALLED_BIT, /* a call is being held at it */
	GLASSED_SCREEN_BEACON_SPENT_BIT, /* the viewer's squad's call is spent */
	GLASSED_SCREEN_GULAG_CLOSED_BIT = 0,
	GLASSED_SCREEN_SQUAD_DOWNED_BIT = 0
};

/* a pod's state, from the loot's plan and the match clock */
enum glassed_screen_pod_state
{
	GLASSED_SCREEN_POD_WAITING = 0, /* before its fall (seconds: to it, NONE before PLAY) */
	GLASSED_SCREEN_POD_FALLING,
	GLASSED_SCREEN_POD_LANDED
};

/* the fire as the map draws it */
enum glassed_screen_fire
{
	GLASSED_SCREEN_FIRE_NONE = 0, /* no beam, or a line's (no ring) */
	GLASSED_SCREEN_FIRE_RING, /* a ring about its point, of a radius now and at its target */
	GLASSED_SCREEN_FIRE_ALL /* the ring's sweep done: everything is glassed */
};

#define GLASSED_SCREEN_MAXIMUM_SQUAD 4
#define GLASSED_SCREEN_MAXIMUM_BEACONS 8
#define GLASSED_SCREEN_MAXIMUM_PODS 3
#define GLASSED_SCREEN_MAXIMUM_HUNTERS 2
#define GLASSED_SCREEN_MAXIMUM_MARKERS (2 + GLASSED_SCREEN_MAXIMUM_SQUAD + GLASSED_SCREEN_MAXIMUM_BEACONS + \
	GLASSED_SCREEN_MAXIMUM_PODS + GLASSED_SCREEN_MAXIMUM_HUNTERS + 1)

struct glassed_screen_marker
{
	short kind; /* enum glassed_screen_marker_kind */
	short index; /* the beacon's, the pod's, the boss unit's (0 the first Hunter, as glassed_ai.c counts them,
		a dead one's passed over); a squad member's slot */
	real u;
	real v;
	real facing; /* (you) radians, the world's: 0 east, a quarter turn north */
	short flags;
	short state; /* (a pod) enum glassed_screen_pod_state */
	short seconds; /* (a pod) to its fall, NONE if not known */
};

struct glassed_screen_model
{
	short fire; /* enum glassed_screen_fire */
	real ring_u; /* the ring's point */
	real ring_v;
	real radius; /* world units: the fire's reach now, and at its target */
	real target_radius;
	/* what this match has for the viewer, for the key's rows and the map's
	words: a gulag, a squad-mate for a beacon to bring back, the Covenant's
	Hunters (alive or not), and their prize lying there */
	boolean have_gulag;
	boolean have_squadmate;
	boolean have_hunters;
	boolean have_prize;
	short count;
	struct glassed_screen_marker markers[GLASSED_SCREEN_MAXIMUM_MARKERS];
};

/* what the model is built from: plain values the game gathers each time
(glassed_screen_model_build) */
struct glassed_screen_input
{
	real land_minimum[2]; /* x, y */
	real land_maximum[2];
	/* the viewer: their slot, and whether they have a living unit (its place
	and facing) */
	long viewer_slot;
	boolean viewer_living;
	real viewer_x;
	real viewer_y;
	real viewer_facing;
	/* the viewer's squad, the viewer among them, each with a living unit or
	not */
	short squad_count;
	long squad_slot[GLASSED_SCREEN_MAXIMUM_SQUAD];
	boolean squad_living[GLASSED_SCREEN_MAXIMUM_SQUAD];
	boolean squad_downed[GLASSED_SCREEN_MAXIMUM_SQUAD];
	real squad_x[GLASSED_SCREEN_MAXIMUM_SQUAD];
	real squad_y[GLASSED_SCREEN_MAXIMUM_SQUAD];
	/* the fire: the beam runs, is a ring, its sweep is done; the ring's
	point and the margin at it now and at its target (the margin is the
	distance less the reach: at the point itself, minus the reach) */
	boolean fire_running;
	boolean fire_ring;
	boolean fire_done;
	real ring_x;
	real ring_y;
	real ring_margin;
	real ring_target_margin;
	/* the beacons, drawn for a viewer with a squad-mate
	(glassed_screen_has_squadmate), and for any other where a call is held */
	boolean have_squadmate;
	short beacon_count;
	real beacon_x[GLASSED_SCREEN_MAXIMUM_BEACONS];
	real beacon_y[GLASSED_SCREEN_MAXIMUM_BEACONS];
	boolean beacon_taken[GLASSED_SCREEN_MAXIMUM_BEACONS];
	boolean beacon_called[GLASSED_SCREEN_MAXIMUM_BEACONS];
	boolean squad_call_spent;
	/* the gulag, if the match has one: its centre, closed or not */
	boolean have_gulag;
	real gulag_x;
	real gulag_y;
	boolean gulag_closed;
	/* the pods: each one's spot, its fall's start (NONE before PLAY), the
	match clock, a fall's length and a second's ticks */
	short pod_count;
	real pod_x[GLASSED_SCREEN_MAXIMUM_PODS];
	real pod_y[GLASSED_SCREEN_MAXIMUM_PODS];
	long pod_fall_start[GLASSED_SCREEN_MAXIMUM_PODS];
	long now;
	long fall_ticks;
	long ticks_per_second;
	/* the boss's units: whether this match has them (the gametype's COVENANT
	on), each one's place, and whether it lives */
	boolean have_hunters;
	short hunter_count;
	real hunter_x[GLASSED_SCREEN_MAXIMUM_HUNTERS];
	real hunter_y[GLASSED_SCREEN_MAXIMUM_HUNTERS];
	boolean hunter_living[GLASSED_SCREEN_MAXIMUM_HUNTERS];
	/* their prize, while it lies there (glassed_ai_prize_place) */
	boolean have_prize;
	real prize_x;
	real prize_y;
};

/* a world point in map coordinates (glassed_screen.h's top); FALSE (and
nothing set) for a land box with no size */
boolean glassed_screen_map_point(real const *land_minimum, real const *land_maximum, real x, real y, real *u,
	real *v);
/* the fire as the map draws it, and its reach now and at its target (0
unless a ring's) */
short glassed_screen_fire(boolean running, boolean ring, boolean done, real margin, real target_margin,
	real *radius, real *target_radius);
/* a pod's state at the tick now, and the whole seconds to its fall while it
waits (NONE before its fall is known) */
short glassed_screen_pod_state(long now, long fall_start, long fall_ticks, long ticks_per_second, short *seconds);
/* the viewer has a squad-mate for a beacon to bring back (pure): until the
squads are drawn, everyone, unless each squad is one player's (solos); after,
one with a mate who is not out
for good (down, watching and in the gulag still count) */
boolean glassed_screen_has_squadmate(boolean drawn, boolean solos, boolean mate);
/* the model from the input (pure) */
void glassed_screen_model_make(struct glassed_screen_input const *input, struct glassed_screen_model *model);
/* the model of a local player's view now (FALSE, the model empty, outside
a Glassed game in its match) */
boolean glassed_screen_model_build(short local_player_index, struct glassed_screen_model *model);

/* ---------- the pods' call-out */

/* the warning: this long before a pod's fall (ENDGAME drops every pod still
waiting at once: their warning then comes as they start to fall, once for
all of them, glassed_screen_pods_unwarned) */
#define GLASSED_SCREEN_POD_WARNING_SECONDS 5
/* the arrow stays on the pod's spot this long after it lands */
#define GLASSED_SCREEN_POD_ARROW_AFTER_SECONDS 5
/* within this, the fall's line says the pod is overhead (metres) */
#define GLASSED_SCREEN_POD_OVERHEAD_METRES 5

enum glassed_screen_pod_line
{
	GLASSED_SCREEN_POD_LINE_NONE = 0,
	GLASSED_SCREEN_POD_LINE_WARNING,
	GLASSED_SCREEN_POD_LINE_FALL
};

/* a pod's fall's start as the loot works it out (royale_loot_pod_fall_start)
and the start it was planned for (PLAY's start and its drop), both NONE
outside PLAY and ENDGAME, from the match clock, the phase (enum
royale_phase), its ticks so far, PLAY's start and the pod's drop (pure) */
void glassed_screen_pod_fall(long now, short phase, long phase_time, long play_start, long drop_ticks,
	long *fall_start, long *planned);

/* the call-out's lines each pod has had, and whether this machine has had
a tick in PLAY or ENDGAME */
struct glassed_screen_callout
{
	boolean seen;
	boolean warned[GLASSED_SCREEN_MAXIMUM_PODS];
	boolean called[GLASSED_SCREEN_MAXIMUM_PODS];
};

/* one tick of the call-out (pure): each pod's fall's start and the line due
for it now (enum glassed_screen_pod_line), the lines had kept. On this
machine's first tick in PLAY or ENDGAME (a machine that joins late has
LOBBY's until the host's state comes), a pod already landed (fall_ticks
after its fall) is passed over with no line */
void glassed_screen_callout_step(struct glassed_screen_callout *callout, long now, short phase, long phase_time,
	long play_start, long const *drop_ticks, short pod_count, long warning_ticks, long fall_ticks, long *fall_start,
	short *lines);

/* the line due for a pod at the tick now: its fall's start as the loot has
it (royale_loot_pod_fall_start: NONE before PLAY, ENDGAME's start if that
comes first), the start it was planned for (PLAY's start and its drop,
NONE before PLAY), the warning's ticks, and the lines it has had. The
fall's line comes on the first tick the clock reaches the fall's start,
the tick the loot's crate starts to fall */
short glassed_screen_pod_line(long now, long fall_start, long planned, long warning_ticks, boolean warned,
	boolean called);
/* a fall's line is due (lines) for a pod never warned of (warned: before this
tick's step): the first such pod's index, NONE for none. Its warning's line
goes before the falls' lines, once for them all (a HUD shows four lines) */
short glassed_screen_pods_unwarned(boolean const *warned, short const *lines, short count);
/* the pod's arrow is shown at the tick now: from its warning (or its fall,
if that comes first) until after_ticks past its landing */
boolean glassed_screen_pod_arrow(long now, long fall_start, long planned, long warning_ticks, long fall_ticks,
	long after_ticks);
/* a player in this state (enum royale_player_state) is told of the pods:
alive or down, on the island or riding to it; never a gulag fighter, a
spectator or one out of the game */
boolean glassed_screen_pod_told(short state);
/* the words of a line (glassed_screen.c's glassed_screen_pod_words: 0 the
warning, 1 the distance and the way, 2 overhead) for a pod this far
(metres, not rounded) */
short glassed_screen_pod_word(short line, real metres);
/* the eight ways (0 east, 1 north-east, counterclockwise to 7 south-east)
of a horizontal offset (the world's x east, y north) */
short glassed_screen_way(real dx, real dy);
/* the pod's arrow for a local player's view: whether shown now, and where
(its spot, a little over the ground) */
boolean glassed_screen_pod_arrow_shown(short local_player_index, short pod, real_point3d *position);

/* ---------- the beacon calls */

/* a tone's pulse at a beacon this often while a call is held there
(royale_audio.c keeps one long sound up by them); a call's
line once, after it has been held this long, and only if its squad's last
line was this long ago; a call held this far past its whole hold is stale (a
client whose host has gone quiet) and sounds no tone */
#define GLASSED_SCREEN_CALL_PULSE_TICKS 36
#define GLASSED_SCREEN_CALL_LINE_TICKS 15
#define GLASSED_SCREEN_CALL_AGAIN_TICKS 600
#define GLASSED_SCREEN_CALL_SLACK_TICKS 30
/* the calls held at once (royale.c's) and the squads (royale_rules.h's) */
#define GLASSED_SCREEN_MAXIMUM_CALLS 8
#define GLASSED_SCREEN_MAXIMUM_SQUADS 64

/* a call held, as every machine has it */
struct glassed_screen_call
{
	long slot; /* the caller's */
	short beacon;
	short squad; /* the caller's, NONE if not known */
	long start; /* the match tick it began */
};

/* what this machine has told of the calls: whether it has had a tick in PLAY
or ENDGAME, the calls held at the last tick (known by their caller and start,
never by their place; quiet: held already at that first tick, so never told
or sounded), each squad's last line and each beacon's last tone (NONE none) */
struct glassed_screen_calls
{
	boolean seen;
	short count;
	struct
	{
		long slot;
		long start;
		boolean quiet;
		boolean line_done;
	} held[GLASSED_SCREEN_MAXIMUM_CALLS];
	long squad_line[GLASSED_SCREEN_MAXIMUM_SQUADS];
	long beacon_tone[GLASSED_SCREEN_MAXIMUM_BEACONS];
};

/* the lines and tones due this tick */
struct glassed_screen_call_due
{
	short line_count;
	struct glassed_screen_call line[GLASSED_SCREEN_MAXIMUM_CALLS];
	short tone_count;
	short tone_beacon[GLASSED_SCREEN_MAXIMUM_CALLS];
};

/* nothing told yet */
void glassed_screen_calls_reset(struct glassed_screen_calls *calls);
/* one tick of the calls (pure): from the calls held now (playing: in PLAY or
ENDGAME), the lines and tones due */
void glassed_screen_call_step(struct glassed_screen_calls *calls, long now, boolean playing, long hold_ticks,
	struct glassed_screen_call const *held, short count, struct glassed_screen_call_due *due);
/* a player in this state (enum royale_player_state) of a squad is given a
call's line: one told of the pods, of another squad than the caller's */
boolean glassed_screen_call_told(short viewer_state, short viewer_squad, short caller_squad);

/* ---------- the squad's tags */

/* the squad's players to tag for a viewer: every member but the viewer
(members: the squad's slots, the viewer's among them), the slots into
others; how many */
short glassed_screen_tag_slots(long viewer_slot, long const *members, short member_count, long *others);
/* the players of the viewer's squad but the viewer (player indices), how
many; 0 outside a Glassed game, and for a viewer neither in the fight nor
watching (in the gulag, out or not in the game) */
short glassed_screen_squad_others(long viewer_player_index, long *others, short maximum);

/* ---------- pings */

/* (network_markers.c's) pings are played in this game though it has no
teams: a Glassed game's, for squads */
boolean glassed_screen_pings(void);
/* the player (a player index, or a slot) may not ping now: a Glassed
player not in the fight (a gulag fighter, a spectator, one out or one not
in the game), whose pings would reach no one but themselves */
boolean glassed_screen_ping_refused(long player_index);
/* who sees whose ping in a game without teams (pure): the pinger
themselves; else another of the same squad, both in the fight (in the
Pelican, falling, alive or down: never one in the gulag, watching, out or
not in the game) (the squads as royale.h's, NONE for none; states as enum
royale_player_state) */
boolean glassed_screen_ping_seen(boolean same_player, short pinger_squad, short pinger_state, short viewer_squad,
	short viewer_state);
/* the game's: the viewer sees the pinger's pings (player indices) */
boolean glassed_screen_ping_sees(long pinger_player_index, long viewer_player_index);
/* whose machine is to have a pinger's pings (pure): another of the same
squad's, in the fight or out of it with a way back (watching: a call at a
beacon; in the gulag: a win), who may be in it again while a ping is up. Not
who sees it: glassed_screen_ping_seen says that, each frame */
boolean glassed_screen_ping_kept(short pinger_squad, short viewer_squad, short viewer_state);
/* the game's: the viewer's machine is to have the pinger's pings (player
indices) */
boolean glassed_screen_ping_sent(long pinger_player_index, long viewer_player_index);
/* (a ping's object) the unit is a player of the viewer's squad, so not an
enemy to them */
boolean glassed_screen_ping_squadmate(long viewer_player_index, long unit_index);

/* ---------- the module (royale.c's) */

void glassed_screen_start(struct royale_map_config const *config);
void glassed_screen_reset(void);
/* each tick, after the loot's: the call-out's lines and the model's log */
void glassed_screen_tick(void);

#endif
