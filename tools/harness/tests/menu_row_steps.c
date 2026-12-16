/* menu_row_steps.c: a table's rows take left and right (menu_screen_tall.inc's tall_row_widget and
tall_table_steps): a table with a left or right action, with display.goat_menus, gets the row that steps */
#include "harness.h"

#include <string.h>

struct menu_table_file
{
	char const *left_action;
	char const *right_action;
};

struct screen_tall
{
	struct menu_table_file const *table;
};

static boolean goat_menus;

static boolean config_boolean(char const *name)
{
	return !strcmp(name, "display.goat_menus") && goat_menus;
}

#include "under_test.inc"

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";

	CASE("widget")
	{
		CHECK(!strcmp(tall_row_widget(FALSE, FALSE, FALSE, TRUE), "step_row"), "a table that steps: the row that steps");
		CHECK(!strcmp(tall_row_widget(FALSE, FALSE, FALSE, FALSE), "row"), "one that does not: the plain row");
		CHECK(!strcmp(tall_row_widget(TRUE, FALSE, TRUE, TRUE), "lane_row"), "a lane's row stays a lane's");
		CHECK(!strcmp(tall_row_widget(FALSE, TRUE, TRUE, TRUE), "touch_row"), "a touchscreen's row stays a touchscreen's");
		CHECK(!strcmp(tall_row_widget(FALSE, FALSE, TRUE, TRUE), "plate_row"), "a table of plates that steps: no picture");
		CHECK(!strcmp(tall_row_widget(FALSE, FALSE, TRUE, FALSE), "plate_row"),
			"a list of plates (the CHANGES pop-up): no picture (P11)");
		return 0;
	}
	CASE("steps")
	{
		struct menu_table_file both = { "goat left", "goat right" };
		struct menu_table_file right = { NULL, "licenses page down" };
		struct menu_table_file none = { NULL, NULL };
		struct screen_tall tall = { &both };
		struct screen_tall bare = { NULL };

		goat_menus = TRUE;
		CHECK(tall_table_steps(&tall), "left and right: steps");
		tall.table = &right;
		CHECK(tall_table_steps(&tall), "right alone: steps");
		tall.table = &none;
		CHECK(!tall_table_steps(&tall), "neither: no step");
		CHECK(!tall_table_steps(&bare), "no table: no step");
		goat_menus = FALSE;
		tall.table = &both;
		CHECK(!tall_table_steps(&tall), "display.goat_menus off: the stock rows");
		return 0;
	}
	return 2;
}
