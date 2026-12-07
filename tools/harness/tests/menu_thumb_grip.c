/*
MENU_THUMB_GRIP.C (test)

A table of scroll="pixel"'s thumb: port/linux/game/menu_screen_tall.inc's
tall_thumb_on (the thumb and its grip, where a press takes it and the
pointer widens it) and tall_thumb_grow (its width grown and shrunk over
time). test_menu_thumb_grip.py takes the code and the constants.
*/

#include "harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

#include "under_test.inc"

static boolean near(real a, real b)
{
	return a > b - 0.0001f && a < b + 0.0001f;
}

static void thumb_on(void)
{
	real x = 300.0f, track = 200.0f;

	CHECK(tall_thumb_on(x, track, x, 50.0f), "the pointer on the thumb is not on it");
	CHECK(tall_thumb_on(x, track, x - TALL_THUMB_GAP, 50.0f), "the gap left of the thumb is not on it");
	CHECK(!tall_thumb_on(x, track, x - TALL_THUMB_GAP - 0.5f, 50.0f), "past the gap left of the thumb is on it");
	/* (its grip, right of its drawn width) */
	CHECK(tall_thumb_on(x, track, x + TALL_THUMB_WIDTH + TALL_THUMB_GRIP - 0.5f, 50.0f), "the grip's right is not on it");
	CHECK(tall_thumb_on(x, track, x + TALL_THUMB_WIDTH + 4.0f, 50.0f), "4 right of the thumb is not on it");
	CHECK(!tall_thumb_on(x, track, x + TALL_THUMB_WIDTH + TALL_THUMB_GRIP, 50.0f), "past the grip is on it");
	/* (along its track only) */
	CHECK(tall_thumb_on(x, track, x, 0.0f), "the track's top is not on it");
	CHECK(!tall_thumb_on(x, track, x, -1.0f), "above the track is on it");
	CHECK(!tall_thumb_on(x, track, x, track), "the track's foot is on it");
	CHECK(TALL_THUMB_GRIP > TALL_THUMB_GAP, "the grip (%.1f) is no wider than the old gap (%.1f)",
		(double)TALL_THUMB_GRIP, (double)TALL_THUMB_GAP);
}

static void thumb_grow(void)
{
	real wide = 0.0f;
	long frames = 0;

	/* (grown over TALL_THUMB_GROW_MS: 10 ms frames, the whole way in 9) */
	while (wide < 1.0f && frames < 100)
	{
		real was = wide;

		wide = tall_thumb_grow(wide, TRUE, 10);
		CHECK(wide > was && wide <= 1.0f, "a frame on, it grew from %.3f to %.3f", was, wide);
		frames++;
	}
	CHECK(frames == (long)((TALL_THUMB_GROW_MS + 9.0f) / 10.0f), "it grew in %ld 10 ms frames", frames);
	CHECK(near(tall_thumb_grow(1.0f, TRUE, 10), 1.0f), "a grown thumb grew past its width");
	CHECK(near(tall_thumb_grow(0.95f, TRUE, 45), 1.0f), "a nearly grown thumb grew to %.3f, past its width",
		tall_thumb_grow(0.95f, TRUE, 45));
	CHECK(near(tall_thumb_grow(0.0f, TRUE, 45), 45.0f / TALL_THUMB_GROW_MS), "45 ms grew it %.3f",
		tall_thumb_grow(0.0f, TRUE, 45));
	/* (shrunk the same way) */
	CHECK(near(tall_thumb_grow(1.0f, FALSE, 45), 1.0f - 45.0f / TALL_THUMB_GROW_MS), "45 ms shrank it to %.3f",
		tall_thumb_grow(1.0f, FALSE, 45));
	CHECK(near(tall_thumb_grow(0.0f, FALSE, 10), 0.0f), "an own-width thumb shrank past it");
	CHECK(near(tall_thumb_grow(0.2f, FALSE, 1000), 0.0f), "a long frame shrank it past its own width");
	/* (no time known: at once) */
	CHECK(near(tall_thumb_grow(0.0f, TRUE, 0), 1.0f), "with no time known it grew to %.3f",
		tall_thumb_grow(0.0f, TRUE, 0));
	CHECK(near(tall_thumb_grow(1.0f, FALSE, 0), 0.0f), "with no time known it shrank to %.3f",
		tall_thumb_grow(1.0f, FALSE, 0));
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "thumb-on"))
		thumb_on();
	else if (!strcmp(name, "thumb-grow"))
		thumb_grow();
	else
		return 2;
	return 0;
}
