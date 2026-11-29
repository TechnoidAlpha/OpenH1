#include "harness.h"

#include <math.h>
#include <string.h>

#include "under_test.inc"

#define CLOSE(a, b) (fabs((double)((a) - (b))) < 0.01)

/* a box's quadrilateral, its corners turning as menu_shapes.c's */
static void box(float x0, float y0, float x1, float y1, float *x, float *y, unsigned long *color, unsigned long fill)
{
	x[0] = x0; y[0] = y0;
	x[1] = x1; y[1] = y0;
	x[2] = x1; y[2] = y1;
	x[3] = x0; y[3] = y1;
	color[0] = color[1] = color[2] = color[3] = fill;
}

static float least_y(float const *y, short count)
{
	float least = y[0];
	short index;

	for (index = 1; index < count; index++)
		least = y[index] < least ? y[index] : least;
	return least;
}

static float most_y(float const *y, short count)
{
	float most = y[0];
	short index;

	for (index = 1; index < count; index++)
		most = y[index] > most ? y[index] : most;
	return most;
}

/* the turn of a polygon's corners (+ or -: one way, the same as the box's) */
static float turn(float const *x, float const *y, short count)
{
	float area = 0.0f;
	short index;

	for (index = 0; index < count; index++)
	{
		short next = (short)((index + 1) % count);

		area += x[index] * y[next] - x[next] * y[index];
	}
	return area;
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";
	float x[4], y[4], px[3][MENU_SHAPE_BAND_CORNERS], py[3][MENU_SHAPE_BAND_CORNERS];
	unsigned long color[4], pc[3][MENU_SHAPE_BAND_CORNERS];
	short made[3], pieces, piece, index;
	struct menu_shape_band band;

	CASE("inside")
	{
		/* (a box wholly in the band, no fades: itself, one piece) */
		band.low = 0.0f; band.high = 100.0f; band.fade_low = 0.0f; band.fade_high = 0.0f;
		box(10.0f, 20.0f, 50.0f, 40.0f, x, y, color, 0xFF112233UL);
		pieces = menu_shape_band_split(&band, x, y, color, 4, px, py, pc, made);
		CHECK(pieces == 1 && made[0] == 4, "pieces %d, corners %d", pieces, made[0]);
		for (index = 0; index < 4; index++)
			CHECK(CLOSE(px[0][index], x[index]) && CLOSE(py[0][index], y[index]) && pc[0][index] == color[index],
				"corner %d moved", index);
	}
	CASE("cut")
	{
		/* (a box across both ends: cut to the band, nothing past it) */
		band.low = 30.0f; band.high = 60.0f; band.fade_low = 0.0f; band.fade_high = 0.0f;
		box(0.0f, 10.0f, 20.0f, 90.0f, x, y, color, 0xFFFFFFFFUL);
		pieces = menu_shape_band_split(&band, x, y, color, 4, px, py, pc, made);
		CHECK(pieces == 1, "pieces %d", pieces);
		CHECK(CLOSE(least_y(py[0], made[0]), 30.0f) && CLOSE(most_y(py[0], made[0]), 60.0f), "not cut to the band: %g-%g",
			least_y(py[0], made[0]), most_y(py[0], made[0]));
	}
	CASE("outside")
	{
		/* (a box wholly past the band: nothing) */
		band.low = 30.0f; band.high = 60.0f; band.fade_low = 8.0f; band.fade_high = 8.0f;
		box(0.0f, 61.0f, 20.0f, 90.0f, x, y, color, 0xFFFFFFFFUL);
		CHECK(menu_shape_band_split(&band, x, y, color, 4, px, py, pc, made) == 0, "drawn past the band");
		box(0.0f, 0.0f, 20.0f, 29.0f, x, y, color, 0xFFFFFFFFUL);
		CHECK(menu_shape_band_split(&band, x, y, color, 4, px, py, pc, made) == 0, "drawn before the band");
	}
	CASE("fade")
	{
		/* (faded in from nothing at the low end over fade_low, solid past it,
		its colour's other bytes kept) */
		band.low = 100.0f; band.high = 200.0f; band.fade_low = 8.0f; band.fade_high = 0.0f;
		box(0.0f, 90.0f, 40.0f, 150.0f, x, y, color, 0xFF336699UL);
		pieces = menu_shape_band_split(&band, x, y, color, 4, px, py, pc, made);
		CHECK(pieces == 2, "pieces %d", pieces);
		for (index = 0; index < made[0]; index++)
		{
			unsigned long alpha = pc[0][index] >> 24;

			CHECK((pc[0][index] & 0x00FFFFFFUL) == 0x336699UL, "colour changed: %08lx", pc[0][index]);
			if (CLOSE(py[0][index], 100.0f))
				CHECK(alpha == 0, "low edge alpha %lu", alpha);
			else
				CHECK(CLOSE(py[0][index], 108.0f) && alpha == 0xFF, "fade's end at %g alpha %lu", py[0][index], alpha);
		}
		for (index = 0; index < made[1]; index++)
			CHECK(pc[1][index] == 0xFF336699UL && py[1][index] >= 108.0f - 0.01f, "middle faded or misplaced");
	}
	CASE("fade-high")
	{
		band.low = 0.0f; band.high = 50.0f; band.fade_low = 0.0f; band.fade_high = 10.0f;
		box(0.0f, 20.0f, 40.0f, 70.0f, x, y, color, 0x80FFFFFFUL);
		pieces = menu_shape_band_split(&band, x, y, color, 4, px, py, pc, made);
		CHECK(pieces == 2, "pieces %d", pieces);
		for (index = 0; index < made[1]; index++)
		{
			unsigned long alpha = pc[1][index] >> 24;

			CHECK(CLOSE(py[1][index], 50.0f) ? alpha == 0 : CLOSE(py[1][index], 40.0f) && alpha == 0x80,
				"high fade at %g alpha %lu", py[1][index], alpha);
		}
	}
	CASE("turn")
	{
		/* (each piece turning as the box does, which the renderer culls by) */
		band.low = 15.0f; band.high = 45.0f; band.fade_low = 5.0f; band.fade_high = 5.0f;
		box(0.0f, 0.0f, 30.0f, 60.0f, x, y, color, 0xFFFFFFFFUL);
		pieces = menu_shape_band_split(&band, x, y, color, 4, px, py, pc, made);
		CHECK(pieces == 3, "pieces %d", pieces);
		for (piece = 0; piece < pieces; piece++)
			CHECK(turn(px[piece], py[piece], made[piece]) * turn(x, y, 4) > 0.0f, "piece %d turned", piece);
	}
	CASE("short")
	{
		/* (fades longer than the band: shared out, each piece in the band) */
		band.low = 0.0f; band.high = 10.0f; band.fade_low = 8.0f; band.fade_high = 8.0f;
		box(0.0f, -5.0f, 30.0f, 20.0f, x, y, color, 0xFFFFFFFFUL);
		pieces = menu_shape_band_split(&band, x, y, color, 4, px, py, pc, made);
		CHECK(pieces == 2, "pieces %d", pieces);
		for (piece = 0; piece < pieces; piece++)
			CHECK(least_y(py[piece], made[piece]) >= -0.01f && most_y(py[piece], made[piece]) <= 10.01f,
				"piece %d past the band", piece);
		CHECK(pieces < 2 || most_y(py[0], made[0]) <= least_y(py[1], made[1]) + 0.01f, "the pieces overlap");
	}
	CASE("slant")
	{
		/* (a slanted shape's cut corners on its sides: x where each side crosses the band's end) */
		short index, found = 0;

		band.low = 15.0f; band.high = 100.0f; band.fade_low = 0.0f; band.fade_high = 0.0f;
		x[0] = 0.0f; y[0] = 0.0f; x[1] = 30.0f; y[1] = 0.0f; x[2] = 40.0f; y[2] = 60.0f; x[3] = 10.0f; y[3] = 60.0f;
		for (index = 0; index < 4; index++)
			color[index] = 0xFFFFFFFFUL;
		pieces = menu_shape_band_split(&band, x, y, color, 4, px, py, pc, made);
		CHECK(pieces == 1, "pieces %d", pieces);
		for (index = 0; index < made[0]; index++)
			if (py[0][index] < 15.01f)
			{
				CHECK((px[0][index] > 2.49f && px[0][index] < 2.51f) || (px[0][index] > 32.49f && px[0][index] < 32.51f),
					"cut corner at x %g", (double)px[0][index]);
				found++;
			}
		CHECK(found == 2, "cut corners %d", found);
	}
	return 0;
}
