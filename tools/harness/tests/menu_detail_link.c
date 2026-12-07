/*
MENU_DETAIL_LINK.C (test)

<header detail-do> (docs/menu_screens.md), its helper taken from
menu_screen_tall.inc: the link's chevron before its words (its gap from
them) and its frame's box round chevron and words (a pad past each end, as
tall as <buttons style="frame">'s frame, about the detail's middle); none
while it has no words; the View key's cap ending where the words begin.
The generated under_test.inc supplies the TALL_* constants,
tall_detail_link_box, tall_detail_key_left and tall_detail_words_color
(the words at rest in the chevron's blue, white while lit).
*/

#include "harness.h"

#include "under_test.inc"

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";
	real chevron = -1.0f, box[4] = { -1.0f, -1.0f, -1.0f, -1.0f };

	CASE("link")
	{
		boolean shown = tall_detail_link_box(612.0f, 20.0f, 80.0f, &chevron, box);

		CHECK(shown, "a detail with words has no link");
		CHECK(chevron == 612.0f - 80.0f - 4.0f - 7.0f, "the chevron at %g, not 521", chevron);
		CHECK(box[0] == chevron - 6.0f && box[2] == 618.0f, "the frame across from %g to %g, not 515 to 618", box[0],
			box[2]);
		CHECK(box[1] == 10.0f && box[3] == 30.0f, "the frame down from %g to %g, not 10 to 30", box[1], box[3]);
	}
	CASE("no-words")
	{
		CHECK(!tall_detail_link_box(612.0f, 20.0f, 0.0f, &chevron, box), "a detail without words has a link");
	}
	CASE("chevron-clear")
	{
		tall_detail_link_box(400.0f, 9.0f, 50.0f, &chevron, box);
		CHECK(chevron + TALL_DETAIL_CHEVRON_WIDTH < 400.0f - 50.0f, "the chevron (to %g) runs into the words (from %g)",
			chevron + TALL_DETAIL_CHEVRON_WIDTH, 400.0f - 50.0f);
		CHECK(box[0] < chevron && box[2] > 400.0f, "the frame from %g to %g misses chevron %g or words' end 400",
			box[0], box[2], chevron);
	}
	CASE("key-cap")
	{
		short left = tall_detail_key_left(612, 80.4f, 27);

		CHECK(left == 612 - 80 - 27, "the cap from %d, not 505", left);
		CHECK(left + 27 <= 612 - 80, "the cap (to %d) runs into the words (from 532)", left + 27);
	}
	CASE("cue")
	{
		int detail = 0, bar = 0, row = 0;

		CHECK(tall_pointer_keeps_cue(&detail, &detail, &bar), "the pointer on the link takes the d-pad's cue (P37)");
		CHECK(tall_pointer_keeps_cue(&bar, &detail, &bar), "the pointer on the link's bar takes the d-pad's cue");
		CHECK(!tall_pointer_keeps_cue(&row, &detail, &bar), "the pointer on a row keeps the d-pad's cue");
		CHECK(!tall_pointer_keeps_cue(0, 0, 0), "no widget, on a screen with no link, keeps the cue");
		/* (a stock header's detail, no detail-do: no bar, no cue kept) */
		CHECK(!tall_pointer_keeps_cue(&detail, &detail, 0), "a detail with no link keeps the d-pad's cue");
	}
	CASE("colour")
	{
		CHECK(tall_detail_words_color(FALSE) == 0x6F9CD0FFUL, "the words at rest are %08lX, not the chevron's blue "
			"6F9CD0FF", tall_detail_words_color(FALSE));
		CHECK(tall_detail_words_color(TRUE) == 0xFFFFFFFFUL, "the words lit are %08lX, not white",
			tall_detail_words_color(TRUE));
	}
	return 0;
}
