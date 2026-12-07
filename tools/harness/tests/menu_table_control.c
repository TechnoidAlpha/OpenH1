/*
MENU_TABLE_CONTROL.C (test)

The control cell's helpers taken from menu_screen_tall.inc (kind="control").
The generated under_test.inc supplies tall_control_span,
tall_control_segments_fit, tall_control_thousandths, tall_control_at,
tall_control_arrow, tall_control_spins, tall_arrows_look (a control
column's arrows="..."), tall_mark_box (a mark in their place, a cell's
opens), tall_control_click_focuses and tall_plate_dimmed. tall_wide is the layout's move at
16:9; here it is the move as given, times wide (0 at 4:3).
*/

#include "harness.h"

#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define TALL_MAXIMUM_COLUMNS 8
#define MENU_TABLE_CHOICES 4
#define TALL_CONTROL_ARROW 12
#define TALL_ARROWS_ROOM 10
#define TALL_ARROWS_WIDTH 6.0f
#define TALL_ARROWS_HEIGHT 11.0f
#define TALL_MARK_BURGER_WIDTH 12.0f
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#define TALL_CONTROL_TAP 48
#define TALL_PLATE_SEEN 0x020A29UL

enum
{
	MENU_TABLE_CONTROL_NONE,
	MENU_TABLE_CONTROL_SEGMENTS,
	MENU_TABLE_CONTROL_BAR,
	MENU_TABLE_CONTROL_PIP
};

enum
{
	MENU_TABLE_OPENS_NONE,
	MENU_TABLE_OPENS_PAGE,
	MENU_TABLE_OPENS_LIST,
	MENU_TABLE_OPENS_REVERT
};

struct screen_row_widgets
{
	short control_x[TALL_MAXIMUM_COLUMNS], control_move[TALL_MAXIMUM_COLUMNS],
		control_width[TALL_MAXIMUM_COLUMNS], control_grow[TALL_MAXIMUM_COLUMNS];
	short control[TALL_MAXIMUM_COLUMNS];
	short control_spin[TALL_MAXIMUM_COLUMNS], control_opens[TALL_MAXIMUM_COLUMNS];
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

/* a value between its column's arrows (arrows="..."): a bar's arrows the
room the arrows keep, words' halves the arrows */
static void spin(void)
{
	struct screen_row_widgets row = row_of(MENU_TABLE_CONTROL_BAR);

	wide = 0;
	row.control_spin[1] = TRUE;
	CHECK(tall_control_arrow(&row, 1, 300) == -1 && tall_control_arrow(&row, 1, 309) == -1,
		"a bar's left picture arrow missed");
	CHECK(tall_control_arrow(&row, 1, 310) == 0 && tall_control_arrow(&row, 1, 489) == 0,
		"a bar between picture arrows is an arrow");
	CHECK(tall_control_arrow(&row, 1, 490) == 1 && tall_control_arrow(&row, 1, 499) == 1,
		"a bar's right picture arrow missed");
	CHECK(tall_control_at(&row, 1, 309) == NONE && tall_control_at(&row, 1, 310) == 0 &&
		tall_control_at(&row, 1, 400) == 500 && tall_control_at(&row, 1, 490) == NONE,
		"a bar between picture arrows is picked in the wrong place");
	/* (words: the halves) */
	row.control[1] = MENU_TABLE_CONTROL_NONE;
	CHECK(tall_control_arrow(&row, 1, 300) == -1 && tall_control_arrow(&row, 1, 399) == -1,
		"the words' left half is not the left arrow");
	CHECK(tall_control_arrow(&row, 1, 400) == 1 && tall_control_arrow(&row, 1, 499) == 1,
		"the words' right half is not the right arrow");
	CHECK(tall_control_arrow(&row, 1, 299) == 0 && tall_control_arrow(&row, 1, 500) == 0,
		"off the words is an arrow");
	CHECK(tall_control_at(&row, 1, 400) == NONE, "words between arrows are picked along");
	wide = 1;
	CHECK(tall_control_arrow(&row, 1, 310) == -1 && tall_control_arrow(&row, 1, 549) == 1 &&
		tall_control_arrow(&row, 1, 429) == -1 && tall_control_arrow(&row, 1, 430) == 1,
		"the words' halves do not follow the place at 16:9");
	wide = 0;
	/* (words with no arrows: none) */
	row.control_spin[1] = FALSE;
	CHECK(tall_control_arrow(&row, 1, 300) == 0, "words without arrows have arrows");
}

static void spins(void)
{
	short none = MENU_TABLE_OPENS_NONE;

	CHECK(tall_control_spins(MENU_TABLE_CONTROL_NONE, TRUE, TRUE, 200, none), "words in a column with arrows have none");
	CHECK(tall_control_spins(MENU_TABLE_CONTROL_BAR, TRUE, FALSE, 200, none), "a bar in a column with arrows has none");
	CHECK(tall_control_spins(MENU_TABLE_CONTROL_PIP, TRUE, TRUE, 200, none),
		"a pip's words in a column with arrows have none");
	CHECK(!tall_control_spins(MENU_TABLE_CONTROL_NONE, FALSE, TRUE, 200, none), "a column without arrows has them");
	CHECK(!tall_control_spins(MENU_TABLE_CONTROL_SEGMENTS, TRUE, TRUE, 200, none), "segments have arrows");
	CHECK(!tall_control_spins(MENU_TABLE_CONTROL_NONE, TRUE, FALSE, 200, none), "a cell of no words has arrows");
	CHECK(!tall_control_spins(MENU_TABLE_CONTROL_BAR, TRUE, TRUE, 20, none), "a place as narrow as the arrows has them");
	CHECK(tall_control_spins(MENU_TABLE_CONTROL_BAR, TRUE, TRUE, 21, none), "a place just past the arrows has none");
	/* (a column without arrows: a list's or a change's mark at the right,
	the words before it; a page's mark, a bar or a pip none) */
	CHECK(tall_control_spins(MENU_TABLE_CONTROL_NONE, FALSE, TRUE, 150, MENU_TABLE_OPENS_REVERT),
		"a change's revert loop in a column without arrows not shown");
	CHECK(tall_control_spins(MENU_TABLE_CONTROL_NONE, FALSE, TRUE, 150, MENU_TABLE_OPENS_LIST),
		"a list's burger in a column without arrows not shown");
	CHECK(!tall_control_spins(MENU_TABLE_CONTROL_NONE, FALSE, TRUE, 150, MENU_TABLE_OPENS_PAGE),
		"a page's mark at the right of a column without arrows");
	CHECK(!tall_control_spins(MENU_TABLE_CONTROL_BAR, FALSE, TRUE, 150, MENU_TABLE_OPENS_REVERT) &&
		!tall_control_spins(MENU_TABLE_CONTROL_PIP, FALSE, TRUE, 150, MENU_TABLE_OPENS_LIST),
		"a bar or a pip in a column without arrows given a mark");
	CHECK(!tall_control_spins(MENU_TABLE_CONTROL_SEGMENTS, FALSE, TRUE, 150, MENU_TABLE_OPENS_REVERT),
		"segments given a mark");
	/* (the words centred between the arrows' rooms, a mark's or not) */
	CHECK(tall_spin_words_room(150) == 150 - 2 * TALL_ARROWS_ROOM, "words' place %d wide, not %d",
		tall_spin_words_room(150), 150 - 2 * TALL_ARROWS_ROOM);
	CHECK(tall_spin_words_room(15) == 0, "words given a place in one narrower than the arrows' rooms");
}

static void look(void)
{
	short frame = -1;

	/* (a row not focused: dim, whole) */
	CHECK(tall_arrows_look(-1, 0, 0, FALSE, FALSE, &frame) == 0xFF && frame == 0, "a resting row's arrow is not dim");
	/* (the focused row: lit) */
	CHECK(tall_arrows_look(1, 0, 0, TRUE, FALSE, &frame) == 0xFF && frame == 1, "the focused row's arrow is not lit");
	/* (at a limit: that side's a third) */
	CHECK(tall_arrows_look(-1, -1, 0, TRUE, FALSE, &frame) == 0x55, "the arrow at its limit is not a third");
	CHECK(tall_arrows_look(1, -1, 0, TRUE, FALSE, &frame) == 0xFF, "the arrow away from the limit is faint");
	/* (the pointer on the right: it lit, the left dim and a third) */
	CHECK(tall_arrows_look(1, 0, 1, TRUE, FALSE, &frame) == 0xFF && frame == 1, "the arrow under the pointer is not lit");
	CHECK(tall_arrows_look(-1, 0, 1, TRUE, FALSE, &frame) == 0x55 && frame == 0,
		"the arrow away from the pointer is not dim and a third");
	/* (not enabled: a third, and a third again) */
	CHECK(tall_arrows_look(-1, 0, 0, FALSE, TRUE, &frame) == 0x55, "a control not enabled's arrow is not a third");
	CHECK(tall_arrows_look(-1, -1, 0, FALSE, TRUE, &frame) == 0x1C, "a control not enabled's arrow at its limit is not a ninth");
}

/* a mark in the place of the arrows (a cell's opens): no arrows to click,
a page's at the left, a list's and a change's at the right, as tall as the
arrows */
static void marks(void)
{
	struct screen_row_widgets row = row_of(MENU_TABLE_CONTROL_NONE);
	real left, top, right, bottom;
	short opens;

	wide = 0;
	row.control_spin[1] = TRUE;
	for (opens = MENU_TABLE_OPENS_PAGE; opens <= MENU_TABLE_OPENS_REVERT; opens++)
	{
		row.control_opens[1] = opens;
		CHECK(tall_control_arrow(&row, 1, 300) == 0 && tall_control_arrow(&row, 1, 499) == 0,
			"a value with a mark in place of its arrows steps as if it had them");
	}
	row.control_opens[1] = MENU_TABLE_OPENS_NONE;
	CHECK(tall_control_arrow(&row, 1, 300) == -1, "a value with no mark lost its arrows");
	CHECK(!tall_mark_box(MENU_TABLE_OPENS_NONE, 100.0f, 300.0f, 50.0f, &left, &top, &right, &bottom),
		"no mark has a place");
	CHECK(tall_mark_box(MENU_TABLE_OPENS_PAGE, 100.0f, 300.0f, 50.0f, &left, &top, &right, &bottom) &&
		left == 100.0f && right == 106.0f, "a page's mark is not where the left arrow is");
	CHECK(top == 44.5f && bottom == 55.5f, "a mark is not as tall as the arrows, about the middle");
	CHECK(tall_mark_box(MENU_TABLE_OPENS_LIST, 100.0f, 300.0f, 50.0f, &left, &top, &right, &bottom) &&
		left == 288.0f && right == 300.0f, "a list's burger is not at the right, 12 wide");
	CHECK(tall_mark_box(MENU_TABLE_OPENS_REVERT, 100.0f, 300.0f, 50.0f, &left, &top, &right, &bottom) &&
		right == 300.0f && left == 289.0f, "a change's loop is not at the right, as wide as it is tall");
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

static void click_focuses(void)
{
	CHECK(tall_control_click_focuses(MENU_TABLE_CONTROL_BAR, 0, NONE),
		"a click on a bar row's label sets its value (P27)");
	CHECK(!tall_control_click_focuses(MENU_TABLE_CONTROL_BAR, 0, 500), "a click along a bar only focuses its row");
	CHECK(!tall_control_click_focuses(MENU_TABLE_CONTROL_BAR, -1, NONE), "a click on a bar's left arrow only focuses");
	CHECK(!tall_control_click_focuses(MENU_TABLE_CONTROL_BAR, 1, NONE), "a click on a bar's right arrow only focuses");
	CHECK(!tall_control_click_focuses(MENU_TABLE_CONTROL_SEGMENTS, 0, NONE),
		"a click on a segments row's label no longer runs its action");
	CHECK(!tall_control_click_focuses(MENU_TABLE_CONTROL_NONE, 0, NONE), "a click on a plain row only focuses it");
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
	else if (!strcmp(name, "spin"))
		spin();
	else if (!strcmp(name, "spins"))
		spins();
	else if (!strcmp(name, "look"))
		look();
	else if (!strcmp(name, "marks"))
		marks();
	else if (!strcmp(name, "fit"))
		fit();
	else if (!strcmp(name, "dimmed"))
		dimmed();
	else if (!strcmp(name, "click-focuses"))
		click_focuses();
	else
		return 2;
	return 0;
}
