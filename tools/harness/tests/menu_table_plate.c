/*
MENU_TABLE_PLATE.C (test)

The plate and list helpers taken from menu_screen_tall.inc. The generated
under_test.inc supplies tall_plate_dimmed, tall_plate_pin_mark,
tall_plate_look (with menu_screens.h's enum menu_screen_rest),
tall_plate_rows_top, tall_plate_words, tall_plate_heading,
tall_list_place, tall_list_across, tall_list_box_place,
tall_place_outside (a pop-up's box across its buttons as well as its rows,
a click outside it its B) and tall_panel_widget.
*/

#include "harness.h"

#ifndef MIN
#define MIN(a, b) ((a) > (b) ? (b) : (a))
#endif
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

#define TALL_ROW_HEIGHT 24
#define TALL_PLATE_STEP 29
#define TALL_PLATE_SEEN 0x020A29UL
#define TALL_PLATE_FILL 0x99000021UL
#define TALL_PLATE_FOCUSED 0xFF000C21UL
#define TALL_PLATE_EDGE 2.0f
#define TALL_LIST_LEAST 200
#define TALL_LIST_MOST 10
#define TALL_LIST_BAR_GAP 8
#define PROMPT_TOP 1
#define TALL_PROMPT_HEIGHT 24
#define TALL_TAB_HEIGHT 22
#define TALL_FOLDER_HEIGHT 29
#define TALL_FOLDER_ROWS_GAP 9
#define TALL_CONTROL_WORDS 0xCCCCCCFFUL
#define TALL_CONTROL_WORDS_BLUE 0x2895FFFFUL
#define TALL_HEADING_COLOR 0x6F9CD0FFUL
#define TALL_LIST_PAD 8.0f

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

static void plate_look(void)
{
	unsigned long fill = 0;
	real edge = -1.0f;

	CHECK(tall_plate_look(MENU_SCREEN_REST_FILL, FALSE, &fill, &edge) && fill == TALL_PLATE_FILL && edge == 0.0f,
		"a resting row of rest=fill is not on an unringed plate");
	fill = 0;
	edge = -1.0f;
	CHECK(tall_plate_look(MENU_SCREEN_REST_FILL, TRUE, &fill, &edge) && fill == TALL_PLATE_FOCUSED &&
		edge == TALL_PLATE_EDGE, "the focused row of rest=fill is not on its ringed plate");
	CHECK(!tall_plate_look(MENU_SCREEN_REST_NONE, FALSE, &fill, &edge), "a resting row of rest=none has a plate");
	fill = 0;
	edge = -1.0f;
	CHECK(tall_plate_look(MENU_SCREEN_REST_NONE, TRUE, &fill, &edge) && fill == TALL_PLATE_FOCUSED &&
		edge == TALL_PLATE_EDGE, "the focused row of rest=none is not on its ringed plate");
}

static void rows_top(void)
{
	/* (under folders, rest="none": the strip's top, half the tab and the
	folder, then the gap: 46 + 26 + 9) */
	CHECK(tall_plate_rows_top(MENU_SCREEN_REST_NONE, TRUE, 74, 46) == 81, "rest=none's rows not under the folders' gap");
	CHECK(tall_plate_rows_top(MENU_SCREEN_REST_NONE, TRUE, 80, 52) == 87, "the strip's own top not followed");
	CHECK(tall_plate_rows_top(MENU_SCREEN_REST_NONE, FALSE, 74, 46) == 74, "rest=none's rows moved with no folders");
	CHECK(tall_plate_rows_top(MENU_SCREEN_REST_FILL, TRUE, 74, 46) == 74, "rest=fill's rows moved under folders");
}

static void words(void)
{
	CHECK(tall_plate_words(MENU_SCREEN_REST_NONE, TRUE, 0, 0) == TALL_CONTROL_WORDS_BLUE,
		"a resting strong cell of rest=none is not blue");
	CHECK(tall_plate_words(MENU_SCREEN_REST_NONE, TRUE, 1, 0) == TALL_CONTROL_WORDS,
		"the focused strong cell of rest=none is not CE's light grey (P2)");
	CHECK(tall_plate_words(MENU_SCREEN_REST_NONE, TRUE, 2, 0) == TALL_CONTROL_WORDS,
		"the chosen strong cell of rest=none is not CE's light grey (P2)");
	CHECK(tall_plate_words(MENU_SCREEN_REST_FILL, TRUE, 1, 0) == 0xFFFFFFFFUL,
		"the focused strong cell of rest=fill is not white");
	CHECK(tall_plate_words(MENU_SCREEN_REST_FILL, TRUE, 0, 0) == 0xFFFFFFFFUL,
		"a resting strong cell of rest=fill is not white");
	CHECK(tall_plate_words(MENU_SCREEN_REST_NONE, FALSE, 0, 0) == 0, "a plain cell is given a color");
	CHECK(tall_plate_words(MENU_SCREEN_REST_NONE, TRUE, 0, 0x11223344UL) == 0x11223344UL,
		"a cell's own color is not kept");
}

static void heading(void)
{
	CHECK(tall_plate_heading(MENU_SCREEN_REST_NONE) == TALL_CONTROL_WORDS_BLUE, "rest=none's heading not blue");
	CHECK(tall_plate_heading(MENU_SCREEN_REST_FILL) == TALL_HEADING_COLOR, "rest=fill's heading changed");
}

static void list_buttons(void)
{
	real left, right;

	/* (rows 220 wide at 210 of 640, drawn 80 in on a wider screen; buttons
	341 wide in all) */
	tall_list_across(290.0f, 510.0f, 210, 341, &left, &right);
	CHECK(left == 80.0f + 320.0f - 170.0f, "the box's left at %g, not the buttons' 230", left);
	CHECK(right == 80.0f + 320.0f + 171.0f, "the box's right at %g, not the buttons' 571", right);
	/* (buttons narrower than the rows: the rows' own) */
	tall_list_across(290.0f, 510.0f, 210, 100, &left, &right);
	CHECK(left == 290.0f && right == 510.0f, "the box from %g to %g, not the rows' 290 to 510", left, right);
	/* (no buttons) */
	tall_list_across(290.0f, 510.0f, 210, 0, &left, &right);
	CHECK(left == 290.0f && right == 510.0f, "the box without buttons from %g to %g, not 290 to 510", left, right);
}

static void list_outside(void)
{
	real box[4];

	/* (rows 220 wide from 210, 2 rows from 100 (53 tall), the bar's room
	under them (33), buttons 341 wide; the pad 8 past each side) */
	tall_list_box_place(210.0f, 100.0f, 430.0f, 210, 341, 53.0f, TRUE, box);
	CHECK(box[0] == 320.0f - 170.0f - 8.0f && box[2] == 320.0f + 171.0f + 8.0f, "the box across from %g to %g, "
		"not 142 to 499", box[0], box[2]);
	CHECK(box[1] == 92.0f && box[3] == 100.0f + 53.0f + 33.0f + 8.0f, "the box down from %g to %g, not 92 to 194",
		box[1], box[3]);
	CHECK(!tall_place_outside(320.0f, 170.0f, box), "a click on the buttons is outside the box");
	CHECK(!tall_place_outside(145.0f, 95.0f, box), "a click in the pad is outside the box");
	CHECK(tall_place_outside(320.0f, 400.0f, box), "a click under the box is not outside it");
	CHECK(tall_place_outside(100.0f, 120.0f, box), "a click left of the box is not outside it");
	CHECK(tall_place_outside(320.0f, 194.0f, box), "a click on the box's foot edge is not outside it");
	/* (no bar shown: the rows' own box, no room under them) */
	tall_list_box_place(210.0f, 100.0f, 430.0f, 210, 341, 53.0f, FALSE, box);
	CHECK(box[0] == 202.0f && box[2] == 438.0f && box[3] == 161.0f, "the box without its bar is %g..%g down to %g, "
		"not 202..438 down to 161", box[0], box[2], box[3]);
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

static void rest_fits(void)
{
	CHECK(table_rest_fits(MENU_SCREEN_REST_NONE, MENU_SCREEN_STYLE_PLATE), "rest=none refused on a plate table");
	CHECK(table_rest_fits(MENU_SCREEN_REST_NONE, MENU_SCREEN_STYLE_LIST), "rest=none refused on a list (P29)");
	CHECK(!table_rest_fits(MENU_SCREEN_REST_NONE, MENU_SCREEN_STYLE_STOCK), "rest=none taken on a stock table");
	CHECK(table_rest_fits(MENU_SCREEN_REST_FILL, MENU_SCREEN_STYLE_STOCK), "rest=fill refused on a stock table");
}

static void panel_widget(void)
{
	CHECK(!strcmp(tall_panel_widget(TRUE), "plate_panel"), "a plate panel has the stock panel's picture");
	CHECK(!strcmp(tall_panel_widget(FALSE), "panel"), "a stock panel lost its picture");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "dimmed"))
		dimmed();
	else if (!strcmp(name, "pin-mark"))
		pin_mark();
	else if (!strcmp(name, "plate-look"))
		plate_look();
	else if (!strcmp(name, "rows-top"))
		rows_top();
	else if (!strcmp(name, "words"))
		words();
	else if (!strcmp(name, "heading"))
		heading();
	else if (!strcmp(name, "list-place"))
		list_place();
	else if (!strcmp(name, "rest-fits"))
		rest_fits();
	else if (!strcmp(name, "panel-widget"))
		panel_widget();
	else if (!strcmp(name, "list-buttons"))
		list_buttons();
	else if (!strcmp(name, "list-outside"))
		list_outside();
	else
		return 2;
	return 0;
}
