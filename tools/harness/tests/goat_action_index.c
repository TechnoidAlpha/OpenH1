/*
GOAT_ACTION_INDEX.C (test)

GOAT Settings' actions (goat_settings.inc): the table's row an action is for
is its place on the table, counted from the first row shown, so the row in
goat.rows is that place from goat.first; NONE is the chosen row. The
generated under_test.inc is the rule's function.
*/

#include "harness.h"

#include <string.h>

#include "under_test.inc"

/* the table at its top: a row's place is its index */
static void top(void)
{
	CHECK(goat_action_index(4, 0, 9) == 4, "place 4 at the top is row %d, not 4", goat_action_index(4, 0, 9));
}

/* the table scrolled 3 rows: place 7 is row 10 (HDR CALIBRATION under the
first 3), not row 7 */
static void scrolled(void)
{
	CHECK(goat_action_index(7, 3, 0) == 10, "place 7 scrolled 3 is row %d, not 10", goat_action_index(7, 3, 0));
	CHECK(goat_action_index(0, 3, 0) == 3, "the first shown scrolled 3 is row %d, not 3",
		goat_action_index(0, 3, 0));
}

/* no row given (a key on the screen): the chosen row, wherever the table is */
static void chosen(void)
{
	CHECK(goat_action_index(NONE, 3, 11) == 11, "no row given is row %d, not the chosen 11",
		goat_action_index(NONE, 3, 11));
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "top"))
		top();
	else if (!strcmp(name, "scrolled"))
		scrolled();
	else if (!strcmp(name, "chosen"))
		chosen();
	else
		return 2;
	return 0;
}
