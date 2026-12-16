/*
FRAME_PACING.H

When the game may start its next frame, and how long its input takes to
reach the screen: one policy for the command stream's host
(port/android/host/host_render_stream.c) and its backends, Vulkan's and
Metal's.

A frame's input is read when the game starts it: D3DDevice_Present pumps
the window's events after the frame before has gone to the renderer, and
the main loop's input_update reads them at once (source/main/main.c). So
the game should start a frame as late as it can and still have it on
screen at the next refresh: every frame queued before it is a refresh
more between the player's hand and the picture.

- The time from that read to the frame on screen (the display's own time
  for it) is kept for each frame: frame_pacing_latency_add, and its median
  and 95th percentile since the last look, frame_pacing_latency_take.
- The game starts a frame only while at most FRAME_PACING_QUEUED of its
  frames are finished and not yet taken by the display (the one on screen
  not counted): frame_pacing_may_start. With 1, the display has the next
  frame ready at each refresh while the game writes the one after.
- And not before frame_pacing_start_time: a display that says when it
  latches each refresh's frame (the last moment a frame can still be taken
  for it) and how far apart its refreshes are has each frame started its
  budget before the latch it is for, the one after those its frames
  already wait for. The budget is the most a frame took from its start to
  ready for the display (its renderer done) of the last FRAME_PACING_COSTS,
  and FRAME_PACING_MARGIN_NS more: frame_pacing_cost_add,
  frame_pacing_budget.
- A display that says when each frame reached the screen (Vulkan's,
  xgpu_vulkan_pacing.c) has the margin learned: a frame shown a refresh or
  more after the one it was started for, though it started at its time,
  widens it by FRAME_PACING_MARGIN_STEP_NS (frame_pacing_margin_missed);
  frames shown in time narrow it again, slowly, but not below the margin
  that last missed and a little more, which itself comes down more slowly
  still (frame_pacing_margin_kept). So a frame misses its refresh once in
  minutes at most, where the display's own lead (a compositor that takes
  its frames a few milliseconds before the refresh) and the frames' spikes
  call for more.
- A display of variable refresh (VRR: HOST_RENDER_DISPLAY_VARIABLE) has no
  latch to start a frame for: it shows each frame once its GPU work is
  done, so the display's word on a frame comes only after the GPU has
  finished it, and later still where a present is answered as the frame
  after it reaches the screen. Bounded by the display alone, at most one
  frame waiting for it, the game started a frame only once the GPU had
  finished the one before: each frame took the game's time and the GPU's
  added, not the longer of the two (a 138 Hz VRR display at 4K, capped at
  135: 70 to 100 frames a second, 10 to 14.5 ms each, at about 3.5 ms of
  the game's and 6 of the GPU's). With VRR, FRAME_PACING_VARIABLE_QUEUED
  frames may wait for the display (the one the GPU draws and the one it
  has done), the GPU's own bound (host_render_stream_frames_ahead) keeps
  no more than one frame before on the GPU, and each frame is started just
  in time for the GPU: its lead before the GPU is predicted to be free of
  the frames it has (frame_pacing_gpu_free,
  frame_pacing_variable_start_time). The lead is not estimated but
  measured: each frame whose GPU work is done had a start that would have
  had it reach the GPU just as the GPU finished the one before (its start
  moved by its own wait on the GPU, from handed over to the GPU done with
  the frame before; negative where the GPU waited for it), and its lead is
  the GPU's free time as predicted for it less that start
  (frame_pacing_variable_lead): what the prediction errs by is in it.
  Which lead the next frame is given is display.low_latency's choice
  (frame_pacing_lead). On (and auto, which is on): the last frame's, so
  that each frame's wait on the GPU is driven to nothing, the least
  latency; a frame whose own work runs long then leaves the GPU a little
  idle, a few percent of the frame rate where the GPU is the limit and the
  frames' times spread. Off: the most the last FRAME_PACING_LEADS frames
  needed, so that the GPU is not left waiting for such a frame, the most
  frames: each reaches the GPU the frames' spread before it is free
  (about 2 to 3 ms on a MacBook's M1 Max in b40). Each second the stream's
  log says the frames' waits on the GPU and its idle times before them
  (frame_pacing_waits).
  (The lead had been the most of the last 128 frames' starts to handed
  over and a 1.5 ms margin, before a GPU predicted free by the least of
  its last 8 times: early by each of their spreads, stacked. GPU-bound on
  a MacBook's M1 Max each frame waited about 4.5 ms on the GPU behind the
  one before, two frames in flight, 22 to 25 ms from input to screen
  against 16 to 20 capped under the GPU: #1448.) The game writes a frame
  while the GPU draws the one before, and the frames come at the cap
  whenever the longer of the two fits it.
- Battery saver (display.battery_saver, battery_saver.c) shows each frame
  for a whole number of the display's refreshes, each on screen as long as
  the others, so that the game draws BATTERY_SAVER_MOST frames a second or
  fewer, but never fewer than BATTERY_SAVER_LEAST: frame_pacing_divisor.
  At least 30, so that every one of the game's 30 ticks a second is drawn;
  at most 60, a shooter's smoothness at half or less of the work on a
  display of 120 Hz and more (60 at 60, 120 or 240 Hz, 45 at 90, 48 at 144,
  55 at 165). A display at 60 Hz or below keeps its own rate: there battery
  saver changes only the graphics. VR never has it (battery_saver.c).

The times are nanoseconds of the game's monotonic clock (CLOCK_MONOTONIC
as the game reads it; a guest's is its host's). Header only, C89, with no
other header of the port's: the guests, the hosts and the native builds
include it as it is.
*/

#ifndef FRAME_PACING_H
#define FRAME_PACING_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* finished frames that may wait for the display while the game writes the
next (the one on screen not counted) */
#define FRAME_PACING_QUEUED 1
/* with VRR: the frame the GPU draws, and the one it has done that the
display has not yet said it took */
#define FRAME_PACING_VARIABLE_QUEUED 2
/* the longest the game waits for the display to take a frame: a display
that takes none (a window covered, minimized, between the desktop and
fullscreen) must not stop the game, nor one that pauses for a few refreshes
hold it longer than two at 60 Hz (100 ms froze an iPhone's game in play) */
#define FRAME_PACING_WAIT_MAXIMUM_NS 34000000ull
/* the frames whose start to ready times the budget is the most of, and the
time added to it */
#define FRAME_PACING_COSTS 128
#define FRAME_PACING_MARGIN_NS 1500000ull
/* the learned margin (frame_pacing_margin_missed, frame_pacing_margin_kept):
widened by a step for each miss, to at most half a refresh; narrowed by a
decay each DECAY_FRAMES frames shown in time, down to the margin that last
missed and a quarter step, which comes down by a decay each HOLD_FRAMES */
#define FRAME_PACING_MARGIN_STEP_NS 1000000ull
#define FRAME_PACING_MARGIN_DECAY_NS 100000ull
#define FRAME_PACING_MARGIN_DECAY_FRAMES 120u
#define FRAME_PACING_MARGIN_HOLD_FRAMES 3600u
/* the input to screen times kept between looks */
#define FRAME_PACING_SAMPLES 1024
/* battery saver's frames a second, at least and at most (frame_pacing_divisor) */
#define BATTERY_SAVER_LEAST 30
#define BATTERY_SAVER_MOST 60

/* (the game's renderer front end, d3d8_device.c: not in the hosts) when the
game read the input of the frame it draws, as D3DDevice_Present stamped it */
uint64_t d3d_frame_input_time(void);
/* ... stamped now instead: the frame after a step frame's wait reads its
input at that wait's end (sdl_platform.c's platform_frame_wait) */
void d3d_frame_input_now(void);
/* (the game's, source/main/main.c: not in the hosts) the frames' own clock,
microseconds: the sum of every frame's time as the game ran it (the render
stream's FRAME_END) */
unsigned long long main_frames_clock_microseconds(void);

struct frame_pacing_latency
{
	/* (written by the display's thread, taken by the logging one) */
	uint32_t count;
	float milliseconds[FRAME_PACING_SAMPLES];
};

struct frame_pacing_costs
{
	uint64_t nanoseconds[FRAME_PACING_COSTS];
	uint32_t next;
	/* the margin added (0: FRAME_PACING_MARGIN_NS), the least it narrows
	to (the margin that last missed and a quarter step), and the frames
	shown in time since it or the least last changed; the misses counted */
	uint64_t margin, hold;
	uint32_t kept, held, misses;
};

/* with VRR: the frames whose measured leads the lead given is the most of
(frame_pacing_lead): the stream's frames in its rings */
#define FRAME_PACING_LEADS 8

/* (VRR) the GPU's time on the last frame it finished (frame_pacing_gpu_add;
0: none yet) */
struct frame_pacing_gpu
{
	uint64_t nanoseconds;
};

/* (VRR) the leads measured of the last frames (frame_pacing_lead_add) */
struct frame_pacing_leads
{
	int64_t nanoseconds[FRAME_PACING_LEADS];
	uint32_t next, count;
};

#if defined(__GNUC__) || defined(__clang__)
#define FRAME_PACING_UNUSED __attribute__((unused))
#else
#define FRAME_PACING_UNUSED
#endif

/* whether the game may start a frame: submitted, the frames it has given
the renderer; taken, those the display has taken (shown, or dropped) */
static FRAME_PACING_UNUSED int frame_pacing_may_start(uint32_t submitted, uint32_t taken, uint32_t queued)
{
	return (int32_t)(submitted - taken) <= (int32_t)queued;
}

/* a frame ready for the display: the time from its start (its input read)
to then */
static FRAME_PACING_UNUSED void frame_pacing_cost_add(struct frame_pacing_costs *costs, uint64_t start, uint64_t ready)
{
	if (!start || ready <= start || ready - start > 1000000000ull)
		return;
	costs->nanoseconds[costs->next++ % FRAME_PACING_COSTS] = ready - start;
}

/* the time to give a frame: the most of the last FRAME_PACING_COSTS, and
the margin; but not more than a refresh and a half (period): a frame that
took longer missed its refresh whenever it started, and an earlier start
for every frame after it would only add to their latency */
static FRAME_PACING_UNUSED uint64_t frame_pacing_budget(const struct frame_pacing_costs *costs, uint64_t period)
{
	uint64_t most = 0;
	uint32_t index;

	for (index = 0; index < FRAME_PACING_COSTS; index++)
	{
		if (costs->nanoseconds[index] > most && (!period || costs->nanoseconds[index] <= period * 3 / 2))
			most = costs->nanoseconds[index];
	}
	return most + (costs->margin ? costs->margin : FRAME_PACING_MARGIN_NS);
}

/* a frame started at its time was shown a refresh or more late (period:
the refreshes', 0 unknown): the margin widened by a step, to at most half
a refresh, and the least it narrows to held above the margin that missed */
static FRAME_PACING_UNUSED void frame_pacing_margin_missed(struct frame_pacing_costs *costs, uint64_t period)
{
	uint64_t margin = costs->margin ? costs->margin : FRAME_PACING_MARGIN_NS;
	uint64_t most = period ? period / 2 : 8000000ull;

	costs->misses++;
	costs->hold = margin + FRAME_PACING_MARGIN_STEP_NS / 4;
	margin += FRAME_PACING_MARGIN_STEP_NS;
	if (most < FRAME_PACING_MARGIN_NS)
		most = FRAME_PACING_MARGIN_NS;
	if (costs->hold > most)
		costs->hold = most;
	costs->margin = margin < most ? margin : most;
	costs->kept = costs->held = 0;
}

/* a frame shown at the refresh it was started for: the margin narrowed
by a decay once in FRAME_PACING_MARGIN_DECAY_FRAMES of them, not below the
least (nor FRAME_PACING_MARGIN_NS), which comes down by one once in
FRAME_PACING_MARGIN_HOLD_FRAMES */
static FRAME_PACING_UNUSED void frame_pacing_margin_kept(struct frame_pacing_costs *costs)
{
	uint64_t least;

	if (!costs->margin)
		return;
	if (++costs->held >= FRAME_PACING_MARGIN_HOLD_FRAMES)
	{
		costs->held = 0;
		costs->hold = costs->hold > FRAME_PACING_MARGIN_NS + FRAME_PACING_MARGIN_DECAY_NS ?
			costs->hold - FRAME_PACING_MARGIN_DECAY_NS : FRAME_PACING_MARGIN_NS;
	}
	if (++costs->kept < FRAME_PACING_MARGIN_DECAY_FRAMES)
		return;
	costs->kept = 0;
	least = costs->hold > FRAME_PACING_MARGIN_NS ? costs->hold : FRAME_PACING_MARGIN_NS;
	if (costs->margin > least)
		costs->margin = costs->margin - least > FRAME_PACING_MARGIN_DECAY_NS ?
			costs->margin - FRAME_PACING_MARGIN_DECAY_NS : least;
}

/* when the game should start its next frame: latch, the display's last
latch (passed); period, the time between refreshes; pending, the game's
frames not yet taken, which the latches after it take first (0 latch: the
display gives none, at once) */
static FRAME_PACING_UNUSED uint64_t frame_pacing_start_time(uint64_t latch, uint64_t period, uint32_t pending,
	uint64_t budget)
{
	uint64_t target;

	if (!latch || !period)
		return 0;
	target = latch + (uint64_t)(pending + 1) * period;
	return target > budget ? target - budget : 0;
}

/* (VRR) a frame's time on the GPU: from when it was handed to the GPU, or
the GPU finished the frame before if that was later, to when the GPU
finished it. Conservative asymmetric EWMA: drops quickly (3/4 weight) when
GPU time falls so drops from heavy to light frames do not make display_wait
oversleep and leave the GPU idle, while rising smoothly (1/4 weight) on
single-frame spikes. */
static FRAME_PACING_UNUSED void frame_pacing_gpu_add(struct frame_pacing_gpu *gpu, uint64_t nanoseconds)
{
	if (!nanoseconds || nanoseconds > 1000000000ull)
		return;
	if (!gpu->nanoseconds)
		gpu->nanoseconds = nanoseconds;
	else if (nanoseconds < gpu->nanoseconds)
		gpu->nanoseconds = (gpu->nanoseconds + 3ull * nanoseconds) / 4ull;
	else
		gpu->nanoseconds = (3ull * gpu->nanoseconds + nanoseconds) / 4ull;
}

/* (VRR) the time a frame is predicted to take on the GPU: the last one's
(0: none yet). Not the least or the most of several: what the prediction
errs by is measured and taken out (frame_pacing_variable_lead) */
static FRAME_PACING_UNUSED uint64_t frame_pacing_gpu_time(const struct frame_pacing_gpu *gpu)
{
	return gpu->nanoseconds;
}

/* (VRR) when the GPU is predicted to be free of the game's frames: done,
when it finished the last of them it has finished (0: not known); handed,
when the first it has not finished was handed to it (0: not yet, it is
still being played: now); pending, the frames it has not finished, the one
the game has just given among them (0: none, the GPU free now); gpu, a
frame's time on it (frame_pacing_gpu_time). 0: free now */
static FRAME_PACING_UNUSED uint64_t frame_pacing_gpu_free(uint64_t done, uint64_t handed, uint32_t pending,
	uint64_t gpu, uint64_t now)
{
	uint64_t start = handed ? handed : now;

	if (!pending || !gpu)
		return 0;
	if (done > start)
		start = done;
	return start + (uint64_t)pending * gpu;
}

/* (VRR) a frame's lead, measured once the GPU has its work: free, the
GPU's free time as predicted when the frame was started
(frame_pacing_gpu_free); start, when it started (its input read); wait, its
time handed over before the GPU was done with the frame before (negative:
the GPU done that long before the frame came). start + wait is the start
that would have had it reach the GPU just as the GPU was free; its lead is
the prediction less that, signed (a prediction late, as much after it).
Nanoseconds (frame_pacing_lead_add) */
static FRAME_PACING_UNUSED int64_t frame_pacing_variable_lead(uint64_t free, uint64_t start, int64_t wait)
{
	return (int64_t)(free - start) - wait;
}

static FRAME_PACING_UNUSED void frame_pacing_lead_add(struct frame_pacing_leads *leads, int64_t lead)
{
	if (lead > 1000000000ll || lead < -1000000000ll)
		return;
	leads->nanoseconds[leads->next++ % FRAME_PACING_LEADS] = lead;
	if (leads->count < FRAME_PACING_LEADS)
		leads->count++;
}

/* (VRR) the lead to give the next frame: last (display.low_latency on), the
last frame's measured; else the most of the last frames' (0: none yet,
*lead not written) */
static FRAME_PACING_UNUSED int frame_pacing_lead(const struct frame_pacing_leads *leads, int last, int64_t *lead)
{
	uint32_t index;

	if (!leads->count)
		return 0;
	if (last)
	{
		*lead = leads->nanoseconds[(leads->next - 1) % FRAME_PACING_LEADS];
		return 1;
	}
	*lead = leads->nanoseconds[0];
	for (index = 1; index < leads->count; index++)
	{
		if (leads->nanoseconds[index] > *lead)
			*lead = leads->nanoseconds[index];
	}
	return 1;
}

/* (VRR) the most of the last window measured leads (1..FRAME_PACING_LEADS;
0: none yet, *lead not written) */
static FRAME_PACING_UNUSED int frame_pacing_lead_recent(const struct frame_pacing_leads *leads, uint32_t window,
	int64_t *lead)
{
	uint32_t count, index;

	if (!leads->count || !window)
		return 0;
	count = leads->count < window ? leads->count : window;
	if (count > FRAME_PACING_LEADS)
		count = FRAME_PACING_LEADS;
	*lead = leads->nanoseconds[(leads->next - 1u) % FRAME_PACING_LEADS];
	for (index = 1; index < count; index++)
	{
		int64_t value = leads->nanoseconds[(leads->next - 1u - index) % FRAME_PACING_LEADS];

		if (value > *lead)
			*lead = value;
	}
	return 1;
}

/* (VRR) the frames' waits on the GPU since the last look (the stream's log,
each second): the frames, the time they waited behind the frame before
and the most one did, and the GPU's idle time before the frames it waited
for, in nanoseconds */
struct frame_pacing_waits
{
	uint32_t frames, waited_frames;
	uint64_t waited, most, idle;
};

/* (VRR) a frame's wait on the GPU (frame_pacing_variable_lead's wait:
negative, the GPU's idle time before it) */
static FRAME_PACING_UNUSED void frame_pacing_wait_add(struct frame_pacing_waits *waits, int64_t wait)
{
	if (wait > 1000000000ll || wait < -1000000000ll)
		return;
	waits->frames++;
	if (wait > 0)
	{
		waits->waited_frames++;
		waits->waited += (uint64_t)wait;
		if ((uint64_t)wait > waits->most)
			waits->most = (uint64_t)wait;
	}
	else
	{
		waits->idle += (uint64_t)-wait;
	}
}

/* (VRR) when the game should start its next frame: lead
(frame_pacing_lead's, of the frames' measured) before the GPU is
predicted free (frame_pacing_gpu_free), so that the frame reaches the GPU
as it finishes the one before, neither before nor after (0: at once; free
0, the GPU free now) */
static FRAME_PACING_UNUSED uint64_t frame_pacing_variable_start_time(uint64_t free, int64_t lead)
{
	if (!free)
		return 0;
	if (lead < 0)
		return free + (uint64_t)-lead;
	return free > (uint64_t)lead ? free - (uint64_t)lead : 0;
}

/* (display.step_in_wait: main.c's main_frame_step_lead) when the game's
wait for its next frame's start (start, after now) wakes early for a step
of the game's clock instead, a frame of the game's own then running the
step and drawing nothing before it waits on to start: at the step's time
(due; now where it is due already), but no earlier than whole (that step
frame's whole cost and its margin) before start, so that the step's input
is read as late as the frame would read it and no later; and only where
that frame's work beside the step (cost, with its margin) ends before
start, the frame then starting sooner than one that runs the step itself.
0: no wake, the wait runs to start (as sdl_platform.c's frames' limit and
port/linux/game/unseen_frames.c's frame_step_wake decide it) */
static FRAME_PACING_UNUSED uint64_t frame_pacing_step_wake(uint64_t now, uint64_t start, uint64_t due,
	uint64_t whole, uint64_t cost)
{
	uint64_t wake = due > now ? due : now;

	if (!due || start <= now)
		return 0;
	if (start > whole && wake < start - whole)
		wake = start - whole;
	if (wake + cost >= start)
		return 0;
	return wake;
}

/* a display that takes no frames while its window is hidden (a Mac's on
another desktop, covered or minimized: its link calls seldom or not at all,
and nothing it presents reaches the screen) is stood in for by the host's own
refreshes on the grid of its last ones, so that the game goes on at the
display's pace and phase, and the display's first refresh back finds the
frame started for it: the latch after last (its period on) nearest the time
a take now (margin before its latch) is for, the ones passed skipped as a
display skips them. now and last on one clock; 0: no grid yet */
static FRAME_PACING_UNUSED uint64_t frame_pacing_next_latch(uint64_t last, uint64_t period, uint64_t now,
	uint64_t margin)
{
	uint64_t steps = 1;

	if (!last || !period)
		return 0;
	if (now + margin > last + period)
		steps = (now + margin - last + period / 2) / period;
	return last + steps * period;
}

/* the refreshes each frame is shown for, at a display's refresh rate (frames
a second; 0 or less: unknown, taken as 60): the fewest that bring the frames
a second to most or below, but not so many that they fall below least; 1
where the display's own rate is no more than most. (A rate a little off a
whole multiple, 59.94 Hz, counts as the multiple.) */
static FRAME_PACING_UNUSED uint32_t frame_pacing_divisor(float refresh_rate, uint32_t least, uint32_t most)
{
	float faster, slower;
	uint32_t divisor, longest;

	if (refresh_rate <= 0.0f)
		refresh_rate = 60.0f;
	if (!most || refresh_rate <= (float)most + 0.5f)
		return 1;
	/* (the fewest refreshes that bring it to most or below, and the most
	that keep it at least or above) */
	faster = refresh_rate / (float)most - 0.05f;
	divisor = (uint32_t)faster;
	if ((float)divisor < faster)
		divisor++;
	slower = least ? refresh_rate / (float)least + 0.05f : (float)divisor;
	longest = (uint32_t)slower;
	if (divisor > longest)
		divisor = longest;
	return divisor ? divisor : 1;
}

/* a frame on screen: the time its input was read and the time it was shown
(0 either: unknown, not counted) */
static FRAME_PACING_UNUSED void frame_pacing_latency_add(struct frame_pacing_latency *latency, uint64_t input,
	uint64_t shown)
{
	uint32_t sample;

	if (!input || !shown || shown <= input || shown - input > 1000000000ull)
		return;
	sample = __atomic_fetch_add(&latency->count, 1, __ATOMIC_RELAXED);
	if (sample < FRAME_PACING_SAMPLES)
		latency->milliseconds[sample] = (float)((double)(shown - input) / 1e6);
}

static FRAME_PACING_UNUSED int frame_pacing_float_compare(const void *a, const void *b)
{
	float x = *(const float *)a, y = *(const float *)b;

	return x < y ? -1 : x > y;
}

/* the times added since the last look: their median and 95th percentile in
milliseconds; returns how many (0: none, and the values 0) */
static FRAME_PACING_UNUSED uint32_t frame_pacing_latency_take(struct frame_pacing_latency *latency, float *median,
	float *high)
{
	uint32_t count = __atomic_exchange_n(&latency->count, 0, __ATOMIC_RELAXED);
	float sorted[FRAME_PACING_SAMPLES];

	*median = *high = 0.0f;
	if (count > FRAME_PACING_SAMPLES)
		count = FRAME_PACING_SAMPLES;
	if (!count)
		return 0;
	memcpy(sorted, latency->milliseconds, sizeof(float) * count);
	qsort(sorted, count, sizeof(float), frame_pacing_float_compare);
	*median = sorted[count / 2];
	*high = sorted[count * 95 / 100];
	return count;
}

#endif
