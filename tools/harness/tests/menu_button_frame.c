/*
MENU_BUTTON_FRAME.C (test)

<buttons style="frame"> (docs/menu_screens.md), its helpers taken from
menu_screen_tall.inc: a button's slot's width (128, wider only for words it
cannot hold), the bar's margin (2 from the screen's edges in a frame, the
tall layout's own without), and the frame's box in its slot (a unit in from
each side, 20 tall in the middle of the prompt's 24). The generated
under_test.inc supplies the TALL_* constants and tall_button_frame_width,
tall_bar_margin and tall_button_frame_box.
*/

#include "harness.h"

#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

#include "under_test.inc"

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";

	CASE("slot")
	{
		CHECK(tall_button_frame_width(0) == 128, "no words: %d wide, not 128", tall_button_frame_width(0));
		CHECK(tall_button_frame_width(26) == 128, "BACK's words: %d wide, not 128", tall_button_frame_width(26));
		CHECK(tall_button_frame_width(112) == 128, "words filling the slot: %d wide", tall_button_frame_width(112));
		CHECK(tall_button_frame_width(113) == 129, "words a unit too wide: %d wide, not 129",
			tall_button_frame_width(113));
		CHECK(tall_button_frame_width(200) == 216, "long words: %d wide, not 216", tall_button_frame_width(200));
	}
	CASE("margin")
	{
		CHECK(tall_bar_margin(TRUE) == 2, "a frame's margin %d, not 2", tall_bar_margin(TRUE));
		CHECK(tall_bar_margin(FALSE) == TALL_PROMPT_MARGIN, "without, margin %d, not the tall layout's %d",
			tall_bar_margin(FALSE), TALL_PROMPT_MARGIN);
	}
	CASE("box")
	{
		real box[4];

		tall_button_frame_box(512.0f, 414.0f, 128.0f, box);
		CHECK(box[0] == 513.0f && box[2] == 639.0f, "across from %g to %g, not 513 to 639", box[0], box[2]);
		CHECK(box[1] == 416.0f && box[3] == 436.0f, "down from %g to %g, not 416 to 436", box[1], box[3]);
	}
	CASE("box-wide")
	{
		real box[4];

		tall_button_frame_box(2.0f, 0.0f, 216.0f, box);
		CHECK(box[2] - box[0] == 214.0f, "a wide slot's frame %g across, not 214", box[2] - box[0]);
		CHECK(box[3] - box[1] == 20.0f, "a frame %g tall, not 20", box[3] - box[1]);
	}
	return 0;
}
