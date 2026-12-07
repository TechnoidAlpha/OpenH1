/*
MENU_POINTER_REST.C (test)

Whether a read of the pointer gives no focus on a screen with a table of
scroll="pixel": port/linux/game/menu_screen.c's menu_pointer_rests (B4: a
screen come on top until the pointer moved 4 units from where it was then;
BN01: while the keys moved the focus last, a move under 4 units from where
the pointer rested). test_menu_pointer_rest.py takes the code.
*/

#include "harness.h"

#include <string.h>

#include "under_test.inc"

static int screen_a, screen_b;

/* (the pointer's own focus, as after the click that opened a screen: only
B4 holds a move back) */
static void came_on_top(void)
{
	struct menu_pointer_rest rest;

	memset(&rest, 0, sizeof(rest));
	CHECK(menu_pointer_rests(&rest, &screen_a, TRUE, TRUE, 100, 100, TRUE), "the first read on a new screen gave focus");
	CHECK(menu_pointer_rests(&rest, &screen_a, TRUE, TRUE, 102, 101, TRUE),
		"a move of 2 units on a screen just come on top gave focus (B4)");
	CHECK(!menu_pointer_rests(&rest, &screen_a, TRUE, TRUE, 104, 100, TRUE), "a move of 4 units held back");
	CHECK(!menu_pointer_rests(&rest, &screen_a, TRUE, TRUE, 105, 100, TRUE), "a move after B4 held back");
	/* (another screen came on top where the pointer was last read: a move
	as it came counts from there) */
	CHECK(menu_pointer_rests(&rest, &screen_b, TRUE, TRUE, 108, 100, TRUE),
		"a move of 3 units as another screen came on top gave focus (B4)");
	CHECK(!menu_pointer_rests(&rest, &screen_a, TRUE, TRUE, 113, 100, TRUE),
		"a move of 5 units as the first screen came back on top held back");
	/* (no table of scroll="pixel": every move the player's) */
	memset(&rest, 0, sizeof(rest));
	CHECK(!menu_pointer_rests(&rest, &screen_a, FALSE, FALSE, 100, 100, TRUE), "a stock screen's move held back");
}

/* (the keys' focus: the pointer's resting place, then moves from it) */
static void keys_last(void)
{
	struct menu_pointer_rest rest;

	memset(&rest, 0, sizeof(rest));
	menu_pointer_rests(&rest, &screen_a, TRUE, FALSE, 0, 0, FALSE);
	/* (moved 10 from where it came on top: past B4; it rests there) */
	menu_pointer_rests(&rest, &screen_a, TRUE, FALSE, 10, 0, FALSE);
	CHECK(menu_pointer_rests(&rest, &screen_a, TRUE, FALSE, 12, 2, TRUE),
		"a move under 4 units from where it rested gave focus while the keys had it (BN01)");
	CHECK(!menu_pointer_rests(&rest, &screen_a, TRUE, FALSE, 14, 0, TRUE),
		"a move of 4 units from where it rested gave no focus");
	/* (the pointer's own focus: every move the player's; the keys taking it
	again, a new resting place) */
	CHECK(!menu_pointer_rests(&rest, &screen_a, TRUE, TRUE, 15, 0, TRUE), "a move while the pointer had the focus held back");
	menu_pointer_rests(&rest, &screen_a, TRUE, FALSE, 40, 40, FALSE);
	CHECK(menu_pointer_rests(&rest, &screen_a, TRUE, FALSE, 41, 41, TRUE),
		"a move of 1.4 units from the new resting place gave focus");
	CHECK(!menu_pointer_rests(&rest, &screen_a, TRUE, FALSE, 46, 40, TRUE), "a move of 6 units held back");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "came-on-top"))
		came_on_top();
	else if (!strcmp(name, "keys-last"))
		keys_last();
	else
		return 2;
	return 0;
}
