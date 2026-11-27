/*
STICK_DEAD_ZONE.INC

A stick's dead zone setting as the game takes it (xinput_sdl.c's
stick_dead_zones, the Stick Test's view), and the dead zone the Stick Test
suggests from a stick's drift at rest. Pure: tools/harness/tests
(test_stick_dead_zone.py) compiles it alone.

input.left_stick_dead_zone and input.right_stick_dead_zone: a percentage of
the travel (0 to STICK_DEAD_ZONE_MAXIMUM), -1 the game's own (27%,
STICK_DEAD_RANGE), or -2, STICK TEST: the stick's own,
input.left_stick_tested_dead_zone or input.right_stick_tested_dead_zone, which
the Stick Test keeps; a stick never tested, XInput's own dead zones
(XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE 7849 and
XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE 8689 of 32767: 24% and 27%).
*/

/* STICK TEST: the stick's tested dead zone */
#define STICK_DEAD_ZONE_TESTED (-2)
/* a stick never tested: XInput's own dead zones, in percent (24% the left,
27% the right) */
#define STICK_DEAD_ZONE_UNTESTED_LEFT 24
#define STICK_DEAD_ZONE_UNTESTED_RIGHT 27
/* the Stick Test's suggestion: the drift's percentage up to the next of
these steps above it (a stick at rest reads as none, with room to spare) */
#define STICK_DEAD_ZONE_SUGGESTION_STEP 5

/* a stick's (0 the left, 1 the right) dead zone setting as the game takes
it, in percent (below 0: the game's own): setting the setting's value,
tested the stick's tested dead zone (below 0: none yet) */
static long stick_dead_zone_resolve(long setting, long tested, int stick)
{
	if (setting != STICK_DEAD_ZONE_TESTED)
		return setting;
	if (tested >= 0 && tested <= STICK_DEAD_ZONE_MAXIMUM)
		return tested;
	return stick ? STICK_DEAD_ZONE_UNTESTED_RIGHT : STICK_DEAD_ZONE_UNTESTED_LEFT;
}

/* the dead zone the Stick Test suggests for a stick's drift at rest (of
32767): the next step above the drift's percentage, at most
STICK_DEAD_ZONE_MAXIMUM */
static long stick_dead_zone_suggestion(long drift)
{
	long percent = (drift < 0 ? 0 : drift) * 100 / 32767;
	long suggestion = (percent / STICK_DEAD_ZONE_SUGGESTION_STEP + 1) * STICK_DEAD_ZONE_SUGGESTION_STEP;

	return suggestion > STICK_DEAD_ZONE_MAXIMUM ? STICK_DEAD_ZONE_MAXIMUM : suggestion;
}
