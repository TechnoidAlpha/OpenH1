/*
GOAT_MEMORY_ROW.C (test)

GOAT Settings opened again (goat_settings.inc's goat_memory_row): the row
the tab had last, found by its model row, else its heading, else its place,
as pre-PR af62ba7bd's B5 (menu_nav_restore). The generated under_test.inc
supplies goat_memory_row; the rows here are stand-ins.
*/

#include "harness.h"

#include <string.h>

struct halo_menu_model_row { int unused; };
struct goat_row { struct halo_menu_model_row const *row; char const *heading; };

static struct halo_menu_model_row model[6];
static char const heading_a[] = "VIDEO", heading_b[] = "AUDIO";
/* 0 heading, 1-3 rows, 4 heading, 5-6 rows */
static struct goat_row rows[7] =
{
	{ NULL, heading_a }, { &model[0], NULL }, { &model[1], NULL }, { &model[2], NULL },
	{ NULL, heading_b }, { &model[3], NULL }, { &model[4], NULL },
};

static int takes(void *data, short row)
{
	(void)data;
	return row >= 0 && row < 7 && rows[row].row != NULL;
}

#include "under_test.inc"

static void found(void)
{
	CHECK(goat_memory_row(rows, 7, &model[3], NULL, 1, takes) == 5, "the row is not found by its model row");
	CHECK(goat_memory_row(rows, 7, &model[1], NULL, 6, takes) == 2, "the place wins over the model row");
}

static void place(void)
{
	CHECK(goat_memory_row(rows, 7, &model[5], NULL, 4, takes) == 5, "a row gone does not fall to the next at its place");
	CHECK(goat_memory_row(rows, 7, &model[5], NULL, 9, takes) == 6, "a row gone past the end is not the last");
	CHECK(goat_memory_row(rows, 7, NULL, heading_b, 0, takes) == 1, "a heading, which takes no focus, is chosen");
}

static void none(void)
{
	CHECK(goat_memory_row(rows, 0, &model[0], NULL, 0, takes) == NONE, "an empty tab gives a row");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "found"))
		found();
	else if (!strcmp(name, "place"))
		place();
	else if (!strcmp(name, "none"))
		none();
	else
		return 2;
	return 0;
}
