/*
MENU_SHAPE_PATH.H

A shape's outline as one closed path in the display's pixels (port/linux/game/menu_shapes.c draws its fill, its edge
and its blended rim from it, every strip along it sharing its corners with the next): its corners from arcs and points,
closed and turned as the rectangles' corners are, moved in or out along their sides' normals, its inside cut into
triangles; and the path of a table's focused plate's tab running into the panel beside it (a <table> of join="panel",
port/linux/game/menu_screen_tall.inc). No engine types: tools/harness/tests/test_menu_shape_path.py tests it as it is.
*/

#ifndef MENU_SHAPE_PATH_H
#define MENU_SHAPE_PATH_H

/* a path's corners at most */
#define MENU_SHAPE_PATH_MAXIMUM 384
/* how far a corner's offset may reach, times the distance: its mitre */
#define MENU_SHAPE_PATH_MITRE 4.0f
#define MENU_SHAPE_PATH_QUARTER_TURN 1.57079633f

struct menu_shape_path
{
	short count;
	float x[MENU_SHAPE_PATH_MAXIMUM], y[MENU_SHAPE_PATH_MAXIMUM];
};

/* a corner added (none the same as the last, none past the most) */
void menu_shape_path_point(struct menu_shape_path *path, float x, float y);

/* an arc about a centre from angle a0 to a1 (radians, the y axis down: 0 to
the right, a quarter turn down), in steps whose chords keep within a tenth of
a pixel of the curve (radius 0: the centre alone) */
void menu_shape_path_arc(struct menu_shape_path *path, float cx, float cy, float radius, float a0, float a1);

/* twice the area count corners enclose: more than 0 where they turn as the
rectangles' corners do (the y axis down), less than 0 the other way, 0 for
none */
float menu_shape_path_turn(float const *x, float const *y, short count);

/* the path closed (its last corner not its first again) and turned as the
rectangles' corners are (a positive area, the y axis down); 0 if it encloses
nothing */
int menu_shape_path_close(struct menu_shape_path *path);

/* the path's corners moved distance in (less than 0: out), each along its
two sides' inward normals, mitred (MENU_SHAPE_PATH_MITRE at most) */
void menu_shape_path_offset(struct menu_shape_path const *path, float distance, float *x, float *y);

/* the inside of a closed path (count corners turning as the rectangles'),
as triangles: a fan where it is convex, else its ears cut off one by one;
each triangle's three corners' indices into it (3 * (count - 2) at most), how
many triangles */
short menu_shape_path_triangles(float const *x, float const *y, short count, short *corners);

/* the path of a table's focused plate's tab (its left tab_x0, from tab_y0 to
tab_y1, its left corners rounded by tab_radius) running into a panel's left
edge (x0, y0 to x1, y1, its corners rounded by panel_radius), all in the
display's pixels: one closed path round both, the tab's top and foot meeting
the panel's edge square (join_radius 0) or curving into it, and into the
panel's corner's curve where they meet it within its sweep, tangent to it. 0,
the path left empty, where the tab is not within the panel's height, is too
short for its corners, or reaches the panel's edge */
int menu_shape_path_tab_panel(struct menu_shape_path *path, float tab_x0, float tab_y0, float tab_y1, float x0,
	float y0, float x1, float y1, float tab_radius, float panel_radius, float join_radius);

#endif
