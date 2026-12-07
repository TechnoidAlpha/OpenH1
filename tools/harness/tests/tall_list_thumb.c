/*
TALL_LIST_THUMB.C (test)

A list pop-up's thumb (menu_screen_tall.inc), by rows: none while all its
rows show; its height the share shown (the least at least), its top at the
track's top for the first rows and at its foot for the last. The generated
under_test.inc is the rule's function.
*/

#include "harness.h"

#include <string.h>

#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#ifndef PIN
#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#endif
#define TALL_THUMB_LEAST 16.0f

#include "under_test.inc"

static int near(real a, real b)
{
	return a - b < 0.01f && b - a < 0.01f;
}

/* all rows shown: no thumb */
static void none(void)
{
	real top = -1.0f, height = -1.0f;

	CHECK(!tall_list_thumb(0, 10, 10, 200.0f, &top, &height), "ten rows of ten shown give a thumb");
	CHECK(!tall_list_thumb(0, 4, 10, 200.0f, &top, &height), "four rows give a thumb");
}

/* twenty rows, ten shown: half the track, at its top, then its foot */
static void places(void)
{
	real top = -1.0f, height = -1.0f;

	CHECK(tall_list_thumb(0, 20, 10, 200.0f, &top, &height), "twenty rows of ten shown give no thumb");
	CHECK(near(height, 100.0f), "the thumb is %f tall, not half the track", (double)height);
	CHECK(near(top, 0.0f), "the first rows' thumb is at %f, not the top", (double)top);
	tall_list_thumb(10, 20, 10, 200.0f, &top, &height);
	CHECK(near(top, 100.0f), "the last rows' thumb is at %f, not the foot", (double)top);
	tall_list_thumb(5, 20, 10, 200.0f, &top, &height);
	CHECK(near(top, 50.0f), "the middle rows' thumb is at %f, not the middle", (double)top);
}

/* many rows: the least height */
static void least(void)
{
	real top, height;

	tall_list_thumb(0, 1000, 10, 200.0f, &top, &height);
	CHECK(near(height, 16.0f), "a thousand rows' thumb is %f tall, not the least", (double)height);
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "none"))
		none();
	else if (!strcmp(name, "places"))
		places();
	else if (!strcmp(name, "least"))
		least();
	else
		return 2;
	return 0;
}
