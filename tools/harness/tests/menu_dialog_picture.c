/*
MENU_DIALOG_PICTURE.C (test)

A <dialog>'s screen (docs/menu_screens.md; Quit's, made in the PC version's
quit_screen, whose own picture is its alert box) draws its box itself, as
tall as its words need, so the widget it is made in draws no picture of its
own (menu_screen.c's menu_screen_picture_hidden): only one box shows under
the question. Another screen's widget, and the dialog's own parts, keep
theirs. The generated under_test.inc is the game's function.
*/

#include "harness.h"

#include <string.h>

#define SCREEN_MAXIMUM_OPEN 4

struct widget_instance { int id; };
struct screen_open { struct widget_instance *widget, *dialog_box; };

static struct
{
	boolean blocks_found;
	struct screen_open open[SCREEN_MAXIMUM_OPEN];
} screens;

#include "under_test.inc"

static struct widget_instance quit_screen, box, gradient_screen;

static void opened(void)
{
	memset(&screens, 0, sizeof(screens));
	screens.blocks_found = TRUE;
	/* (a settings screen under it, the Quit question over it) */
	screens.open[0].widget = &gradient_screen;
	screens.open[2].widget = &quit_screen;
	screens.open[2].dialog_box = &box;
}

/* the widget Quit's dialog is made in: no picture of its own */
static void dialog(void)
{
	opened();
	CHECK(menu_screen_picture_hidden(&quit_screen), "the dialog's widget still draws its own picture");
}

/* another screen's widget (its gradient), and the dialog's own box: theirs */
static void others(void)
{
	opened();
	CHECK(!menu_screen_picture_hidden(&gradient_screen), "a screen with no dialog lost its picture");
	CHECK(!menu_screen_picture_hidden(&box), "the dialog's own box lost its picture");
	CHECK(!menu_screen_picture_hidden(NULL), "no widget is hidden");
}

/* the dialog closed (its place emptied): its widget's picture back */
static void closed(void)
{
	opened();
	memset(&screens.open[2], 0, sizeof(screens.open[2]));
	CHECK(!menu_screen_picture_hidden(&quit_screen), "a closed dialog's widget is still hidden");
	opened();
	screens.blocks_found = FALSE;
	CHECK(!menu_screen_picture_hidden(&quit_screen), "hidden with no hand-written screens read");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "dialog"))
		dialog();
	else if (!strcmp(name, "others"))
		others();
	else if (!strcmp(name, "closed"))
		closed();
	else
		return 2;
	return 0;
}
