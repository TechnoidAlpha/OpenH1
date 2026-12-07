/*
HOVER_SOUND.C (test)

The pointer's hover sound (ui_widget.c's ui_mouse_hover_sounds): once as the
pointer enters a widget that takes the focus, again only after it left; none
where the focus did not move, nor over a pixel-scrolling table's rows, which
sound their own. The generated under_test.inc is the rule's function.
*/

#include "harness.h"

#include <string.h>

struct widget_instance
{
	int unused;
};

#include "under_test.inc"

static struct widget_instance one, two;

/* a screen taking the focus back each frame: every move takes it again;
the first sounds, the rest over the same widget do not */
static void once(void)
{
	struct widget_instance const *entered = NULL;

	CHECK(ui_mouse_hover_sounds(TRUE, &one, entered, FALSE), "entering a widget is silent");
	entered = &one;
	CHECK(!ui_mouse_hover_sounds(TRUE, &one, entered, FALSE), "a move over the same widget sounds again");
	CHECK(!ui_mouse_hover_sounds(TRUE, &one, entered, FALSE), "a third move over it sounds again");
}

/* another widget, or the same after leaving it: sounds */
static void again(void)
{
	CHECK(ui_mouse_hover_sounds(TRUE, &two, &one, FALSE), "moving onto another widget is silent");
	CHECK(ui_mouse_hover_sounds(TRUE, &one, NULL, FALSE), "back onto a widget after leaving it is silent");
}

/* over a pixel-scrolling table's rows: theirs, not the engine's */
static void rows(void)
{
	CHECK(!ui_mouse_hover_sounds(TRUE, &one, NULL, TRUE), "the engine sounds a table's row");
}

/* the focus already there: no sound */
static void kept(void)
{
	CHECK(!ui_mouse_hover_sounds(FALSE, &one, NULL, FALSE), "a widget already focused sounds");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "once"))
		once();
	else if (!strcmp(name, "again"))
		again();
	else if (!strcmp(name, "rows"))
		rows();
	else if (!strcmp(name, "kept"))
		kept();
	else
		return 2;
	return 0;
}
