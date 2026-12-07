/*
MENU_SHAPE_PLASMA.C

A plate's fill="plasma" (port/linux/game/menu_shapes.c and
menu_screen_tall.inc): the plasma's maps drifting in step with the engine's
focused list item (source/interface/ui_widget.c's compute_offset_coordinate),
a flat fill where the map has no plasma map, and the plasma on a table's
focused plate and a panel's alone.
*/

#include "harness.h"

#include <float.h>
#include <math.h>

#include "under_test.inc"

/* the engine's focused list item's offsets at a time (ui_widget.c) */
static void engine_offsets(long time, real offsets[4])
{
	offsets[0] = compute_offset_coordinate(time, 0.03215434f) * 311.0f;
	offsets[1] = compute_offset_coordinate(time, 0.026795285f) * 311.0f;
	offsets[2] = -compute_offset_coordinate(time, 0.035536603f) * 201.0f;
	offsets[3] = -compute_offset_coordinate(time, 0.031094525f) * 201.0f;
}

static void offsets(void)
{
	static long const times[] = { 0, 1, 16, 1000, 31099, 123456, 9999999 };
	short index, axis;

	for (index = 0; index < (short)(sizeof(times) / sizeof(times[0])); index++)
	{
		real ours[4], engine[4];

		/* (a float's rounding of the pace times the time, at most 0.04 a second:
		x87 may keep it in a register for one and not the other) */
		real slack = 0.001f + 2.0f * FLT_EPSILON * 0.04f * 0.001f * times[index] * 311.0f;

		menu_shape_plasma_offsets(times[index], ours);
		engine_offsets(times[index], engine);
		for (axis = 0; axis < 4; axis++)
		{
			CHECK(fabsf(ours[axis] - engine[axis]) < slack,
				"at %ld ms the plasma's offset %d is %f, the engine's %f", times[index], axis, ours[axis],
				engine[axis]);
			CHECK(axis < 2 ? ours[axis] >= 0.0f && ours[axis] < 311.0f : ours[axis] <= 0.0f && ours[axis] > -201.0f,
				"at %ld ms the plasma's offset %d (%f) is past its map's wrap", times[index], axis, ours[axis]);
		}
	}
}

static void ready(void)
{
	CHECK(menu_shape_plasma_ready(TRUE, 7, 1), "the plasma is not drawn with its map there");
	CHECK(!menu_shape_plasma_ready(FALSE, 7, 1), "the plasma is drawn where it was not asked for");
	CHECK(!menu_shape_plasma_ready(TRUE, NONE, 0), "the plasma is drawn with no map: no flat fill");
	CHECK(!menu_shape_plasma_ready(TRUE, 7, 0), "the plasma is drawn from a map of no bitmaps: no flat fill");
}

static void plate(void)
{
	CHECK(tall_plate_plasma(MENU_SCREEN_FILL_PLASMA, TRUE), "the focused plate of fill=plasma is flat");
	CHECK(!tall_plate_plasma(MENU_SCREEN_FILL_PLASMA, FALSE), "a resting plate of fill=plasma has the plasma");
	CHECK(!tall_plate_plasma(MENU_SCREEN_FILL_FLAT, TRUE), "the focused plate of fill=flat has the plasma");
	CHECK(!tall_plate_plasma(MENU_SCREEN_FILL_FLAT, FALSE), "a resting plate of fill=flat has the plasma");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "offsets"))
		offsets();
	else if (!strcmp(name, "ready"))
		ready();
	else if (!strcmp(name, "plate"))
		plate();
	else
		return 2;
	return 0;
}
