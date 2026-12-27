/*
ROYALE_BEACON.C (test)

Glassed's beacons (port/linux/game/royale.c): when a squad's call for a
Pelican may be held (royale_beacon_call_allowed: in play, the caller ALIVE,
the mate out watching them and not in the gulag, the squad's one call not
spent, the beacon lit, not reached by the fire), a call held to its end
spending the squad's call (royale_beacon_call_done), when a player out is
told they can be called back (royale_beacon_return_open), and the beacons'
part of the host's state, written and read (royale_beacon_write, _read).
test_royale_beacon.py takes the code (under_test.inc).
*/

#include "harness.h"

#define csmemset memset
#ifndef VALID_INDEX
#define VALID_INDEX(index, count) ((index) >= 0 && (index) < (count))
#endif

#include "under_test_header.inc"

static struct
{
	struct royale_beacon_call calls[ROYALE_BEACON_MAXIMUM_CALLS];
} royale;
static boolean fake_glassed;
static boolean royale_glassed(void) { return fake_glassed; }

#include "under_test.inc"

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("allowed")
	{
		byte phase;

		CHECK(royale_beacon_call_allowed(ROYALE_RULES_PHASE_PLAY, ROYALE_RULES_ALIVE, ROYALE_RULES_SPECTATING, FALSE, TRUE),
			"a call refused in play");
		CHECK(royale_beacon_call_allowed(ROYALE_RULES_PHASE_ENDGAME, ROYALE_RULES_ALIVE, ROYALE_RULES_SPECTATING, FALSE,
			TRUE), "a call refused in the endgame");
		for (phase = ROYALE_RULES_PHASE_LOBBY; phase <= ROYALE_RULES_PHASE_OVER; phase++)
		{
			if (phase != ROYALE_RULES_PHASE_PLAY && phase != ROYALE_RULES_PHASE_ENDGAME)
				CHECK(!royale_beacon_call_allowed(phase, ROYALE_RULES_ALIVE, ROYALE_RULES_SPECTATING, FALSE, TRUE),
					"a call allowed in phase %d", phase);
		}
		CHECK(!royale_beacon_call_allowed(ROYALE_RULES_PHASE_PLAY, ROYALE_RULES_ALIVE, ROYALE_RULES_SPECTATING, FALSE,
			FALSE), "a dark beacon (the fire on it) still calls");
		CHECK(!royale_beacon_call_allowed(ROYALE_RULES_PHASE_PLAY, ROYALE_RULES_ALIVE, ROYALE_RULES_GULAG, FALSE, TRUE),
			"a mate in the gulag called for");
		CHECK(!royale_beacon_call_allowed(ROYALE_RULES_PHASE_PLAY, ROYALE_RULES_ALIVE, ROYALE_RULES_ELIMINATED, FALSE,
			TRUE), "an eliminated mate called for");
		CHECK(!royale_beacon_call_allowed(ROYALE_RULES_PHASE_PLAY, ROYALE_RULES_ALIVE, ROYALE_RULES_ALIVE, FALSE, TRUE),
			"a mate in the fight called for");
		CHECK(!royale_beacon_call_allowed(ROYALE_RULES_PHASE_PLAY, ROYALE_RULES_IN_PELICAN, ROYALE_RULES_SPECTATING,
			FALSE, TRUE), "a caller aboard a Pelican calls");
		CHECK(!royale_beacon_call_allowed(ROYALE_RULES_PHASE_PLAY, ROYALE_RULES_FALLING, ROYALE_RULES_SPECTATING, FALSE,
			TRUE), "a caller falling calls");
		CHECK(!royale_beacon_call_allowed(ROYALE_RULES_PHASE_PLAY, ROYALE_RULES_ALIVE, ROYALE_RULES_SPECTATING, TRUE,
			TRUE), "a squad's spent call allowed");
		return 0;
	}
	CASE("spent")
	{
		boolean spent = FALSE;
		long const hold = 120;
		long tick;

		/* (held through, the call done at the hold's end and not before;
		then the squad's call is spent and a second refused) */
		for (tick = 1000; tick < 1000 + hold; tick++)
			CHECK(!royale_beacon_call_done(1000, tick, hold, &spent) && !spent, "done %ld ticks early",
				1000 + hold - tick);
		CHECK(royale_beacon_call_done(1000, 1000 + hold, hold, &spent), "not done at the hold's end");
		CHECK(spent, "the squad's call not spent by a done call");
		CHECK(!royale_beacon_call_allowed(ROYALE_RULES_PHASE_PLAY, ROYALE_RULES_ALIVE, ROYALE_RULES_SPECTATING, spent,
			TRUE), "a second call allowed after the first was done");
		return 0;
	}
	CASE("return")
	{
		byte phase, state;

		/* (one out, watching: told only while their mate is on the island or
		on the way to it, in play, with the call left and a beacon lit) */
		for (state = ROYALE_RULES_IN_PELICAN; state <= ROYALE_RULES_ELIMINATED; state++)
		{
			boolean there = state == ROYALE_RULES_ALIVE || state == ROYALE_RULES_IN_PELICAN || state == ROYALE_RULES_FALLING;

			CHECK(royale_beacon_return_open(ROYALE_RULES_PHASE_PLAY, ROYALE_RULES_SPECTATING, state, FALSE, TRUE) == there,
				"a mate in state %d: can%s call", state, there ? "" : "not");
			CHECK(royale_beacon_return_open(ROYALE_RULES_PHASE_PLAY, state, ROYALE_RULES_ALIVE, FALSE, TRUE) ==
				(state == ROYALE_RULES_SPECTATING), "a player in state %d told", state);
		}
		for (phase = ROYALE_RULES_PHASE_LOBBY; phase <= ROYALE_RULES_PHASE_OVER; phase++)
		{
			CHECK(royale_beacon_return_open(phase, ROYALE_RULES_SPECTATING, ROYALE_RULES_ALIVE, FALSE, TRUE) ==
				(phase == ROYALE_RULES_PHASE_PLAY || phase == ROYALE_RULES_PHASE_ENDGAME), "phase %d", phase);
		}
		CHECK(!royale_beacon_return_open(ROYALE_RULES_PHASE_PLAY, ROYALE_RULES_SPECTATING, ROYALE_RULES_ALIVE, TRUE, TRUE),
			"told with the call spent");
		CHECK(!royale_beacon_return_open(ROYALE_RULES_PHASE_PLAY, ROYALE_RULES_SPECTATING, ROYALE_RULES_ALIVE, FALSE,
			FALSE), "told with no beacon lit");
		return 0;
	}
	CASE("wire")
	{
		boolean spent[ROYALE_RULES_MAXIMUM_SQUADS] = { 0 };
		boolean got[ROYALE_RULES_MAXIMUM_SQUADS];
		struct royale_beacon_call calls[ROYALE_BEACON_MAXIMUM_CALLS];
		struct royale_beacon_call read_calls[ROYALE_BEACON_MAXIMUM_CALLS];
		byte buffer[256];
		long written;
		long read;
		short index;

		for (index = 0; index < ROYALE_BEACON_MAXIMUM_CALLS; index++)
		{
			memset(&calls[index], 0, sizeof(calls[index]));
			calls[index].slot = NONE;
		}
		spent[0] = TRUE;
		spent[9] = TRUE;
		calls[2].slot = 7;
		calls[2].beacon = 2;
		calls[2].start = 123456;
		written = royale_beacon_write(spent, 10, calls, buffer, sizeof(buffer));
		CHECK(written == 1 + 2 + 1 + 6, "%ld bytes written for 10 squads and a call", written);
		read = royale_beacon_read(buffer, written, 10, got, read_calls);
		CHECK(read == written, "%ld bytes read of %ld", read, written);
		for (index = 0; index < ROYALE_RULES_MAXIMUM_SQUADS; index++)
			CHECK(got[index] == (index == 0 || index == 9), "squad %d's spent call read as %d", index, got[index]);
		CHECK(read_calls[0].slot == 7 && read_calls[0].beacon == 2 && read_calls[0].start == 123456,
			"the call read as slot %ld beacon %d start %ld", read_calls[0].slot, read_calls[0].beacon,
			read_calls[0].start);
		for (index = 1; index < ROYALE_BEACON_MAXIMUM_CALLS; index++)
			CHECK(read_calls[index].slot == NONE, "a call %d read that was not sent", index);
		CHECK(royale_beacon_read(buffer, written - 1, 10, got, read_calls) == NONE, "a short part read");
		CHECK(royale_beacon_read(buffer, written, 11, got, read_calls) == NONE, "a part for other squads read");
		CHECK(royale_beacon_write(spent, 10, calls, buffer, written - 1) == 0, "written into too little room");
		buffer[1 + 2 + 1] = ROYALE_RULES_MAXIMUM_SLOTS;
		CHECK(royale_beacon_read(buffer, written, 10, got, read_calls) == NONE, "a caller past the slots read");
		/* (no squads, no calls: two bytes) */
		calls[2].slot = NONE;
		written = royale_beacon_write(spent, 0, calls, buffer, sizeof(buffer));
		CHECK(written == 2 && royale_beacon_read(buffer, written, 0, got, read_calls) == 2, "the empty part: %ld bytes",
			written);
		return 0;
	}
	CASE("call-get")
	{
		long slot = 99, start = 99;
		short beacon = 99;
		short index;

		for (index = 0; index < ROYALE_BEACON_MAXIMUM_CALLS; index++)
			royale.calls[index].slot = NONE;
		royale.calls[2].slot = 7;
		royale.calls[2].beacon = 1;
		royale.calls[2].start = 4321;
		fake_glassed = TRUE;
		CHECK(royale_beacon_call_get(2, &slot, &beacon, &start) && slot == 7 && beacon == 1 && start == 4321,
			"a held call read as %ld %d %ld", slot, beacon, start);
		CHECK(!royale_beacon_call_get(0, &slot, &beacon, &start), "an empty call read");
		CHECK(!royale_beacon_call_get(-1, &slot, &beacon, &start) &&
			!royale_beacon_call_get(ROYALE_BEACON_MAXIMUM_CALLS, &slot, &beacon, &start), "a call past the calls read");
		fake_glassed = FALSE;
		CHECK(!royale_beacon_call_get(2, &slot, &beacon, &start), "a call read outside a Glassed game");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
