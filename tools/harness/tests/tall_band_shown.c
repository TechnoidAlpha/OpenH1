/*
TALL_BAND_SHOWN.C (test)

A value's arrows and a row's mark in a tall screen's rows' band
(menu_screen_tall.inc): inside, wholly shown; wholly past an end, not shown;
partly past, faded over the fade's units. The generated under_test.inc is
the rule's function.
*/

#include "harness.h"

#include <string.h>

#include "under_test.inc"

static int near(real value, real wanted)
{
	return value > wanted - 0.001f && value < wanted + 0.001f;
}

/* inside the band: all of it */
static void inside(void)
{
	CHECK(near(tall_band_shown(20.0f, 30.0f, 10.0f, 100.0f, 8.0f), 1.0f), "inside gives %f",
		(double)tall_band_shown(20.0f, 30.0f, 10.0f, 100.0f, 8.0f));
	CHECK(near(tall_band_shown(10.0f, 100.0f, 10.0f, 100.0f, 8.0f), 1.0f), "edge to edge gives %f",
		(double)tall_band_shown(10.0f, 100.0f, 10.0f, 100.0f, 8.0f));
}

/* wholly past either end: none of it */
static void outside(void)
{
	CHECK(near(tall_band_shown(101.0f, 103.0f, 10.0f, 100.0f, 8.0f), 0.0f), "below the foot gives %f",
		(double)tall_band_shown(101.0f, 103.0f, 10.0f, 100.0f, 8.0f));
	CHECK(near(tall_band_shown(7.0f, 9.0f, 10.0f, 100.0f, 8.0f), 0.0f), "above the top gives %f",
		(double)tall_band_shown(7.0f, 9.0f, 10.0f, 100.0f, 8.0f));
}

/* partly past: faded by what is past, none past the fade */
static void partly(void)
{
	CHECK(near(tall_band_shown(90.0f, 104.0f, 10.0f, 100.0f, 8.0f), 0.5f), "4 past the foot gives %f",
		(double)tall_band_shown(90.0f, 104.0f, 10.0f, 100.0f, 8.0f));
	CHECK(near(tall_band_shown(8.0f, 20.0f, 10.0f, 100.0f, 8.0f), 0.75f), "2 past the top gives %f",
		(double)tall_band_shown(8.0f, 20.0f, 10.0f, 100.0f, 8.0f));
	CHECK(near(tall_band_shown(90.0f, 110.0f, 10.0f, 100.0f, 8.0f), 0.0f), "10 past the foot gives %f",
		(double)tall_band_shown(90.0f, 110.0f, 10.0f, 100.0f, 8.0f));
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "inside"))
		inside();
	else if (!strcmp(name, "outside"))
		outside();
	else if (!strcmp(name, "partly"))
		partly();
	else
		return 2;
	return 0;
}
