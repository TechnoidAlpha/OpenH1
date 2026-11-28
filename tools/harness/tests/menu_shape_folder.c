/*
MENU_SHAPE_FOLDER.C (test)

A folder tab's shape (port/linux/game/menu_shapes.c's
menu_shape_folder_drawn, <tabs style="folder">) as the quadrilaterals it is
drawn as: inside its tab and its line, open at its foot between its sides,
its sides meeting the line in square corners, its top corners round, no
piece of its edge over another. The quadrilaterals are noted, not drawn.
test_menu_shape_folder.py takes the code.
*/

#include "harness.h"

#include <math.h>

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MENU_SHAPE_PIXEL_ORIGIN 0.5f

typedef unsigned long pixel32;
struct bitmap_data { int unused; };

static real pixels_per_unit = 2.25f;
static real menu_shape_pixels(void) { return pixels_per_unit; }

/* what was drawn: each quadrilateral's corners, their texture's
coordinates (white's: 0), their colours' alpha */
#define MAXIMUM_QUADS 4096
static struct
{
	real x[4], y[4], u[4], v[4];
	unsigned alpha[4];
	int textured;
} quads[MAXIMUM_QUADS];
static int quad_count;

struct menu_shape_texture;
static void menu_shape_quad(struct bitmap_data *white, struct menu_shape_texture const *texture, real pixels,
	real const x[4], real const y[4], pixel32 const color[4]);

#include "under_test.inc"

static void menu_shape_quad(struct bitmap_data *white, struct menu_shape_texture const *texture, real pixels,
	real const x[4], real const y[4], pixel32 const color[4])
{
	int index;

	(void)white;
	(void)pixels;
	CHECK(quad_count < MAXIMUM_QUADS, "too many quadrilaterals");
	for (index = 0; index < 4; index++)
	{
		quads[quad_count].x[index] = x[index];
		quads[quad_count].y[index] = y[index];
		quads[quad_count].u[index] = !texture ? 0.0f :
			texture->u0 + (x[index] - texture->x0) * (texture->u1 - texture->u0) / (texture->x1 - texture->x0);
		quads[quad_count].v[index] = !texture ? 0.0f :
			texture->v0 + (y[index] - texture->y0) * (texture->v1 - texture->v0) / (texture->y1 - texture->y0);
		quads[quad_count].alpha[index] = (unsigned)(color[index] >> 24);
	}
	quads[quad_count].textured = texture != NULL;
	quad_count++;
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";
	static struct bitmap_data white;

	CASE("folder")
	{
		/* a folder: one shape, inside its tab and its line; nothing at its
		foot between its sides (the line open there), its sides down to the
		foot in square corners, its top corners round; no piece of its edge
		over another */
		static real const x0 = 40.0f, y0 = 20.0f, x1 = 120.0f, y1 = 60.0f, left = 10.0f, right = 200.0f;
		static real const radius = 9.0f, edge = 2.0f;
		int quad, other, corner, joins = 0, top_corner = 0;

		quad_count = 0;
		menu_shape_folder_drawn(&white, 2.25f, x0, y0, x1, y1, left, right, radius, edge, 0, 0xFF2896FFUL);
		CHECK(quad_count > 5, "the folder drawn as %d quadrilaterals", quad_count);
		for (quad = 0; quad < quad_count; quad++)
		{
			real qx0 = quads[quad].x[0], qx1 = quads[quad].x[0], qy0 = quads[quad].y[0], qy1 = quads[quad].y[0];

			for (corner = 0; corner < 4; corner++)
			{
				real x = quads[quad].x[corner], y = quads[quad].y[corner];

				CHECK((x >= x0 - 0.001f && x <= x1 + 0.001f && y >= y0 - 0.001f && y <= y1 + 0.001f) ||
					(x >= left - 0.001f && x <= right + 0.001f && y >= y1 - edge - 0.001f && y <= y1 + 0.001f),
					"a point at %g, %g past the folder and its line", x, y);
				qx0 = MIN(qx0, x);
				qx1 = MAX(qx1, x);
				qy0 = MIN(qy0, y);
				qy1 = MAX(qy1, y);
			}
			/* (the open foot: nothing between the sides at the line) */
			CHECK(!(qx1 > x0 + edge + 0.001f && qx0 < x1 - edge - 0.001f && qy1 > y1 - edge + 0.001f),
				"a piece from %g to %g at the folder's open foot", qx0, qx1);
			/* (the square joins: a side reaching the foot at the tab's corner) */
			joins += qy1 >= y1 - 0.001f && ((qx0 <= x0 + 0.5f && qx1 >= x0 + 0.5f && qy0 <= y1 - 0.5f) ||
				(qx0 <= x1 - 0.5f && qx1 >= x1 - 0.5f && qy0 <= y1 - 0.5f));
			top_corner += qx0 <= x0 + 0.25f && qy0 <= y0 + 0.25f && qx1 > x0 + 0.25f && qy1 > y0 + 0.25f &&
				quads[quad].x[0] == quads[quad].x[3] && quads[quad].y[0] == quads[quad].y[1];
		}
		CHECK(joins >= 2, "the folder's sides do not meet its line in square corners (%d)", joins);
		CHECK(!top_corner, "the folder's top corner square");
		CHECK(quads[0].x[0] <= left + 0.001f || quads[quad_count - 1].x[1] >= right - 0.001f,
			"the line not from left to right");
		/* (no axis-aligned piece of the edge over another) */
		for (quad = 0; quad < quad_count; quad++)
			for (other = quad + 1; other < quad_count; other++)
			{
				int a_box = quads[quad].x[0] == quads[quad].x[3] && quads[quad].y[0] == quads[quad].y[1];
				int b_box = quads[other].x[0] == quads[other].x[3] && quads[other].y[0] == quads[other].y[1];

				if (!a_box || !b_box)
					continue;
				CHECK(MIN(MAX(quads[quad].x[1], quads[quad].x[0]), MAX(quads[other].x[1], quads[other].x[0])) -
					MAX(MIN(quads[quad].x[1], quads[quad].x[0]), MIN(quads[other].x[1], quads[other].x[0])) <= 0.001f ||
					MIN(MAX(quads[quad].y[2], quads[quad].y[0]), MAX(quads[other].y[2], quads[other].y[0])) -
					MAX(MIN(quads[quad].y[2], quads[quad].y[0]), MIN(quads[other].y[2], quads[other].y[0])) <= 0.001f,
					"pieces %d and %d of the edge over each other", quad, other);
			}
	}
	return 0;
}
