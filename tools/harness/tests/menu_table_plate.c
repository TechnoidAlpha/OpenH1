/*
MENU_TABLE_PLATE.C (test)

The plate and list helpers taken from menu_screen_tall.inc. The generated
under_test.inc supplies tall_plate_dimmed, tall_plate_pin_mark and
tall_list_place.
*/

#include "harness.h"

#define TALL_ROW_HEIGHT 24
#define TALL_PLATE_STEP 29
#define TALL_PLATE_SEEN 0x020A29UL
#define TALL_LIST_LEAST 200
#define TALL_LIST_MOST 10
#define TALL_LIST_BAR_GAP 8
#define PROMPT_TOP 1
#define TALL_PROMPT_HEIGHT 24

#include "under_test.inc"

static void dimmed(void)
{
	/* (each channel two thirds of the way to 0x020A29, its alpha kept) */
	CHECK(tall_plate_dimmed(0xFFFFFFFFUL) == 0x565B70FFUL, "white is not dimmed toward the seen color");
	CHECK(tall_plate_dimmed(0x10203000UL) == 0x06112B00UL, "a transparent color's alpha is not kept");
	CHECK(tall_plate_dimmed(0x020A2980UL) == 0x020A2980UL, "the seen color itself is moved");
}

static void pin_mark(void)
{
	CHECK(tall_plate_pin_mark(0, 1) == 0, "a row of no pin has a mark");
	CHECK(tall_plate_pin_mark(1, 0) == 0, "an unfocused unpinned row is marked");
	CHECK(tall_plate_pin_mark(1, 1) == 1, "a focused unpinned row is not hollow");
	CHECK(tall_plate_pin_mark(2, 0) == 2 && tall_plate_pin_mark(2, 1) == 2, "a pinned row is not filled");
}

static void list_place(void)
{
	short x, width, top, rows_height;

	tall_list_place(100, 0, 0, &x, &width, &top, &rows_height);
	CHECK(x == 220 && width == 200 && top == 228 && rows_height == 24, "the least one-row list is wrong");
	tall_list_place(300, 10, 0, &x, &width, &top, &rows_height);
	CHECK(x == 170 && width == 300 && top == 98 && rows_height == 285, "the ten-row list is wrong");
	tall_list_place(300, 50, 1, &x, &width, &top, &rows_height);
	CHECK(x == 170 && width == 300 && top == 81 && rows_height == 285, "fifty rows with a bar are not clamped to ten");
	tall_list_place(240, 3, 1, &x, &width, &top, &rows_height);
	CHECK(x == 200 && width == 240 && top == 183 && rows_height == 82, "three rows with a bar are wrong");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "dimmed"))
		dimmed();
	else if (!strcmp(name, "pin-mark"))
		pin_mark();
	else if (!strcmp(name, "list-place"))
		list_place();
	else
		return 2;
	return 0;
}
