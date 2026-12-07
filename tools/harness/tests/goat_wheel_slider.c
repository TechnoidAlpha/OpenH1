/*
GOAT_WHEEL_SLIDER.C (test)

GOAT Settings' wheel over a slider (goat_settings.inc's goat_engaged_kept
and goat_wheel_steps): the slider the pointer last set is stepped by the
wheel while it is the row chosen and the pointer stays on it, as pre-PR
af62ba7bd (R581); anywhere else the wheel scrolls. The generated
under_test.inc supplies them.
*/

#include "harness.h"

#include <string.h>

#include "under_test.inc"

static void steps(void)
{
	CHECK(goat_wheel_steps(4, 3, 3), "the wheel over the slider just set, chosen, does not step it");
}

static void scrolls(void)
{
	CHECK(!goat_wheel_steps(0, 3, 3), "the wheel steps a slider the pointer never set");
	CHECK(!goat_wheel_steps(4, 2, 3), "the wheel steps a slider that is not the row chosen");
	CHECK(!goat_wheel_steps(4, 3, 5), "the wheel steps a slider the pointer is off");
	CHECK(!goat_wheel_steps(4, 3, NONE), "the wheel steps a slider with the pointer off the rows");
}

static void kept(void)
{
	CHECK(goat_engaged_kept(4, 3) == 4, "the slider set is let go while the pointer stays on it");
	CHECK(goat_engaged_kept(4, 2) == 0, "the slider set is kept after the pointer left it");
	CHECK(goat_engaged_kept(4, NONE) == 0, "the slider set is kept with the pointer off the rows");
	CHECK(goat_engaged_kept(0, NONE) == 0, "a slider is set from nothing");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "steps"))
		steps();
	else if (!strcmp(name, "scrolls"))
		scrolls();
	else if (!strcmp(name, "kept"))
		kept();
	else
		return 2;
	return 0;
}
