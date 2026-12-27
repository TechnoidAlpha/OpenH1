/* glassed_events.h: one line in the log for each thing that happens in a
Glassed match (port/linux/game/glassed_events.c)

The host writes them, in a Glassed game that is really being played (not a
film). A line is "glassed event: " and then key=value pairs, a value one
word. Every line has v (the shape's version), t (the match tick), p (the
ticks since play began, -1 before it) and kind. A player is their slot and
holder (1 the first to have the slot in the match, from the draw on), never
a name. A number not known is -1, a word none. tools/glassed_log.py reads
them.

Nothing here changes the game or takes a random number: it reads the rules'
slot states, compares them with the last ones it saw, and writes what
changed. So it is asked after each change, not once a tick. */
#ifndef HALO_GLASSED_EVENTS_H
#define HALO_GLASSED_EVENTS_H

#include "cseries.h"
#include "math/real_math.h"

struct damage_data;
struct royale_rules;

/* raised when a key changes its meaning; a new key does not raise it */
#define GLASSED_EVENTS_VERSION 1
/* a line's and a word's room */
#define GLASSED_EVENTS_LINE 400
#define GLASSED_EVENTS_WORD 96
/* the gulag's waits, as many as the island file may list */
#define GLASSED_EVENTS_WAITS 8

/* the match as it starts, for its first line */
struct glassed_events_match
{
	unsigned long seed;
	char const *map;
	unsigned long config_hash;
	long network_version;
	boolean solos, gulag, vehicles, covenant, marines, dedicated;
	/* the fire's ring: its point, and its reach at the start and end of its
	sweep (-1 with none) */
	real ring_x, ring_y, reach_near, reach_far;
	/* the island file's [fire] table, in struct royale_glassed_fire's order
	(FALSE: no table), and the sweep's tick its last surge starts at (-1:
	none) */
	boolean fire;
	real fire_table[8];
	long last_surge;
	/* the gulag's waits, seconds, by the surges started (from coming in, and
	while nobody fights), and once it is closed */
	short wait_count, alone_count;
	real waits[GLASSED_EVENTS_WAITS], alones[GLASSED_EVENTS_WAITS];
	real closed_wait;
};

/* who is changing the slots, as a scan is told */
enum
{
	_glassed_events_by_lane = 0,
	/* the rules' own tick: a landing then is the drop's time limit's */
	_glassed_events_by_rules_tick,
	_glassed_events_by_leaver,
	_glassed_events_by_no_unit,
	_glassed_events_by_death
};

/* how one left the gulag, told before they do */
enum
{
	_glassed_events_how_kill = 0,
	_glassed_events_how_time,
	_glassed_events_how_alone,
	_glassed_events_how_quit
};

/* royale.c's: the match's facts, kept until the squads are drawn */
void glassed_events_start(struct glassed_events_match const *match);
/* everything forgotten but the count of rounds */
void glassed_events_reset(void);
/* every slot's state compared with the last seen, and what changed written
(slot_player the player who holds each slot) */
void glassed_events_scan(struct royale_rules const *rules, long const *slot_player, short by);
/* the host's tick's last: a scan, the squads newly placed, and the end */
void glassed_events_tick(struct royale_rules const *rules, long const *slot_player);
/* before a slot's player is taken: another than it had leaves first, their
lines written while they are still theirs */
void glassed_events_holder(struct royale_rules const *rules, long const *slot_player, long slot, long player_index);
/* damage.c's: a blow that killed a unit, before anyone is told of the death
(falling: the damage is of the falling kind) */
void glassed_events_killing_blow(long object_index, struct damage_data const *damage, boolean falling,
	boolean head_hit);
/* a player's death as the game tells it, before the rules move */
void glassed_events_death(struct royale_rules const *rules, long slot, long killer_slot);
/* a beacon's call begun and done; and the slots that hold one now (a call
begun and no longer held was broken) */
void glassed_events_beacon_call(struct royale_rules const *rules, long slot, short beacon);
void glassed_events_beacon_done(struct royale_rules const *rules, long slot);
void glassed_events_beacons_held(struct royale_rules const *rules, long const *slots, short count);
/* the gulag's: two go into the room; and how one is about to leave */
void glassed_events_gulag_fight(struct royale_rules const *rules, long slot_a, long slot_b);
void glassed_events_gulag_how(long slot, short how, long versus);
/* before a slot's way in is written: it has nobody to fight; and, before a
default win, which wait limit ended its wait (long, empty or closed) */
void glassed_events_gulag_odd(long slot, boolean odd);
void glassed_events_gulag_limit(long slot, char const *limit);
/* a Hunter's death (cause: player, fire or other), and the prize's steps
(what: placed, taken, gone or none) */
void glassed_events_hunter(struct royale_rules const *rules, short number, short of, char const *cause, long by,
	real_point3d const *position);
/* the Marines' fight (what: start, real or held; who is near as it becomes
real): held from its start until real */
void glassed_events_fight(struct royale_rules const *rules, char const *what, long slot);
void glassed_events_prize(struct royale_rules const *rules, char const *what, char const *item, long slot, long after,
	real_point3d const *position);

#endif
