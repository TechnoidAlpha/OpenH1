/*
TALL_TABS_KEEP.C (test)

A strip of folders' tab kept in sight (menu_screen_tall.inc's
tall_tabs_keep), as pre-PR's: the current tab only when it has just
changed, a focused one only when a key has just moved the focus to it;
otherwise none, so the strip stays where the wheel turned it. The
generated under_test.inc is the rule's function.
*/

#include "harness.h"

#include <string.h>

#define NONE (-1)

#include "under_test.inc"

/* a steady strip keeps nothing: the wheel's turn stands */
static void steady(void)
{
	CHECK(tall_tabs_keep(2, 2, NONE, NONE, 0) == NONE, "the current tab is kept every frame (the wheel undone)");
	CHECK(tall_tabs_keep(2, 2, 3, 3, 0) == NONE, "a focused tab is kept every frame");
}

/* the current tab changed: it is kept */
static void changed(void)
{
	CHECK(tall_tabs_keep(4, 2, NONE, NONE, 0) == 4, "a new current tab is not kept in sight");
	CHECK(tall_tabs_keep(0, NONE, NONE, NONE, 1) == 0, "the first frame's tab is not kept in sight");
}

/* the focus moved by a key: kept; by the pointer's hover: not */
static void focus(void)
{
	CHECK(tall_tabs_keep(2, 2, 5, 4, 0) == 5, "a tab a key focused is not kept in sight");
	CHECK(tall_tabs_keep(2, 2, 5, 4, 1) == NONE, "a tab the pointer hovers is kept (the strip jumps)");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "steady"))
		steady();
	else if (!strcmp(name, "changed"))
		changed();
	else if (!strcmp(name, "focus"))
		focus();
	else
		return 2;
	return 0;
}
