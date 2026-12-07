/*
GOAT_ROWS_SCROLL.C (test)

GOAT Settings' rows as a table of scroll="pixel" (goat_settings.inc): a
d-pad step stops at either end, past headings, and is always taken (so the
engine's focus never wraps); the wheel scrolls the view and leaves the row
chosen; a dimmed row takes a step's focus but not the pointer's. The
generated scroll.inc supplies menu_scroll.c's model, under_test.inc the
goat_scroll_* functions.
*/

#include "harness.h"

#include <math.h>
#include <string.h>

#include "scroll.inc"

#define CLOSE(a, b) (fabs((double)((a) - (b))) < 0.001)

struct goat_row
{
	int unused;
};

static struct
{
	short count, engaged, chosen, typing;
} goat;
static unsigned char heading[8], dimmed[8];
static struct goat_row listed_rows[8];
static struct menu_scroll goat_scroll;

static int goat_row_heading(short index)
{
	return index >= 0 && index < 8 && heading[index];
}

static struct goat_row const *goat_row_at(short index)
{
	return index >= 0 && index < goat.count && !heading[index] ? &listed_rows[index] : NULL;
}

static int goat_row_dimmed(struct goat_row const *listed)
{
	return dimmed[listed - listed_rows];
}

/* (the wheel over an engaged slider, test_goat_wheel_slider's: no row is
engaged here) */
#define SOUND_CURSOR 0

static void ui_play_audio_feedback_sound(int sound)
{
	(void)sound;
}

static boolean goat_wheel_steps(short engaged, short chosen, short hover)
{
	(void)engaged;
	(void)chosen;
	(void)hover;
	return FALSE;
}

static boolean goat_slider_step(struct goat_row const *listed, short step)
{
	(void)listed;
	(void)step;
	return FALSE;
}

#include "under_test.inc"

static void rows(short count, float view)
{
	memset(heading, 0, sizeof(heading));
	memset(dimmed, 0, sizeof(dimmed));
	heading[0] = 1;
	goat.count = count;
	menu_scroll_init(&goat_scroll, count, 10.0f, view);
}

static void ends(void)
{
	rows(6, 30.0f);
	goat_scroll.chosen = 4;
	CHECK(goat_scroll_step(1) && goat_scroll.chosen == 5, "a step down did not reach the last row: %d", goat_scroll.chosen);
	CHECK(goat_scroll_step(1), "a step past the last row was not taken (the engine's focus wraps)");
	CHECK(goat_scroll.chosen == 5, "a step past the last row wrapped: %d", goat_scroll.chosen);
	goat_scroll.chosen = 1;
	CHECK(goat_scroll_step(-1), "a step up past the first row was not taken (the engine's focus wraps)");
	CHECK(goat_scroll.chosen == 1, "a step up past the first row went onto the heading or wrapped: %d", goat_scroll.chosen);
}

static void wheel(void)
{
	rows(8, 30.0f);
	goat_scroll.chosen = 2;
	goat_scroll_wheel(2.0f);
	CHECK(goat_scroll.chosen == 2, "the wheel moved the row chosen: %d", goat_scroll.chosen);
	CHECK(CLOSE(goat_scroll.target, 20.0f), "two notches did not scroll the view two rows: %f", goat_scroll.target);
	goat_scroll_wheel(-1.0f);
	CHECK(CLOSE(goat_scroll.target, 10.0f), "a notch up did not scroll the view a row up: %f", goat_scroll.target);
}

static void hover(void)
{
	rows(6, 30.0f);
	dimmed[3] = 1;
	CHECK(goat_scroll_takes(NULL, 3), "a dimmed row does not take a step's focus");
	CHECK(!goat_scroll_hover_takes(NULL, 3), "a dimmed row takes the pointer's focus");
	CHECK(goat_scroll_hover_takes(NULL, 2), "a row that is not dimmed does not take the pointer's focus");
	CHECK(!goat_scroll_hover_takes(NULL, 0) && !goat_scroll_takes(NULL, 0), "a heading takes the focus");
	CHECK(!goat_scroll_takes(NULL, 6), "a row past the last takes the focus");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "ends"))
		ends();
	else if (!strcmp(name, "wheel"))
		wheel();
	else if (!strcmp(name, "hover"))
		hover();
	else
		return 2;
	return 0;
}
