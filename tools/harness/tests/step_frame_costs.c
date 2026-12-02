/* Steps when due (source/main/main.c's main_frame_step_due, with
port/linux/game/step_frame_costs.h's costs and unseen_frames.c's
frame_step_wake): a model of frames paced by the frames' limit (120 a
second), each drawing for a while and then waiting for the next frame's
time, and 30 Hz steps of the game's clock. A step that falls due in a wait
must be run there, by a frame of its own, once the costs are learned: from
the first steps on, not never (master from 3ab303f28 on: the step frame's
whole cost kept apart from its work beside the step and let go of alike,
the two stayed equal, the wake's window was empty and no step frame ever
ran). And such a frame must start no earlier than its step falls due and
end by the frame's time. */
#include "harness.h"
#include <stdint.h>
#include "under_test.inc"

#define MS 1000000ull
#define FRAMES 3600
/* the frames' limit, the steps' rate */
#define PERIOD (1000000000ull / 120)
#define STEP_PERIOD (1000000000ull / 30)

static void play(unsigned long long draw, unsigned long long step, unsigned long long beside, unsigned *woken,
	unsigned *steps)
{
	struct step_frame_costs costs = STEP_FRAME_COSTS_INITIAL;
	unsigned long long due = STEP_PERIOD;
	unsigned frame;

	*woken = *steps = 0;
	for (frame = 0; frame < FRAMES; frame++)
	{
		unsigned long long start = (unsigned long long)frame * PERIOD, frame_due = start + PERIOD;
		unsigned long long now = start + draw, wake;

		/* (a step due by the frame's start runs in the frame, drawn) */
		if (due <= start)
		{
			step_frame_costs_step_ran(&costs, step);
			now += step;
			due += STEP_PERIOD;
			(*steps)++;
		}
		if (now >= frame_due)
			continue;
		/* (the frame's wait, as main_frame_step_due asks it) */
		step_frame_costs_decay(&costs);
		wake = frame_step_wake(now, frame_due, step_frame_costs_left(&costs, now, frame_due,
			(long long)due - (long long)now), step_frame_costs_beside(&costs));
		if (!wake)
			continue;
		CHECK(wake >= due, "frame %u: a step frame woken %.3f ms before its step fell due", frame,
			(double)(due - wake) / 1e6);
		/* (one held back from its step to end by the frame's time does so,
		once a step has been timed; one that cannot, started at once, still
		has the frame start sooner than the step in it would) */
		CHECK(!*steps || wake <= (due > now ? due : now) || wake + beside + step <= frame_due,
			"frame %u: a step frame held back ended %.3f ms past the frame's time", frame,
			(double)(wake + beside + step - frame_due) / 1e6);
		step_frame_costs_step_frame(&costs, beside + step, step);
		due += STEP_PERIOD;
		(*woken)++;
		(*steps)++;
	}
}

int main(int argc, char **argv)
{
	char const *which = argc > 1 ? argv[1] : "";
	unsigned woken, steps;

	if (!strcmp(which, "room"))
	{
		/* (2 ms a frame's drawing, a step of 3 ms, 0.5 ms beside it: the
		6 ms wait holds it. Every step after the first few runs there) */
		play(2 * MS, 3 * MS, MS / 2, &woken, &steps);
		CHECK(woken * 10 >= steps * 9, "%u of %u steps run in a wait", woken, steps);
	}
	else if (!strcmp(which, "small"))
	{
		/* (a step of 0.2 ms, bloodgulch without bots, as the diagnosis's
		build: still run in the waits) */
		play(2 * MS, MS / 5, MS / 5, &woken, &steps);
		CHECK(woken * 10 >= steps * 9, "%u of %u steps run in a wait", woken, steps);
	}
	else
		return 2;
	return 0;
}
