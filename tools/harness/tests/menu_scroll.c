#include "harness.h"

#include <math.h>
#include <string.h>

#include "under_test.inc"

#define CLOSE(a, b) (fabs((double)((a) - (b))) < 0.001)

static int takes(void *data, short row)
{
	unsigned char const *rows = data;
	return rows[row];
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";
	struct menu_scroll s;
	struct menu_repeat repeat;
	struct menu_slider_drag drag;
	static unsigned char const rows[] = { 1, 1, 1, 1, 1, 1 };
	static unsigned char const headings[] = { 0, 1, 1, 1, 1, 0 };

	CASE("nowrap")
	{
		menu_scroll_init(&s, 6, 10.0f, 20.0f);
		s.chosen = 1;
		CHECK(menu_scroll_step(&s, 99, takes, (void *)headings) == 4, "down wrapped or selected heading: %d", s.chosen);
		CHECK(menu_scroll_step(&s, -99, takes, (void *)headings) == 1, "up wrapped or selected heading: %d", s.chosen);
	}
	CASE("disabled")
	{
		menu_scroll_init(&s, 6, 10.0f, 20.0f);
		s.chosen = 1;
		CHECK(menu_scroll_step(&s, 1, takes, (void *)rows) == 2, "disabled row did not take focus");
	}
	CASE("wheel")
	{
		menu_scroll_init(&s, 10, 10.0f, 20.0f);
		s.chosen = 3;
		menu_scroll_wheel(&s, 1.5f, 2.0f);
		CHECK(CLOSE(s.target, 30.0f) && s.chosen == 3, "fractional wheel changed focus or target");
		menu_scroll_wheel(&s, 99.0f, 2.0f);
		CHECK(CLOSE(s.target, menu_scroll_most(&s)), "wheel did not clamp at most");
		menu_scroll_wheel(&s, -999.0f, 2.0f);
		CHECK(CLOSE(s.target, 0.0f), "wheel did not clamp at zero");
	}
	CASE("hover")
	{
		menu_scroll_init(&s, 8, 10.0f, 20.0f);
		s.chosen = 1;
		menu_scroll_after_scroll(&s, takes, (void *)headings);
		menu_scroll_pointer(&s, 20.0f, 5.0f, 0);
		CHECK(s.pointer_active && s.chosen == 1, "pointer did not focus initial row");
		s.offset = 15.0f;
		menu_scroll_after_scroll(&s, takes, (void *)headings);
		CHECK(s.chosen == 2, "scroll did not put highlight under pointer: %d", s.chosen);
		s.offset = 0.0f;
		menu_scroll_after_scroll(&s, takes, (void *)headings);
		CHECK(s.chosen == 2, "heading under pointer took focus");
	}
	CASE("slop")
	{
		menu_scroll_init(&s, 6, 10.0f, 20.0f);
		menu_scroll_pointer(&s, 10.0f, 10.0f, 0);
		menu_scroll_device(&s);
		menu_scroll_pointer(&s, 13.0f, 10.0f, 0);
		CHECK(!s.pointer_active, "three-unit jitter took focus");
		menu_scroll_pointer(&s, 15.0f, 10.0f, 0);
		CHECK(s.pointer_active, "five-unit move did not take focus");
	}
	CASE("reveal")
	{
		menu_scroll_init(&s, 10, 10.0f, 25.0f);
		menu_scroll_reveal(&s, 2);
		CHECK(CLOSE(s.target, 5.0f), "partial row was treated visible: %g", s.target);
		menu_scroll_reveal(&s, 1);
		CHECK(CLOSE(s.target, 5.0f), "visible row moved scroll");
		s.chosen = 1;
		CHECK(menu_scroll_step(&s, 3, takes, (void *)rows) == 4 && CLOSE(s.target, 25.0f), "step did not minimally reveal row");
	}
	CASE("ease")
	{
		float previous;
		menu_scroll_init(&s, 20, 10.0f, 20.0f);
		menu_scroll_to(&s, 100.0f);
		menu_scroll_tick(&s, 0, 0);
		CHECK(CLOSE(s.offset, 0.0f), "zero elapsed moved");
		previous = s.offset;
		menu_scroll_tick(&s, 20, 0);
		CHECK(s.offset > previous && s.offset < s.target, "ease overshot or did not move");
		previous = s.offset;
		menu_scroll_tick(&s, 20, 0);
		CHECK(s.offset > previous && s.offset < s.target, "ease was not monotonic");
		menu_scroll_tick(&s, 1, 1);
		CHECK(CLOSE(s.offset, s.target), "reduced motion did not snap");
	}
	CASE("thumb")
	{
		float top, height;
		menu_scroll_init(&s, 20, 10.0f, 50.0f);
		menu_scroll_thumb(&s, 100.0f, &top, &height);
		CHECK(CLOSE(top, 0.0f) && CLOSE(height, 25.0f), "thumb %g, %g", top, height);
		menu_scroll_thumb_drag(&s, 100.0f, top, 1000.0f);
		CHECK(CLOSE(s.offset, menu_scroll_most(&s)) && CLOSE(s.target, s.offset), "thumb drag did not snap to end");
	}
	CASE("entered")
	{
		/* a row the pointer comes onto is entered once, either way; a heading
		none; off the rows and back, again */
		menu_scroll_init(&s, 6, 10.0f, 60.0f);
		s.chosen = 1;
		menu_scroll_after_scroll(&s, takes, (void *)headings);
		menu_scroll_pointer(&s, 20.0f, 25.0f, 0);
		CHECK(s.entered == 2, "pointer onto row 2 entered %d", s.entered);
		s.entered = MENU_SCROLL_NONE;
		menu_scroll_pointer(&s, 20.0f, 27.0f, 0);
		menu_scroll_after_scroll(&s, takes, (void *)headings);
		CHECK(s.entered == MENU_SCROLL_NONE, "moving within row 2 entered %d", s.entered);
		menu_scroll_pointer(&s, 20.0f, 15.0f, 0);
		CHECK(s.entered == 1, "moving up onto row 1 entered %d", s.entered);
		s.entered = MENU_SCROLL_NONE;
		menu_scroll_pointer(&s, 20.0f, 5.0f, 0);
		CHECK(s.entered == MENU_SCROLL_NONE && s.chosen == 1, "heading entered %d, chosen %d", s.entered, s.chosen);
		menu_scroll_pointer(&s, 20.0f, 15.0f, 0);
		CHECK(s.entered == 1, "back from the heading onto row 1 entered %d", s.entered);
		s.entered = MENU_SCROLL_NONE;
		s.pointer_active = 0;
		menu_scroll_after_scroll(&s, takes, (void *)headings);
		s.pointer_active = 1;
		menu_scroll_after_scroll(&s, takes, (void *)headings);
		CHECK(s.entered == 1, "off the rows and back onto row 1 entered %d", s.entered);
	}
	CASE("repeat")
	{
		memset(&repeat, 0, sizeof(repeat));
		CHECK(menu_repeat_fire(&repeat, 1, 100) && !menu_repeat_fire(&repeat, 1, 499) && menu_repeat_fire(&repeat, 1, 500), "repeat delay");
		CHECK(!menu_repeat_fire(&repeat, 1, 569) && menu_repeat_fire(&repeat, 1, 570), "repeat rate");
		CHECK(!menu_repeat_fire(&repeat, 0, 571) && menu_repeat_fire(&repeat, 1, 600), "release did not reset");
	}
	CASE("slider")
	{
		memset(&drag, 0, sizeof(drag));
		drag.last_press_ms = -1000;
		CHECK(menu_slider_press(&drag, 20.0f, 8.0f, 10.0f, 100.0f, 100) == MENU_SLIDER_GRAB, "first press");
		CHECK(menu_slider_thousandths(&drag, 60.0f) == 500 && menu_slider_thousandths(&drag, -5.0f) == 0 && menu_slider_thousandths(&drag, 200.0f) == 1000, "slider mapping");
		menu_slider_release(&drag);
		CHECK(!drag.dragging && menu_slider_press(&drag, 23.0f, 10.0f, 10.0f, 100.0f, 600) == MENU_SLIDER_DOUBLE, "close double press");
		CHECK(menu_slider_press(&drag, 40.0f, 10.0f, 10.0f, 100.0f, 700) == MENU_SLIDER_GRAB, "distant press doubled");
	}
	CASE("typed")
	{
		double value;
		CHECK(menu_typed_number("105", 0.0, 100.0, &value) && value == 100.0, "105");
		CHECK(menu_typed_number("105 deg", 0.0, 180.0, &value) && value == 105.0, "degrees");
		CHECK(menu_typed_number(" 1.5 ", 0.0, 2.0, &value) && value == 1.5, "decimal");
		CHECK(menu_typed_number("-3", -2.0, 2.0, &value) && value == -2.0, "negative clamp");
		CHECK(menu_typed_number("50%", 0.0, 100.0, &value) && value == 50.0 && !menu_typed_number("junk", 0.0, 1.0, &value), "percent or junk");
	}
	return 0;
}
