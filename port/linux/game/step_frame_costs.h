/*
STEP_FRAME_COSTS.H

How long a step frame takes (source/main/main.c's steps when due: a step of
the game's clock run in a frame's wait by a frame of its own that draws
nothing): its work beside the step (cost) and the step itself (step), each
the longest of late, let go of slowly. Its whole time is the two together,
not a third figure kept apart: the wake waits for the frame's time less the
whole, and is taken only where the work beside the step still ends before
the frame's time, which leaves the step's own time as its window. Kept
apart and let go of alike from the same first value, the whole stayed equal
to the work beside the step, the window was empty, no step frame ran, and
none ever learned either figure (master from 3ab303f28 on).

The step's time is learned from every frame that runs a step (its
game_time_update), drawn or not, so it is known before the first step
frame runs; the work beside it only from step frames (their time less the
step's). Pure, for tools/harness/tests/test_step_frame_costs.py.
*/

#ifndef STEP_FRAME_COSTS_H
#define STEP_FRAME_COSTS_H

/* nanoseconds: the first guesses, the most a hitch teaches (a hitch is not
the next's), and the margin over each */
#define STEP_FRAME_FIRST_COST 1500000ULL
#define STEP_FRAME_LONGEST_COST 4000000ULL
#define STEP_FRAME_LONGEST_STEP 10000000ULL
#define STEP_FRAME_MARGIN 300000ULL

struct step_frame_costs
{
	/* nanoseconds: the work beside the step, the step's own */
	unsigned long long cost, step;
};

#define STEP_FRAME_COSTS_INITIAL { STEP_FRAME_FIRST_COST, STEP_FRAME_FIRST_COST }

/* (each frame's wait) the longest of late let go of slowly */
static inline void step_frame_costs_decay(struct step_frame_costs *costs)
{
	costs->cost -= costs->cost / 256;
	costs->step -= costs->step / 256;
}

/* (a frame that ran a step, drawn or not) its game_time_update's time */
static inline void step_frame_costs_step_ran(struct step_frame_costs *costs, unsigned long long step)
{
	if (step > STEP_FRAME_LONGEST_STEP)
		step = STEP_FRAME_LONGEST_STEP;
	if (step > costs->step)
		costs->step = step;
}

/* (a step frame, at its end) its whole time and its game_time_update's */
static inline void step_frame_costs_step_frame(struct step_frame_costs *costs, unsigned long long whole,
	unsigned long long step)
{
	unsigned long long beside = whole > step ? whole - step : 0;

	step_frame_costs_step_ran(costs, step);
	if (beside > STEP_FRAME_LONGEST_COST)
		beside = STEP_FRAME_LONGEST_COST;
	if (beside > costs->cost)
		costs->cost = beside;
}

/* the step frame's work beside the step with its margin (the room it needs
before the frame's time), and its whole time with the margin (how long
before the frame's time it starts at the latest) */
static inline unsigned long long step_frame_costs_beside(const struct step_frame_costs *costs)
{
	return costs->cost + STEP_FRAME_MARGIN;
}

static inline unsigned long long step_frame_costs_whole(const struct step_frame_costs *costs)
{
	return costs->cost + costs->step + STEP_FRAME_MARGIN;
}

/* nanoseconds from now to the wake for the step (left of them to it, 0 or
less: due already) in a wait until frame_due: no earlier than the whole
before frame_due. With unseen_frames.c's frame_step_wake (and frame_pacing.h's
frame_pacing_step_wake, the host's) taking it only where the work beside the
step still ends before frame_due */
static inline long long step_frame_costs_left(const struct step_frame_costs *costs, unsigned long long now,
	unsigned long long frame_due, long long left)
{
	long long latest;

	if (frame_due <= now)
		return left;
	latest = (long long)(frame_due - now) - (long long)step_frame_costs_whole(costs);
	return left > latest ? left : latest;
}

#endif
