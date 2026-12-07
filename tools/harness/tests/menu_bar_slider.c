/*
MENU_BAR_SLIDER.C (test)

A bar between a column's arrows, Custom Edition's slider: helpers taken from
menu_screen_tall.inc. The generated under_test.inc supplies
tall_bar_end_radius, tall_bar_grip_left and tall_bar_grip_hollow.
*/

#include "harness.h"

#define TALL_BAR_ROUND_FROM 0.95f
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

#include "under_test.inc"

static int near(real a, real b)
{
	return a - b < 0.001f && b - a < 0.001f;
}

static void end_radius(void)
{
	short value;
	real last = 0.0f;

	CHECK(tall_bar_end_radius(0, 4.0f) == 0.0f, "an empty bar's end is rounded");
	CHECK(tall_bar_end_radius(500, 4.0f) == 0.0f, "a half bar's end is rounded");
	CHECK(tall_bar_end_radius(950, 4.0f) == 0.0f, "the end is rounded before 95 percent of the way");
	CHECK(tall_bar_end_radius(1000, 4.0f) == 4.0f, "a full bar's end is not the track's radius");
	CHECK(tall_bar_end_radius(1200, 4.0f) == 4.0f, "a bar past full is not the track's radius");
	CHECK(near(tall_bar_end_radius(975, 4.0f), 2.0f), "the easing's middle is not half the radius");
	CHECK(tall_bar_end_radius(960, 4.0f) < 0.6f, "the easing starts as fast as a line");
	CHECK(tall_bar_end_radius(990, 4.0f) > 3.4f, "the easing ends as fast as a line");
	for (value = 950; value <= 1000; value++)
	{
		real radius = tall_bar_end_radius(value, 4.0f);

		CHECK(radius >= last, "the end's radius shrinks as the bar fills");
		last = radius;
	}
	CHECK(tall_bar_end_radius(1000, 0.0f) == 0.0f && tall_bar_end_radius(990, -2.0f) == 0.0f,
		"a track of no radius gives a rounded end");
}

static void grip_left(void)
{
	CHECK(near(tall_bar_grip_left(150.0f, 100.0f, 200.0f, 8.0f), 146.0f), "the grip is not about the value");
	CHECK(near(tall_bar_grip_left(100.0f, 100.0f, 200.0f, 8.0f), 100.0f), "an empty bar's grip leaves the track");
	CHECK(near(tall_bar_grip_left(200.0f, 100.0f, 200.0f, 8.0f), 192.0f), "a full bar's grip leaves the track");
	CHECK(near(tall_bar_grip_left(90.0f, 100.0f, 200.0f, 8.0f), 100.0f), "a grip before the track is not kept in");
	CHECK(near(tall_bar_grip_left(210.0f, 100.0f, 200.0f, 8.0f), 192.0f), "a grip past the track is not kept in");
	CHECK(near(tall_bar_grip_left(101.0f, 100.0f, 104.0f, 8.0f), 98.0f), "a narrow track's grip is not centred");
}

static void hollow(void)
{
	CHECK(tall_bar_grip_hollow(145.0f, 8.0f, 150.0f, 10.0f), "a grip under the words is not hollow");
	CHECK(tall_bar_grip_hollow(152.0f, 8.0f, 150.0f, 10.0f), "a grip under the words' right half is not hollow");
	CHECK(!tall_bar_grip_hollow(100.0f, 8.0f, 150.0f, 10.0f), "a grip left of the words is hollow");
	CHECK(!tall_bar_grip_hollow(170.0f, 8.0f, 150.0f, 10.0f), "a grip right of the words is hollow");
	CHECK(!tall_bar_grip_hollow(132.0f, 8.0f, 150.0f, 10.0f), "a grip touching the words' left is hollow");
	CHECK(!tall_bar_grip_hollow(160.0f, 8.0f, 150.0f, 10.0f), "a grip touching the words' right is hollow");
	CHECK(!tall_bar_grip_hollow(146.0f, 8.0f, 150.0f, 0.0f), "a bar with no words has a hollow grip");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "end-radius"))
		end_radius();
	else if (!strcmp(name, "grip-left"))
		grip_left();
	else if (!strcmp(name, "hollow"))
		hollow();
	else
		return 2;
	return 0;
}
