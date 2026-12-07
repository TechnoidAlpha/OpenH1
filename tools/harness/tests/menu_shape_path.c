#include "harness.h"

#include <math.h>
#include <string.h>

#include "under_test.inc"

#define NEAR(a, b, within) (fabs((double)(a) - (double)(b)) <= (within))
#define QUARTER MENU_SHAPE_PATH_QUARTER_TURN

static double area_of(float const *x, float const *y, short count)
{
	double area = 0.0;
	short index;

	for (index = 0; index < count; index++)
	{
		short next = (short)((index + 1) % count);

		area += (double)x[index] * y[next] - (double)x[next] * y[index];
	}
	return area / 2.0;
}

static double triangle_area(float const *x, float const *y, short a, short b, short c)
{
	return ((double)(x[b] - x[a]) * (y[c] - y[a]) - (double)(y[b] - y[a]) * (x[c] - x[a])) / 2.0;
}

/* whether two segments cross (not at a shared end) */
static int crossing(float ax, float ay, float bx, float by, float cx, float cy, float dx, float dy)
{
	double d1 = (double)(bx - ax) * (cy - ay) - (double)(by - ay) * (cx - ax);
	double d2 = (double)(bx - ax) * (dy - ay) - (double)(by - ay) * (dx - ax);
	double d3 = (double)(dx - cx) * (ay - cy) - (double)(dy - cy) * (ax - cx);
	double d4 = (double)(dx - cx) * (by - cy) - (double)(dy - cy) * (bx - cx);

	return ((d1 > 1e-6 && d2 < -1e-6) || (d1 < -1e-6 && d2 > 1e-6)) &&
		((d3 > 1e-6 && d4 < -1e-6) || (d3 < -1e-6 && d4 > 1e-6));
}

/* a closed path that crosses itself nowhere */
static void check_simple(struct menu_shape_path const *path)
{
	short i, j, n = path->count;

	for (i = 0; i < n; i++)
	{
		for (j = (short)(i + 2); j < n; j++)
		{
			short i1 = (short)((i + 1) % n), j1 = (short)((j + 1) % n);

			if (j1 == i)
				continue;
			CHECK(!crossing(path->x[i], path->y[i], path->x[i1], path->y[i1], path->x[j], path->y[j], path->x[j1],
				path->y[j1]), "sides %d and %d cross", i, j);
		}
	}
}

/* the path's inside cut into made triangles, each turning the rectangles'
way, together its whole area */
static void check_triangles(float const *x, float const *y, short count, short made)
{
	short corners[3 * MENU_SHAPE_PATH_MAXIMUM];
	short index;
	double sum = 0.0, area = area_of(x, y, count);

	CHECK(menu_shape_path_triangles(x, y, count, corners) == made, "not %d triangles", made);
	for (index = 0; index < made; index++)
	{
		double piece = triangle_area(x, y, corners[index * 3], corners[index * 3 + 1], corners[index * 3 + 2]);

		CHECK(piece >= -0.01, "triangle %d turned the wrong way (%f)", index, piece);
		sum += piece;
	}
	CHECK(NEAR(sum, area, fabs(area) * 0.0005), "triangles %f, the path %f", sum, area);
}

/* whether a point is in a triangle of corners turning the rectangles' way */
static int in_triangle(float px, float py, float const *x, float const *y)
{
	short index;

	for (index = 0; index < 3; index++)
	{
		short next = (short)((index + 1) % 3);

		if ((double)(x[next] - x[index]) * (py - y[index]) - (double)(y[next] - y[index]) * (px - x[index]) < -1e-4)
			return 0;
	}
	return 1;
}

static void rectangle(struct menu_shape_path *path, float x0, float y0, float x1, float y1)
{
	path->count = 0;
	menu_shape_path_point(path, x0, y0);
	menu_shape_path_point(path, x1, y0);
	menu_shape_path_point(path, x1, y1);
	menu_shape_path_point(path, x0, y1);
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";
	static struct menu_shape_path path;

	CASE("rounded")
	{
		/* (a 100 by 40 box, its corners rounded by 8: four quarter turns) */
		float r = 8.0f;
		double expected = 100.0 * 40.0 - (4.0 - 3.14159265) * r * r;

		path.count = 0;
		menu_shape_path_arc(&path, r, r, r, 2.0f * QUARTER, 3.0f * QUARTER);
		menu_shape_path_arc(&path, 100.0f - r, r, r, 3.0f * QUARTER, 4.0f * QUARTER);
		menu_shape_path_arc(&path, 100.0f - r, 40.0f - r, r, 0.0f, QUARTER);
		menu_shape_path_arc(&path, r, 40.0f - r, r, QUARTER, 2.0f * QUARTER);
		CHECK(menu_shape_path_close(&path), "not closed");
		CHECK(path.count > 8, "%d corners", path.count);
		CHECK(menu_shape_path_turn(path.x, path.y, path.count) > 0.0f, "not turned as the rectangles'");
		CHECK(NEAR(area_of(path.x, path.y, path.count), expected, expected * 0.005), "area %f, not %f",
			area_of(path.x, path.y, path.count), expected);
		check_simple(&path);
		return 0;
	}
	CASE("turn")
	{
		float x[4] = { 0.0f, 0.0f, 10.0f, 10.0f }, y[4] = { 0.0f, 10.0f, 10.0f, 0.0f };
		float lx[4] = { 0.0f, 5.0f, 10.0f, 15.0f }, ly[4] = { 0.0f, 5.0f, 10.0f, 15.0f };
		short index;

		rectangle(&path, 0.0f, 0.0f, 10.0f, 10.0f);
		CHECK(NEAR(menu_shape_path_turn(path.x, path.y, path.count), 200.0, 0.001), "a rectangle's turn %f",
			menu_shape_path_turn(path.x, path.y, path.count));
		CHECK(NEAR(menu_shape_path_turn(x, y, 4), -200.0, 0.001), "the other way's turn %f",
			menu_shape_path_turn(x, y, 4));
		CHECK(menu_shape_path_turn(lx, ly, 4) == 0.0f, "a line's turn %f", menu_shape_path_turn(lx, ly, 4));
		/* (the other way round, closed: turned, the same corners) */
		path.count = 0;
		for (index = 0; index < 4; index++)
			menu_shape_path_point(&path, x[index], y[index]);
		menu_shape_path_point(&path, x[0], y[0]);
		CHECK(menu_shape_path_close(&path) && path.count == 4, "%d corners", path.count);
		CHECK(menu_shape_path_turn(path.x, path.y, path.count) > 0.0f, "not turned");
		for (index = 0; index < 4; index++)
		{
			short other, found = 0;

			for (other = 0; other < 4; other++)
				found |= path.x[other] == x[index] && path.y[other] == y[index];
			CHECK(found, "corner (%f, %f) lost", x[index], y[index]);
		}
		return 0;
	}
	CASE("refused")
	{
		path.count = 0;
		menu_shape_path_point(&path, 0.0f, 0.0f);
		menu_shape_path_point(&path, 10.0f, 0.0f);
		CHECK(!menu_shape_path_close(&path), "two corners closed");
		path.count = 0;
		menu_shape_path_point(&path, 0.0f, 0.0f);
		menu_shape_path_point(&path, 5.0f, 5.0f);
		menu_shape_path_point(&path, 10.0f, 10.0f);
		CHECK(!menu_shape_path_close(&path), "three corners on a line closed");
		path.count = 0;
		menu_shape_path_point(&path, 0.0f, 0.0f);
		menu_shape_path_point(&path, 10.0f, 0.0f);
		menu_shape_path_point(&path, 0.0f, 0.0f);
		CHECK(!menu_shape_path_close(&path), "two corners and the first again closed");
		/* (the same corner twice in a row kept once) */
		path.count = 0;
		menu_shape_path_point(&path, 3.0f, 4.0f);
		menu_shape_path_point(&path, 3.0f, 4.0f);
		CHECK(path.count == 1, "%d corners of one", path.count);
		return 0;
	}
	CASE("triangle")
	{
		float out_x[3], out_y[3], in_x[3], in_y[3];
		short index;

		/* (given the other way round) */
		path.count = 0;
		menu_shape_path_point(&path, 0.0f, 0.0f);
		menu_shape_path_point(&path, 0.0f, 30.0f);
		menu_shape_path_point(&path, 40.0f, 0.0f);
		CHECK(menu_shape_path_close(&path) && path.count == 3, "not closed");
		CHECK(menu_shape_path_turn(path.x, path.y, 3) > 0.0f, "not turned");
		check_triangles(path.x, path.y, 3, 1);
		menu_shape_path_offset(&path, -0.5f, out_x, out_y);
		menu_shape_path_offset(&path, 0.5f, in_x, in_y);
		CHECK(area_of(out_x, out_y, 3) > area_of(path.x, path.y, 3) && area_of(in_x, in_y, 3) < area_of(path.x,
			path.y, 3), "offsets' areas %f, %f", area_of(out_x, out_y, 3), area_of(in_x, in_y, 3));
		for (index = 0; index < 3; index++)
		{
			CHECK(in_triangle(path.x[index], path.y[index], out_x, out_y), "corner %d outside out by a half", index);
			CHECK(in_triangle(in_x[index], in_y[index], path.x, path.y), "in by a half: corner %d outside", index);
		}
		return 0;
	}
	CASE("concave")
	{
		/* (a convex quadrilateral: a fan of two; an L of six corners from
		the end of its notch, which a fan would cross: four, none across it) */
		float qx[4] = { 0.0f, 20.0f, 25.0f, 2.0f }, qy[4] = { 0.0f, 2.0f, 15.0f, 12.0f };
		float lx[6] = { 30.0f, 10.0f, 10.0f, 0.0f, 0.0f, 30.0f }, ly[6] = { 10.0f, 10.0f, 30.0f, 30.0f, 0.0f, 0.0f };

		check_triangles(qx, qy, 4, 2);
		check_triangles(lx, ly, 6, 4);
		return 0;
	}
	CASE("offset")
	{
		float x[4], y[4];
		short index;

		rectangle(&path, 0.0f, 0.0f, 100.0f, 40.0f);
		CHECK(menu_shape_path_close(&path), "not closed");
		menu_shape_path_offset(&path, 3.0f, x, y);
		CHECK(NEAR(x[0], 3.0f, 0.001) && NEAR(y[0], 3.0f, 0.001) && NEAR(x[2], 97.0f, 0.001) && NEAR(y[2], 37.0f, 0.001),
			"in by 3: (%f, %f) (%f, %f)", x[0], y[0], x[2], y[2]);
		menu_shape_path_offset(&path, -3.0f, x, y);
		CHECK(NEAR(x[0], -3.0f, 0.001) && NEAR(y[0], -3.0f, 0.001) && NEAR(x[2], 103.0f, 0.001) &&
			NEAR(y[2], 43.0f, 0.001), "out by 3: (%f, %f) (%f, %f)", x[0], y[0], x[2], y[2]);
		/* (a spike's point out by 1 reaches no further than the mitre) */
		path.count = 0;
		menu_shape_path_point(&path, 0.0f, 0.0f);
		menu_shape_path_point(&path, 100.0f, 1.0f);
		menu_shape_path_point(&path, 0.0f, 2.0f);
		CHECK(menu_shape_path_close(&path), "the spike not closed");
		menu_shape_path_offset(&path, -1.0f, x, y);
		for (index = 0; index < 3; index++)
		{
			double moved = hypot((double)x[index] - path.x[index], (double)y[index] - path.y[index]);

			CHECK(moved <= MENU_SHAPE_PATH_MITRE + 0.001, "corner %d moved %f, past the mitre", index, moved);
		}
		CHECK(x[1] > path.x[1], "the spike's point not moved out");
		return 0;
	}
	fprintf(stderr, "no such case: %s\n", case_name);
	return 2;
}
