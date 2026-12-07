/*
TALL_LIST_WIDTH.C (test)

A list pop-up's width (menu_screen_tall.inc): the value that opened it, its
columns or its least, the widest. The generated under_test.inc is the
rule's function.
*/

#include "harness.h"

#include <string.h>

#define TALL_LIST_LEAST 200

#include "under_test.inc"

/* a value wider than the columns: the value's */
static void anchor(void)
{
	CHECK(tall_list_width(260, 150) == 260, "a wide value gives %d, not 260", tall_list_width(260, 150));
	CHECK(tall_list_width(150, 260) == 260, "wider columns give %d, not 260", tall_list_width(150, 260));
}

/* short values and columns, or none: the least */
static void least(void)
{
	CHECK(tall_list_width(120, 150) == 200, "a short list gives %d, not the least", tall_list_width(120, 150));
	CHECK(tall_list_width(0, 0) == 200, "no anchor or columns gives %d", tall_list_width(0, 0));
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "anchor"))
		anchor();
	else if (!strcmp(name, "least"))
		least();
	else
		return 2;
	return 0;
}
