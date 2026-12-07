/*
GOAT_SLIDER_SCALE.C (test)

GOAT Settings' slider steps (goat_settings.inc's goat_step_scale_of and
goat_slider_step, with menu_readout.c's menu_readout_step): ten steps with
Shift or the controller's X held, a tenth with Ctrl, as pre-PR af62ba7bd.
The generated under_test.inc supplies them; the slider and its scale here
are stand-ins.
*/

#include "harness.h"

#include <math.h>
#include <string.h>

#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define MENU_READOUT_FINE -1
#define MENU_READOUT_NORMAL 0
#define MENU_READOUT_COARSE 1

struct settings_slider_stop { double value; };
struct settings_slider
{
	double least, most, step;
	boolean whole;
	struct settings_slider_stop stops[4];
	short stop_count;
};
struct goat_row { struct settings_slider const *slider; };

static double slider_value;
static int scale_now;

static struct settings_slider const *goat_slider(struct goat_row const *listed) { return listed->slider; }
static double settings_slider_value(struct settings_slider const *slider) { (void)slider; return slider_value; }
static void settings_slider_set(struct settings_slider const *slider, double value) { (void)slider; slider_value = value; }
static double settings_slider_stop_place(struct settings_slider const *slider, double value)
{
	(void)slider;
	return value;
}
static int goat_step_scale(void) { return scale_now; }

#include "under_test.inc"

static void scale(void)
{
	CHECK(goat_step_scale_of(FALSE, FALSE) == MENU_READOUT_NORMAL, "no key held is not one step");
	CHECK(goat_step_scale_of(TRUE, FALSE) == MENU_READOUT_COARSE, "Shift or X held is not ten steps");
	CHECK(goat_step_scale_of(FALSE, TRUE) == MENU_READOUT_FINE, "Ctrl held is not a tenth of a step");
	CHECK(goat_step_scale_of(TRUE, TRUE) == MENU_READOUT_COARSE, "Shift and Ctrl together are not ten steps");
}

static void steps(void)
{
	struct settings_slider slider = { 0.0, 100.0, 1.0, FALSE, { { 0 } }, 0 };
	struct goat_row row = { &slider };

	slider_value = 50.0; scale_now = MENU_READOUT_NORMAL;
	CHECK(goat_slider_step(&row, 1) && fabs(slider_value - 51.0) < 1e-9, "a step is not one step (%g)", slider_value);
	slider_value = 50.0; scale_now = MENU_READOUT_COARSE;
	CHECK(goat_slider_step(&row, 1) && fabs(slider_value - 60.0) < 1e-9, "a coarse step is not ten (%g)", slider_value);
	slider_value = 50.0; scale_now = MENU_READOUT_FINE;
	CHECK(goat_slider_step(&row, -1) && fabs(slider_value - 49.9) < 1e-9, "a fine step is not a tenth (%g)",
		slider_value);
}

static void ends(void)
{
	struct settings_slider slider = { 0.0, 100.0, 1.0, FALSE, { { 0 } }, 0 };
	struct goat_row row = { &slider };

	slider_value = 95.0; scale_now = MENU_READOUT_COARSE;
	CHECK(goat_slider_step(&row, 1) && fabs(slider_value - 100.0) < 1e-9, "a coarse step passes the end (%g)",
		slider_value);
	CHECK(!goat_slider_step(&row, 1), "a step at the end moved");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "scale"))
		scale();
	else if (!strcmp(name, "steps"))
		steps();
	else if (!strcmp(name, "ends"))
		ends();
	else
		return 2;
	return 0;
}
