/* display.step_in_wait in the host's wait for the display (frame_pacing.h's
frame_pacing_step_wake, host_render_stream.c's display_wait): a wait for the
next frame's start wakes early for a step of the game's clock, which a frame
of the game's own runs, drawing nothing, before the wait goes on. It must
wake no earlier than the step falls due (its input is the step's own), as
late as the step frame's whole cost before the start allows (its input read
no earlier than the frame would read it), and only where that frame's work
beside the step leaves the start in time (else the frame runs the step, as
before). */
#include "harness.h"
#include <stdint.h>
#include "under_test.inc"

#define MS 1000000ull

int main(int argc, char **argv)
{
	char const *which = argc > 1 ? argv[1] : "";
	uint64_t now = 1000 * MS, wake;

	if (!strcmp(which, "late"))
	{
		/* (a step due at once, the frame's start 6 ms off, the step frame 4
		ms whole: it starts 4 ms before the start, not now) */
		wake = frame_pacing_step_wake(now, now + 6 * MS, now, 4 * MS, MS);
		CHECK(wake == now + 2 * MS, "woke at %.2f ms, not the start less the whole cost (2 ms)",
			(double)(wake - now) / 1e6);
	}
	else if (!strcmp(which, "due"))
	{
		/* (a step due 3 ms on, the start 6 ms off, the step frame 4 ms whole:
		at the step, never before it) */
		wake = frame_pacing_step_wake(now, now + 6 * MS, now + 3 * MS, 4 * MS, MS);
		CHECK(wake == now + 3 * MS, "woke at %.2f ms, not at the step (3 ms)", (double)(wake - now) / 1e6);
		/* (due already, a whole cost longer than the wait: at once) */
		wake = frame_pacing_step_wake(now, now + 6 * MS, now - MS, 9 * MS, MS);
		CHECK(wake == now, "woke at %.2f ms, not at once", (double)((int64_t)(wake - now)) / 1e6);
	}
	else if (!strcmp(which, "no-room"))
	{
		/* (the step due 5 ms on, the start 6 ms off, the frame's work beside
		the step 1.5 ms: past the start, the frame runs the step) */
		wake = frame_pacing_step_wake(now, now + 6 * MS, now + 5 * MS, 4 * MS, 3 * MS / 2);
		CHECK(!wake, "woke at %.2f ms, its work beside the step past the start", (double)(wake - now) / 1e6);
		/* (a step due after the start: the frame's) */
		wake = frame_pacing_step_wake(now, now + 6 * MS, now + 7 * MS, 4 * MS, MS);
		CHECK(!wake, "woke at %.2f ms for a step due after the start", (double)(wake - now) / 1e6);
	}
	else if (!strcmp(which, "none"))
	{
		/* (no step told; a start already passed) */
		CHECK(!frame_pacing_step_wake(now, now + 6 * MS, 0, 4 * MS, MS), "woke with no step");
		CHECK(!frame_pacing_step_wake(now, now, now, 4 * MS, MS), "woke with the start passed");
		CHECK(!frame_pacing_step_wake(now, now - MS, now, 4 * MS, MS), "woke with the start passed");
	}
	else
		return 2;
	return 0;
}
