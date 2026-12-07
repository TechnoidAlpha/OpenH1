/*
TALL_DRAG_ALONG.C (test)

A control bar dragged (menu_screen_tall.inc's tall_drag_along): nothing
until the pointer has moved MENU_SLIDER_DOUBLE_SLOP from the press, then
its value where the pointer is along the bar, held to the bar's ends past
them. The generated under_test.inc is the rule's function.
*/

#include "harness.h"

#include <string.h>

#ifndef ABS
#define ABS(x) ((x) < 0 ? -(x) : (x))
#endif
#ifndef PIN
#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#endif
#define NONE (-1)
#define MENU_SLIDER_DOUBLE_SLOP 4.0f

#include "under_test.inc"

/* a press that has not moved past the slop drags nothing */
static void slop(void)
{
	CHECK(tall_drag_along(100, 100, 0, 0, 200) == NONE, "a press that did not move drags");
	CHECK(tall_drag_along(103, 100, 0, 0, 200) == NONE, "a press that moved under the slop drags");
	CHECK(tall_drag_along(97, 100, 0, 0, 200) == NONE, "a press that moved left under the slop drags");
	CHECK(tall_drag_along(104, 100, 0, 0, 200) == 520, "a press that moved the slop does not drag");
	CHECK(tall_drag_along(100, 100, 1, 0, 200) == 500, "a drag back to where it began stops");
}

/* the value follows the pointer along the bar */
static void along(void)
{
	CHECK(tall_drag_along(150, 120, 1, 100, 200) == 250, "a quarter along is not 250");
	CHECK(tall_drag_along(299, 100, 1, 100, 200) == 995, "the bar's last pixel is not its last value");
	CHECK(tall_drag_along(100, 150, 1, 100, 200) == 0, "the bar's left end is not 0");
}

/* past the bar's ends: held at them */
static void ends(void)
{
	CHECK(tall_drag_along(10, 150, 1, 100, 200) == 0, "past the left end is not 0");
	CHECK(tall_drag_along(500, 150, 1, 100, 200) == 999, "past the right end is not 999");
	CHECK(tall_drag_along(150, 100, 1, 100, 0) == NONE, "a bar of no width drags");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "slop"))
		slop();
	else if (!strcmp(name, "along"))
		along();
	else if (!strcmp(name, "ends"))
		ends();
	else
		return 2;
	return 0;
}
