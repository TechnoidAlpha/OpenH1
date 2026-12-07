/*
MENU_SHAPE_PATH.C

A shape's outline as one closed path in the display's pixels
(menu_shape_path.h), for menu_shapes.c's shapes drawn as one path: among
them a table of join="panel"'s focused plate's tab and the panel it runs
into (menu_shapes.c's menu_shape_tab_panel).
*/

#include "menu_shape_path.h"

#include <math.h>

void menu_shape_path_point(struct menu_shape_path *path, float x, float y)
{
	short last = (short)(path->count - 1);

	if (path->count && fabsf(x - path->x[last]) < 0.001f && fabsf(y - path->y[last]) < 0.001f)
		return;
	if (path->count >= MENU_SHAPE_PATH_MAXIMUM)
		return;
	path->x[path->count] = x;
	path->y[path->count++] = y;
}

void menu_shape_path_arc(struct menu_shape_path *path, float cx, float cy, float radius, float a0, float a1)
{
	float sweep = fabsf(a1 - a0);
	long steps;
	short step;

	if (radius <= 0.0f || sweep <= 0.0f)
	{
		menu_shape_path_point(path, cx + radius * cosf(a0), cy + radius * sinf(a0));
		return;
	}
	steps = (long)ceilf(sweep / (2.0f * acosf(1.0f - 0.1f / radius > 0.0f ? 1.0f - 0.1f / radius : 0.0f)));
	steps = steps < 1 ? 1 : steps > 32 ? 32 : steps;
	for (step = 0; step <= steps; step++)
	{
		float angle = a0 + (a1 - a0) * (float)step / (float)steps;

		menu_shape_path_point(path, cx + radius * cosf(angle), cy + radius * sinf(angle));
	}
}

float menu_shape_path_turn(float const *x, float const *y, short count)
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

int menu_shape_path_close(struct menu_shape_path *path)
{
	float area;
	short index;

	while (path->count > 1 && fabsf(path->x[path->count - 1] - path->x[0]) < 0.001f &&
		fabsf(path->y[path->count - 1] - path->y[0]) < 0.001f)
	{
		path->count--;
	}
	if (path->count < 3)
		return 0;
	area = menu_shape_path_turn(path->x, path->y, path->count);
	if (fabsf(area) < 0.001f)
		return 0;
	if (area < 0.0f)
	{
		for (index = 0; index < path->count / 2; index++)
		{
			short other = (short)(path->count - 1 - index);
			float x = path->x[index], y = path->y[index];

			path->x[index] = path->x[other];
			path->y[index] = path->y[other];
			path->x[other] = x;
			path->y[other] = y;
		}
	}
	return 1;
}

void menu_shape_path_offset(struct menu_shape_path const *path, float distance, float *x, float *y)
{
	short count = path->count, index;

	for (index = 0; index < count; index++)
	{
		short previous = (short)((index + count - 1) % count), next = (short)((index + 1) % count);
		float ax = path->x[index] - path->x[previous], ay = path->y[index] - path->y[previous];
		float bx = path->x[next] - path->x[index], by = path->y[next] - path->y[index];
		float la = sqrtf(ax * ax + ay * ay), lb = sqrtf(bx * bx + by * by);
		float nx0, ny0, nx1, ny1, along, least = 2.0f / (MENU_SHAPE_PATH_MITRE * MENU_SHAPE_PATH_MITRE);

		if (la <= 0.0f && lb <= 0.0f)
		{
			x[index] = path->x[index];
			y[index] = path->y[index];
			continue;
		}
		/* (inward: right of the way round, the y axis down) */
		nx0 = la > 0.0f ? -ay / la : -by / lb;
		ny0 = la > 0.0f ? ax / la : bx / lb;
		nx1 = lb > 0.0f ? -by / lb : nx0;
		ny1 = lb > 0.0f ? bx / lb : ny0;
		along = 1.0f + nx0 * nx1 + ny0 * ny1;
		along = along > least ? along : least;
		x[index] = path->x[index] + (nx0 + nx1) * distance / along;
		y[index] = path->y[index] + (ny0 + ny1) * distance / along;
	}
}

/* whether a point is in a triangle (on its sides counting) */
static int menu_shape_path_inside(float px, float py, float ax, float ay, float bx, float by, float cx, float cy)
{
	float d0 = (bx - ax) * (py - ay) - (by - ay) * (px - ax);
	float d1 = (cx - bx) * (py - by) - (cy - by) * (px - bx);
	float d2 = (ax - cx) * (py - cy) - (ay - cy) * (px - cx);

	return d0 >= -0.0001f && d1 >= -0.0001f && d2 >= -0.0001f;
}

short menu_shape_path_triangles(float const *x, float const *y, short count, short *corners)
{
	short ring[MENU_SHAPE_PATH_MAXIMUM];
	short left = count, index, guard = 0, made = 0;
	int convex = 1;

	if (count < 3 || count > MENU_SHAPE_PATH_MAXIMUM)
		return 0;
	for (index = 0; index < count && convex; index++)
	{
		short previous = (short)((index + count - 1) % count), next = (short)((index + 1) % count);

		convex = (x[index] - x[previous]) * (y[next] - y[index]) - (y[index] - y[previous]) * (x[next] - x[index]) >=
			-0.001f;
	}
	if (convex)
	{
		for (index = 1; index + 1 < count; index++, made++)
		{
			corners[made * 3] = 0;
			corners[made * 3 + 1] = index;
			corners[made * 3 + 2] = (short)(index + 1);
		}
		return made;
	}
	for (index = 0; index < count; index++)
		ring[index] = index;
	while (left > 3 && guard++ < count * 2)
	{
		int cut = 0;
		short at;

		for (at = 0; at < left && !cut; at++)
		{
			short p = ring[(at + left - 1) % left], c = ring[at], n = ring[(at + 1) % left], other;
			float turn = (x[c] - x[p]) * (y[n] - y[c]) - (y[c] - y[p]) * (x[n] - x[c]);
			int ear = turn > 0.0f;

			if (fabsf(turn) <= 0.0001f)
				ear = 1;
			for (other = 0; ear && turn > 0.0001f && other < left; other++)
			{
				short o = ring[other];

				if (o == p || o == c || o == n || (x[o] == x[p] && y[o] == y[p]) || (x[o] == x[n] && y[o] == y[n]) ||
					(x[o] == x[c] && y[o] == y[c]))
				{
					continue;
				}
				ear = !menu_shape_path_inside(x[o], y[o], x[p], y[p], x[c], y[c], x[n], y[n]);
			}
			if (!ear)
				continue;
			/* (a corner on the line between its neighbours goes without a
			triangle) */
			if (turn > 0.0001f)
			{
				corners[made * 3] = p;
				corners[made * 3 + 1] = c;
				corners[made * 3 + 2] = n;
				made++;
			}
			for (other = at; other + 1 < left; other++)
				ring[other] = ring[other + 1];
			left--;
			cut = 1;
		}
		if (!cut)
			break;
	}
	for (index = 1; index + 1 < left; index++, made++)
	{
		corners[made * 3] = ring[0];
		corners[made * 3 + 1] = ring[index];
		corners[made * 3 + 2] = ring[index + 1];
	}
	return made;
}

int menu_shape_path_tab_panel(struct menu_shape_path *path, float tab_x0, float tab_y0, float tab_y1, float x0,
	float y0, float x1, float y1, float tab_radius, float panel_radius, float join_radius)
{
	float quarter = MENU_SHAPE_PATH_QUARTER_TURN;
	float rt = tab_radius, rp = panel_radius, f = join_radius;
	float cx = x0 + rp, cy, fy;

	path->count = 0;
	if (tab_y0 < y0 || tab_y1 > y1 || tab_y1 - tab_y0 < 2.0f * rt || tab_x0 + rt > x0 || x1 - x0 < 2.0f * rp ||
		y1 - y0 < 2.0f * rp)
	{
		return 0;
	}
	/* (the tab's top left corner) */
	menu_shape_path_arc(path, tab_x0 + rt, tab_y0 + rt, rt, 2.0f * quarter, 3.0f * quarter);
	/* (the tab's top into the panel: along its side, or into its corner) */
	fy = tab_y0 - f;
	cy = y0 + rp;
	if (fy >= cy)
	{
		menu_shape_path_arc(path, x0 - f, fy, f, quarter, 0.0f);
		menu_shape_path_arc(path, cx, cy, rp, 2.0f * quarter, 3.0f * quarter);
	}
	else
	{
		float dy = fy - cy, reach = (rp + f) * (rp + f) - dy * dy;
		float fx = cx - sqrtf(reach > 0.0f ? reach : 0.0f);
		float at = atan2f(cy - fy, cx - fx);

		menu_shape_path_arc(path, fx, fy, f, quarter, at);
		menu_shape_path_arc(path, cx, cy, rp, at + 2.0f * quarter, 3.0f * quarter);
	}
	/* (the panel's right corners) */
	menu_shape_path_arc(path, x1 - rp, y0 + rp, rp, 3.0f * quarter, 4.0f * quarter);
	menu_shape_path_arc(path, x1 - rp, y1 - rp, rp, 0.0f, quarter);
	/* (the panel's foot into the tab's) */
	fy = tab_y1 + f;
	cy = y1 - rp;
	if (fy <= cy)
	{
		menu_shape_path_arc(path, cx, cy, rp, quarter, 2.0f * quarter);
		menu_shape_path_arc(path, x0 - f, fy, f, 0.0f, -quarter);
	}
	else
	{
		float dy = fy - cy, reach = (rp + f) * (rp + f) - dy * dy;
		float fx = cx - sqrtf(reach > 0.0f ? reach : 0.0f);
		float at = atan2f(cy - fy, cx - fx);

		menu_shape_path_arc(path, cx, cy, rp, quarter, at + 2.0f * quarter);
		menu_shape_path_arc(path, fx, fy, f, at, -quarter);
	}
	/* (the tab's foot left corner) */
	menu_shape_path_arc(path, tab_x0 + rt, tab_y1 - rt, rt, quarter, 2.0f * quarter);
	return menu_shape_path_close(path);
}
