/* duel_rules.h: Duel's rounds and line as a state machine of plain data
(port/linux/game/duel_rules.c)

The phases, the round, the line of players waiting, the champion and the
challenger, by player slot (a player's absolute index), with no game state
of its own: duel.c tells it who joins, leaves and dies, and each tick
whether the two fighters have a unit and their health, and does what its
event says (a point given, a unit ended). The host runs it, and sends its
clients what their players' HUDs say (duel_rules_write).
Only basic types (boolean, short, long, real, NONE), so the asset-free
harness compiles it (tools/harness/tests/test_duel_rules.py). */
#ifndef HALO_DUEL_RULES_H
#define HALO_DUEL_RULES_H

#define DUEL_RULES_MAXIMUM_SLOTS 128

enum
{
	/* fewer than two players: everyone held */
	DUEL_RULES_PHASE_WAITING = 0,
	/* the champion and the challenger named; nobody spawns yet */
	DUEL_RULES_PHASE_COUNTDOWN,
	/* the two fighters spawn and fight; the clock runs once both have a unit */
	DUEL_RULES_PHASE_FIGHT,
	/* the round decided; a pause, then the next */
	DUEL_RULES_PHASE_ROUND_OVER
};

/* what duel_rules_step tells duel.c, at most one a tick */
enum
{
	DUEL_RULES_EVENT_NONE = 0,
	/* a round's fighters named (fighter[0] the champion, fighter[1] the challenger) */
	DUEL_RULES_EVENT_COUNTDOWN,
	/* both fighters have a unit: the fight's clock starts */
	DUEL_RULES_EVENT_FIGHT,
	/* the round decided: a point to winner, if not NONE */
	DUEL_RULES_EVENT_ROUND_OVER,
	/* back to waiting: too few players for a round */
	DUEL_RULES_EVENT_WAITING
};

/* why a round ended */
enum
{
	DUEL_RULES_CAUSE_NONE = 0,
	/* one fighter died */
	DUEL_RULES_CAUSE_KILL,
	/* the clock ran out: the healthier fighter wins (the champion on a tie) */
	DUEL_RULES_CAUSE_TIME_UP,
	/* both died on the same tick: no point */
	DUEL_RULES_CAUSE_BOTH_DIED,
	/* a fighter left: the round to the one left in FIGHT, no point in
	COUNTDOWN or with both gone */
	DUEL_RULES_CAUSE_LEFT,
	/* a fighter had no unit in time: no point */
	DUEL_RULES_CAUSE_NO_SPAWN
};

struct duel_rules_timing
{
	long countdown_ticks;
	/* the fight's clock, from the tick both fighters have a unit */
	long fight_ticks;
	/* the longest FIGHT waits for both fighters to have a unit */
	long spawn_wait_ticks;
	long round_over_ticks;
};

struct duel_rules_event
{
	short type;
	short cause;
	long round;
	/* the round's fighters: the champion, the challenger */
	long fighter[2];
	long winner;
	long loser;
	/* time up with the two equally healthy: the champion stays on a tie,
	not as the healthier */
	boolean tie;
};

struct duel_rules
{
	short phase;
	long phase_ticks;
	/* the fight's clock: started once both fighters have had a unit */
	boolean clock_started;
	long clock_ticks;
	/* the rounds begun */
	long round;
	/* the players waiting, the next first */
	long line[DUEL_RULES_MAXIMUM_SLOTS];
	short line_count;
	/* the champion and the challenger, NONE for none */
	long fighter[2];
	/* the round's two as it began (fighter[] changes as they leave) */
	long round_fighter[2];
	/* the last round's winner, NONE for no point */
	long last_winner;
	/* the deaths of each fighter recorded since the last step (in FIGHT
	only), and a fighter gone from the game */
	boolean died[2];
	boolean left;
};

void duel_rules_reset(struct duel_rules *rules);
/* a player in the game: to the back of the line */
void duel_rules_join(struct duel_rules *rules, long slot);
/* a player gone: out of the line, its order kept; a fighter's round the
other's in FIGHT, void in COUNTDOWN */
void duel_rules_leave(struct duel_rules *rules, long slot);
/* a fighter's death, recorded only in FIGHT: no point and no phase here,
duel_rules_step decides */
void duel_rules_died(struct duel_rules *rules, long slot);
/* once a tick, at the host's tick's end: alive[side] whether the fighter
has a living unit, health[side] its shield plus health (any value when it
has none) */
void duel_rules_step(struct duel_rules *rules, struct duel_rules_timing const *timing, boolean const alive[2],
	real const health[2], struct duel_rules_event *event);
/* a player's place in the line (0: next), NONE if not waiting */
short duel_rules_waiting_place(struct duel_rules const *rules, long slot);
/* 0 for the champion, 1 for the challenger, NONE for neither */
short duel_rules_fighter_side(struct duel_rules const *rules, long slot);
/* a fighter with no unit may spawn: in FIGHT, before the clock starts,
not dead this round */
boolean duel_rules_fighter_may_spawn(struct duel_rules const *rules, long slot);
/* the pair of starts (points: x, y, z for each of count) whose distance is
nearest band_low to band_high, ties drawn by the seed and the round; FALSE
with fewer than two */
boolean duel_rules_pick_starts(real const *points, short count, real band_low, real band_high, unsigned long seed,
	long round, short *out_a, short *out_b);

/* ---- what the host sends its clients */

/* the most duel_rules_write takes, and what duel_rules_write_clock does */
#define DUEL_RULES_WRITE_SIZE (13 + DUEL_RULES_MAXIMUM_SLOTS)
#define DUEL_RULES_CLOCK_SIZE 4

/* what changes only with events: the phase, the round, the fighters, the
last round's end and the line; the size written, 0 for no room */
long duel_rules_write(struct duel_rules const *rules, struct duel_rules_event const *end, byte *buffer, long size);
/* read and checked whole: the size read, NONE for what no host sends */
long duel_rules_read(byte const *buffer, long size, struct duel_rules *rules, struct duel_rules_event *end);
/* the phase's ticks and the fight's clock, which every machine counts itself */
long duel_rules_write_clock(struct duel_rules const *rules, byte *buffer, long size);
long duel_rules_read_clock(byte const *buffer, long size, struct duel_rules *rules);
/* (a client) the host's rules taken, sent ahead ticks ago: in the same phase
of the same round its own count is kept while it is within slack ticks */
void duel_rules_take(struct duel_rules *local, struct duel_rules const *host, long ahead, long slack);
/* (a client) a tick passes: the counts alone, the host decides the rest */
void duel_rules_advance(struct duel_rules *rules);

#endif
