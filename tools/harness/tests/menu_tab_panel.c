#include "harness.h"

#include <math.h>
#include <string.h>

/* (menu_screen_tall.inc's widgets: their place in the tree alone) */
struct widget_instance
{
	struct widget_instance *parent, *child, *next;
};

#include "under_test.inc"

#define NEAR(a, b, within) (fabs((double)(a) - (double)(b)) <= (within))

/* the Settings' place at 1920x1080 (2.25 pixels a unit): a row's plate
left of the help panel, the panel taller */
#define TAB_X0 72.0f
#define TAB_Y0 553.0f
#define TAB_Y1 578.0f
#define PANEL_X0 1386.0f
#define PANEL_Y0 187.0f
#define PANEL_X1 1840.0f
#define PANEL_Y1 1100.0f
#define TAB_RADIUS 12.0f
#define PANEL_RADIUS 20.0f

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

/* whether the path has a corner at x, y */
static int has_corner(struct menu_shape_path const *path, float x, float y)
{
	short index;

	for (index = 0; index < path->count; index++)
	{
		if (NEAR(path->x[index], x, 0.01) && NEAR(path->y[index], y, 0.01))
			return 1;
	}
	return 0;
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

/* one closed path that crosses itself nowhere, turning as the rectangles'
(a positive area, the y axis down) */
static void check_simple(struct menu_shape_path const *path)
{
	short i, j, n = path->count;

	CHECK(n >= 8, "%d corners", n);
	CHECK(area_of(path->x, path->y, n) > 0.0, "area %f", area_of(path->x, path->y, n));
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

/* the path's inside cut into triangles: each turning the same way, together
its whole area */
static void check_triangles(struct menu_shape_path const *path)
{
	short corners[3 * MENU_SHAPE_PATH_MAXIMUM];
	short made = menu_shape_path_triangles(path->x, path->y, path->count, corners), index;
	double sum = 0.0, area = area_of(path->x, path->y, path->count);

	CHECK(made > 0 && made <= path->count - 2, "%d triangles of %d corners", made, path->count);
	for (index = 0; index < made; index++)
	{
		double piece = triangle_area(path->x, path->y, corners[index * 3], corners[index * 3 + 1],
			corners[index * 3 + 2]);

		CHECK(piece >= -0.01, "triangle %d turned the wrong way (%f)", index, piece);
		sum += piece;
	}
	CHECK(NEAR(sum, area, area * 0.0005), "triangles %f, the path %f", sum, area);
}

/* every corner of the path within the tab's and the panel's boxes, and
nothing of it in the space above or below the tab between it and the panel */
static void check_bounds(struct menu_shape_path const *path, float tab_y0, float tab_y1)
{
	short index;

	for (index = 0; index < path->count; index++)
	{
		float x = path->x[index], y = path->y[index];

		CHECK(x >= TAB_X0 - 0.01f && x <= PANEL_X1 + 0.01f && y >= PANEL_Y0 - 0.01f && y <= PANEL_Y1 + 0.01f,
			"corner %d (%f, %f) outside", index, x, y);
		CHECK(x >= PANEL_X0 - 0.01f || (y >= tab_y0 - 0.01f && y <= tab_y1 + 0.01f),
			"corner %d (%f, %f) left of the panel, off the tab", index, x, y);
	}
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";
	static struct menu_shape_path path;

	if (!strcmp(case_name, "grow"))
	{
		/* (a focused plate on a row of 24 units: 2 out on every side, 28
		tall, as Custom Edition's; one of no ring its row's) */
		real x0 = 10.0f, y0 = 20.0f, x1 = 110.0f, y1 = 44.0f;

		tall_plate_grow(2.0f, &x0, &y0, &x1, &y1);
		CHECK(NEAR(x0, 8.0f, 1e-4) && NEAR(x1, 112.0f, 1e-4), "the plate at x %f to %f, not 8 to 112", x0, x1);
		CHECK(NEAR(y0, 18.0f, 1e-4) && NEAR(y1 - y0, 28.0f, 1e-4), "the plate %f tall from %f, not 28 from 18 (P3)",
			y1 - y0, y0);
		x0 = 10.0f, y0 = 20.0f, x1 = 110.0f, y1 = 44.0f;
		tall_plate_grow(0.0f, &x0, &y0, &x1, &y1);
		CHECK(x0 == 10.0f && y0 == 20.0f && x1 == 110.0f && y1 == 44.0f, "a plate of no ring grown");
		return 0;
	}

	if (!strcmp(case_name, "closed"))
	{
		/* (along the panel's side: square joins where the tab's top and foot
		meet its edge; its own corners round) */
		CHECK(menu_shape_path_tab_panel(&path, TAB_X0, TAB_Y0, TAB_Y1, PANEL_X0, PANEL_Y0, PANEL_X1, PANEL_Y1,
			TAB_RADIUS, PANEL_RADIUS, 0.0f), "not joined");
		check_simple(&path);
		check_bounds(&path, TAB_Y0, TAB_Y1);
		CHECK(has_corner(&path, PANEL_X0, TAB_Y0), "no square join at the tab's top");
		CHECK(has_corner(&path, PANEL_X0, TAB_Y1), "no square join at the tab's foot");
		CHECK(has_corner(&path, TAB_X0, TAB_Y0 + TAB_RADIUS) && has_corner(&path, TAB_X0 + TAB_RADIUS, TAB_Y0),
			"the tab's top corner not rounded by its radius");
		CHECK(has_corner(&path, TAB_X0, TAB_Y1 - TAB_RADIUS) && has_corner(&path, TAB_X0 + TAB_RADIUS, TAB_Y1),
			"the tab's foot corner not rounded by its radius");
		CHECK(has_corner(&path, PANEL_X1, PANEL_Y0 + PANEL_RADIUS) && has_corner(&path, PANEL_X1 - PANEL_RADIUS, PANEL_Y0),
			"the panel's corner not rounded by its radius");
		CHECK(has_corner(&path, PANEL_X0, PANEL_Y1 - PANEL_RADIUS) && has_corner(&path, PANEL_X0 + PANEL_RADIUS, PANEL_Y1),
			"the panel's foot corner not rounded by its radius");
		return 0;
	}
	if (!strcmp(case_name, "corner-meet"))
	{
		/* (the tab's top within the panel's top corner's sweep: it meets the
		curve there, the panel's edge not reached) */
		float top = PANEL_Y0 + 6.0f, dy = top - (PANEL_Y0 + PANEL_RADIUS);
		float meet = PANEL_X0 + PANEL_RADIUS - sqrtf(PANEL_RADIUS * PANEL_RADIUS - dy * dy);

		CHECK(menu_shape_path_tab_panel(&path, TAB_X0, top, top + 25.0f, PANEL_X0, PANEL_Y0, PANEL_X1, PANEL_Y1,
			TAB_RADIUS, PANEL_RADIUS, 0.0f), "not joined");
		check_simple(&path);
		check_bounds(&path, top, top + 25.0f);
		CHECK(has_corner(&path, meet, top), "the tab's top does not meet the corner's curve at %f", meet);
		check_triangles(&path);
		return 0;
	}
	if (!strcmp(case_name, "triangles"))
	{
		CHECK(menu_shape_path_tab_panel(&path, TAB_X0, TAB_Y0, TAB_Y1, PANEL_X0, PANEL_Y0, PANEL_X1, PANEL_Y1,
			TAB_RADIUS, PANEL_RADIUS, 0.0f), "not joined");
		check_triangles(&path);
		return 0;
	}
	if (!strcmp(case_name, "refused"))
	{
		CHECK(!menu_shape_path_tab_panel(&path, TAB_X0, PANEL_Y0 - 1.0f, TAB_Y1, PANEL_X0, PANEL_Y0, PANEL_X1,
			PANEL_Y1, TAB_RADIUS, PANEL_RADIUS, 0.0f) && !path.count, "a tab above the panel joined");
		CHECK(!menu_shape_path_tab_panel(&path, TAB_X0, TAB_Y0, PANEL_Y1 + 1.0f, PANEL_X0, PANEL_Y0, PANEL_X1,
			PANEL_Y1, TAB_RADIUS, PANEL_RADIUS, 0.0f) && !path.count, "a tab below the panel joined");
		CHECK(!menu_shape_path_tab_panel(&path, PANEL_X0 - 5.0f, TAB_Y0, TAB_Y1, PANEL_X0, PANEL_Y0, PANEL_X1,
			PANEL_Y1, TAB_RADIUS, PANEL_RADIUS, 0.0f) && !path.count, "a tab reaching the panel joined");
		CHECK(!menu_shape_path_tab_panel(&path, TAB_X0, TAB_Y0, TAB_Y0 + 2.0f * TAB_RADIUS - 1.0f, PANEL_X0, PANEL_Y0,
			PANEL_X1, PANEL_Y1, TAB_RADIUS, PANEL_RADIUS, 0.0f) && !path.count, "a tab too short for its corners joined");
		return 0;
	}
	if (!strcmp(case_name, "ready"))
	{
		CHECK(tall_join_ready(MENU_SCREEN_JOIN_PANEL, TRUE, TRUE, FALSE, 1), "not joined");
		CHECK(!tall_join_ready(MENU_SCREEN_JOIN_NONE, TRUE, TRUE, FALSE, 1), "joined unasked");
		CHECK(!tall_join_ready(MENU_SCREEN_JOIN_PANEL, FALSE, TRUE, FALSE, 1), "joined without plates");
		CHECK(!tall_join_ready(MENU_SCREEN_JOIN_PANEL, TRUE, FALSE, FALSE, 1), "joined with no panel of plates");
		CHECK(!tall_join_ready(MENU_SCREEN_JOIN_PANEL, TRUE, TRUE, TRUE, 1), "joined on a touchscreen");
		CHECK(!tall_join_ready(MENU_SCREEN_JOIN_PANEL, TRUE, TRUE, FALSE, 2), "joined with lanes");
		return 0;
	}
	if (!strcmp(case_name, "order"))
	{
		/* (screen: table (body: row a, row b), panel (line); and a widget of
		no screen) */
		static struct widget_instance screen, table, body, a, b, panel, line, alone;

		table.parent = panel.parent = &screen;
		screen.child = &table;
		table.next = &panel;
		body.parent = &table;
		table.child = &body;
		a.parent = b.parent = &body;
		body.child = &a;
		a.next = &b;
		line.parent = &panel;
		panel.child = &line;
		CHECK(tall_drawn_before(&b, &panel), "a row of a table before the panel after it");
		CHECK(!tall_drawn_before(&panel, &b), "the panel before a row of the table before it");
		CHECK(tall_drawn_before(&a, &b) && !tall_drawn_before(&b, &a), "rows in turn");
		CHECK(tall_drawn_before(&table, &a) && !tall_drawn_before(&a, &table), "a widget before its children");
		CHECK(tall_drawn_before(&a, &line), "a row before the panel's line");
		CHECK(!tall_drawn_before(&a, &a), "a widget before itself");
		CHECK(!tall_drawn_before(&a, &alone) && !tall_drawn_before(&alone, &a), "a widget of no screen in turn");
		return 0;
	}
	CASE("row")
	{
		CHECK(!strcmp(tall_row_widget(FALSE, FALSE, TRUE, FALSE), "plate_row"), "a table of plates' row has a picture");
		CHECK(!strcmp(tall_row_widget(FALSE, FALSE, FALSE, FALSE), "row"), "a plain table's row lost its picture");
		CHECK(!strcmp(tall_row_widget(TRUE, FALSE, TRUE, FALSE), "lane_row"), "a lane's row not a lane's");
		CHECK(!strcmp(tall_row_widget(FALSE, TRUE, TRUE, FALSE), "touch_row"), "a touchscreen's row not a touchscreen's");
		return 0;
	}
	fprintf(stderr, "no such case: %s\n", case_name);
	return 2;
}
