/*
MENU_BADGE_CAPSULE.C (test)

A <table badge="capsule">'s badges: port/linux/game/menu_screen_tall.inc's
tall_badge_width, tall_badge_box and tall_badge_draw, over stand-ins for
the structures they read and the rounded box they draw.
test_menu_badge_capsule.py takes the code and the constants.
*/

#include "harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX(a, b) ((a) > (b) ? (a) : (b))

enum { MENU_SCREEN_BADGE_STOCK, MENU_SCREEN_BADGE_CAPSULE };

#define COLUMNS 2
#define ROWS 3

typedef unsigned long pixel32;
typedef struct { short x, y; } point2d;

struct widget_instance
{
	short horizontal_offset, vertical_offset;
	boolean visible;
};

struct menu_screen_block
{
	short badge;
};

struct screen_box
{
	struct widget_instance const *widget;
	short width;
};

struct screen_row_widgets
{
	struct widget_instance *row;
	struct widget_instance *text[COLUMNS], *badge[COLUMNS];
};

struct screen_tall
{
	struct menu_screen_block const *table;
	struct screen_row_widgets rows[ROWS];
	long row_count;
	long column_count;
	struct screen_box boxes[ROWS * COLUMNS];
};

static struct screen_box *tall_box_of(struct screen_tall *tall, struct widget_instance const *widget)
{
	long index;

	for (index = 0; index < ROWS * COLUMNS; index++)
	{
		if (tall->boxes[index].widget == widget)
			return &tall->boxes[index];
	}
	return NULL;
}

/* (the rounded boxes drawn) */
static struct { real x0, y0, x1, y1, radius, edge; pixel32 fill, color; } drawn[8];
static long drawn_count;

static void tall_rounded(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 fill, pixel32 color)
{
	if (drawn_count < 8)
	{
		drawn[drawn_count].x0 = x0;
		drawn[drawn_count].y0 = y0;
		drawn[drawn_count].x1 = x1;
		drawn[drawn_count].y1 = y1;
		drawn[drawn_count].radius = radius;
		drawn[drawn_count].edge = edge;
		drawn[drawn_count].fill = fill;
		drawn[drawn_count].color = color;
	}
	drawn_count++;
}

#include "under_test.inc"

static void badge_width(void)
{
	static short const words[] = { 0, 12, 20, 25, 80 };
	unsigned index;

	for (index = 0; index < sizeof(words) / sizeof(*words); index++)
	{
		short stock = tall_badge_width(MENU_SCREEN_BADGE_STOCK, words[index]);
		short capsule = tall_badge_width(MENU_SCREEN_BADGE_CAPSULE, words[index]);
		short want = (short)MAX(TALL_BADGE_WIDTH, words[index] + 2 * TALL_BADGE_PAD);

		CHECK(stock == TALL_BADGE_WIDTH, "a stock badge of words %d is %d wide, not the pill's %d", words[index], stock,
			TALL_BADGE_WIDTH);
		CHECK(capsule == want, "a capsule of words %d is %d wide, not %d", words[index], capsule, want);
	}
	CHECK(tall_badge_width(MENU_SCREEN_BADGE_CAPSULE, 25) == 35, "a capsule of words 25 is not 35 wide");
	CHECK(tall_badge_width(MENU_SCREEN_BADGE_CAPSULE, 12) == 30, "a capsule of short words is narrower than the pill");
}

static void badge_box(void)
{
	real box[4];

	CHECK(tall_badge_box(100.0f, 50.0f, 40, box), "a badge 40 wide has no capsule");
	CHECK(box[0] == 100.0f && box[1] == 50.0f && box[2] == 140.0f && box[3] == 50.0f + TALL_BADGE_HEIGHT,
		"a badge 40 wide at 100, 50 has its capsule at %.1f %.1f %.1f %.1f", box[0], box[1], box[2], box[3]);
	CHECK(!tall_badge_box(100.0f, 50.0f, 0, box), "a badge of no width has a capsule");
}

/* a table of 3 rows (the last hidden) and 2 columns, each row's badges at
100, 3 in their row, 40 wide */
static struct widget_instance widgets[ROWS][1 + 2 * COLUMNS];
static struct menu_screen_block table;
static struct screen_tall tall;

static void table_make(short badge)
{
	long row, column;

	memset(widgets, 0, sizeof(widgets));
	memset(&tall, 0, sizeof(tall));
	table.badge = badge;
	tall.table = &table;
	tall.row_count = ROWS;
	tall.column_count = COLUMNS;
	for (row = 0; row < ROWS; row++)
	{
		struct screen_row_widgets *widget = &tall.rows[row];

		widget->row = &widgets[row][0];
		widget->row->visible = row != 2;
		for (column = 0; column < COLUMNS; column++)
		{
			widget->text[column] = &widgets[row][1 + column];
			widget->text[column]->visible = TRUE;
			widget->badge[column] = &widgets[row][1 + COLUMNS + column];
			widget->badge[column]->visible = TRUE;
			widget->badge[column]->horizontal_offset = 100;
			widget->badge[column]->vertical_offset = 3;
			tall.boxes[row * COLUMNS + column].widget = widget->badge[column];
			tall.boxes[row * COLUMNS + column].width = 40;
		}
	}
}

static void badge_draw(void)
{
	point2d offset = { 5, 7 };

	/* (a capsule table's badge: one capsule under it) */
	table_make(MENU_SCREEN_BADGE_CAPSULE);
	drawn_count = 0;
	tall_badge_draw(&tall, tall.rows[1].badge[1], offset);
	CHECK(drawn_count == 1, "a capsule table's badge drew %ld boxes, not 1", drawn_count);
	CHECK(drawn[0].x0 == 105.0f && drawn[0].y0 == 10.0f && drawn[0].x1 == 145.0f &&
		drawn[0].y1 == 10.0f + TALL_BADGE_HEIGHT, "the capsule at %.1f %.1f %.1f %.1f, not 105 10 145 %d",
		drawn[0].x0, drawn[0].y0, drawn[0].x1, drawn[0].y1, 10 + TALL_BADGE_HEIGHT);
	CHECK(drawn[0].radius * 2.0f == (real)TALL_BADGE_HEIGHT, "the capsule's corners are %.1f, not round at its ends",
		drawn[0].radius);
	CHECK(drawn[0].fill == ((pixel32)TALL_CONTROL_FILL_FOCUSED << 24 | TALL_CONTROL_BLUE) &&
		drawn[0].color == (0xFF000000UL | TALL_CONTROL_BLUE), "the capsule's fill %08lX and ring %08lX",
		drawn[0].fill, drawn[0].color);
	/* (its box's width, as wide as its words) */
	tall.boxes[1 * COLUMNS + 1].width = 63;
	drawn_count = 0;
	tall_badge_draw(&tall, tall.rows[1].badge[1], offset);
	CHECK(drawn_count == 1 && drawn[0].x1 - drawn[0].x0 == 63.0f, "a badge 63 wide drew a capsule %.1f wide",
		drawn[0].x1 - drawn[0].x0);
	/* (none for a row's words, a hidden badge, a hidden row's badge) */
	drawn_count = 0;
	tall_badge_draw(&tall, tall.rows[0].text[0], offset);
	CHECK(drawn_count == 0, "a row's words drew a capsule");
	tall.rows[0].badge[0]->visible = FALSE;
	tall_badge_draw(&tall, tall.rows[0].badge[0], offset);
	CHECK(drawn_count == 0, "a hidden badge drew a capsule");
	tall_badge_draw(&tall, tall.rows[2].badge[0], offset);
	CHECK(drawn_count == 0, "a hidden row's badge drew a capsule");
	/* (a stock table: none, its pill is its picture) */
	table_make(MENU_SCREEN_BADGE_STOCK);
	drawn_count = 0;
	tall_badge_draw(&tall, tall.rows[1].badge[1], offset);
	CHECK(drawn_count == 0, "a stock table's badge drew a capsule");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "badge-width"))
		badge_width();
	else if (!strcmp(name, "badge-box"))
		badge_box();
	else if (!strcmp(name, "badge-draw"))
		badge_draw();
	else
		return 2;
	return 0;
}
