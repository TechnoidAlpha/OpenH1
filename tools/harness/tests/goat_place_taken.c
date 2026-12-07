/*
GOAT_PLACE_TAKEN.C (test)

Whether a GOAT Settings row's same-place chain lists another row
(goat_settings.inc's goat_place_taken): a chain (same_place=, a row's
variants) lists its row shown, else its first only another row's value or
the game's state hides, one row in all. The generated under_test.inc is the
rule's function; the model and the conditions are the test's own ("shown":
its page shows it; "loose": only a value or the state hides it).
*/

#include "harness.h"

#include <string.h>

struct halo_menu_model_row
{
	char const *when;
	long same_place;
};
struct halo_menu_model
{
	struct halo_menu_model_row *rows;
};
struct halo_menu_model_screen
{
	long first_row, row_count;
};

static struct halo_menu_model_row rows[8];
static struct halo_menu_model model = { rows };

static struct halo_menu_model const *menu_engine_model(void)
{
	return &model;
}

static boolean goat_model_condition(struct halo_menu_model_screen const *screen, char const *when)
{
	(void)screen;
	return !strcmp(when, "shown");
}

static boolean goat_model_shown(char const *when)
{
	return !strcmp(when, "shown") || !strcmp(when, "loose");
}

#include "under_test.inc"

/* rows 1-3 one chain (2 and 3 same_place), 0 and 4 alone */
static void chain(char const *a, char const *b, char const *c)
{
	char const *whens[5] = { "loose", a, b, c, "loose" };
	short index;

	memset(rows, 0, sizeof(rows));
	for (index = 0; index < 5; index++)
		rows[index].when = whens[index];
	rows[2].same_place = TRUE;
	rows[3].same_place = TRUE;
}

static struct halo_menu_model_screen const screen = { 0, 5 };

/* a chain with a row shown: its loose rows not listed */
static void shown(void)
{
	chain("shown", "loose", "loose");
	CHECK(goat_place_taken(&screen, 2), "a variant listed beside the row shown");
	CHECK(goat_place_taken(&screen, 3), "a last variant listed beside the row shown");
	chain("loose", "loose", "shown");
	CHECK(goat_place_taken(&screen, 1), "the first row listed beside a variant shown");
}

/* a chain with none shown: its first loose row only */
static void first(void)
{
	chain("hidden", "loose", "loose");
	CHECK(!goat_place_taken(&screen, 2), "a chain's first loose row not listed");
	CHECK(goat_place_taken(&screen, 3), "a chain's second loose row listed too");
}

/* a row alone, or beside another chain: its own */
static void alone(void)
{
	chain("shown", "loose", "loose");
	CHECK(!goat_place_taken(&screen, 0), "a row before a chain taken by it");
	CHECK(!goat_place_taken(&screen, 4), "a row after a chain taken by it");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "shown"))
		shown();
	else if (!strcmp(name, "first"))
		first();
	else if (!strcmp(name, "alone"))
		alone();
	else
		return 2;
	return 0;
}
