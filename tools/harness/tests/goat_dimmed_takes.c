/*
GOAT_DIMMED_TAKES.C (test)

GOAT Settings' dimmed rows (goat_settings.inc's goat_dimmed_takes): Left,
Right, A and a click on its bar are taken with an error sound, as pre-PR
af62ba7bd; X's RESET and R3's PIN are not. The generated under_test.inc
supplies goat_dimmed_takes.
*/

#include "harness.h"

#include <string.h>

#include "under_test.inc"

static void steps(void)
{
	CHECK(goat_dimmed_takes("goat left"), "Left on a dimmed row falls through, silent");
	CHECK(goat_dimmed_takes("goat right"), "Right on a dimmed row falls through, silent");
}

static void presses(void)
{
	CHECK(goat_dimmed_takes("goat row"), "A on a dimmed row is not taken");
	CHECK(goat_dimmed_takes("goat pick"), "a click on a dimmed row's bar is not taken");
}

static void others(void)
{
	CHECK(!goat_dimmed_takes("goat reset"), "X's RESET is refused on a dimmed row");
	CHECK(!goat_dimmed_takes("goat pin"), "R3's PIN is refused on a dimmed row");
	CHECK(!goat_dimmed_takes("goat cancel"), "B is swallowed on a dimmed row");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "steps"))
		steps();
	else if (!strcmp(name, "presses"))
		presses();
	else if (!strcmp(name, "others"))
		others();
	else
		return 2;
	return 0;
}
