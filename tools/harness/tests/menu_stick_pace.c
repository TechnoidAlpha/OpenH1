#include "harness.h"
#include <string.h>

/* A held stick's and ui_widget.c's own screens' held D-pad pace (event_manager.c's event_manager_port_stick_pace,
ui_widget.c's ui_widget_port_dpad_wait): with GOAT H1's menus off (display.goat_menus, false by default) no
change: the stick's stock rule is used (-1, nothing kept) and the D-pad waits DPAD_EVENT_REPEAT_MILLISECONDS each time;
on, a push from the centre posts at once, held the same way it repeats after input.menu_repeat_delay and then at
input.menu_repeat_speed's step, and one axis wavering at the threshold no longer posts each time it crosses. */

#define ABS(x) ((x) < 0 ? -(x) : (x))
#define NUMBER_OF_GAMEPAD_STICKS 2
#define MAXIMUM_GAMEPADS 4

/* the fake world: the config */
static int world_goat;
static long world_delay = 500, world_speed = 10;

static int config_boolean(const char *name) { return !strcmp(name, "display.goat_menus") ? world_goat : 0; }
static long config_integer(const char *name)
{
	return !strcmp(name, "input.menu_repeat_delay") ? world_delay : !strcmp(name, "input.menu_repeat_speed") ? world_speed : 0;
}

#include "under_test.inc"

/* a stick held for the frames given (16 ms each), y at the threshold's far side, x wavering across it every other
frame when wobble: the posts made, and the times of the first three */
static int held(int wobble, int frames, unsigned long *at)
{
	unsigned long time = 1000;
	int frame, posts = 0;

	event_manager_port_stick_centred(0, 0);
	for (frame = 0; frame < frames; frame++, time += 16)
	{
		long x = wobble ? (frame & 1 ? STICK_EVENT_THRESHOLD : STICK_EVENT_THRESHOLD - 10) : 0;
		int paced = event_manager_port_stick_pace(0, 0, x, 32767, time);

		if (paced > 0)
		{
			if (posts < 3)
				at[posts] = time - 1000;
			posts++;
		}
		else if (paced < 0)
			return -1;
	}
	return posts;
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";
	unsigned long at[3] = { 0, 0, 0 };

	CASE("stock_by_default")
	{
		/* (GOAT H1's menus off: the stick's stock rule, nothing kept; the D-pad 250 every time) */
		static long const delays[] = { 500, 150, 2000, 0 };
		unsigned index;

		for (index = 0; index < sizeof(delays) / sizeof(delays[0]); index++)
		{
			world_delay = delays[index];
			CHECK(held(0, 100, at) == -1 && held(1, 100, at) == -1, "goat off paced the stick");
			CHECK(event_manager_port_stick_repeats[0][0] == 0 && event_manager_port_stick_times[0][0] == 0 &&
				event_manager_port_stick_directions[0][0] == 0, "goat off kept a stick state");
			CHECK(ui_widget_port_dpad_wait(0) == DPAD_EVENT_REPEAT_MILLISECONDS &&
				ui_widget_port_dpad_wait(1) == DPAD_EVENT_REPEAT_MILLISECONDS &&
				ui_widget_port_dpad_wait(9) == DPAD_EVENT_REPEAT_MILLISECONDS,
				"goat off: the D-pad waited %lu, %lu", ui_widget_port_dpad_wait(0), ui_widget_port_dpad_wait(1));
		}
		CHECK(DPAD_EVENT_REPEAT_MILLISECONDS == 250, "the stock D-pad wait is %d", DPAD_EVENT_REPEAT_MILLISECONDS);
		return 0;
	}
	CASE("goat_pace")
	{
		world_goat = 1;
		world_delay = 500;
		world_speed = 10;
		/* (held 2 s: at once, after 500, then each 100 or so) */
		CHECK(held(0, 125, at) >= 15 && held(0, 125, at) <= 17, "held 2 s posted %d", held(0, 125, at));
		held(0, 125, at);
		CHECK(at[0] == 0 && at[1] >= 500 && at[1] < 520 && at[2] - at[1] >= 100 && at[2] - at[1] < 120,
			"posted at %lu, %lu, %lu", at[0], at[1], at[2]);
		/* (the D-pad on ui_widget.c's screens: the same) */
		CHECK(ui_widget_port_dpad_wait(0) == 500 && ui_widget_port_dpad_wait(1) == 100 && ui_widget_port_dpad_wait(7) == 100,
			"the D-pad waited %lu, %lu", ui_widget_port_dpad_wait(0), ui_widget_port_dpad_wait(1));
		/* (let go and pushed again: at once) */
		event_manager_port_stick_centred(0, 0);
		CHECK(event_manager_port_stick_pace(0, 0, 0, 32767, 99999) == 1, "a new push waited");
		return 0;
	}
	CASE("no_floods")
	{
		world_goat = 1;
		/* (x wavering across the threshold each frame, y held: no faster than the repeat step) */
		CHECK(held(1, 125, at) <= 21, "a wavering stick posted %d in 2 s", held(1, 125, at));
		held(1, 125, at);
		CHECK(at[1] - at[0] >= 100, "a wavering axis posted after %lu ms", at[1] - at[0]);
		/* (turned another way while held: at the repeat step, not at once) */
		event_manager_port_stick_centred(0, 0);
		CHECK(event_manager_port_stick_pace(0, 0, 0, 32767, 5000) == 1, "the push waited");
		CHECK(event_manager_port_stick_pace(0, 0, 32767, 0, 5016) == 0, "a turn posted at once");
		CHECK(event_manager_port_stick_pace(0, 0, 32767, 0, 5100) == 1, "a turn waited past the step");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
