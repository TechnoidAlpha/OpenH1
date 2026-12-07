/*
GOAT_BACK_FIRST.C (test)

Back from a page section's page in GOAT Settings (goat_settings.inc): the
first row shown puts the row that opened it in the middle (half the rows
shown above it), not at the foot; not back, the fallback. The generated
under_test.inc is the rule's function.
*/

#include "harness.h"

#include <string.h>

#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

#include "under_test.inc"

/* 10 rows shown: row 12 in the middle, 5 above it */
static void middle(void)
{
	CHECK(goat_back_first(TRUE, 3, 12, 10) == 7, "row 12 of 10 shown gave first %d, not 7",
		goat_back_first(TRUE, 3, 12, 10));
	CHECK(goat_back_first(TRUE, 0, 11, 9) == 7, "row 11 of 9 shown gave first %d, not 7",
		goat_back_first(TRUE, 0, 11, 9));
}

/* a row near the top: the list from its first row */
static void top(void)
{
	CHECK(goat_back_first(TRUE, 3, 2, 10) == 0, "row 2 gave first %d, not 0", goat_back_first(TRUE, 3, 2, 10));
}

/* not back from a page, or no rows shown: the fallback */
static void fallback(void)
{
	CHECK(goat_back_first(FALSE, 3, 12, 10) == 3, "not back gave %d", goat_back_first(FALSE, 3, 12, 10));
	CHECK(goat_back_first(TRUE, 3, 12, 0) == 3, "no rows shown gave %d", goat_back_first(TRUE, 3, 12, 0));
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "middle"))
		middle();
	else if (!strcmp(name, "top"))
		top();
	else if (!strcmp(name, "fallback"))
		fallback();
	else
		return 2;
	return 0;
}
