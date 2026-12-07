/*
MENU_TITLE_GLOW.C (test)

A <header glow="ce">'s title glow: port/linux/game/menu_shapes.c's
menu_shape_glow_path and menu_shape_glow (as the quadrilaterals it is drawn
as, noted, not drawn) and menu_screen_tall.inc's tall_title_glow_box with
its measured falloff (TALL_TITLE_GLOW_*). test_menu_title_glow.py takes the
code.
*/

#include "harness.h"

#include <math.h>
#include <string.h>

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define PIN(x, low, high) ((x) < (low) ? (low) : (x) > (high) ? (high) : (x))
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define MENU_SHAPE_PIXEL_ORIGIN 0.5f

typedef unsigned long pixel32;
struct bitmap_data { int unused; };
struct menu_shape_texture;

static struct bitmap_data white_map;
static real pixels_per_unit = 2.25f;
static real menu_shape_pixels(void) { return pixels_per_unit; }
static struct bitmap_data *menu_shape_white(void) { return &white_map; }

/* what was drawn: each quadrilateral's corners and their colours' alpha */
#define MAXIMUM_QUADS 8192
static struct
{
	real x[4], y[4];
	unsigned alpha[4];
} quads[MAXIMUM_QUADS];
static int quad_count;

static void menu_shape_quad(struct bitmap_data *white, struct menu_shape_texture const *texture, real pixels,
	real const x[4], real const y[4], pixel32 const color[4])
{
	int index;

	(void)white;
	(void)texture;
	(void)pixels;
	CHECK(quad_count < MAXIMUM_QUADS, "too many quadrilaterals");
	for (index = 0; index < 4; index++)
	{
		quads[quad_count].x[index] = x[index];
		quads[quad_count].y[index] = y[index];
		quads[quad_count].alpha[index] = (unsigned)(color[index] >> 24);
	}
	quad_count++;
}

#include "under_test.inc"

static real area_of(real const *x, real const *y, int count)
{
	real area = 0.0f;
	int index;

	for (index = 0; index < count; index++)
		area += x[index] * y[(index + 1) % count] - x[(index + 1) % count] * y[index];
	return 0.5f * area;
}

/* a glow's path out from a box round about its corners, in from it mitred,
clockwise, as many points at every distance */
static void glow_path(void)
{
	real x[MENU_SHAPE_GLOW_POINTS], y[MENU_SHAPE_GLOW_POINTS];
	real const left = 10.0f, top = 20.0f, right = 110.0f, bottom = 60.0f;
	int count, index;

	count = menu_shape_glow_path(left, top, right, bottom, 8.0f, x, y);
	CHECK(count == MENU_SHAPE_GLOW_POINTS, "an outset path of %d points", count);
	for (index = 0; index < count; index++)
	{
		real cx = x[index] < 0.5f * (left + right) ? left : right, cy = y[index] < 0.5f * (top + bottom) ? top : bottom;
		real distance = sqrtf((x[index] - cx) * (x[index] - cx) + (y[index] - cy) * (y[index] - cy));

		CHECK(fabsf(distance - 8.0f) < 0.01f, "an outset point %d is %.3f from its corner, not 8", index, distance);
	}
	CHECK(area_of(x, y, count) > 0.0f, "the outset path does not turn the rectangles' way");
	CHECK(fabsf(x[0] - (left - 8.0f)) < 0.01f && fabsf(y[0] - top) < 0.01f, "the path does not start at its top left");
	count = menu_shape_glow_path(left, top, right, bottom, -5.0f, x, y);
	CHECK(count == MENU_SHAPE_GLOW_POINTS, "an inset path of %d points", count);
	for (index = 0; index < count; index++)
	{
		real cx = x[index] < 0.5f * (left + right) ? left + 5.0f : right - 5.0f;
		real cy = y[index] < 0.5f * (top + bottom) ? top + 5.0f : bottom - 5.0f;

		CHECK(fabsf(x[index] - cx) < 0.01f && fabsf(y[index] - cy) < 0.01f,
			"an inset point %d (%.2f, %.2f) is not on its mitred corner", index, x[index], y[index]);
	}
}

/* the CE glow drawn: every quadrilateral facing the rectangles' way, a solid
core at the first alpha, bands brighter in than out, nothing past the last
distance, and nothing left at it */
static void glow_draw(void)
{
	real const x0 = 100.0f, y0 = 30.0f, x1 = 220.0f, y1 = 49.0f;
	real pixels = menu_shape_pixels();
	real left = (x0 - MENU_SHAPE_PIXEL_ORIGIN) * pixels, top = (y0 - MENU_SHAPE_PIXEL_ORIGIN) * pixels;
	real right = (x1 - MENU_SHAPE_PIXEL_ORIGIN) * pixels, bottom = (y1 - MENU_SHAPE_PIXEL_ORIGIN) * pixels;
	real reach = tall_title_glow_outset[TALL_TITLE_GLOW_STEPS - 1] * pixels;
	unsigned core = (unsigned)(tall_title_glow_alpha[0] * 255.0f + 0.5f);
	int quad, corner, cores = 0;

	quad_count = 0;
	menu_shape_glow(x0, y0, x1, y1, (pixel32)TALL_TITLE_GLOW, tall_title_glow_outset, tall_title_glow_alpha,
		TALL_TITLE_GLOW_STEPS);
	CHECK(quad_count > 100, "the glow drawn as %d quadrilaterals", quad_count);
	for (quad = 0; quad < quad_count; quad++)
	{
		real area = area_of(quads[quad].x, quads[quad].y, 4);
		boolean solid = TRUE;

		CHECK(area > 0.0f, "quadrilateral %d does not turn the rectangles' way (%.3f)", quad, area);
		for (corner = 0; corner < 4; corner++)
		{
			CHECK(quads[quad].x[corner] >= left - reach - 0.01f && quads[quad].x[corner] <= right + reach + 0.01f &&
				quads[quad].y[corner] >= top - reach - 0.01f && quads[quad].y[corner] <= bottom + reach + 0.01f,
				"quadrilateral %d is past the glow's last distance", quad);
			solid = solid && quads[quad].alpha[corner] == core;
		}
		cores += solid;
		/* (a band's outer side, its first two corners, no brighter than its inner) */
		CHECK(quads[quad].alpha[0] <= quads[quad].alpha[3] && quads[quad].alpha[1] <= quads[quad].alpha[2],
			"quadrilateral %d is brighter out than in", quad);
	}
	CHECK(cores >= 2, "the glow has no solid core (%d)", cores);
	CHECK(quads[quad_count - 1].alpha[0] == 0 && quads[quad_count - 1].alpha[1] == 0,
		"the glow's last distance is not clear");
}

/* the glow's box: from the title's words' left, as wide as they are at the
title's scale, between its measured top and foot; none without words */
static void glow_box(void)
{
	real box[4];

	CHECK(tall_title_glow_box(40.0f, 12.0f, 100, 1.4f, box), "a title's words have no glow");
	CHECK(fabsf(box[0] - 40.0f) < 0.001f && fabsf(box[2] - 180.0f) < 0.001f,
		"the glow's box runs %.2f to %.2f, not 40 to 180", box[0], box[2]);
	CHECK(fabsf(box[1] - (12.0f + TALL_TITLE_GLOW_TOP)) < 0.001f &&
		fabsf(box[3] - (12.0f + TALL_TITLE_GLOW_FOOT)) < 0.001f, "the glow's box's top or foot is off");
	CHECK(!tall_title_glow_box(40.0f, 12.0f, 0, 1.4f, box), "a title with no words has a glow");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "glow-path"))
		glow_path();
	else if (!strcmp(name, "glow-draw"))
		glow_draw();
	else if (!strcmp(name, "glow-box"))
		glow_box();
	else
		return 2;
	return 0;
}
