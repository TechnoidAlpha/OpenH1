/*
MENU_TABLE_INDENT.C (test)

A <table indent=>'s labels under a heading and a <panel scale=>'s text:
port/linux/game/menu_screen_tall.inc's tall_indent_by, tall_rows_indent
and tall_panel_text_scale, and port/linux/src/menu_screens.c's scale_read,
over stand-ins for the structures they read. test_menu_table_indent.py
takes the code.
*/

#include "harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MENU_SCREEN_CELL_PLAIN, MENU_SCREEN_CELL_STRONG };
enum { MENU_SCREEN_PANEL_HEADING = 1, MENU_SCREEN_PANEL_TEXT, MENU_SCREEN_PAIR };

#define COLUMNS 3
#define TALL_PLATE_PIN_ROOM 14
#define TALL_SWATCH_ROOM 18
#define ROWS 4

struct widget_instance
{
	short horizontal_offset;
	boolean visible;
};

struct menu_screen_block
{
	short kind, cell, indent, scale;
};

struct screen_row_widgets
{
	struct widget_instance *row;
	struct widget_instance *text[COLUMNS], *badge[COLUMNS], *lock[COLUMNS];
	struct widget_instance *heading;
	boolean under, headed;
	unsigned long swatch[COLUMNS];
	short in;
};

struct screen_column
{
	struct menu_screen_block const *block;
};

struct screen_panel
{
	struct menu_screen_block const *block;
};

struct screen_line
{
	struct menu_screen_block const *block;
	short panel;
};

struct screen_tall
{
	struct menu_screen_block const *table;
	struct screen_row_widgets rows[ROWS];
	long row_count;
	struct screen_column columns[COLUMNS];
	long column_count;
	struct screen_panel panels[2];
	long panel_count;
};

struct reader
{
	int failed;
};

static void reader_problem(struct reader *reader, char const *format, char const *detail)
{
	(void)format;
	(void)detail;
	reader->failed = 1;
}

#include "under_test.inc"

/* a table of 4 rows (a heading, two under it, one hidden) and 3 columns
(strong, plain, strong), every widget at 10, its pin marks' room pin_room */
static struct widget_instance widgets[ROWS][2 + 3 * COLUMNS];
static struct menu_screen_block table, strong, plain;
static struct screen_tall tall;

static void table_make(short indent, short pin_room)
{
	long row, column;

	memset(widgets, 0, sizeof(widgets));
	memset(&tall, 0, sizeof(tall));
	table.indent = indent;
	strong.cell = MENU_SCREEN_CELL_STRONG;
	plain.cell = MENU_SCREEN_CELL_PLAIN;
	tall.table = &table;
	tall.row_count = ROWS;
	tall.column_count = COLUMNS;
	tall.columns[0].block = &strong;
	tall.columns[1].block = &plain;
	tall.columns[2].block = &strong;
	for (row = 0; row < ROWS; row++)
	{
		struct screen_row_widgets *widget = &tall.rows[row];

		widget->row = &widgets[row][0];
		widget->row->visible = row != 3;
		widget->under = row > 0;
		widget->headed = row == 0;
		widget->heading = &widgets[row][1 + 3 * COLUMNS];
		widget->in = tall_row_in(indent, pin_room, widget->headed, widget->under);
		for (column = 0; column < COLUMNS; column++)
		{
			widget->text[column] = &widgets[row][1 + column];
			widget->badge[column] = column == 1 ? NULL : &widgets[row][1 + COLUMNS + column];
			widget->lock[column] = &widgets[row][1 + 2 * COLUMNS + column];
		}
	}
	for (row = 0; row < ROWS; row++)
	{
		for (column = 0; column < 2 + 3 * COLUMNS; column++)
			widgets[row][column].horizontal_offset = 10;
	}
}

static void rows_indent(void)
{
	long row, column;

	table_make(17, 0);
	tall_rows_indent(&tall);
	for (row = 0; row < ROWS; row++)
	{
		boolean in = row == 1 || row == 2;

		CHECK(tall.rows[row].row->horizontal_offset == 10, "row %ld itself moved", row);
		for (column = 0; column < COLUMNS; column++)
		{
			short want = (short)(10 + (in && column != 1 ? 17 : 0));

			CHECK(tall.rows[row].text[column]->horizontal_offset == want, "row %ld column %ld's words at %d, not %d",
				row, column, tall.rows[row].text[column]->horizontal_offset, want);
			CHECK(tall.rows[row].lock[column]->horizontal_offset == want, "row %ld column %ld's lock at %d, not %d",
				row, column, tall.rows[row].lock[column]->horizontal_offset, want);
			if (tall.rows[row].badge[column])
				CHECK(tall.rows[row].badge[column]->horizontal_offset == want,
					"row %ld column %ld's pill at %d, not %d", row, column,
					tall.rows[row].badge[column]->horizontal_offset, want);
		}
	}
	CHECK(tall.rows[0].heading->horizontal_offset == 10, "a heading moved in a table of no pins");
	/* (a table of pins: the heading where it is, at the cells' left, the
	labels under it the indent past it) */
	table_make(31, 14);
	tall_rows_indent(&tall);
	CHECK(tall.rows[0].heading->horizontal_offset == 10, "the heading at %d, not at the cells' left (10)",
		tall.rows[0].heading->horizontal_offset);
	CHECK(tall.rows[0].text[0]->horizontal_offset == 10, "the heading's row's label moved");
	CHECK(tall.rows[1].text[0]->horizontal_offset == 10 + 31, "a label under it at %d, not 31 past the heading (41)",
		tall.rows[1].text[0]->horizontal_offset);
	CHECK(tall.rows[1].text[1]->horizontal_offset == 10, "a value moved with its label");
	CHECK(tall.rows[1].heading->horizontal_offset == 10, "a label's row's heading moved");
	/* (a table of pins and no indent: the labels past the pins' room, the
	values and the heading where they are) */
	table_make(0, 14);
	tall_rows_indent(&tall);
	for (row = 0; row < ROWS; row++)
	{
		short want = (short)(10 + (row == 1 || row == 2 ? 14 : 0));

		CHECK(tall.rows[row].text[0]->horizontal_offset == want, "row %ld's label at %d, not %d", row,
			tall.rows[row].text[0]->horizontal_offset, want);
		CHECK(tall.rows[row].text[1]->horizontal_offset == 10, "row %ld's value moved", row);
		CHECK(tall.rows[row].heading->horizontal_offset == 10, "row %ld's heading moved", row);
	}
	/* (a table of neither: as it was) */
	table_make(0, 0);
	tall_rows_indent(&tall);
	for (row = 0; row < ROWS; row++)
	{
		for (column = 0; column < 2 + 3 * COLUMNS; column++)
			CHECK(widgets[row][column].horizontal_offset == 10, "a table of no indent or pins moved row %ld", row);
	}
}

/* a row's in from the cells' left (the columns start there, pins or not):
a heading none, a label under it the indent (its pin in that), any other
label the pins' room (pre's labels, P1); a pin mark that room before its
label */
static void row_in(void)
{
	CHECK(tall_row_in(31, 14, TRUE, FALSE) == 0, "a heading by %d, not at the cells' left",
		tall_row_in(31, 14, TRUE, FALSE));
	CHECK(tall_row_in(31, 14, FALSE, TRUE) == 31, "a label under a heading by %d, not the indent",
		tall_row_in(31, 14, FALSE, TRUE));
	CHECK(tall_row_in(31, 14, FALSE, FALSE) == 14, "a label before the first heading by %d, not past its pin",
		tall_row_in(31, 14, FALSE, FALSE));
	CHECK(tall_row_in(31, 0, TRUE, FALSE) == 0 && tall_row_in(31, 0, FALSE, TRUE) == 31 &&
		tall_row_in(31, 0, FALSE, FALSE) == 0, "a table of no pins: the heading or a label moved wrongly");
	CHECK(tall_row_in(0, 14, TRUE, FALSE) == 0 && tall_row_in(0, 14, FALSE, TRUE) == 14 &&
		tall_row_in(0, 14, FALSE, FALSE) == 14, "a table of pins and no indent: a label not past its pin");
	CHECK(tall_row_in(0, 0, FALSE, TRUE) == 0, "a table of neither moved");
	CHECK(tall_pin_in(tall_row_in(31, 14, FALSE, FALSE)) == 0, "a pin mark not at the cells' left");
	CHECK(tall_pin_in(tall_row_in(31, 14, FALSE, TRUE)) == 17, "a pin mark under a heading at %d, not 17",
		tall_pin_in(tall_row_in(31, 14, FALSE, TRUE)));
}

static void panel_scale(void)
{
	struct menu_screen_block scaled, own, text, heading;
	struct screen_line line;
	real scale;

	memset(&tall, 0, sizeof(tall));
	scaled.scale = 875;
	own.scale = 0;
	text.kind = MENU_SCREEN_PANEL_TEXT;
	heading.kind = MENU_SCREEN_PANEL_HEADING;
	tall.panels[0].block = &own;
	tall.panels[1].block = &scaled;
	tall.panel_count = 2;
	line.block = &text;
	line.panel = 1;
	scale = tall_panel_text_scale(&tall, &line);
	CHECK(scale > 0.8749f && scale < 0.8751f, "a text in a panel of scale 0.875 is at %.4f", scale);
	line.panel = 0;
	CHECK(tall_panel_text_scale(&tall, &line) == 0.0f, "a text in a panel of no scale is scaled");
	line.panel = 1;
	line.block = &heading;
	CHECK(tall_panel_text_scale(&tall, &line) == 0.0f, "a panel's heading is scaled");
	line.block = &text;
	line.panel = -1;
	CHECK(tall_panel_text_scale(&tall, &line) == 0.0f, "a line of no panel is scaled");
	line.panel = 2;
	CHECK(tall_panel_text_scale(&tall, &line) == 0.0f, "a line past the panels is scaled");
}

static void scale_parse(void)
{
	static struct { char const *text; short want; } const good[] = {
		{ "0.875", 875 }, { "1", 1000 }, { "0.5", 500 }, { "0.9", 900 } };
	static char const *const bad[] = { "0.4", "1.2", "", "x", "0.9x", "-1" };
	unsigned index;

	for (index = 0; index < sizeof(good) / sizeof(*good); index++)
	{
		struct reader reader = { 0 };
		short got = scale_read(&reader, good[index].text, "a <panel>'s scale");

		CHECK(!reader.failed && got == good[index].want, "\"%s\" read as %d, not %d", good[index].text, got,
			good[index].want);
	}
	for (index = 0; index < sizeof(bad) / sizeof(*bad); index++)
	{
		struct reader reader = { 0 };

		scale_read(&reader, bad[index], "a <panel>'s scale");
		CHECK(reader.failed, "\"%s\" read as a scale", bad[index]);
	}
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "rows-indent"))
		rows_indent();
	else if (!strcmp(name, "row-in"))
		row_in();
	else if (!strcmp(name, "panel-scale"))
		panel_scale();
	else if (!strcmp(name, "scale-read"))
		scale_parse();
	else
		return 2;
	return 0;
}
