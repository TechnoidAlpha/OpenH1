/*
DUEL_RULES.C (test)

The real Duel rules (port/linux/game/duel_rules.c): one life a round,
winner stays on, the loser to the back of the line; every point named by
the step alone (a double death none, time up one, a death outside the
fight none); a fighter who leaves mid-fight gives the one left the round, and
in the countdown voids it; the fight's clock from both fighters' units; the
pair of starts nearest a band; what the host sends a client, read whole or
refused, and the client's own counts.
test_duel_rules.py takes the code (under_test.inc).
*/

#include "harness.h"

#include "under_test.inc"

#define A 1
#define B 2
#define C 3
#define D 4
#define E 5

static struct duel_rules_timing const timing =
{
	3, /* countdown_ticks */
	10, /* fight_ticks */
	5, /* spawn_wait_ticks */
	2, /* round_over_ticks */
};

static struct duel_rules rules;
static long points[DUEL_RULES_MAXIMUM_SLOTS];
static int point_events;

/* one step: alive and health of the champion and the challenger; a point
for each winner the step names, as duel.c gives it */
static struct duel_rules_event step(boolean alive0, boolean alive1, real health0, real health1)
{
	struct duel_rules_event event;
	boolean alive[2];
	real health[2];

	alive[0] = alive0;
	alive[1] = alive1;
	health[0] = health0;
	health[1] = health1;
	duel_rules_step(&rules, &timing, alive, health, &event);
	if (event.type == DUEL_RULES_EVENT_ROUND_OVER && event.winner != NONE)
	{
		points[event.winner]++;
		point_events++;
	}
	return event;
}

static struct duel_rules_event idle(void)
{
	return step(FALSE, FALSE, 0.0f, 0.0f);
}

static void start(void)
{
	memset(points, 0, sizeof(points));
	point_events = 0;
	duel_rules_reset(&rules);
}

/* steps until an event of the type (with no units), at most limit; the event */
static struct duel_rules_event until(short type, int limit)
{
	struct duel_rules_event event;
	int count;

	for (count = 0; count < limit; count++)
	{
		event = idle();
		if (event.type == type)
			return event;
	}
	event.type = DUEL_RULES_EVENT_NONE;
	return event;
}

/* to a round's fight with both fighters spawned and the clock running:
the round's COUNTDOWN event (as it was, if the countdown is on already) */
static struct duel_rules_event to_fight(void)
{
	struct duel_rules_event countdown;
	struct duel_rules_event event;
	int count;

	if (rules.phase == DUEL_RULES_PHASE_COUNTDOWN)
	{
		countdown.type = DUEL_RULES_EVENT_COUNTDOWN;
		countdown.round = rules.round;
		countdown.fighter[0] = rules.fighter[0];
		countdown.fighter[1] = rules.fighter[1];
	}
	else
		countdown = until(DUEL_RULES_EVENT_COUNTDOWN, 20);
	CHECK(countdown.type == DUEL_RULES_EVENT_COUNTDOWN, "no round began");
	for (count = 0; count < 10 && rules.phase != DUEL_RULES_PHASE_FIGHT; count++)
		idle();
	CHECK(rules.phase == DUEL_RULES_PHASE_FIGHT, "no fight (phase %d)", rules.phase);
	event = step(TRUE, TRUE, 1.0f, 1.0f);
	CHECK(event.type == DUEL_RULES_EVENT_FIGHT, "the clock did not start with both units (event %d)", event.type);
	return countdown;
}

static void fighters_are(long champion, long challenger)
{
	CHECK(rules.fighter[0] == champion && rules.fighter[1] == challenger, "fighters %ld vs %ld, not %ld vs %ld",
		rules.fighter[0], rules.fighter[1], champion, challenger);
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("winner-stays")
	{
		struct duel_rules_event event;

		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		duel_rules_join(&rules, C);
		event = to_fight();
		CHECK(event.round == 1 && event.fighter[0] == A && event.fighter[1] == B, "round %ld: %ld vs %ld", event.round,
			event.fighter[0], event.fighter[1]);
		CHECK(duel_rules_waiting_place(&rules, C) == 0, "C next");
		duel_rules_died(&rules, B);
		event = step(TRUE, FALSE, 1.0f, 0.0f);
		CHECK(event.type == DUEL_RULES_EVENT_ROUND_OVER && event.winner == A && event.loser == B &&
			event.cause == DUEL_RULES_CAUSE_KILL, "A beat B (event %d winner %ld cause %d)", event.type, event.winner,
			event.cause);
		CHECK(points[A] == 1 && point_events == 1, "one point to A");
		event = until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		CHECK(event.fighter[0] == A && event.fighter[1] == C && event.round == 2, "next A vs C, not %ld vs %ld",
			event.fighter[0], event.fighter[1]);
		CHECK(duel_rules_waiting_place(&rules, B) == 0 && rules.line_count == 1, "B at the back");
		CHECK(duel_rules_fighter_side(&rules, A) == 0 && duel_rules_fighter_side(&rules, C) == 1 &&
			duel_rules_fighter_side(&rules, B) == NONE, "the sides");
	}
	else CASE("challenger-wins")
	{
		struct duel_rules_event event;

		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, C);
		duel_rules_join(&rules, B);
		to_fight();
		duel_rules_died(&rules, A);
		event = step(FALSE, TRUE, 0.0f, 1.0f);
		CHECK(event.winner == C && event.loser == A, "C beat A");
		CHECK(rules.last_winner == C, "the last winner");
		event = until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		CHECK(event.fighter[0] == C && event.fighter[1] == B, "next C vs B, not %ld vs %ld", event.fighter[0],
			event.fighter[1]);
		CHECK(duel_rules_waiting_place(&rules, A) == 0, "A at the back");
	}
	else CASE("two-players")
	{
		int round;

		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		for (round = 0; round < 4; round++)
		{
			struct duel_rules_event event = to_fight();

			CHECK((event.fighter[0] == A && event.fighter[1] == B) || (event.fighter[0] == B && event.fighter[1] == A),
				"round %d: always A and B (%ld vs %ld)", round, event.fighter[0], event.fighter[1]);
			duel_rules_died(&rules, round % 2 ? A : B);
			event = step(TRUE, TRUE, 1.0f, 1.0f);
			CHECK(event.type == DUEL_RULES_EVENT_ROUND_OVER, "round %d over", round);
		}
		CHECK(points[A] + points[B] == 4, "a point a round");
	}
	else CASE("time-up")
	{
		struct duel_rules_event event;
		int count;

		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		to_fight();
		/* (the clock runs fight_ticks from the FIGHT event) */
		for (count = 1; count < timing.fight_ticks; count++)
			CHECK(step(TRUE, TRUE, 0.5f, 1.2f).type == DUEL_RULES_EVENT_NONE, "nothing at tick %d", count);
		event = step(TRUE, TRUE, 0.5f, 1.2f);
		CHECK(event.type == DUEL_RULES_EVENT_ROUND_OVER && event.cause == DUEL_RULES_CAUSE_TIME_UP,
			"time up (event %d cause %d)", event.type, event.cause);
		CHECK(event.winner == B && event.loser == A, "the healthier wins (%ld)", event.winner);
		CHECK(!event.tie, "the healthier's time up is no tie");
		CHECK(rules.phase == DUEL_RULES_PHASE_ROUND_OVER, "the round over in the same step");
		/* (the host ends the loser's unit: that death arrives after) */
		duel_rules_died(&rules, A);
		event = until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		CHECK(points[B] == 1 && points[A] == 0 && point_events == 1, "exactly one point (B %ld, A %ld, %d given)",
			points[B], points[A], point_events);
		/* (a tie: the champion, now B) */
		CHECK(event.fighter[0] == B && event.fighter[1] == A, "B the champion (%ld vs %ld)", event.fighter[0],
			event.fighter[1]);
		to_fight();
		for (count = 0; count < timing.fight_ticks && event.type != DUEL_RULES_EVENT_ROUND_OVER; count++)
			event = step(TRUE, TRUE, 0.8f, 0.8f);
		CHECK(event.type == DUEL_RULES_EVENT_ROUND_OVER && event.winner == B, "a tie goes to the champion (%ld)",
			event.winner);
		CHECK(event.tie, "the equal healths' time up marked as a tie");
		CHECK(points[B] == 2 && point_events == 2, "one point for the tie's round");
	}
	else CASE("time-up-one-point")
	{
		struct duel_rules_event event;
		int count;

		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		duel_rules_join(&rules, C);
		to_fight();
		event.type = DUEL_RULES_EVENT_NONE;
		for (count = 0; count < timing.fight_ticks && event.type != DUEL_RULES_EVENT_ROUND_OVER; count++)
			event = step(TRUE, TRUE, 0.5f, 1.2f);
		CHECK(event.type == DUEL_RULES_EVENT_ROUND_OVER && event.cause == DUEL_RULES_CAUSE_TIME_UP && event.winner == B,
			"the fight ended in a time up for B (event %d cause %d winner %ld)", event.type, event.cause, event.winner);
		/* (the host ends the loser's unit after the time up: its death, then the
		next step, when the loser has no unit; the point count is checked
		first) */
		duel_rules_died(&rules, A);
		step(FALSE, TRUE, 0.0f, 1.2f);
		CHECK(point_events == 1 && points[B] == 1 && points[A] == 0,
			"exactly one point for a time up (B %ld, A %ld, %d given)", points[B], points[A], point_events);
		event = until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		CHECK(point_events == 1, "still one point at the next round (%d given)", point_events);
		CHECK(event.fighter[0] == B && event.fighter[1] == C && duel_rules_waiting_place(&rules, A) == 0,
			"B vs C next, A at the back (%ld vs %ld)", event.fighter[0], event.fighter[1]);
	}
	else CASE("both-die")
	{
		struct duel_rules_event event;

		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		duel_rules_join(&rules, C);
		to_fight();
		/* (the engine reports each death in turn, then the step) */
		duel_rules_died(&rules, A);
		duel_rules_died(&rules, B);
		event = step(FALSE, FALSE, 0.0f, 0.0f);
		CHECK(event.type == DUEL_RULES_EVENT_ROUND_OVER && event.cause == DUEL_RULES_CAUSE_BOTH_DIED &&
			event.winner == NONE, "both died (cause %d winner %ld)", event.cause, event.winner);
		CHECK(point_events == 0 && points[A] == 0 && points[B] == 0, "no point (A %ld B %ld)", points[A], points[B]);
		event = until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		CHECK(event.fighter[0] == A && event.fighter[1] == C, "the champion stays: %ld vs %ld", event.fighter[0],
			event.fighter[1]);
		CHECK(duel_rules_waiting_place(&rules, B) == 0, "the challenger at the back");
	}
	else CASE("leave-fighter")
	{
		struct duel_rules_event event;

		/* (the challenger quits mid-fight: the round and the point to the one
		left, who stays; the leaver goes to no line) */
		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		duel_rules_join(&rules, C);
		to_fight();
		duel_rules_leave(&rules, B);
		event = step(TRUE, FALSE, 1.0f, 0.0f);
		CHECK(event.type == DUEL_RULES_EVENT_ROUND_OVER && event.cause == DUEL_RULES_CAUSE_LEFT &&
			event.winner == A, "the one left wins (cause %d winner %ld)", event.cause, event.winner);
		CHECK(event.loser == B, "the one who left lost it (%ld)", event.loser);
		CHECK(rules.last_winner == A && points[A] == 1 && point_events == 1, "one point to the one left (%d given)",
			point_events);
		/* (the leaver's unit dies after, in the same tick's objects) */
		duel_rules_died(&rules, B);
		event = until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		CHECK(event.fighter[0] == A && event.fighter[1] == C && event.round == 2, "the next in line steps up: %ld vs %ld",
			event.fighter[0], event.fighter[1]);
		CHECK(duel_rules_waiting_place(&rules, B) == NONE && rules.line_count == 0, "B gone");
		/* (the champion quits before either has a unit: the fight has begun) */
		duel_rules_join(&rules, D);
		while (rules.phase != DUEL_RULES_PHASE_FIGHT)
			idle();
		duel_rules_leave(&rules, A);
		event = idle();
		CHECK(event.cause == DUEL_RULES_CAUSE_LEFT && event.winner == C && event.loser == A,
			"the challenger left wins (cause %d winner %ld loser %ld)", event.cause, event.winner, event.loser);
		event = until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		CHECK(event.fighter[0] == C && event.fighter[1] == D, "C the champion: %ld vs %ld", event.fighter[0],
			event.fighter[1]);
		CHECK(point_events == 2 && points[C] == 1, "one point each (%d given)", point_events);
	}
	else CASE("leave-countdown")
	{
		struct duel_rules_event event;

		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		duel_rules_join(&rules, C);
		until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		/* (nobody has fought: no point; the one left stays, the next steps up) */
		duel_rules_leave(&rules, A);
		event = idle();
		CHECK(event.type == DUEL_RULES_EVENT_ROUND_OVER && event.cause == DUEL_RULES_CAUSE_LEFT &&
			event.winner == NONE && event.loser == NONE, "void in the countdown (winner %ld loser %ld)", event.winner,
			event.loser);
		fighters_are(B, NONE);
		event = until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		CHECK(event.fighter[0] == B && event.fighter[1] == C, "B stays: %ld vs %ld", event.fighter[0], event.fighter[1]);
		CHECK(point_events == 0, "no point (%d given)", point_events);
	}
	else CASE("leave-with-death")
	{
		int way;

		/* (a death and a leave in one tick: the round is the one left's, whoever
		died and whichever side left) */
		for (way = 0; way < 4; way++)
		{
			long leaver = way & 1 ? A : B;
			long left = way & 1 ? B : A;
			struct duel_rules_event event;

			start();
			duel_rules_join(&rules, A);
			duel_rules_join(&rules, B);
			to_fight();
			duel_rules_died(&rules, way & 2 ? left : leaver);
			duel_rules_leave(&rules, leaver);
			event = step(FALSE, FALSE, 0.0f, 0.0f);
			CHECK(event.cause == DUEL_RULES_CAUSE_LEFT && event.winner == left && event.loser == leaver &&
				point_events == 1, "way %d: the one left's round (cause %d winner %ld loser %ld, %d given)", way, event.cause,
				event.winner, event.loser, point_events);
			event = until(DUEL_RULES_EVENT_WAITING, 10);
			CHECK(event.type == DUEL_RULES_EVENT_WAITING && point_events == 1, "way %d: still one point", way);
		}
	}
	else CASE("leave-both")
	{
		struct duel_rules_event event;

		/* (two players of one machine, gone in one tick) */
		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		duel_rules_join(&rules, C);
		duel_rules_join(&rules, D);
		to_fight();
		duel_rules_leave(&rules, A);
		duel_rules_leave(&rules, B);
		event = step(FALSE, FALSE, 0.0f, 0.0f);
		CHECK(event.type == DUEL_RULES_EVENT_ROUND_OVER && event.cause == DUEL_RULES_CAUSE_LEFT &&
			event.winner == NONE && event.loser == NONE && point_events == 0, "both gone: no point (winner %ld loser %ld)",
			event.winner, event.loser);
		event = until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		CHECK(event.fighter[0] == C && event.fighter[1] == D, "the next two: %ld vs %ld", event.fighter[0],
			event.fighter[1]);
	}
	else CASE("leave-last")
	{
		struct duel_rules_event event;
		int count;

		/* (the only opponent quits: the point, then the wait, then whoever comes) */
		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		to_fight();
		duel_rules_leave(&rules, B);
		CHECK(step(TRUE, FALSE, 1.0f, 0.0f).winner == A, "A's round");
		event = until(DUEL_RULES_EVENT_WAITING, 10);
		CHECK(event.type == DUEL_RULES_EVENT_WAITING && event.fighter[0] == A && event.fighter[1] == NONE,
			"A waits alone (event %d, %ld vs %ld)", event.type, event.fighter[0], event.fighter[1]);
		for (count = 0; count < 50; count++)
			CHECK(idle().type == DUEL_RULES_EVENT_NONE && rules.phase == DUEL_RULES_PHASE_WAITING, "waits on at %d", count);
		duel_rules_join(&rules, C);
		event = idle();
		CHECK(event.type == DUEL_RULES_EVENT_COUNTDOWN && event.fighter[0] == A && event.fighter[1] == C && event.round == 2,
			"A vs C, round 2 (event %d, %ld vs %ld, round %ld)", event.type, event.fighter[0], event.fighter[1], event.round);
		CHECK(point_events == 1, "one point (%d given)", point_events);
	}
	else CASE("leave-round-over")
	{
		struct duel_rules_event event;

		/* (the round's winner quits in the pause after it: the point given
		stays the only one, and the loser, first in line, is left alone) */
		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		to_fight();
		duel_rules_died(&rules, B);
		CHECK(step(TRUE, FALSE, 1.0f, 0.0f).winner == A, "A's round");
		duel_rules_leave(&rules, A);
		event = until(DUEL_RULES_EVENT_WAITING, 10);
		CHECK(event.type == DUEL_RULES_EVENT_WAITING && event.fighter[0] == B && event.fighter[1] == NONE,
			"B waits alone (event %d, %ld vs %ld)", event.type, event.fighter[0], event.fighter[1]);
		CHECK(point_events == 1 && points[B] == 0, "no point for a quit between rounds (%d given)", point_events);
		/* (and the last: nobody at all) */
		duel_rules_leave(&rules, B);
		CHECK(idle().type == DUEL_RULES_EVENT_NONE, "nobody, nothing said");
		fighters_are(NONE, NONE);
	}
	else CASE("leave-waiting")
	{
		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		duel_rules_join(&rules, C);
		duel_rules_join(&rules, D);
		duel_rules_join(&rules, E);
		to_fight();
		duel_rules_leave(&rules, D);
		CHECK(rules.line_count == 2 && duel_rules_waiting_place(&rules, C) == 0 &&
			duel_rules_waiting_place(&rules, E) == 1, "C then E (count %d, C %d, E %d)", rules.line_count,
			duel_rules_waiting_place(&rules, C), duel_rules_waiting_place(&rules, E));
		CHECK(rules.phase == DUEL_RULES_PHASE_FIGHT && !rules.left, "the fight goes on");
		fighters_are(A, B);
	}
	else CASE("join")
	{
		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		duel_rules_join(&rules, C);
		to_fight();
		duel_rules_join(&rules, D);
		CHECK(duel_rules_waiting_place(&rules, C) == 0 && duel_rules_waiting_place(&rules, D) == 1, "D at the back");
		duel_rules_join(&rules, C);
		duel_rules_join(&rules, A);
		CHECK(rules.line_count == 2, "no one twice, no fighter in line (%d)", rules.line_count);
		duel_rules_join(&rules, DUEL_RULES_MAXIMUM_SLOTS);
		duel_rules_join(&rules, NONE);
		CHECK(rules.line_count == 2, "a slot out of range");
	}
	else CASE("outside-fight")
	{
		struct duel_rules_event event;
		int count;

		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		event = until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		/* (a death in the countdown: a unit left from the round before) */
		duel_rules_died(&rules, A);
		for (count = 0; count < 10 && rules.phase != DUEL_RULES_PHASE_FIGHT; count++)
			idle();
		event = step(TRUE, TRUE, 1.0f, 1.0f);
		CHECK(event.type == DUEL_RULES_EVENT_FIGHT, "the fight starts (event %d)", event.type);
		duel_rules_died(&rules, B);
		event = step(TRUE, FALSE, 1.0f, 0.0f);
		CHECK(event.winner == A && point_events == 1, "A's point");
		/* (the survivor ended at the round's end: a death in ROUND_OVER) */
		duel_rules_died(&rules, A);
		event = to_fight();
		for (count = 0; count < 3; count++)
			CHECK(step(TRUE, TRUE, 1.0f, 1.0f).type == DUEL_RULES_EVENT_NONE, "the fight goes on at %d", count);
		CHECK(point_events == 1 && points[A] == 1 && points[B] == 0, "no point outside the fight (%d given)",
			point_events);
	}
	else CASE("late-spawn")
	{
		struct duel_rules_event event;
		int count;
		int ticks;

		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		for (count = 0; count < 10 && rules.phase != DUEL_RULES_PHASE_FIGHT; count++)
			idle();
		CHECK(rules.phase == DUEL_RULES_PHASE_FIGHT, "the fight");
		/* (the challenger's spawn waits three ticks) */
		for (count = 0; count < 3; count++)
			CHECK(step(TRUE, FALSE, 1.0f, 0.0f).type == DUEL_RULES_EVENT_NONE, "nothing while one has no unit");
		event = step(TRUE, TRUE, 1.0f, 1.0f);
		CHECK(event.type == DUEL_RULES_EVENT_FIGHT, "the clock starts with both units (event %d)", event.type);
		for (ticks = 1; ticks <= 2 * timing.fight_ticks; ticks++)
		{
			event = step(TRUE, TRUE, 1.0f, 1.0f);
			if (event.type == DUEL_RULES_EVENT_ROUND_OVER)
				break;
		}
		CHECK(event.cause == DUEL_RULES_CAUSE_TIME_UP && ticks == timing.fight_ticks,
			"time up %d ticks after both had a unit, not %ld", ticks, timing.fight_ticks);
		/* (no unit in time: void, no point, the one without to the back) */
		until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		fighters_are(A, B);
		for (count = 0; count < 10 && rules.phase != DUEL_RULES_PHASE_FIGHT; count++)
			idle();
		for (count = 0; count < 2 * timing.spawn_wait_ticks; count++)
		{
			event = step(FALSE, TRUE, 0.0f, 1.0f);
			if (event.type != DUEL_RULES_EVENT_NONE)
				break;
		}
		CHECK(event.type == DUEL_RULES_EVENT_ROUND_OVER && event.cause == DUEL_RULES_CAUSE_NO_SPAWN &&
			event.winner == NONE, "void with no unit in time (event %d cause %d)", event.type, event.cause);
		CHECK(count + 1 == timing.spawn_wait_ticks, "after the wait (%d)", count + 1);
		fighters_are(B, NONE);
		CHECK(duel_rules_waiting_place(&rules, A) == 0 && point_events == 1, "A to the back, no point for the void");
	}
	else CASE("spawn-rule")
	{
		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		duel_rules_join(&rules, C);
		until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		CHECK(!duel_rules_fighter_may_spawn(&rules, A), "not in the countdown");
		while (rules.phase != DUEL_RULES_PHASE_FIGHT)
			idle();
		CHECK(duel_rules_fighter_may_spawn(&rules, A) && duel_rules_fighter_may_spawn(&rules, B), "the fighters spawn");
		CHECK(!duel_rules_fighter_may_spawn(&rules, C), "not one waiting");
		/* (the champion falls to their death before the challenger spawns: no
		second life before the step decides) */
		step(TRUE, FALSE, 1.0f, 0.0f);
		duel_rules_died(&rules, A);
		CHECK(!duel_rules_fighter_may_spawn(&rules, A), "a fighter dead this round");
		CHECK(step(FALSE, TRUE, 0.0f, 1.0f).winner == B, "B wins");
		CHECK(!duel_rules_fighter_may_spawn(&rules, B), "not once the round is over");
		to_fight();
		CHECK(!duel_rules_fighter_may_spawn(&rules, B) && !duel_rules_fighter_may_spawn(&rules, C),
			"not once the clock runs");
	}
	else CASE("early-death")
	{
		struct duel_rules_event event;

		/* (a death in FIGHT before the clock starts scores for the other fighter, though the
		other has no unit yet) */
		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		duel_rules_join(&rules, C);
		until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		while (rules.phase != DUEL_RULES_PHASE_FIGHT)
			idle();
		step(TRUE, FALSE, 1.0f, 0.0f);
		duel_rules_died(&rules, A);
		event = step(FALSE, FALSE, 0.0f, 0.0f);
		CHECK(event.type == DUEL_RULES_EVENT_ROUND_OVER && event.cause == DUEL_RULES_CAUSE_KILL && event.winner == B &&
			point_events == 1 && points[B] == 1, "a death before the clock scores for the other (event %d cause %d "
			"winner %ld, %d given)", event.type, event.cause, event.winner, point_events);
		event = until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		CHECK(event.fighter[0] == B && event.fighter[1] == C && duel_rules_waiting_place(&rules, A) == 0,
			"B vs C next, A at the back (%ld vs %ld)", event.fighter[0], event.fighter[1]);
	}
	else CASE("start-pair")
	{
		/* along x: pairs 10, 30, 100, 20, 90, 70 apart; 30 and 20 in the band */
		static real const line[] = { 0, 0, 0, 10, 0, 0, 30, 0, 0, 100, 0, 0 };
		/* none in the band: 5 (13 short) is nearer than 95 (55 past) */
		static real const spread[] = { 0, 0, 0, 5, 0, 0, 100, 0, 0 };
		short a;
		short b;
		boolean seen[2] = { FALSE, FALSE };
		unsigned long seed;
		long round;

		for (seed = 1; seed < 6; seed++)
		{
			for (round = 1; round < 6; round++)
			{
				short again_a;
				short again_b;
				real distance;

				CHECK(duel_rules_pick_starts(line, 4, 18.0f, 40.0f, seed, round, &a, &b), "a pair");
				distance = line[a * 3] > line[b * 3] ? line[a * 3] - line[b * 3] : line[b * 3] - line[a * 3];
				CHECK(a != b && distance >= 18.0f && distance <= 40.0f, "seed %lu round %ld: %d and %d, %.1f apart",
					seed, round, a, b, distance);
				seen[distance == 30.0f ? 0 : 1] = TRUE;
				duel_rules_pick_starts(line, 4, 18.0f, 40.0f, seed, round, &again_a, &again_b);
				CHECK(again_a == a && again_b == b, "the same seed and round, the same pair");
			}
		}
		CHECK(seen[0] && seen[1], "both pairs in the band drawn");
		CHECK(duel_rules_pick_starts(spread, 3, 18.0f, 40.0f, 7, 1, &a, &b), "a pair");
		CHECK((a == 0 && b == 1) || (a == 1 && b == 0), "the nearest to the band: %d and %d", a, b);
		CHECK(!duel_rules_pick_starts(spread, 1, 18.0f, 40.0f, 7, 1, &a, &b) && a == NONE && b == NONE,
			"one start: none");
	}
	else CASE("wire")
	{
		struct duel_rules had;
		struct duel_rules_event end;
		struct duel_rules_event end_had;
		byte buffer[DUEL_RULES_WRITE_SIZE + DUEL_RULES_CLOCK_SIZE];
		long size;
		long clock;
		short place;
		long slot;

		start();
		for (slot = 0; slot < DUEL_RULES_MAXIMUM_SLOTS; slot++)
			duel_rules_join(&rules, slot);
		to_fight();
		rules.round = 70000;
		step(TRUE, TRUE, 1.0f, 1.0f);
		memset(&end, 0, sizeof(end));
		end.cause = DUEL_RULES_CAUSE_TIME_UP;
		end.tie = TRUE;
		end.winner = 127;
		end.loser = NONE;
		size = duel_rules_write(&rules, &end, buffer, sizeof(buffer));
		CHECK(size == 13 + 126 && size <= DUEL_RULES_WRITE_SIZE, "a full game's line takes %ld", size);
		CHECK(!duel_rules_write(&rules, &end, buffer, size - 1), "written past its room");
		clock = duel_rules_write_clock(&rules, buffer + size, DUEL_RULES_CLOCK_SIZE);
		CHECK(clock == DUEL_RULES_CLOCK_SIZE && !duel_rules_write_clock(&rules, buffer + size, 3), "the clock takes %ld", clock);
		CHECK(duel_rules_read(buffer, size, &had, &end_had) == size, "what was written is refused");
		CHECK(duel_rules_read_clock(buffer + size, clock, &had) == clock, "the clock is refused");
		CHECK(had.phase == rules.phase && had.clock_started && had.round == 70000 && had.fighter[0] == rules.fighter[0] &&
			had.fighter[1] == rules.fighter[1] && had.phase_ticks == rules.phase_ticks &&
			had.clock_ticks == rules.clock_ticks, "the round read: phase %d round %ld, %ld vs %ld, ticks %ld and %ld",
			had.phase, had.round, had.fighter[0], had.fighter[1], had.phase_ticks, had.clock_ticks);
		CHECK(end_had.cause == end.cause && end_had.tie && end_had.winner == 127 && end_had.loser == NONE,
			"the last round's end read: cause %d winner %ld loser %ld", end_had.cause, end_had.winner, end_had.loser);
		CHECK(had.line_count == rules.line_count, "a line of %d read", had.line_count);
		for (place = 0; place < rules.line_count; place++)
			CHECK(had.line[place] == rules.line[place], "place %d read as %ld", place, had.line[place]);
		/* (a round a fighter left, with its winner) */
		end.cause = DUEL_RULES_CAUSE_LEFT;
		end.tie = FALSE;
		end.winner = 1;
		end.loser = 0;
		duel_rules_write(&rules, &end, buffer, sizeof(buffer));
		CHECK(duel_rules_read(buffer, size, &had, &end_had) == size && end_had.cause == DUEL_RULES_CAUSE_LEFT &&
			end_had.winner == 1 && end_had.loser == 0, "a left round's winner read: cause %d winner %ld loser %ld",
			end_had.cause, end_had.winner, end_had.loser);
	}
	else CASE("wire-refused")
	{
		/* (A fights B, C and D wait: each byte that no host sends) */
		static struct { int at; byte value; char const *what; } const bad[] = {
			{ 0, 4, "a phase past the last" }, { 1, 2, "a clock neither on nor off" }, { 5, 0x80, "a round below 0" },
			{ 10, 200, "a winner past the slots" }, { 6, 128, "a fighter past the slots" }, { 7, A, "one player both fighters" },
			{ 8, 6, "a cause past the last" },
			{ 9, 2, "a tie neither on nor off" }, { 11, 128, "a loser past the slots" },
			{ 12, 3, "a line longer than the bytes" }, { 12, 129, "a line past the slots" }, { 13, 0xFF, "nobody in the line" },
			{ 13, 128, "one past the slots in the line" }, { 13, A, "a fighter in the line" }, { 14, C, "one in the line twice" } };
		struct duel_rules had;
		struct duel_rules_event end;
		byte good[32];
		byte buffer[32];
		long size;
		unsigned index;

		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		duel_rules_join(&rules, C);
		duel_rules_join(&rules, D);
		end = until(DUEL_RULES_EVENT_COUNTDOWN, 10);
		size = duel_rules_write(&rules, &end, good, sizeof(good));
		CHECK(size == 15 && duel_rules_read(good, size, &had, &end) == size, "a good state refused (%ld)", size);
		for (index = 0; index < (unsigned)size; index++)
			CHECK(duel_rules_read(good, index, &had, &end) == NONE, "read from %u of its bytes", index);
		for (index = 0; index < sizeof(bad) / sizeof(bad[0]); index++)
		{
			memcpy(buffer, good, sizeof(good));
			buffer[bad[index].at] = bad[index].value;
			CHECK(duel_rules_read(buffer, size, &had, &end) == NONE, "read: %s", bad[index].what);
		}
	}
	else CASE("client-clock")
	{
		struct duel_rules local;
		struct duel_rules host;

		start();
		duel_rules_join(&rules, A);
		duel_rules_join(&rules, B);
		to_fight();
		host = rules;
		duel_rules_reset(&local);
		/* (a phase new to it: the host's counts and the trip) */
		duel_rules_take(&local, &host, 2, 7);
		CHECK(local.phase == DUEL_RULES_PHASE_FIGHT && local.fighter[1] == host.fighter[1] &&
			local.clock_ticks == host.clock_ticks + 2, "a new phase: the clock %ld", local.clock_ticks);
		duel_rules_advance(&local);
		duel_rules_advance(&local);
		CHECK(local.clock_ticks == host.clock_ticks + 4 && local.phase_ticks == host.phase_ticks + 4, "two ticks on: %ld and %ld",
			local.clock_ticks, local.phase_ticks);
		/* (near the host's: its own count runs on) */
		duel_rules_take(&local, &host, 2, 7);
		CHECK(local.clock_ticks == host.clock_ticks + 4, "near the host's, put to %ld", local.clock_ticks);
		/* (far off: put right) */
		host.clock_ticks += 100;
		host.phase_ticks += 100;
		duel_rules_take(&local, &host, 2, 7);
		CHECK(local.clock_ticks == host.clock_ticks + 2 && local.phase_ticks == host.phase_ticks + 2, "far off, left at %ld",
			local.clock_ticks);
		/* (the fight's clock stands until both have a unit) */
		host.clock_started = FALSE;
		host.clock_ticks = 0;
		duel_rules_take(&local, &host, 2, 7);
		duel_rules_advance(&local);
		CHECK(local.clock_ticks == 0, "a clock not started counts: %ld", local.clock_ticks);
		/* (the clock started between two states: the host's, however near) */
		host.clock_started = TRUE;
		host.clock_ticks = 3;
		duel_rules_take(&local, &host, 0, 7);
		CHECK(local.clock_ticks == 3, "a clock just started put to %ld", local.clock_ticks);
		/* (the next round's, the same phase: the host's) */
		host.round++;
		host.phase_ticks = local.phase_ticks + 5;
		duel_rules_take(&local, &host, 0, 7);
		CHECK(local.phase_ticks == host.phase_ticks, "a new round keeps the last one's count");
	}
	else
		return 2;
	return 0;
}
