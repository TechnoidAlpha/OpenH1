/*
MENU_FRAME.C (test)

A tall screen's frame of band= and foot= (docs/menu_screens.md), its helpers
taken from menu_screen_tall.inc: how much lower the band and all under it
are, how much higher the bar and the rows' and panel's foot are, and the
frame's pieces down the screen (the top band, the band's line, the body, the
footer's line, the footer's band), each meeting the next. The generated
under_test.inc supplies the TALL_* constants and tall_frame_drop,
tall_frame_lift and tall_frame_pieces.
*/

#include "harness.h"

typedef unsigned long pixel32;

#define SCREEN_HEIGHT 480

#include "under_test.inc"

static real top[TALL_FRAME_PIECES], bottom[TALL_FRAME_PIECES];
static pixel32 from[TALL_FRAME_PIECES], to[TALL_FRAME_PIECES];

/* the pieces meet, top to the screen's foot or the footer's band's */
static void joined(short count, real last)
{
	short index;

	CHECK(top[0] == 0.0f, "the frame starts at %g", top[0]);
	for (index = 1; index < count; index++)
		CHECK(top[index] == bottom[index - 1], "piece %d starts at %g, the one before ends at %g", index, top[index],
			bottom[index - 1]);
	CHECK(bottom[count - 1] == last, "the frame ends at %g, not %g", bottom[count - 1], last);
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";

	CASE("drop")
	{
		CHECK(tall_frame_drop(0) == 0, "no band moved %d", tall_frame_drop(0));
		CHECK(tall_frame_drop(TALL_BAND) == 0, "the tall layout's band moved %d", tall_frame_drop(TALL_BAND));
		CHECK(tall_frame_drop(70) == 30, "CE's band's line at 70: moved %d, not 30", tall_frame_drop(70));
		CHECK(tall_frame_drop(160) == 120, "a band at 160 moved %d", tall_frame_drop(160));
	}
	CASE("lift")
	{
		CHECK(tall_frame_lift(0) == 0, "no footer moved %d", tall_frame_lift(0));
		CHECK(tall_frame_lift(TALL_FOOT) == 0, "the tall layout's footer moved %d", tall_frame_lift(TALL_FOOT));
		CHECK(tall_frame_lift(409) == 34, "CE's footer's line at 409: moved %d, not 34", tall_frame_lift(409));
		CHECK(tall_frame_lift(320) == 123, "a footer at 320 moved %d", tall_frame_lift(320));
	}
	CASE("ce")
	{
		short count = tall_frame_pieces(70, 409, top, bottom, from, to);

		CHECK(count == 5, "%d pieces", count);
		joined(count, 409.0f + 1.0f + TALL_FRAME_FOOT_BAND);
		CHECK(top[1] == 70.0f && bottom[1] == 71.0f, "the band's line from %g to %g", top[1], bottom[1]);
		CHECK(from[1] == TALL_FRAME_BAND_LINE && to[1] == TALL_FRAME_BAND_LINE, "the band's line's colour");
		CHECK(top[3] == 409.0f && bottom[3] == 410.0f, "the footer's line from %g to %g", top[3], bottom[3]);
		CHECK(from[3] == TALL_FRAME_FOOT_LINE, "the footer's line's colour");
		CHECK(bottom[4] == 444.0f, "CE's footer's band ends at %g, not at the tall layout's footer's line", bottom[4]);
		CHECK(from[2] == TALL_FRAME_BODY_TOP && to[2] == TALL_FRAME_BODY_BOTTOM, "the body not shaded down");
		CHECK(from[0] == TALL_FRAME_TOP && from[4] == TALL_FRAME_FOOTER, "the bands' colours");
	}
	CASE("band-only")
	{
		short count = tall_frame_pieces(70, 0, top, bottom, from, to);

		CHECK(count == 5, "%d pieces", count);
		joined(count, (real)SCREEN_HEIGHT);
		CHECK(top[3] == (real)TALL_FOOT, "the footer's line at %g, not the tall layout's", top[3]);
	}
	CASE("foot-only")
	{
		short count = tall_frame_pieces(0, 409, top, bottom, from, to);

		CHECK(count == 5, "%d pieces", count);
		joined(count, 444.0f);
		CHECK(top[1] == (real)TALL_BAND, "the band's line at %g, not the tall layout's", top[1]);
	}
	CASE("foot-set")
	{
		/* (a footer set at the tall layout's line: its own band under it, the
		scene under that) */
		short count = tall_frame_pieces(40, TALL_FOOT, top, bottom, from, to);

		joined(count, (real)TALL_FOOT + 1.0f + TALL_FRAME_FOOT_BAND);
	}
	return 0;
}
