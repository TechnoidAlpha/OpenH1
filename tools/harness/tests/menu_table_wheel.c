/*
MENU_TABLE_WHEEL.C (test)

A table's wheel="": the rows a desktop wheel's notches scroll a table of
scroll="pixel"'s view. The generated under_test.inc supplies tall_wheel_rows
from menu_screen_tall.inc.
*/

#include "harness.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

#include "under_test.inc"

static void unset(void)
{
	CHECK(tall_wheel_rows(1.0f, 1) == 1.0f, "a table with no wheel scrolls other than a row a notch");
	CHECK(tall_wheel_rows(3.0f, 1) == 3.0f, "three notches with no wheel are not three rows");
	CHECK(tall_wheel_rows(2.0f, 0) == 2.0f, "a wheel under 1 is not a row a notch");
	CHECK(tall_wheel_rows(2.0f, -3) == 2.0f, "a negative wheel is not a row a notch");
}

static void rows(void)
{
	CHECK(tall_wheel_rows(1.0f, 3) == 3.0f, "a notch does not scroll the wheel's rows");
	CHECK(tall_wheel_rows(2.0f, 5) == 10.0f, "two notches do not scroll twice the wheel's rows");
	CHECK(tall_wheel_rows(1.0f, 9) == 5.0f, "a wheel past 5 is not 5 rows");
	CHECK(tall_wheel_rows(0.5f, 2) == 1.0f, "half a notch (a fine wheel) is not half the rows");
}

static void up(void)
{
	CHECK(tall_wheel_rows(-1.0f, 3) == -3.0f, "a notch up does not scroll the rows up");
	CHECK(tall_wheel_rows(-2.0f, 9) == -10.0f, "a wheel past 5 up is not 5 rows a notch");
	CHECK(tall_wheel_rows(0.0f, 4) == 0.0f, "no notch scrolls");
}

static void anywhere(void)
{
	CHECK(tall_wheel_scrolls(TRUE, FALSE, NULL), "a table's view does not scroll at the wheel over its rows");
	CHECK(!tall_wheel_scrolls(FALSE, FALSE, NULL), "a table with no wheel scrolls at the wheel off its rows");
	CHECK(tall_wheel_scrolls(FALSE, FALSE, "3"), "a table with a wheel does not scroll at the wheel off its rows (P22)");
	CHECK(tall_wheel_scrolls(FALSE, FALSE, "goat.menu.wheel"), "a table whose wheel is a binding does not scroll off its rows");
	CHECK(tall_wheel_scrolls(TRUE, FALSE, "3"), "a table with a wheel does not scroll at the wheel over its rows");
	CHECK(!tall_wheel_scrolls(FALSE, TRUE, "3"), "a table with a wheel scrolls at the wheel over its tabs (P39)");
}

static void frames(void)
{
	CHECK(tall_row_frame(FALSE, TRUE, TRUE, TRUE) == 2, "the chosen row of a scrolling table is not marked");
	CHECK(tall_row_frame(FALSE, TRUE, FALSE, FALSE) == 2, "the chosen row is not marked");
	CHECK(tall_row_frame(FALSE, FALSE, TRUE, TRUE) == 0,
		"a scrolling table plates its focus slot with the chosen row out of sight (P22)");
	CHECK(tall_row_frame(FALSE, FALSE, TRUE, FALSE) == 1, "a table that does not scroll does not plate its focus");
	CHECK(tall_row_frame(TRUE, TRUE, TRUE, FALSE) == 0, "a heading is plated");
	CHECK(tall_row_frame(FALSE, FALSE, FALSE, FALSE) == 0, "a row neither chosen nor focused is plated");
}

/* the focused plate: rows 3 on in the first slot, the chosen row 5 */
static void plate(void)
{
	CHECK(tall_plate_focus(TRUE, 2, 3, 5, TRUE), "a scrolling table's focus slot with the chosen row not plated");
	CHECK(!tall_plate_focus(TRUE, 0, 3, 5, TRUE),
		"a scrolling table plates the first slot with the chosen row wheeled out of sight (P22)");
	CHECK(!tall_plate_focus(FALSE, 2, 3, 5, TRUE), "a slot without the engine's focus plated");
	CHECK(tall_plate_focus(TRUE, 0, 3, 5, FALSE), "a table that does not scroll does not plate its focus");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "unset"))
		unset();
	else if (!strcmp(name, "rows"))
		rows();
	else if (!strcmp(name, "up"))
		up();
	else if (!strcmp(name, "anywhere"))
		anywhere();
	else if (!strcmp(name, "frames"))
		frames();
	else if (!strcmp(name, "plate"))
		plate();
	else
		return 2;
	return 0;
}
