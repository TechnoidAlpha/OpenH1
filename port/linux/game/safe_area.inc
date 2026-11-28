/*
SAFE_AREA.INC

display.safe_area: the part of the screen, in percent of
its width and height (SAFE_AREA_MINIMUM to SAFE_AREA_MAXIMUM), that the menus
and the HUD keep inside, for a TV that cuts off its picture's edges
(overscan). 100 is the whole screen (a monitor; the menus' own margin, the
CE margin of 24 units, is then the only one); 90 a TV's usual safe area, the
screen inset 5% each side. 100, the default, is the stock whole screen.

One rule, the same for every screen of the menus and for the HUD: a view's
safe rectangle is the view (the whole screen, or a split screen's half or
quarter) inset as far as it must be to keep inside the screen inset so,
the same each side of its middle (safe_area_bounds_of: where the view aims,
its crosshair, stays put), and what is
drawn in the view is fitted into it (safe_area_fit_of): the menus' screens
scaled to fit it, no larger than they were made, centred in it, their wide
layout as wide as it is; their canvas (the dims and fills that cover the
screen) still the whole view. The HUD's anchors are the safe rectangle's
corners (hud.c's hud_draw_screen).

Pure: tools/harness/tests (test_safe_area.py) compiles it alone; menu_view.c
and the HUD read it through menu_view_safe_area.
*/

#define SAFE_AREA_MINIMUM 85
#define SAFE_AREA_MAXIMUM 100

/* the percentage taken: setting display.safe_area's value, kept to
85 to 100 */
static long safe_area_percent_of(long setting)
{
	return setting < SAFE_AREA_MINIMUM ? SAFE_AREA_MINIMUM : setting > SAFE_AREA_MAXIMUM ? SAFE_AREA_MAXIMUM :
		setting;
}

/* how far in from each end of a length this percentage keeps: half of what
it leaves out, rounded (852 at 90: 43; 480 at 90: 24) */
static long safe_area_inset_of(long length, long percent)
{
	return (length * (SAFE_AREA_MAXIMUM - percent) + SAFE_AREA_MAXIMUM) / (2 * SAFE_AREA_MAXIMUM);
}

/* a view's safe rectangle (x0, y0, x1, y1): the view inset, the same at
each end of each way about its middle, as far as it must be to keep inside
the screen's (screen_width by screen_height from 0, 0) inset at this
percentage; nonzero if it is smaller than the view */
static int safe_area_bounds_of(long screen_width, long screen_height, long const view[4], long percent,
	long safe[4])
{
	long inset_x = safe_area_inset_of(screen_width, percent);
	long inset_y = safe_area_inset_of(screen_height, percent);
	long left = inset_x - view[0], right = view[2] - (screen_width - inset_x);
	long top = inset_y - view[1], bottom = view[3] - (screen_height - inset_y);
	long across = left > right ? left : right, down = top > bottom ? top : bottom;

	across = across > 0 ? across : 0;
	down = down > 0 ? down : 0;
	if (2 * across >= view[2] - view[0] || 2 * down >= view[3] - view[1])
		across = down = 0;
	safe[0] = view[0] + across;
	safe[1] = view[1] + down;
	safe[2] = view[2] - across;
	safe[3] = view[3] - down;
	return across || down;
}

/* a screen of the menus fitted into a view's safe rectangle */
struct safe_area_fit
{
	/* the view's units to a menus' unit (no more than 1) */
	float scale;
	/* the canvas, the whole view in the menus' units, and where the
	screen's design's 0 is in it */
	long width, height, left, top;
	/* the width the menus' wide layout has: the safe rectangle's */
	long layout;
};

static long safe_area_round(float value)
{
	return (long)(value < 0.0f ? value - 0.5f : value + 0.5f);
}

/* a screen made for design_width by design_height fitted into the safe
rectangle of a view (both in the screen's units) */
static void safe_area_fit_of(long const view[4], long const safe[4], long design_width, long design_height,
	struct safe_area_fit *fit)
{
	float safe_width = (float)(safe[2] - safe[0]), safe_height = (float)(safe[3] - safe[1]);
	float scale = safe_width / design_width < safe_height / design_height ? safe_width / design_width :
		safe_height / design_height;

	fit->scale = scale < 1.0f ? scale : 1.0f;
	fit->width = safe_area_round((view[2] - view[0]) / fit->scale);
	fit->height = safe_area_round((view[3] - view[1]) / fit->scale);
	fit->layout = safe_area_round(safe_width / fit->scale);
	fit->left = safe_area_round((safe[0] - view[0]) / fit->scale) +
		(safe_area_round(safe_width / fit->scale) - design_width) / 2;
	fit->top = safe_area_round((safe[1] - view[1]) / fit->scale) +
		(safe_area_round(safe_height / fit->scale) - design_height) / 2;
}
