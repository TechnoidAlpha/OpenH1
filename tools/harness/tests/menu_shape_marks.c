/*
MENU_SHAPE_MARKS.C (test)

A control cell's marks' shapes (port/linux/game/menu_shapes.c: a page's
triangle, menu_shape_triangle; a change's revert loop,
menu_shape_revert_path; each one path drawn by menu_shape_path_draw)
as the quadrilaterals they are drawn as: the triangle filled inside its
corners, its rim blended about them; the loop open at its top left, its
head there, filled about as much as a three-quarter ring and its head.
The quadrilaterals are noted, not drawn. test_menu_shape_marks.py takes
the code.
*/

#include "harness.h"

#include <math.h>

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))

typedef unsigned long pixel32;
struct bitmap_data { int unused; };
struct menu_shape_texture { int unused; };

/* (the screen's units as the display's pixels, one to one) */
#define MENU_SHAPE_PIXEL_ORIGIN 0.0f

/* what was drawn: each quadrilateral's corners and their alpha */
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

static struct bitmap_data menu_shape_white_texture;

static struct bitmap_data *menu_shape_white(void)
{
	return &menu_shape_white_texture;
}

static real menu_shape_pixels(void)
{
	return 1.0f;
}

#include "under_test.inc"

static real quad_area(int quad)
{
	real area = 0.0f;
	int index;

	for (index = 0; index < 4; index++)
		area += quads[quad].x[index] * quads[quad].y[(index + 1) % 4] - quads[quad].x[(index + 1) % 4] * quads[quad].y[index];
	return area * 0.5f;
}

/* the area of the quadrilaterals drawn whole (each corner's alpha 255),
each turned as the rectangles' */
static real solid_area(void)
{
	real area = 0.0f;
	int quad;

	for (quad = 0; quad < quad_count; quad++)
	{
		CHECK(quad_area(quad) >= -0.001f, "quadrilateral %d turned against the rectangles", quad);
		if (quads[quad].alpha[0] == 0xFF && quads[quad].alpha[1] == 0xFF && quads[quad].alpha[2] == 0xFF &&
			quads[quad].alpha[3] == 0xFF)
		{
			area += quad_area(quad);
		}
	}
	return area;
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";
	static struct bitmap_data white;

	CASE("triangle")
	{
		/* (its corners turned against the rectangles': turned back) */
		static real const x[3] = { 10.0f, 10.0f, 30.0f }, y[3] = { 10.0f, 30.0f, 20.0f };
		real area;
		int quad, corner;

		quad_count = 0;
		menu_shape_triangle(x[0], y[0], x[1], y[1], x[2], y[2], 0xFFFFFFFFUL);
		area = solid_area();
		CHECK(area > 0.7f * 200.0f && area < 200.0f, "the triangle filled over %g, not inside its 200", area);
		for (quad = 0; quad < quad_count; quad++)
			for (corner = 0; corner < 4; corner++)
			{
				real px = quads[quad].x[corner], py = quads[quad].y[corner];

				CHECK(px >= 9.0f && px <= 31.5f && py >= 9.0f && py <= 31.0f,
					"a point at %g, %g more than a pixel past the triangle", px, py);
			}
		quad_count = 0;
		menu_shape_triangle(x[0], y[0], x[1], y[1], x[2], y[2], 0x00FFFFFFUL);
		CHECK(quad_count == 0, "a triangle of no alpha drawn as %d quadrilaterals", quad_count);
	}
	CASE("revert")
	{
		static struct menu_shape_path outline;
		real const cx = 50.0f, cy = 50.0f, r = 10.0f, w = 3.0f, wing = 1.4f * 3.0f;
		real expected = 0.75f * 2.0f * 3.14159265f * r * w + 0.5f * (2.0f * wing) * (1.5f * wing), area;
		int index, head = 0;

		menu_shape_revert_path(&outline, cx, cy, r, w);
		CHECK(outline.count > 12 && outline.count < MENU_SHAPE_PATH_MAXIMUM, "the loop's path of %d corners",
			outline.count);
		for (index = 0; index < outline.count; index++)
		{
			real dx = outline.x[index] - cx, dy = outline.y[index] - cy;
			real angle = atan2f(dy, dx), distance = sqrtf(dx * dx + dy * dy);

			/* (open from the left round to the top: only the head there) */
			if (angle < -0.35f && angle > -2.8f && dx < 0.0f)
				CHECK(fabsf(dx) <= 1.5f * wing + 0.001f && fabsf(dy - (-r)) <= wing + 0.001f,
					"a corner at %g, %g in the loop's open top left", outline.x[index], outline.y[index]);
			head += fabsf(outline.x[index] - (cx - 1.5f * wing)) < 0.001f && fabsf(outline.y[index] - (cy - r)) < 0.001f;
			CHECK(distance <= r + wing + 0.001f, "a corner at %g, %g past the loop", outline.x[index],
				outline.y[index]);
		}
		CHECK(head == 1, "the loop's head not pointing left at its top");
		quad_count = 0;
		menu_shape_path_draw(&white, NULL, 2.0f, &outline, 0.0f, 0xFFFFFFFFUL, 0);
		area = solid_area();
		CHECK(area > 0.6f * expected && area < expected, "the loop filled over %g, not about %g", area, expected);
	}
	CASE("pin")
	{
		static struct menu_shape_path outline;
		real const cx = 50.0f, cy = 50.0f, r = 6.0f;
		/* (the head's five sixths of a round, and the kite from its middle
		to the point: two right triangles of sides r and r*sqrt(3)) */
		real expected = (5.0f / 6.0f) * 3.14159265f * r * r + r * r * sqrtf(3.0f), area;
		int index, point = 0;

		menu_shape_pin_path(&outline, cx, cy, r);
		CHECK(outline.count > 8 && outline.count < MENU_SHAPE_PATH_MAXIMUM, "the pin's path of %d corners",
			outline.count);
		for (index = 0; index < outline.count; index++)
		{
			real dx = outline.x[index] - cx, dy = outline.y[index] - cy;
			real distance = sqrtf(dx * dx + dy * dy);

			if (fabsf(dx) < 0.001f && fabsf(dy - 2.0f * r) < 0.001f)
				point++;
			else
			{
				CHECK(fabsf(distance - r) < 0.01f, "a corner at %g, %g off the pin's head", outline.x[index],
					outline.y[index]);
				/* (the head's lowest corners where the point's sides touch it:
				half a radius below its middle) */
				CHECK(dy <= 0.5f * r + 0.01f, "a corner at %g, %g below where the point's sides touch the head",
					outline.x[index], outline.y[index]);
			}
		}
		CHECK(point == 1, "the pin without its point, twice its radius straight below");
		quad_count = 0;
		menu_shape_path_draw(&white, NULL, 2.0f, &outline, 0.0f, 0xFFFFFFFFUL, 0);
		area = solid_area();
		CHECK(area > 0.6f * expected && area < expected, "the pin filled over %g, not about %g", area, expected);
	}
	return 0;
}
