/* safe_area.inc: display.safe_area's percentage, the safe rectangle and a
screen of the menus fitted into it (test_safe_area.py) */
#include "harness.h"
#include "under_test.inc"
#include <math.h>

/* the screen's 480 lines, and the menus' design */
#define LINES 480
#define DESIGN_WIDTH 640
#define DESIGN_HEIGHT 480
/* the menus' own margin (24 units, the layout's WIDE_MARGIN) */
#define CE_MARGIN 24

static int widths[] = { 640, 768, 852, 1138 };

/* views: the whole screen, a half (top, bottom) and quarters (the corners) */
static void view_of(int which, long width, long view[4])
{
	long half_w = width / 2, half_h = LINES / 2;
	long all[7][4] = {
		{ 0, 0, width, LINES }, { 0, 0, width, half_h }, { 0, half_h, width, LINES },
		{ 0, 0, half_w, half_h }, { half_w, 0, width, half_h }, { 0, half_h, half_w, LINES },
		{ half_w, half_h, width, LINES } };
	int i;

	for (i = 0; i < 4; i++)
		view[i] = all[which][i];
}

/* the screen's design and its wide layout (as wide as the fit says, centred
on the design) in the screen's units, inside the screen's area inset by
inset_x and inset_y (half a unit's rounding allowed, a unit for the layout's) */
static int fitted_inside(long const view[4], struct safe_area_fit const *fit, long design_width,
	long design_height, float inset_x, float inset_y, long width)
{
	float x0 = view[0] + fit->left * fit->scale, y0 = view[1] + fit->top * fit->scale;
	float x1 = x0 + design_width * fit->scale, y1 = y0 + design_height * fit->scale;
	float middle = (x0 + x1) / 2.0f;
	float layout_half = (fit->layout > design_width ? fit->layout : design_width) * fit->scale / 2.0f;

	return x0 >= inset_x - 0.51f && x1 <= width - inset_x + 0.51f && y0 >= inset_y - 0.51f &&
		y1 <= LINES - inset_y + 0.51f && middle - layout_half >= inset_x - 1.1f &&
		middle + layout_half <= width - inset_x + 1.1f;
}

int main(int argc, char **argv)
{
	CHECK(argc == 2, "case");
	char const *case_name = argv[1];
	CASE("stock")
	{
		long view[4] = { 0, 0, 852, LINES }, safe[4];

		CHECK(safe_area_percent_of(100) == SAFE_AREA_MAXIMUM, "100 is not the whole screen");
		CHECK(!safe_area_bounds_of(852, LINES, view, SAFE_AREA_MAXIMUM, safe), "100 smaller than the view");
		CHECK(safe[0] == 0 && safe[1] == 0 && safe[2] == 852 && safe[3] == LINES, "100 moved the view");
	}
	else CASE("range")
	{
		CHECK(safe_area_percent_of(90) == 90, "90 not kept");
		CHECK(safe_area_percent_of(50) == SAFE_AREA_MINIMUM, "below 85 not raised");
		CHECK(safe_area_percent_of(120) == SAFE_AREA_MAXIMUM, "above 100 not lowered");
		CHECK(SAFE_AREA_MINIMUM == 85 && SAFE_AREA_MAXIMUM == 100, "the range is not 85 to 100");
	}
	else CASE("inset")
	{
		CHECK(safe_area_inset_of(852, 90) == 43, "852 at 90");
		CHECK(safe_area_inset_of(LINES, 90) == 24, "480 at 90");
		CHECK(safe_area_inset_of(640, 90) == 32, "640 at 90");
		CHECK(safe_area_inset_of(LINES, 100) == 0, "480 at 100");
		CHECK(safe_area_inset_of(LINES, 85) == 36, "480 at 85");
		/* the TV's 5% of the lines is the CE margin */
		CHECK(safe_area_inset_of(LINES, 90) == CE_MARGIN, "the TV area's lines not the CE margin");
	}
	else CASE("tv")
	{
		/* the TV preset (90): every view's screen inside the screen's 5% TV
		area, its canvas the whole view */
		int w, v;

		for (w = 0; w < 4; w++)
			for (v = 0; v < 7; v++)
			{
				long width = widths[w], view[4], safe[4];
				long design_w = v ? (v < 3 ? 640 : 320) : DESIGN_WIDTH, design_h = v ? 240 : DESIGN_HEIGHT;
				struct safe_area_fit fit;

				view_of(v, width, view);
				safe_area_bounds_of(width, LINES, view, 90, safe);
				CHECK(safe[0] + safe[2] == view[0] + view[2] && safe[1] + safe[3] == view[1] + view[3],
					"the view's middle (where it aims) moved");
				CHECK(safe[0] >= width / 20 && safe[2] <= width - width / 20 && safe[1] >= LINES / 20 &&
					safe[3] <= LINES - LINES / 20, "the safe rectangle outside the TV area");
				safe_area_fit_of(view, safe, design_w, design_h, &fit);
				CHECK(fit.scale > 0.0f && fit.scale <= 1.0f, "the scale");
				CHECK(fitted_inside(view, &fit, design_w, design_h, width * 0.05f, LINES * 0.05f, width),
					"a screen outside the TV area");
				CHECK(fabsf(fit.width * fit.scale - (view[2] - view[0])) <= 1.0f &&
					fabsf(fit.height * fit.scale - (view[3] - view[1])) <= 1.0f, "the canvas not the view");
			}
	}
	else CASE("pc")
	{
		/* the PC preset (100): the whole screen's view as it always was
		(scale 1, the design centred, the layout the screen's width), the
		menus' own CE margin the only one */
		int w;

		for (w = 0; w < 4; w++)
		{
			long width = widths[w], view[4] = { 0, 0, width, LINES }, safe[4];
			struct safe_area_fit fit;

			CHECK(!safe_area_bounds_of(width, LINES, view, 100, safe), "a margin at 100");
			safe_area_fit_of(view, safe, DESIGN_WIDTH, DESIGN_HEIGHT, &fit);
			CHECK(fit.scale == 1.0f && fit.left == (width - DESIGN_WIDTH) / 2 && fit.top == 0 &&
				fit.layout == width, "100 not the whole screen");
			CHECK(fitted_inside(view, &fit, DESIGN_WIDTH, DESIGN_HEIGHT, 0.0f, 0.0f, width), "outside the screen");
		}
	}
	else CASE("split")
	{
		/* a split screen's view with no margin: as menu_view.c always fitted
		it (the scale to fit, the canvas the view, the design centred) */
		long view[4] = { 0, 240, 852, 480 };
		struct safe_area_fit fit;
		float scale = fminf(fminf(852.0f / 640.0f, 240.0f / 240.0f), 1.0f);
		long width = (long)floorf(852 / scale + 0.5f), height = (long)floorf(240 / scale + 0.5f);

		safe_area_fit_of(view, view, 640, 240, &fit);
		CHECK(fit.scale == scale && fit.width == width && fit.height == height, "the canvas changed");
		CHECK(fit.left == (width - 640) / 2 && fit.top == (height - 240) / 2 && fit.layout == width,
			"the design moved");
	}
	else CASE("shrink")
	{
		/* 90 at 16:9: the safe rectangle 43, 24 to 809, 456; the menus at 0.9 */
		long view[4] = { 0, 0, 852, LINES }, safe[4];
		struct safe_area_fit fit;

		CHECK(safe_area_bounds_of(852, LINES, view, 90, safe), "not smaller");
		CHECK(safe[0] == 43 && safe[1] == 24 && safe[2] == 809 && safe[3] == 456, "the safe rectangle");
		safe_area_fit_of(view, safe, DESIGN_WIDTH, DESIGN_HEIGHT, &fit);
		CHECK(fabsf(fit.scale - 0.9f) < 0.0001f, "the scale not 0.9");
		CHECK(fit.layout == 851 && fit.top == 27, "the layout or the top");
	}
	else return 2;
	return 0;
}
