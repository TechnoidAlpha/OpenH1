/*
MENU_AUTOSCROLL.C (test)

A table of scroll="pixel"'s middle-button autoscroll (menu_screen_tall.inc's
tall_auto_speed), as pre-PR af62ba7bd's: none within TALL_AUTO_DEAD of its
anchor, then faster further from it, toward the pointer's side, up to
TALL_AUTO_MOST. The generated under_test.inc supplies the constants and
tall_auto_speed.
*/

#include "harness.h"

#include <string.h>

#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))

#include "under_test.inc"

static void dead(void)
{
	CHECK(tall_auto_speed(0) == 0.0f, "the anchor's own place runs");
	CHECK(tall_auto_speed(TALL_AUTO_DEAD) == 0.0f, "the dead zone's edge below runs");
	CHECK(tall_auto_speed(-TALL_AUTO_DEAD) == 0.0f, "the dead zone's edge above runs");
}

static void sides(void)
{
	CHECK(tall_auto_speed(TALL_AUTO_DEAD + 10) > 0.0f, "below the anchor does not run down");
	CHECK(tall_auto_speed(-TALL_AUTO_DEAD - 10) < 0.0f, "above the anchor does not run up");
	CHECK(tall_auto_speed(TALL_AUTO_DEAD + 20) > tall_auto_speed(TALL_AUTO_DEAD + 10),
		"further from the anchor is no faster");
}

static void most(void)
{
	CHECK(tall_auto_speed(30000) == TALL_AUTO_MOST, "far below runs past its most");
	CHECK(tall_auto_speed(-30000) == -TALL_AUTO_MOST, "far above runs past its most");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "dead"))
		dead();
	else if (!strcmp(name, "sides"))
		sides();
	else if (!strcmp(name, "most"))
		most();
	else
		return 2;
	return 0;
}
