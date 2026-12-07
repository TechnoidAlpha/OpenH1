/*
MENU_TALL_BACKGROUND.C (test)

Whether the tall layout adds its own background to a screen, its helper
taken from menu_screen_tall.inc: where the screen has none of its own, a
pop-up's too (the screen under it veiled in the frame's blue with the
band's line, as Custom Edition's, not dimmed grey as a dialog dims it).
The generated under_test.inc supplies tall_background_own.
*/

#include "harness.h"

#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#ifndef NONE
#define NONE (-1)
#endif

#include "under_test.inc"

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";

	CASE("own")
	{
		CHECK(tall_background_own(FALSE, NONE), "a screen with no background of its own gets none");
		CHECK(!tall_background_own(FALSE, 7), "a screen with its own background gets the tall one too");
	}
	CASE("popup")
	{
		CHECK(tall_background_own(TRUE, NONE), "a pop-up gets no veil of the frame's blue (P12)");
		CHECK(!tall_background_own(TRUE, 7), "a pop-up with its own background gets the tall one too");
	}
	return 0;
}
