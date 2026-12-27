/* royale_gulag.h: Royale's gulag (port/linux/game/royale_gulag.c)

A player's first death for good sends them to the gulag (once a match, while
the current phase has it open): a walled 1v1 arena in the map's own BSP.
Gulag players fight in pairs, in the order they arrived (never two of a
squad in Glassed), with a pistol each; the first kill wins. The winner
redeploys (the insertion lane's royale_insertion_redeploy); the loser is
eliminated. A player left with no opponent for ROYALE_GULAG_ALONE_SECONDS
wins by default, and a fight that lasts ROYALE_GULAG_FIGHT_SECONDS goes to
the healthier fighter. In Glassed each player in line has their own wait
instead, counted from coming in (royale_gulag_wait_limits): one with nobody
to fight, the line paired to its end, goes back when it ends, even while
others fight. Waiting players watch the fight.

The lane's calls (start, tick, draw and the hooks) are in royale.h; the
queue below is the pure rule, deterministic and free of the engine, so the
harness tests it (tools/harness/tests/test_royale_gulag_queue.py). */
#ifndef HALO_ROYALE_GULAG_H
#define HALO_ROYALE_GULAG_H

#include "royale.h"

#define ROYALE_GULAG_ALONE_SECONDS 20.0f
#define ROYALE_GULAG_FIGHT_SECONDS 60.0f
/* (Glassed's, where the island file says nothing) the longest a player with
nobody to fight waits from coming in, and the wait once the gulag is closed */
#define ROYALE_GULAG_WAIT_SECONDS 45.0f
#define ROYALE_GULAG_CLOSED_WAIT_SECONDS 5.0f
/* a player's wait with no end set yet */
#define ROYALE_GULAG_NO_END 0x7FFFFFFFL
/* the most players in line with nobody to fight: those left once the line is
paired are one squad's */
#define ROYALE_GULAG_MAXIMUM_WAITS 2

enum royale_gulag_event_type
{
	ROYALE_GULAG_EVENT_NONE = 0,
	ROYALE_GULAG_EVENT_FIGHT, /* player[0] and player[1] go into the arena */
	ROYALE_GULAG_EVENT_WIN_BY_DEFAULT, /* player[0] had no opponent in time */
	ROYALE_GULAG_EVENT_TIME_UP, /* the fight of player[0] and player[1] ran out of time */
};

struct royale_gulag_event
{
	short type; /* enum royale_gulag_event_type */
	long player[2];
};

/* the gulag's line and arena: players are datum indices; used is by a
player's absolute index */
struct royale_gulag_queue
{
	long waiting[ROYALE_MAXIMUM_PLAYERS];
	short waiting_count;
	long fighter[2]; /* NONE, NONE when no fight */
	long fight_ticks;
	long alone_ticks;
	/* (Glassed's, the host's) by a player's absolute index: the match tick
	they go back if they have nobody to fight then */
	long wait_end[ROYALE_MAXIMUM_PLAYERS];
	/* (Glassed's) the limit that set it (_royale_gulag_limit_*) */
	byte wait_limit[ROYALE_MAXIMUM_PLAYERS];
	boolean used[ROYALE_MAXIMUM_PLAYERS];
	/* (Glassed's) a player's squad by their absolute index, 0xFF none: a
	fighter's opponent is the first in line who is not their squadmate.
	None given (Royale's), anyone fights anyone */
	byte squad[ROYALE_MAXIMUM_PLAYERS];
};

/* (Glassed's) the match tick, and in ticks the longest wait from coming in
and the wait while nobody fights; whether the gulag has closed, when both are
the closed wait */
struct royale_gulag_clocks
{
	long now;
	long longest;
	long empty;
	boolean closed;
};

/* which limit set a wait's end */
enum
{
	_royale_gulag_limit_long = 0,
	_royale_gulag_limit_empty,
	_royale_gulag_limit_closed
};

/* (Glassed's) the players in line with nobody to fight, as the host sends
them */
struct royale_gulag_waits
{
	short count;
	long player[ROYALE_GULAG_MAXIMUM_WAITS];
	long end[ROYALE_GULAG_MAXIMUM_WAITS]; /* the match tick each goes back */
};

void royale_gulag_queue_reset(struct royale_gulag_queue *queue);
/* a player's first death for good: TRUE (and in line) if the gulag is open
and they haven't used it */
boolean royale_gulag_queue_enter(struct royale_gulag_queue *queue, long player_index, boolean open);
/* once a tick: at most one event (a fight starts, a default win, time up).
With no clocks (Royale's) the first in line wins by default after
alone_limit_ticks with no fight on. With clocks (Glassed's) each one in line
has their own end, which only comes nearer, and one with nobody to fight goes
back at it, fight or no fight */
void royale_gulag_queue_step(struct royale_gulag_queue *queue, long alone_limit_ticks, long fight_limit_ticks,
	struct royale_gulag_clocks const *clocks, struct royale_gulag_event *event);
/* (Glassed's) the two waits in seconds, by the surges started and whether the
gulag has closed */
void royale_gulag_wait_limits(struct royale_glassed_config const *glassed, short surges_started, boolean closed,
	real *longest, real *empty);
/* the whole line paired, as the fights will come: the first in line with the
first one behind who is not their squadmate, and so on. For each place in the
line, the fights before theirs (0: the next to start), NONE for one with
nobody to fight; fights_before holds ROYALE_MAXIMUM_PLAYERS */
void royale_gulag_queue_plan(struct royale_gulag_queue const *queue, short *fights_before);
/* (Glassed's) the waits of the line's players with nobody to fight and an end
set, the first ROYALE_GULAG_MAXIMUM_WAITS of them; returns how many there are */
short royale_gulag_waits_note(struct royale_gulag_queue const *queue, struct royale_gulag_waits *waits);
/* their bytes for the host's state: the count, then each one's absolute index
and end; the bytes written, 0 if size is too small */
long royale_gulag_waits_write(struct royale_gulag_waits const *waits, byte *buffer, long size);
/* a client's read of them: the bytes read, NONE if not valid; a player not
here yet is left out */
long royale_gulag_waits_read(byte const *buffer, long size, long (*player_of_slot)(long slot),
	struct royale_gulag_waits *waits);
/* a fighter died: the fight is over and their opponent (returned) won;
NONE if they weren't fighting */
long royale_gulag_queue_fighter_died(struct royale_gulag_queue *queue, long player_index);
/* a player left the game: out of line, or out of the fight (their opponent,
returned, wins); NONE otherwise */
long royale_gulag_queue_leave(struct royale_gulag_queue *queue, long player_index);
/* the line and the fight for the host's state: players by absolute index, the
fight's start as a match time (now: the match time; the fight's ticks are now
less it); the bytes written, 0 if size is too small */
long royale_gulag_queue_write(struct royale_gulag_queue const *queue, long now, byte *buffer, long size);
/* a client's read of it: the bytes read, NONE if not valid; the players
from their absolute index (player_of_slot, NONE: not here yet, left out),
fight_start the fight's match time */
long royale_gulag_queue_read(byte const *buffer, long size, long (*player_of_slot)(long slot),
	struct royale_gulag_queue *queue, long *fight_start);
/* a fighter's opponent, NONE if not fighting; the fighter's side (0, 1) or
NONE; a waiting player's place in line (0 next) or NONE */
long royale_gulag_queue_opponent(struct royale_gulag_queue const *queue, long player_index);
short royale_gulag_queue_side(struct royale_gulag_queue const *queue, long player_index);
short royale_gulag_queue_place(struct royale_gulag_queue const *queue, long player_index);

/* the gulag takes new players: the map has an arena, and Royale's in
insertion and play (it closes for the endgame); Glassed's (glassed) in
insertion, play and the endgame alike until its closing surge has started
(surge_closed) */
boolean royale_gulag_open_rule(boolean have_arena, enum royale_phase phase, boolean glassed, boolean surge_closed);

#endif
