/*
MENU_TABLE_CONTROL.C (test)

The control cell's helpers taken from menu_screen_tall.inc (kind="control").
The generated under_test.inc supplies tall_control_span,
tall_control_segments_fit, tall_control_thousandths, tall_control_at,
tall_control_arrow and tall_plate_dimmed. tall_wide is the layout's move at
16:9; here it is the move as given, times wide (0 at 4:3).
*/

#include "harness.h"

#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define TALL_MAXIMUM_COLUMNS 8
#define MENU_TABLE_CHOICES 4
#define TALL_CONTROL_ARROW 12
#define TALL_CONTROL_TAP 48
#define TALL_PLATE_SEEN 0x020A29UL

enum
{
	MENU_TABLE_CONTROL_NONE,
	MENU_TABLE_CONTROL_SEGMENTS,
	MENU_TABLE_CONTROL_BAR,
	MENU_TABLE_CONTROL_PIP
};

struct screen_row_widgets
{
	short control_x[TALL_MAXIMUM_COLUMNS], control_move[TALL_MAXIMUM_COLUMNS],
		control_width[TALL_MAXIMUM_COLUMNS], control_grow[TALL_MAXIMUM_COLUMNS];
	short control[TALL_MAXIMUM_COLUMNS];
};

static short wide;

static short tall_wide(short dx, boolean grows, boolean centred)
{
	(void)grows;
	(void)centred;
	return (short)(dx * wide);
}

#include "under_test.inc"

/* a row whose column 1 is a control at x 300, 200 wide, moved 10 and grown 40 at 16:9 */
static struct screen_row_widgets row_of(short control)
{
	struct screen_row_widgets row;

	memset(&row, 0, sizeof(row));
	row.control_x[1] = 300;
	row.control_move[1] = 10;
	row.control_width[1] = 200;
	row.control_grow[1] = 40;
	row.control[1] = control;
	return row;
}

static void thousandths(void)
{
	CHECK(tall_control_thousandths(100, 100, 200) == 0, "a place's left is not 0");
	CHECK(tall_control_thousandths(200, 100, 200) == 500, "a place's middle is not 500");
	CHECK(tall_control_thousandths(299, 100, 200) == 995, "a place's last unit is not 995");
	CHECK(tall_control_thousandths(300, 100, 200) == NONE, "past a place's right is on it");
	CHECK(tall_control_thousandths(99, 100, 200) == NONE, "before a place's left is on it");
	CHECK(tall_control_thousandths(100, 100, 0) == NONE, "a place of no width is clicked");
}

static void span(void)
{
	struct screen_row_widgets row = row_of(MENU_TABLE_CONTROL_BAR);
	short left, width;

	wide = 0;
	tall_control_span(&row, 1, &left, &width);
	CHECK(left == 300 && width == 200, "the place at 4:3 is wrong: %d %d", left, width);
	wide = 1;
	tall_control_span(&row, 1, &left, &width);
	CHECK(left == 310 && width == 240, "the place at 16:9 is not moved and grown: %d %d", left, width);
	wide = 0;
}

static void at(void)
{
	struct screen_row_widgets row = row_of(MENU_TABLE_CONTROL_SEGMENTS);

	wide = 0;
	/* (segments: their whole place; the source takes a segment as pick * count / 1000) */
	CHECK(tall_control_at(&row, 1, 300) == 0, "the segments' left is not 0");
	CHECK(tall_control_at(&row, 1, 400) == 500, "the segments' middle is not 500");
	CHECK(tall_control_at(&row, 1, 349) * 4 / 1000 == 0 && tall_control_at(&row, 1, 350) * 4 / 1000 == 1,
		"four segments split in the wrong place");
	CHECK(tall_control_at(&row, 1, 500) == NONE, "past the segments is on them");
	/* (a bar: between its arrows) */
	row.control[1] = MENU_TABLE_CONTROL_BAR;
	CHECK(tall_control_at(&row, 1, 305) == NONE, "a bar's left arrow is along it");
	CHECK(tall_control_at(&row, 1, 312) == 0, "a bar's start is not 0");
	CHECK(tall_control_at(&row, 1, 400) == 500, "a bar's middle is not 500");
	CHECK(tall_control_at(&row, 1, 490) == NONE, "a bar's right arrow is along it");
	/* (none for a pip, or for words alone) */
	row.control[1] = MENU_TABLE_CONTROL_PIP;
	CHECK(tall_control_at(&row, 1, 400) == NONE, "a pip is picked along");
	row.control[1] = MENU_TABLE_CONTROL_NONE;
	CHECK(tall_control_at(&row, 1, 400) == NONE, "words alone are picked along");
}

static void arrow(void)
{
	struct screen_row_widgets row = row_of(MENU_TABLE_CONTROL_BAR);

	wide = 0;
	CHECK(tall_control_arrow(&row, 1, 300) == -1 && tall_control_arrow(&row, 1, 311) == -1, "the left arrow missed");
	CHECK(tall_control_arrow(&row, 1, 312) == 0 && tall_control_arrow(&row, 1, 487) == 0, "the bar is an arrow");
	CHECK(tall_control_arrow(&row, 1, 488) == 1 && tall_control_arrow(&row, 1, 499) == 1, "the right arrow missed");
	CHECK(tall_control_arrow(&row, 1, 299) == 0 && tall_control_arrow(&row, 1, 500) == 0, "off the bar is an arrow");
	wide = 1;
	CHECK(tall_control_arrow(&row, 1, 310) == -1 && tall_control_arrow(&row, 1, 549) == 1,
		"the arrows do not follow the bar at 16:9");
	wide = 0;
	row.control[1] = MENU_TABLE_CONTROL_SEGMENTS;
	CHECK(tall_control_arrow(&row, 1, 300) == 0, "segments have arrows");
	row.control[1] = MENU_TABLE_CONTROL_BAR;
	row.control_width[1] = 20;
	row.control_grow[1] = 0;
	CHECK(tall_control_arrow(&row, 1, 300) == 0, "a bar too narrow for its arrows has them");
}

static void fit(void)
{
	CHECK(!tall_control_segments_fit(1, 200, FALSE), "one segment fits");
	CHECK(tall_control_segments_fit(2, 200, FALSE) && tall_control_segments_fit(4, 200, FALSE),
		"two to four segments do not fit");
	CHECK(!tall_control_segments_fit(5, 400, FALSE), "five segments fit");
	CHECK(tall_control_segments_fit(4, 100, FALSE), "narrow segments refused without a touchscreen");
	CHECK(!tall_control_segments_fit(4, 191, TRUE), "a touchscreen's segment narrower than a tap fits");
	CHECK(tall_control_segments_fit(4, 192, TRUE), "a touchscreen's segment a tap wide does not fit");
}

static void dimmed(void)
{
	/* (a control not enabled: its words as a row not enabled's, two thirds of the way to the color under it) */
	CHECK(tall_plate_dimmed(0x2895FFFFUL) == 0x0E3870FFUL, "the blue words are not dimmed: %08lX",
		tall_plate_dimmed(0x2895FFFFUL));
	CHECK(tall_plate_dimmed(0xCCCCCCFFUL) == 0x454A5FFFUL, "the light words are not dimmed: %08lX",
		tall_plate_dimmed(0xCCCCCCFFUL));
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "thousandths"))
		thousandths();
	else if (!strcmp(name, "span"))
		span();
	else if (!strcmp(name, "at"))
		at();
	else if (!strcmp(name, "arrow"))
		arrow();
	else if (!strcmp(name, "fit"))
		fit();
	else if (!strcmp(name, "dimmed"))
		dimmed();
	else
		return 2;
	return 0;
}
