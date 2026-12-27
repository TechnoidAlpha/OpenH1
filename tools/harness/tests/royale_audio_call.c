/*
ROYALE_AUDIO_CALL.C (test)

A called beacon's tone (royale_audio.c's royale_audio_call_tone_step): one
long sound to a call, started by the call's first pulse, kept by the rest,
faded out once they stop, and only forgotten if it has played out.
test_royale_audio_call.py takes the code (under_test.inc).
*/

#include "harness.h"

#include "under_test.inc"

/* the sound's length, and a call's pulses' gap (glassed_screen.h's) */
#define SOUND_TICKS 150
#define PULSE_TICKS 36

/* a run of ticks over one beacon's tone: a pulse at every PULSE_TICKS from
the call's start while it is held, the sound going for SOUND_TICKS from each
start unless stopped; the starts and stops counted, the last of each kept */
struct run
{
	struct royale_audio_call_tone tone;
	long sound_until;
	long starts, stops, last_start, last_stop;
};

static void run_tick(struct run *run, long now, boolean held, long call_start)
{
	boolean playing = run->tone.ringing && now < run->sound_until;
	short what = _royale_audio_call_tone_keep;

	if (held && (now - call_start) % PULSE_TICKS == 0)
	{
		what = royale_audio_call_tone_step(&run->tone, now, TRUE, playing);
		playing = run->tone.ringing && now < run->sound_until;
		CHECK(what != _royale_audio_call_tone_stop, "a pulse stopped the tone at tick %ld", now);
	}
	if (what == _royale_audio_call_tone_start)
	{
		run->starts++;
		run->last_start = now;
		run->sound_until = now + SOUND_TICKS;
		playing = TRUE;
	}
	what = royale_audio_call_tone_step(&run->tone, now, FALSE, playing);
	CHECK(what != _royale_audio_call_tone_start, "a tick with no pulse started the tone at tick %ld", now);
	if (what == _royale_audio_call_tone_stop)
	{
		CHECK(playing, "a sound that had ended was stopped at tick %ld", now);
		run->stops++;
		run->last_stop = now;
		run->sound_until = now;
	}
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";
	struct run run;
	long t;

	memset(&run, 0, sizeof(run));
	run.last_start = run.last_stop = NONE;
	CASE("held-to-the-end")
	{
		/* a four-second call from tick 1000: one start, at its first tick;
		the sound, a second longer than the call, plays out before the keep
		time is up, so nothing is stopped: not while the call is held, and
		not once the sound has ended */
		for (t = 900; t < 1400; t++)
			run_tick(&run, t, t >= 1000 && t < 1120, 1000);
		CHECK(run.starts == 1 && run.last_start == 1000, "%ld starts, the last at tick %ld", run.starts, run.last_start);
		CHECK(run.stops == 0, "%ld stops, the last at tick %ld", run.stops, run.last_stop);
		CHECK(!run.tone.ringing, "still ringing after the call");
		return 0;
	}
	CASE("let-go")
	{
		/* a call let go after ten ticks: the tone ends with it, not five
		seconds on */
		for (t = 900; t < 1400; t++)
			run_tick(&run, t, t >= 1000 && t < 1010, 1000);
		CHECK(run.starts == 1, "%ld starts", run.starts);
		CHECK(run.stops == 1 && run.last_stop == 1000 + ROYALE_AUDIO_CALL_KEEP_TICKS + 1, "%ld stops, the last at tick %ld",
			run.stops, run.last_stop);
		return 0;
	}
	CASE("played-out")
	{
		/* a call held past the sound's end (a host gone quiet): the sound
		played out is not stopped, and the next pulse starts it again */
		for (t = 900; t < 1000 + SOUND_TICKS + PULSE_TICKS; t++)
			run_tick(&run, t, t >= 1000, 1000);
		CHECK(run.stops == 0, "%ld stops of a sound that had ended", run.stops);
		CHECK(run.starts == 2 && run.last_start == 1000 + 5 * PULSE_TICKS, "%ld starts, the last at tick %ld", run.starts,
			run.last_start);
		/* (a pulse at the very tick the sound ended, before that tick's own
		look: started again) */
		run.tone.ringing = TRUE;
		run.tone.last = 100;
		CHECK(royale_audio_call_tone_step(&run.tone, 136, TRUE, FALSE) == _royale_audio_call_tone_start,
			"a pulse as the sound ended did not start it again");
		return 0;
	}
	CASE("two-calls")
	{
		/* a second call at the beacon two seconds after the first was let
		go: a tone of its own */
		for (t = 900; t < 1400; t++)
			run_tick(&run, t, (t >= 1000 && t < 1010) || (t >= 1070 && t < 1190), t < 1070 ? 1000 : 1070);
		CHECK(run.starts == 2 && run.last_start == 1070, "%ld starts, the last at tick %ld", run.starts, run.last_start);
		CHECK(run.stops == 1 && run.last_stop == 1000 + ROYALE_AUDIO_CALL_KEEP_TICKS + 1, "%ld stops, the last at tick %ld",
			run.stops, run.last_stop);
		return 0;
	}
	CASE("two-squads")
	{
		/* two squads' calls at one beacon, one after the other with no gap,
		the pulses going on past the sound's end: a second sound from the
		next pulse, ended when the second call is */
		for (t = 900; t < 1400; t++)
			run_tick(&run, t, t >= 1000 && t < 1200, 1000);
		CHECK(run.starts == 2 && run.last_start == 1000 + 5 * PULSE_TICKS, "%ld starts, the last at tick %ld", run.starts,
			run.last_start);
		CHECK(run.stops == 1 && run.last_stop == 1000 + 5 * PULSE_TICKS + ROYALE_AUDIO_CALL_KEEP_TICKS + 1,
			"%ld stops, the last at tick %ld", run.stops, run.last_stop);
		return 0;
	}
	CASE("clock-back")
	{
		/* the match's clock gone back under a tone (a new game): ended */
		run_tick(&run, 1000, TRUE, 1000);
		run.sound_until = 2000;
		CHECK(royale_audio_call_tone_step(&run.tone, 400, FALSE, TRUE) == _royale_audio_call_tone_stop,
			"a tone kept though the clock went back");
		CHECK(!run.tone.ringing, "still ringing");
		return 0;
	}
	CASE("silent")
	{
		/* no call: nothing, whatever is asked */
		for (t = 0; t < 400; t++)
			run_tick(&run, t, FALSE, 0);
		CHECK(run.starts == 0 && run.stops == 0, "%ld starts and %ld stops with no call", run.starts, run.stops);
		CHECK(royale_audio_call_tone_step(&run.tone, 400, FALSE, TRUE) == _royale_audio_call_tone_keep,
			"a sound that is not the tone's stopped");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
