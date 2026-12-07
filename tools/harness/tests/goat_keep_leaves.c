/*
GOAT_KEEP_LEAVES.C (test)

GOAT Settings' KEEP or REVERT asked as B's SAVE leaves (goat_keep_revert.inc's
goat_keep_leaves), as pre-PR af62ba7bd's: KEEP leaves Settings then; REVERT,
B, an answer after the countdown's end, and KEEP asked by APPLY stay. The
generated under_test.inc supplies it.
*/

#include "harness.h"

#include <string.h>

#include "under_test.inc"

static void keep(void)
{
	CHECK(goat_keep_leaves(TRUE, TRUE, "goat keep"), "KEEP asked as B's SAVE left stays on Settings");
}

static void stay(void)
{
	CHECK(!goat_keep_leaves(TRUE, TRUE, "goat keep revert"), "REVERT asked as B's SAVE left leaves Settings");
	CHECK(!goat_keep_leaves(TRUE, FALSE, "goat keep"), "KEEP asked by APPLY leaves Settings");
	CHECK(!goat_keep_leaves(FALSE, TRUE, "goat keep"), "an answer after the countdown's end leaves Settings");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "keep"))
		keep();
	else if (!strcmp(name, "stay"))
		stay();
	else
		return 2;
	return 0;
}
