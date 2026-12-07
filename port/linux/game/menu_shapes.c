/*
MENU_SHAPES.C

Shapes the port draws at the display's resolution rather than from a
picture: a box with rounded corners, filled and edged (the prompts' key
caps, port/linux/game/hud_key_prompts.c; the name keyboard's panels and
keys, source/interface/virtual_keyboard.c; the keyboard's panels shaded
from one colour at the top to another at the bottom), a picture with its corners cut
round (a menu bitmap's radius: the campaign's mission pictures,
source/interface/ui_widget.c), a text field's caret (a bar about the
capitals, source/interface/ui_widget.c), a band shaded from one colour
at its top to another at its bottom (the name keyboard's backdrop, as the
menus' bitmaps\gradient has it), a triangle, a control cell's revert
mark (an open-loop arrow: menu_table_cell's opens) and a table's pin mark
(a map pin); a shape whose outline is
one closed path (menu_shape_path.h) is drawn from that path alone, its fill,
edge and blended rim sharing its corners. Each is drawn as quadrilaterals of the
maps' white texture (the game globals' default textures), or of the
picture's, their corners in the display's pixels, so that it is as sharp
at any resolution as the high-res text drawn with it.

Only what this machine draws: nothing is sent.
*/

#include "cseries.h"
#include "cseries/cseries_windows.h"
#include "bitmaps/bitmaps.h"
#include "bitmaps/bitmap_group.h"
#include "game/game_globals.h"
#include "interface/interface.h"
#include "rasterizer/rasterizer.h"
#include "scenario/scenario.h"

#include "menu_shape_band.h"
#include "menu_shape_path.h"

#include <math.h>

/* port/linux/src/d3d8_device.c: the display's pixels for each of the 480
lines */
float halo_screen_pixel_scale(void);

/* ---------- prototypes */

void menu_shape_rounded_box_pixels(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 fill,
	pixel32 color);
void menu_shape_rounded_box(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 fill,
	pixel32 color);
void menu_shape_rounded_box_band(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 fill,
	pixel32 color, real band_y0, real band_y1, real fade_low, real fade_high);
void menu_shape_shaded_box(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 top, pixel32 bottom,
	pixel32 color);
void menu_shape_rounded_picture(struct bitmap_data *bitmap, real x0, real y0, real x1, real y1, real u0, real v0,
	real u1, real v1, real radius, pixel32 color);
void menu_shape_band(real x0, real y0, real x1, real y1, pixel32 top, pixel32 bottom);
void menu_shape_caret(real x, real y0, real y1, real width, pixel32 color);
void menu_shape_triangle(real x0, real y0, real x1, real y1, real x2, real y2, pixel32 color);
void menu_shape_bar_fill(real x0, real y0, real x1, real y1, real radius, real end_radius, pixel32 fill);
void menu_shape_revert(real cx, real cy, real radius, real line, pixel32 color);
void menu_shape_pin(real cx, real cy, real radius, real line, pixel32 fill, pixel32 color);
void menu_shape_folder(real x0, real y0, real x1, real y1, real left, real right, real radius, real edge, pixel32 fill,
	pixel32 color);
real menu_shape_pixels(void);
void menu_shape_plasma_set(boolean on);
boolean menu_shape_tab_panel(real tab_x0, real tab_y0, real tab_y1, real x0, real y0, real x1, real y1,
	real tab_radius, real panel_radius, real edge, pixel32 fill, pixel32 color, boolean draw);
void menu_shape_glow(real x0, real y0, real x1, real y1, pixel32 color, real const *outset, real const *alpha,
	short count);

/* ---------- constants */

/* (where the screen's unit 0 falls, in its units: the Xbox's pixels'
centres, rasterizer_xbox_dynavobgeom.c) */
#define MENU_SHAPE_PIXEL_ORIGIN 0.5f

/* ---------- private variables */

/* the band a menu_shape_rounded_box_band's quadrilaterals are cut to and
faded in by, in the display's pixels, while it draws (NULL otherwise) */
static struct menu_shape_band const *menu_shape_band_now = NULL;

/* whether a rounded box's fill drawn now has the menus' plasma over it
(menu_shape_plasma_set) */
static boolean menu_shape_plasma_now = FALSE;

/* ---------- private code */

/* the maps' white texture, NULL where the map has none */
static struct bitmap_data *menu_shape_white(void)
{
	struct game_globals *game_globals = scenario_get_game_globals();
	struct game_globals_rasterizer_data *rasterizer_data;

	if (!game_globals || !game_globals->rasterizer_data.count)
		return NULL;
	rasterizer_data = TAG_BLOCK_GET_ELEMENT(&game_globals->rasterizer_data, 0, struct game_globals_rasterizer_data);
	return TAG_BLOCK_GET_ELEMENT(&bitmap_group_get(rasterizer_data->default_textures[0].index)->bitmaps, 1,
		struct bitmap_data);
}

/* a picture's texture laid over a shape: the texture's coordinates (u0, v0)
at the display's pixel x0, y0 and (u1, v1) at x1, y1, each corner's between
them where it falls (bitmap NULL, or the whole NULL: the maps' white
texture, its coordinates 0); and a shade over it, top at y0 to bottom at
y1, which each corner's colour is multiplied by (white for none) */
struct menu_shape_texture
{
	struct bitmap_data *bitmap;
	real x0, y0, x1, y1;
	real u0, v0, u1, v1;
	pixel32 top, bottom;
	/* (the menus' plasma over it: menu_shape_plasma) */
	boolean plasma;
};

/* the plasma's two maps' offsets at a time in milliseconds (x and y of the
first, then of the second), as the engine's focused list item has them
(source/interface/ui_widget.c, draw_bitmap_columns_in_rect: each drifting at
its own pace, wrapped every 311 and 201 of the screen's pixels) */
static void menu_shape_plasma_offsets(long time, real offsets[4])
{
	static real const paces[4] = { 0.03215434f, 0.026795285f, 0.035536603f, 0.031094525f };
	short index;

	for (index = 0; index < 4; index++)
	{
		real wrapped = (real)fmod(paces[index] * 0.001f * time, 1.0);

		offsets[index] = index < 2 ? wrapped * 311.0f : -wrapped * 201.0f;
	}
}

/* whether a fill is drawn with the plasma: asked for, and the interface's
third map there (map_index NONE or no bitmaps in it: a flat fill) */
static boolean menu_shape_plasma_ready(boolean plasma, long map_index, long bitmaps)
{
	return plasma && map_index != NONE && bitmaps > 0;
}

/* a draw's parameters given the menus' plasma over the fill's texture (under),
as the engine gives a focused list item's (draw_bitmap_columns_in_rect: the
interface's third map twice, wrapped and anchored to the screen, drifting,
blended by their least; a lift of 0.05 at most); left as they were, a flat
fill, where the map is missing. The map is the player's own */
static void menu_shape_plasma(struct rasterizer_dynamic_screen_geometry_parameters *parameters,
	struct bitmap_data *under)
{
	static real_rgb_color const tint = { 0.9f, 0.9f, 0.9f };
	static real const fade = 0.9f;
	static real_point2d offsets[2];
	long map_index = interface_get_tag_index(_interface_bitmap_iface_map3);
	struct bitmap_group *group = map_index == NONE ? NULL : bitmap_group_get(map_index);
	unsigned long fixed_time;
	real drift[4];
	short index;

	if (!menu_shape_plasma_ready(TRUE, map_index, group ? group->bitmaps.count : 0))
		return;
	/* (the frames' time where it is fixed, as the engine's: two runs draw
	the plasma alike) */
	menu_shape_plasma_offsets(frames_clock(&fixed_time) ? (long)fixed_time : (long)system_milliseconds(), drift);
	for (index = 0; index < 2; index++)
	{
		offsets[index].x = drift[index * 2];
		offsets[index].y = drift[index * 2 + 1];
		parameters->map[index] = TAG_BLOCK_GET_ELEMENT(&group->bitmaps, 0, struct bitmap_data);
		parameters->map_scale[index].i = parameters->map_scale[index].j = 1.0f;
		parameters->map_wrapped[index] = TRUE;
		parameters->map_anchor_screen[index] = TRUE;
		parameters->map_texture_scale[index].i = parameters->map_texture_scale[index].j =
			1.0f / (index ? 201.0f : 311.0f);
		parameters->map_tint[index] = &tint;
		parameters->map_fade[index] = &fade;
		parameters->map_offset[index] = &offsets[index];
	}
	parameters->map0_to_1_blend_function = 5;
	parameters->map1_to_2_blend_function = 0;
	parameters->plasma_fade.alpha = 0.0f;
	parameters->plasma_fade.red = parameters->plasma_fade.green = parameters->plasma_fade.blue = 0.05f;
	parameters->map[2] = under;
	parameters->map_fade[2] = NULL;
	parameters->map_texture_scale[2].i = parameters->map_texture_scale[2].j = 1.0f;
	parameters->map_scale[2].i = parameters->map_scale[2].j = 1.0f;
	parameters->doing_plasma_effect = TRUE;
}

/* a colour times the texture's shade where y falls between its top and
bottom (each channel of the one by the other's, out of 255) */
static pixel32 menu_shape_shaded(struct menu_shape_texture const *texture, real y, pixel32 color)
{
	real along = (y - texture->y0) / (texture->y1 - texture->y0);
	pixel32 result = 0;
	short shift;

	along = along < 0.0f ? 0.0f : along > 1.0f ? 1.0f : along;
	for (shift = 0; shift < 32; shift += 8)
	{
		real top = (real)((texture->top >> shift) & 0xFF);
		real shade = top + ((real)((texture->bottom >> shift) & 0xFF) - top) * along;
		unsigned long channel = (unsigned long)(shade * (real)((color >> shift) & 0xFF) / 255.0f + 0.5f);

		result |= (pixel32)(MIN(channel, 0xFFUL) << shift);
	}
	return result;
}

/* a quadrilateral, its corners in the display's pixels and their colours,
the colours blended between them, of the white texture or a picture's */
static void menu_shape_quad_draw(struct bitmap_data *white, struct menu_shape_texture const *texture, real pixels,
	real const x[4], real const y[4], pixel32 const color[4])
{
	struct rasterizer_dynamic_screen_geometry_parameters parameters;
	struct dynamic_screen_vertex vertices[4];
	short index;

	for (index = 0; index < 4; index++)
	{
		vertices[index].position.x = x[index] / pixels + MENU_SHAPE_PIXEL_ORIGIN;
		vertices[index].position.y = y[index] / pixels + MENU_SHAPE_PIXEL_ORIGIN;
		vertices[index].texture_coordinates.x = !texture || !texture->bitmap ? 0.0f :
			texture->u0 + (x[index] - texture->x0) * (texture->u1 - texture->u0) / (texture->x1 - texture->x0);
		vertices[index].texture_coordinates.y = !texture || !texture->bitmap ? 0.0f :
			texture->v0 + (y[index] - texture->y0) * (texture->v1 - texture->v0) / (texture->y1 - texture->y0);
		vertices[index].color = texture ? menu_shape_shaded(texture, y[index], color[index]) : color[index];
	}
	csmemset(&parameters, 0, sizeof(parameters));
	parameters.map[0] = texture && texture->bitmap ? texture->bitmap : white;
	parameters.map_texture_scale[0].i = parameters.map_texture_scale[0].j = 1.0f;
	parameters.map_scale[0].i = parameters.map_scale[0].j = 1.0f;
	if (texture && texture->plasma)
		menu_shape_plasma(&parameters, parameters.map[0]);
	rasterizer_globals.current_lock_operation = _rasterizer_lock_cinematics;
	rasterizer_psuedo_dynamic_screen_quad_draw(&parameters, vertices);
	rasterizer_globals.current_lock_operation = _rasterizer_lock_none;
}

/* a quadrilateral (menu_shape_quad_draw), cut to the band being drawn to and
faded in at its ends where there is one (menu_shape_band_split): each piece
drawn as quadrilaterals fanned from its first corner, the last one's last two
corners the same where it has an odd number */
static void menu_shape_quad(struct bitmap_data *white, struct menu_shape_texture const *texture, real pixels,
	real const x[4], real const y[4], pixel32 const color[4])
{
	float px[3][MENU_SHAPE_BAND_CORNERS], py[3][MENU_SHAPE_BAND_CORNERS];
	unsigned long pc[3][MENU_SHAPE_BAND_CORNERS];
	short made[3], pieces, piece, first;

	if (!menu_shape_band_now)
	{
		menu_shape_quad_draw(white, texture, pixels, x, y, color);
		return;
	}
	pieces = menu_shape_band_split(menu_shape_band_now, x, y, color, 4, px, py, pc, made);
	for (piece = 0; piece < pieces; piece++)
	{
		for (first = 1; first + 1 < made[piece]; first += 2)
		{
			short last = (short)MIN(first + 2, made[piece] - 1);
			real qx[4], qy[4];
			pixel32 qc[4];
			short corner;

			for (corner = 0; corner < 4; corner++)
			{
				short from = corner == 0 ? 0 : corner == 3 ? last : (short)(first + corner - 1);

				qx[corner] = px[piece][from];
				qy[corner] = py[piece][from];
				qc[corner] = pc[piece][from];
			}
			menu_shape_quad_draw(white, texture, pixels, qx, qy, qc);
		}
	}
}

static void menu_shape_rectangle(struct bitmap_data *white, struct menu_shape_texture const *texture, real pixels,
	real x0, real y0, real x1, real y1, pixel32 top, pixel32 bottom)
{
	real x[4], y[4];
	pixel32 colors[4];

	if (x1 <= x0 || y1 <= y0)
		return;
	x[0] = x0; y[0] = y0;
	x[1] = x1; y[1] = y0;
	x[2] = x1; y[2] = y1;
	x[3] = x0; y[3] = y1;
	colors[0] = colors[1] = top;
	colors[2] = colors[3] = bottom;
	menu_shape_quad(white, texture, pixels, x, y, colors);
}

/* a corner's band between two radii about its centre (from the centre for
inner 0), towards side_x and side_y, its colour at each radius */
static void menu_shape_corner(struct bitmap_data *white, struct menu_shape_texture const *texture, real pixels,
	real center_x, real center_y, real side_x, real side_y, real inner, real outer, pixel32 inner_color,
	pixel32 outer_color, short segments)
{
	/* (each quadrilateral's corners turning the same way as the
	rectangles', which the renderer may cull otherwise) */
	short turn = side_x * side_y < 0.0f ? 1 : 0;
	short segment;

	if (outer <= inner)
		return;
	for (segment = 0; segment < segments; segment++)
	{
		real angle0 = (real)(segment + turn) * (0.5f * (real)M_PI) / segments;
		real angle1 = (real)(segment + 1 - turn) * (0.5f * (real)M_PI) / segments;
		real x[4], y[4];
		pixel32 colors[4];

		x[0] = center_x + side_x * outer * cosf(angle0);
		y[0] = center_y + side_y * outer * sinf(angle0);
		x[1] = center_x + side_x * outer * cosf(angle1);
		y[1] = center_y + side_y * outer * sinf(angle1);
		x[2] = center_x + side_x * inner * cosf(angle1);
		y[2] = center_y + side_y * inner * sinf(angle1);
		x[3] = center_x + side_x * inner * cosf(angle0);
		y[3] = center_y + side_y * inner * sinf(angle0);
		colors[0] = colors[1] = outer_color;
		colors[2] = colors[3] = inner_color;
		menu_shape_quad(white, texture, pixels, x, y, colors);
	}
}

/* a rounded box in the display's pixels (its sides on their edges, its
corners' radius whole pixels), filled with fill (of a picture's texture,
or white), and edged edge pixels wide in color (none for 0). Everything is
inside the box: the curves' edges are blended over their last pixel, inside
the radius, so that a corner meets its straight sides with none of it past
them (issue 596: a cap's corners stood a pixel past its edges) */
static void menu_shape_rounded(struct bitmap_data *white, struct menu_shape_texture const *texture, real pixels,
	real x0, real y0, real x1, real y1, real radius, real edge, pixel32 fill, pixel32 color)
{
	static real const sides[4][2] = { { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f } };
	boolean edged = edge > 0.0f && (color >> 24) != 0;
	pixel32 rim = edged ? color : fill;
	pixel32 clear = rim & 0x00FFFFFFUL;
	real solid;
	short segments, corner;

	radius = MIN(radius, floorf(MIN(x1 - x0, y1 - y0) / 2.0f));
	if (edged)
		radius = MAX(radius, edge + 1.0f);
	else
		edge = 0.0f;
	radius = MAX(radius, 0.0f);
	if (x1 - x0 < 2.0f * radius || y1 - y0 < 2.0f * radius || x1 <= x0 || y1 <= y0)
		return;
	/* (enough segments that a curve looks round at any size) */
	segments = (short)MAX(2, MIN(8, (long)(radius / 2.0f)));
	/* (the fill's corners solid out to the edge, or to the curve's last
	pixel) */
	solid = edged ? radius - edge : MAX(radius - 1.0f, 0.0f);

	/* the fill: the middle, above and below it, and the corners */
	menu_shape_rectangle(white, texture, pixels, x0, y0 + radius, x1, y1 - radius, fill, fill);
	menu_shape_rectangle(white, texture, pixels, x0 + radius, y0, x1 - radius, y0 + radius, fill, fill);
	menu_shape_rectangle(white, texture, pixels, x0 + radius, y1 - radius, x1 - radius, y1, fill, fill);
	/* the edge over it: the four sides, between the corners */
	if (edged)
	{
		menu_shape_rectangle(white, NULL, pixels, x0 + radius, y0, x1 - radius, y0 + edge, color, color);
		menu_shape_rectangle(white, NULL, pixels, x0 + radius, y1 - edge, x1 - radius, y1, color, color);
		menu_shape_rectangle(white, NULL, pixels, x0, y0 + radius, x0 + edge, y1 - radius, color, color);
		menu_shape_rectangle(white, NULL, pixels, x1 - edge, y0 + radius, x1, y1 - radius, color, color);
	}
	for (corner = 0; corner < 4 && radius > 0.0f; corner++)
	{
		real center_x = sides[corner][0] < 0.0f ? x0 + radius : x1 - radius;
		real center_y = sides[corner][1] < 0.0f ? y0 + radius : y1 - radius;

		menu_shape_corner(white, texture, pixels, center_x, center_y, sides[corner][0], sides[corner][1],
			0.0f, solid, fill, fill, segments);
		if (edged)
		{
			/* (the edge blended into the fill over a pixel, then solid to
			the curve's last pixel) */
			if (solid >= 1.0f)
			{
				menu_shape_corner(white, NULL, pixels, center_x, center_y, sides[corner][0], sides[corner][1],
					solid - 1.0f, solid, color & 0x00FFFFFFUL, color, segments);
			}
			menu_shape_corner(white, NULL, pixels, center_x, center_y, sides[corner][0], sides[corner][1],
				solid, radius - 1.0f, color, color, segments);
		}
		/* (the curve's last pixel blended to nothing, inside the radius) */
		menu_shape_corner(white, edged ? NULL : texture, pixels, center_x, center_y, sides[corner][0],
			sides[corner][1], radius - 1.0f, radius, rim, clear, segments);
	}
}

/* a folder tab in the display's pixels (its sides on their edges, its
radius and edge whole pixels): its top corners rounded by radius, its sides
down to its foot at y1, where they meet a line edge pixels tall from left to
right in square corners (no fillet), the line open between them; filled
with fill inside it (none for no alpha), edged in color. One shape: the
line and the tab's outline are one edge, no piece of it over another */
static void menu_shape_folder_drawn(struct bitmap_data *white, real pixels, real x0, real y0, real x1, real y1,
	real left, real right, real radius, real edge, pixel32 fill, pixel32 color)
{
	static real const sides[2][2] = { { -1.0f, -1.0f }, { 1.0f, -1.0f } };
	pixel32 clear = color & 0x00FFFFFFUL;
	real solid;
	short segments, corner;

	edge = MAX(edge, 1.0f);
	radius = MIN(radius, floorf(MIN(x1 - x0, y1 - y0) / 2.0f));
	radius = MAX(radius, edge + 1.0f);
	if (x1 - x0 < 2.0f * radius || y1 - y0 < radius + edge)
		return;
	segments = (short)MAX(2, MIN(8, (long)(radius / 2.0f)));
	solid = radius - edge;
	/* the fill: under the top, the top between its corners, the corners */
	if (fill >> 24)
	{
		menu_shape_rectangle(white, NULL, pixels, x0 + edge, y0 + radius, x1 - edge, y1, fill, fill);
		menu_shape_rectangle(white, NULL, pixels, x0 + radius, y0 + edge, x1 - radius, y0 + radius, fill, fill);
		for (corner = 0; corner < 2; corner++)
		{
			menu_shape_corner(white, NULL, pixels, sides[corner][0] < 0.0f ? x0 + radius : x1 - radius, y0 + radius,
				sides[corner][0], sides[corner][1], 0.0f, solid, fill, fill, segments);
		}
	}
	/* the edge: the line up to the tab's left side, that side down to the
	foot, the top between the corners, the right side, the line on from it */
	menu_shape_rectangle(white, NULL, pixels, MIN(left, x0), y1 - edge, x0, y1, color, color);
	menu_shape_rectangle(white, NULL, pixels, x0, y0 + radius, x0 + edge, y1, color, color);
	menu_shape_rectangle(white, NULL, pixels, x0 + radius, y0, x1 - radius, y0 + edge, color, color);
	menu_shape_rectangle(white, NULL, pixels, x1 - edge, y0 + radius, x1, y1, color, color);
	menu_shape_rectangle(white, NULL, pixels, x1, y1 - edge, MAX(right, x1), y1, color, color);
	/* (the top corners as a rounded box's: the edge blended into the fill
	over a pixel, solid to the curve's last pixel, that blended to nothing
	inside the radius) */
	for (corner = 0; corner < 2; corner++)
	{
		real center_x = sides[corner][0] < 0.0f ? x0 + radius : x1 - radius;

		if (solid >= 1.0f)
		{
			menu_shape_corner(white, NULL, pixels, center_x, y0 + radius, sides[corner][0], sides[corner][1],
				solid - 1.0f, solid, clear, color, segments);
		}
		menu_shape_corner(white, NULL, pixels, center_x, y0 + radius, sides[corner][0], sides[corner][1], solid,
			radius - 1.0f, color, color, segments);
		menu_shape_corner(white, NULL, pixels, center_x, y0 + radius, sides[corner][0], sides[corner][1],
			radius - 1.0f, radius, color, clear, segments);
	}
}

/* a quadrilateral whichever way its corners turn, drawn as the rectangles'
turn (which the renderer may cull otherwise); nothing for none */
static void menu_shape_quad_turned(struct bitmap_data *white, struct menu_shape_texture const *texture, real pixels,
	real const x[4], real const y[4], pixel32 const color[4])
{
	real area = menu_shape_path_turn(x, y, 4);
	short index;

	if (area > 0.0f)
		menu_shape_quad(white, texture, pixels, x, y, color);
	else if (area < 0.0f)
	{
		real rx[4], ry[4];
		pixel32 rcolor[4];

		for (index = 0; index < 4; index++)
		{
			rx[index] = x[(4 - index) % 4];
			ry[index] = y[(4 - index) % 4];
			rcolor[index] = color[(4 - index) % 4];
		}
		menu_shape_quad(white, texture, pixels, rx, ry, rcolor);
	}
}

/* a strip between two of a path's offsets (as many corners each), from
a_color along the one to b_color along the other: each quadrilateral
sharing its sides with the next, none overlapping, no gap */
static void menu_shape_strip(struct bitmap_data *white, struct menu_shape_texture const *texture, real pixels,
	real const *ax, real const *ay, real const *bx, real const *by, short count, pixel32 a_color, pixel32 b_color)
{
	short index;

	if (!(a_color >> 24) && !(b_color >> 24))
		return;
	for (index = 0; index < count; index++)
	{
		short next = (short)((index + 1) % count);
		real x[4], y[4];
		pixel32 colors[4];

		x[0] = ax[index]; y[0] = ay[index];
		x[1] = ax[next]; y[1] = ay[next];
		x[2] = bx[next]; y[2] = by[next];
		x[3] = bx[index]; y[3] = by[index];
		colors[0] = colors[1] = a_color;
		colors[2] = colors[3] = b_color;
		menu_shape_quad_turned(white, texture, pixels, x, y, colors);
	}
}

/* a closed path drawn (menu_shape_path.h): its inside filled with fill (and
the texture's picture or shade), edged edge pixels wide in color (none for
0, or a colour of no alpha), its rim blended over the pixel about the path,
and the edge's inner side blended into the fill as well; every triangle and
strip sharing its corners with the next, so nothing is pieced and nothing
meets at a seam */
static void menu_shape_path_draw(struct bitmap_data *white, struct menu_shape_texture const *texture, real pixels,
	struct menu_shape_path *path, real edge, pixel32 fill, pixel32 color)
{
	static real ax[MENU_SHAPE_PATH_MAXIMUM], ay[MENU_SHAPE_PATH_MAXIMUM];
	static real bx[MENU_SHAPE_PATH_MAXIMUM], by[MENU_SHAPE_PATH_MAXIMUM];
	static short corners[3 * MENU_SHAPE_PATH_MAXIMUM];
	boolean edged = edge > 0.0f && (color >> 24) != 0;
	pixel32 rim = edged ? color : fill;
	short count, triangles, index;

	if (!menu_shape_path_close(path))
		return;
	count = path->count;
	/* (the fill, to the edge's inner rim, or to the path's) */
	menu_shape_path_offset(path, edged ? edge - 0.5f : 0.5f, ax, ay);
	triangles = (fill >> 24) ? menu_shape_path_triangles(ax, ay, count, corners) : 0;
	for (index = 0; index < triangles; index++)
	{
		real x[4], y[4];
		pixel32 colors[4];
		short corner;

		for (corner = 0; corner < 4; corner++)
		{
			short at = corners[index * 3 + (corner < 3 ? corner : 2)];

			x[corner] = ax[at];
			y[corner] = ay[at];
			colors[corner] = fill;
		}
		menu_shape_quad_turned(white, texture, pixels, x, y, colors);
	}
	/* (the rim: from nothing half a pixel out to the edge's colour, or the
	fill's, half a pixel in) */
	menu_shape_path_offset(path, -0.5f, ax, ay);
	menu_shape_path_offset(path, 0.5f, bx, by);
	menu_shape_strip(white, edged ? NULL : texture, pixels, ax, ay, bx, by, count, rim & 0x00FFFFFFUL, rim);
	if (!edged)
		return;
	if (edge > 1.0f)
	{
		menu_shape_path_offset(path, edge - 0.5f, ax, ay);
		menu_shape_strip(white, NULL, pixels, bx, by, ax, ay, count, color, color);
	}
	else
	{
		for (index = 0; index < count; index++)
		{
			ax[index] = bx[index];
			ay[index] = by[index];
		}
	}
	menu_shape_path_offset(path, edge + 0.5f, bx, by);
	menu_shape_strip(white, NULL, pixels, ax, ay, bx, by, count, color, color & 0x00FFFFFFUL);
}

/* the revert arrow's path about x, y (the display's pixels): an open ring
line w wide on radius r, from its top round by the right, under and up to
its left, then its head at the top pointing left (an anticlockwise arrow):
the outer arc, the inner arc back, the head's inner wing, point and outer
wing */
static void menu_shape_revert_path(struct menu_shape_path *path, real x, real y, real r, real w)
{
	real quarter = MENU_SHAPE_PATH_QUARTER_TURN, wing = 1.4f * w;

	path->count = 0;
	menu_shape_path_arc(path, x, y, r + 0.5f * w, -quarter, 2.0f * quarter);
	menu_shape_path_arc(path, x, y, r - 0.5f * w, 2.0f * quarter, -quarter);
	menu_shape_path_point(path, x, y - (r - wing));
	menu_shape_path_point(path, x - 1.5f * wing, y - r);
	menu_shape_path_point(path, x, y - (r + wing));
}

/* the pin mark's path about x, y (the display's pixels): a map pin, its
round head radius r about x, y, its point twice as far straight below, the
point's sides tangent to the head (a sixth of a turn either side of straight
down, as the point is 2r from the head's middle): from the head's lower
left round by the top to its lower right, then the point */
static void menu_shape_pin_path(struct menu_shape_path *path, real x, real y, real r)
{
	real quarter = MENU_SHAPE_PATH_QUARTER_TURN, side = 2.0f * quarter / 3.0f;

	path->count = 0;
	menu_shape_path_arc(path, x, y, r, quarter + side, 5.0f * quarter - side);
	menu_shape_path_point(path, x, y + 2.0f * r);
}

/* (a glow's path's points about each of a box's corners, less one: its
quarter turn's steps) */
#define MENU_SHAPE_GLOW_STEPS 12
#define MENU_SHAPE_GLOW_POINTS (4 * (MENU_SHAPE_GLOW_STEPS + 1))

/* a glow's path at a distance from a box's sides (more than 0: out, round
about its corners; less: in, mitred), clockwise from its top left corner's
first point, the same number of points at every distance
(MENU_SHAPE_GLOW_POINTS), so that the bands between two of them share their
corners; its count */
static short menu_shape_glow_path(real left, real top, real right, real bottom, real distance, real *x, real *y)
{
	static real const corners[4][2] = { { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f } };
	real quarter = 0.5f * (real)M_PI;
	short corner, step, count = 0;

	for (corner = 0; corner < 4; corner++)
	{
		real cx = corners[corner][0] < 0.0f ? left : right, cy = corners[corner][1] < 0.0f ? top : bottom;
		real start = (real)((corner + 2) % 4) * quarter;

		for (step = 0; step <= MENU_SHAPE_GLOW_STEPS; step++)
		{
			real angle = start + quarter * (real)step / (real)MENU_SHAPE_GLOW_STEPS;

			x[count] = distance >= 0.0f ? cx + distance * cosf(angle) : cx + distance * corners[corner][0];
			y[count++] = distance >= 0.0f ? cy + distance * sinf(angle) : cy + distance * corners[corner][1];
		}
	}
	return count;
}

/* a position in the screen's units as the display's pixel edge nearest it */
static real menu_shape_pixel_edge(real units, real pixels)
{
	return floorf((units - MENU_SHAPE_PIXEL_ORIGIN) * pixels + 0.5f);
}

/* ---------- public code */

/* the display's pixels for each of the screen's units (1 at least) */
real menu_shape_pixels(void)
{
	real pixels = halo_screen_pixel_scale();

	return pixels > 0.0f ? pixels : 1.0f;
}

/* the rounded boxes drawn from now (menu_shape_rounded_box and the ones
that draw through it), their fill with the menus' plasma over it while on
(a flat fill where the map has no plasma map), their edge without: a
<table>'s or a <panel>'s fill="plasma" (port/linux/game/menu_screen_tall.inc).
Off again once they are drawn */
void menu_shape_plasma_set(boolean on)
{
	menu_shape_plasma_now = on;
}

/* a table's focused plate's tab (its left tab_x0, from tab_y0 to tab_y1)
and the panel it runs into (x0, y0 to x1, y1), in the screen's units, as one
path (menu_shape_path_tab_panel: the tab's left corners rounded by
tab_radius, its top and foot meeting the panel's left edge square, the
panel's corners rounded by panel_radius), filled with fill (the menus'
plasma over it while menu_shape_plasma_set has it on) and edged edge units
wide in color; each in the display's pixels, so that each curve meets the
next exactly. FALSE, nothing drawn, where they do not join (draw FALSE:
nothing drawn, only whether they would) */
boolean menu_shape_tab_panel(
	real tab_x0,
	real tab_y0,
	real tab_y1,
	real x0,
	real y0,
	real x1,
	real y1,
	real tab_radius,
	real panel_radius,
	real edge,
	pixel32 fill,
	pixel32 color,
	boolean draw)
{
	static struct menu_shape_path path;
	struct bitmap_data *white = menu_shape_white();
	struct menu_shape_texture plasma;
	real pixels = menu_shape_pixels();
	real top = menu_shape_pixel_edge(tab_y0, pixels), foot = menu_shape_pixel_edge(tab_y1, pixels);
	short index;

	/* (the tab's corners no rounder than half its height, as a plate's:
	menu_shape_rounded) */
	tab_radius = MIN(floorf(tab_radius * pixels + 0.5f), floorf((foot - top) / 2.0f));
	if (!menu_shape_path_tab_panel(&path, menu_shape_pixel_edge(tab_x0, pixels), top, foot,
		menu_shape_pixel_edge(x0, pixels), menu_shape_pixel_edge(y0, pixels), menu_shape_pixel_edge(x1, pixels),
		menu_shape_pixel_edge(y1, pixels), tab_radius, floorf(panel_radius * pixels + 0.5f), 0.0f))
	{
		return FALSE;
	}
	if (!draw || !white)
		return TRUE;
	edge = edge > 0.0f ? MAX(floorf(edge * pixels + 0.5f), 1.0f) : 0.0f;
	if (!menu_shape_plasma_now)
	{
		menu_shape_path_draw(white, NULL, pixels, &path, edge, fill, color);
		return TRUE;
	}
	/* (the plasma over the fill alone: the edge is drawn without it) */
	csmemset(&plasma, 0, sizeof(plasma));
	plasma.x0 = plasma.x1 = path.x[0];
	plasma.y0 = plasma.y1 = path.y[0];
	for (index = 1; index < path.count; index++)
	{
		plasma.x0 = MIN(plasma.x0, path.x[index]);
		plasma.x1 = MAX(plasma.x1, path.x[index]);
		plasma.y0 = MIN(plasma.y0, path.y[index]);
		plasma.y1 = MAX(plasma.y1, path.y[index]);
	}
	plasma.top = plasma.bottom = 0xFFFFFFFFUL;
	plasma.plasma = TRUE;
	menu_shape_path_draw(white, &plasma, pixels, &path, edge, fill, color);
	return TRUE;
}

/* a box in the display's pixels (its sides on their edges), its corners
rounded by radius pixels: filled, edged edge pixels wide (none for 0, or
a colour of no alpha), the curves' edges blended over their last pixel
(menu_shape_rounded) */
void menu_shape_rounded_box_pixels(
	real x0,
	real y0,
	real x1,
	real y1,
	real radius,
	real edge,
	pixel32 fill,
	pixel32 color)
{
	struct bitmap_data *white = menu_shape_white();
	struct menu_shape_texture plasma;

	if (!white)
		return;
	if (!menu_shape_plasma_now)
	{
		menu_shape_rounded(white, NULL, menu_shape_pixels(), x0, y0, x1, y1, radius, edge, fill, color);
		return;
	}
	/* (the plasma over the fill alone: the edge is drawn without it) */
	csmemset(&plasma, 0, sizeof(plasma));
	plasma.x0 = x0;
	plasma.y0 = y0;
	plasma.x1 = x1;
	plasma.y1 = y1;
	plasma.top = plasma.bottom = 0xFFFFFFFFUL;
	plasma.plasma = TRUE;
	menu_shape_rounded(white, &plasma, menu_shape_pixels(), x0, y0, x1, y1, radius, edge, fill, color);
}

/* a box in the screen's units (x from the menus' 640's left, which a wide
screen reaches past), its corners rounded by radius units, edged edge
units wide: its sides on the display's pixels' edges, the edge as wide on
every side, both whole pixels */
void menu_shape_rounded_box(
	real x0,
	real y0,
	real x1,
	real y1,
	real radius,
	real edge,
	pixel32 fill,
	pixel32 color)
{
	real pixels = menu_shape_pixels();

	menu_shape_rounded_box_pixels(
		menu_shape_pixel_edge(x0, pixels),
		menu_shape_pixel_edge(y0, pixels),
		menu_shape_pixel_edge(x1, pixels),
		menu_shape_pixel_edge(y1, pixels),
		floorf(radius * pixels + 0.5f),
		edge > 0.0f ? MAX(floorf(edge * pixels + 0.5f), 1.0f) : 0.0f,
		fill,
		color);
}

/* a box in the screen's units, as menu_shape_rounded_box draws it, cut to
the band from band_y0 to band_y1 (a table's rows window, scroll="pixel") and
faded in from nothing over fade_low units at its top and fade_high at its
bottom (0 for none: a row scrolled part past the window's edge fades there) */
void menu_shape_rounded_box_band(
	real x0,
	real y0,
	real x1,
	real y1,
	real radius,
	real edge,
	pixel32 fill,
	pixel32 color,
	real band_y0,
	real band_y1,
	real fade_low,
	real fade_high)
{
	real pixels = menu_shape_pixels();
	struct menu_shape_band band;

	band.low = menu_shape_pixel_edge(band_y0, pixels);
	band.high = menu_shape_pixel_edge(band_y1, pixels);
	band.fade_low = fade_low > 0.0f ? fade_low * pixels : 0.0f;
	band.fade_high = fade_high > 0.0f ? fade_high * pixels : 0.0f;
	if (band.high <= band.low)
		return;
	menu_shape_band_now = &band;
	menu_shape_rounded_box(x0, y0, x1, y1, radius, edge, fill, color);
	menu_shape_band_now = NULL;
}

/* a folder tab in the screen's units (menu_shape_folder_drawn): from x0, y0
to its foot at y1, its top corners rounded by radius, open at its foot into
a line edge units tall from left to right; its sides, the line and the
edge on the display's pixels' edges, the edge as wide everywhere */
void menu_shape_folder(
	real x0,
	real y0,
	real x1,
	real y1,
	real left,
	real right,
	real radius,
	real edge,
	pixel32 fill,
	pixel32 color)
{
	struct bitmap_data *white = menu_shape_white();
	real pixels = menu_shape_pixels();

	if (!white)
		return;
	menu_shape_folder_drawn(white, pixels, menu_shape_pixel_edge(x0, pixels), menu_shape_pixel_edge(y0, pixels),
		menu_shape_pixel_edge(x1, pixels), menu_shape_pixel_edge(y1, pixels), menu_shape_pixel_edge(left, pixels),
		menu_shape_pixel_edge(right, pixels), floorf(radius * pixels + 0.5f), MAX(floorf(edge * pixels + 0.5f), 1.0f),
		fill, color);
}

/* a box in the screen's units, as menu_shape_rounded_box draws it, its fill
shaded from top at its top to bottom at its bottom */
void menu_shape_shaded_box(
	real x0,
	real y0,
	real x1,
	real y1,
	real radius,
	real edge,
	pixel32 top,
	pixel32 bottom,
	pixel32 color)
{
	struct bitmap_data *white = menu_shape_white();
	struct menu_shape_texture shade;
	real pixels = menu_shape_pixels();

	if (!white)
		return;
	csmemset(&shade, 0, sizeof(shade));
	shade.x0 = menu_shape_pixel_edge(x0, pixels);
	shade.y0 = menu_shape_pixel_edge(y0, pixels);
	shade.x1 = menu_shape_pixel_edge(x1, pixels);
	shade.y1 = menu_shape_pixel_edge(y1, pixels);
	shade.top = top;
	shade.bottom = bottom;
	if (shade.x1 <= shade.x0 || shade.y1 <= shade.y0)
		return;
	menu_shape_rounded(white, &shade, pixels, shade.x0, shade.y0, shade.x1, shade.y1, floorf(radius * pixels + 0.5f),
		edge > 0.0f ? MAX(floorf(edge * pixels + 0.5f), 1.0f) : 0.0f, 0xFFFFFFFFUL, color);
}

/* a picture (a frame's texture, from u0, v0 at its top left to u1, v1 at
its bottom right) drawn over a box in the screen's units, its corners cut
round by radius units, the curves' edges blended over their last pixel:
its own corners never show past them, and nothing is drawn over them (the
campaign's mission pictures, issue 687: a picture of what is around a
square one's corners drawn over them showed it through, and missed where
the picture moved). The color tints and fades it, as a widget's picture */
void menu_shape_rounded_picture(
	struct bitmap_data *bitmap,
	real x0,
	real y0,
	real x1,
	real y1,
	real u0,
	real v0,
	real u1,
	real v1,
	real radius,
	pixel32 color)
{
	struct menu_shape_texture texture;
	real pixels = menu_shape_pixels();

	if (!bitmap)
		return;
	texture.bitmap = bitmap;
	texture.x0 = menu_shape_pixel_edge(x0, pixels);
	texture.y0 = menu_shape_pixel_edge(y0, pixels);
	texture.x1 = menu_shape_pixel_edge(x1, pixels);
	texture.y1 = menu_shape_pixel_edge(y1, pixels);
	texture.u0 = u0;
	texture.v0 = v0;
	texture.u1 = u1;
	texture.v1 = v1;
	texture.top = texture.bottom = 0xFFFFFFFFUL;
	texture.plasma = FALSE;
	if (texture.x1 <= texture.x0 || texture.y1 <= texture.y0)
		return;
	menu_shape_rounded(NULL, &texture, pixels, texture.x0, texture.y0, texture.x1, texture.y1,
		floorf(radius * pixels + 0.5f), 0.0f, color, 0);
}

/* a band in the screen's units, its colour top at its top shading to
bottom at its bottom, its sides on the display's pixels' edges */
void menu_shape_band(
	real x0,
	real y0,
	real x1,
	real y1,
	pixel32 top,
	pixel32 bottom)
{
	struct bitmap_data *white = menu_shape_white();
	real pixels = menu_shape_pixels();

	if (!white)
		return;
	menu_shape_rectangle(white, NULL, pixels, menu_shape_pixel_edge(x0, pixels), menu_shape_pixel_edge(y0, pixels),
		menu_shape_pixel_edge(x1, pixels), menu_shape_pixel_edge(y1, pixels), top, bottom);
}

/* a text field's caret: a bar from x, width units wide (a pixel at least),
from y0 to y1, in the text's units (drawn as the text is, scaled by
rasterizer_text_set_scale about its origin), its sides on the display's
pixels' edges, over the text's drop shadow (a unit down and right, black) */
void menu_shape_caret(
	real x,
	real y0,
	real y1,
	real width,
	pixel32 color)
{
	struct bitmap_data *white = menu_shape_white();
	real pixels = menu_shape_pixels();
	real scale, origin_x, origin_y, left, right, top, bottom, shadow;
	pixel32 dark = color & 0xFF000000UL;

	if (!white || y1 <= y0)
		return;
	rasterizer_text_get_scale(&scale, &origin_x, &origin_y);
	left = menu_shape_pixel_edge(origin_x + (x - origin_x) * scale, pixels);
	right = MAX(menu_shape_pixel_edge(origin_x + (x + width - origin_x) * scale, pixels), left + 1.0f);
	top = menu_shape_pixel_edge(origin_y + (y0 - origin_y) * scale, pixels);
	bottom = menu_shape_pixel_edge(origin_y + (y1 - origin_y) * scale, pixels);
	shadow = MAX(floorf(scale * pixels + 0.5f), 1.0f);
	menu_shape_rectangle(white, NULL, pixels, left + shadow, top + shadow, right + shadow, bottom + shadow, dark, dark);
	menu_shape_rectangle(white, NULL, pixels, left, top, right, bottom, color, color);
}

/* a bar's fill in the screen's units, its sides on the display's pixels'
edges as menu_shape_rounded_box's: its left corners rounded by radius, its
right ones by end_radius (0 square), each no rounder than half the box;
filled, its sides blended over the pixel about them: one path
(menu_shape_path_draw) */
void menu_shape_bar_fill(
	real x0,
	real y0,
	real x1,
	real y1,
	real radius,
	real end_radius,
	pixel32 fill)
{
	static struct menu_shape_path path;
	struct bitmap_data *white = menu_shape_white();
	real pixels = menu_shape_pixels();
	real left = menu_shape_pixel_edge(x0, pixels), top = menu_shape_pixel_edge(y0, pixels);
	real right = menu_shape_pixel_edge(x1, pixels), bottom = menu_shape_pixel_edge(y1, pixels);
	real most = MIN(right - left, bottom - top) * 0.5f;
	real start = MIN(MAX(radius * pixels, 0.0f), most), end = MIN(MAX(end_radius * pixels, 0.0f), most);
	real quarter = MENU_SHAPE_PATH_QUARTER_TURN;

	if (!white || !(fill >> 24) || right <= left || bottom <= top)
		return;
	path.count = 0;
	menu_shape_path_arc(&path, left + start, top + start, start, 2.0f * quarter, 3.0f * quarter);
	menu_shape_path_arc(&path, right - end, top + end, end, 3.0f * quarter, 4.0f * quarter);
	menu_shape_path_arc(&path, right - end, bottom - end, end, 0.0f, quarter);
	menu_shape_path_arc(&path, left + start, bottom - start, start, quarter, 2.0f * quarter);
	menu_shape_path_draw(white, NULL, pixels, &path, 0.0f, fill, 0);
}

/* a triangle in the screen's units, its corners in the display's pixels
where they fall (not on their edges: a point's place is its own), filled,
its sides blended over the pixel about them: one path
(menu_shape_path_draw) */
void menu_shape_triangle(
	real x0,
	real y0,
	real x1,
	real y1,
	real x2,
	real y2,
	pixel32 color)
{
	static struct menu_shape_path path;
	struct bitmap_data *white = menu_shape_white();
	real pixels = menu_shape_pixels();

	if (!white || !(color >> 24))
		return;
	path.count = 0;
	menu_shape_path_point(&path, (x0 - MENU_SHAPE_PIXEL_ORIGIN) * pixels, (y0 - MENU_SHAPE_PIXEL_ORIGIN) * pixels);
	menu_shape_path_point(&path, (x1 - MENU_SHAPE_PIXEL_ORIGIN) * pixels, (y1 - MENU_SHAPE_PIXEL_ORIGIN) * pixels);
	menu_shape_path_point(&path, (x2 - MENU_SHAPE_PIXEL_ORIGIN) * pixels, (y2 - MENU_SHAPE_PIXEL_ORIGIN) * pixels);
	menu_shape_path_draw(white, NULL, pixels, &path, 0.0f, color, 0);
}

/* the revert arrow (a control cell's revert mark): an open ring about cx,
cy (the screen's units) line wide on radius, its head at the top pointing
left (menu_shape_revert_path); one closed path, drawn as every mark is
(menu_shape_path_draw), its rim blended */
void menu_shape_revert(
	real cx,
	real cy,
	real radius,
	real line,
	pixel32 color)
{
	static struct menu_shape_path path;
	struct bitmap_data *white = menu_shape_white();
	real pixels = menu_shape_pixels();
	real w = line * pixels;

	if (!white || !(color >> 24) || radius * pixels - 0.5f * w <= 0.0f)
		return;
	menu_shape_revert_path(&path, (cx - MENU_SHAPE_PIXEL_ORIGIN) * pixels, (cy - MENU_SHAPE_PIXEL_ORIGIN) * pixels,
		radius * pixels, w);
	menu_shape_path_draw(white, NULL, pixels, &path, 0.0f, color, 0);
}

/* a table's pin mark: a map pin, its round head radius units about cx, cy
(the screen's units), its point below (menu_shape_pin_path); one closed
path filled with fill, edged line units wide in color (none for 0, or a
colour of no alpha): filled pinned, edged alone not */
void menu_shape_pin(
	real cx,
	real cy,
	real radius,
	real line,
	pixel32 fill,
	pixel32 color)
{
	static struct menu_shape_path path;
	struct bitmap_data *white = menu_shape_white();
	real pixels = menu_shape_pixels();
	real r = radius * pixels;

	if (!white || r <= 0.0f || (!(fill >> 24) && (!(color >> 24) || line <= 0.0f)))
		return;
	menu_shape_pin_path(&path, (cx - MENU_SHAPE_PIXEL_ORIGIN) * pixels, (cy - MENU_SHAPE_PIXEL_ORIGIN) * pixels, r);
	menu_shape_path_draw(white, NULL, pixels, &path, line > 0.0f ? MAX(floorf(line * pixels + 0.5f), 1.0f) : 0.0f,
		fill, color);
}

/* a soft glow about a box in the screen's units: color's red, green and
blue at each of count distances from the box's sides (outset, rising, 0
among them; less than 0, in from them, at most to the box's middle) at that
alpha, blended between them: round about the box's corners out past it, a
solid core inside the first (a <header glow>'s title glow) */
void menu_shape_glow(
	real x0,
	real y0,
	real x1,
	real y1,
	pixel32 color,
	real const *outset,
	real const *alpha,
	short count)
{
	static real ax[MENU_SHAPE_GLOW_POINTS], ay[MENU_SHAPE_GLOW_POINTS];
	static real bx[MENU_SHAPE_GLOW_POINTS], by[MENU_SHAPE_GLOW_POINTS];
	struct bitmap_data *white = menu_shape_white();
	real pixels = menu_shape_pixels();
	real left = (x0 - MENU_SHAPE_PIXEL_ORIGIN) * pixels, top = (y0 - MENU_SHAPE_PIXEL_ORIGIN) * pixels;
	real right = (x1 - MENU_SHAPE_PIXEL_ORIGIN) * pixels, bottom = (y1 - MENU_SHAPE_PIXEL_ORIGIN) * pixels;
	real half = 0.5f * MIN(right - left, bottom - top);
	short index, point, points;

	if (!white || count < 2 || half <= 0.0f)
		return;
	/* (one path at each distance, the same corners at all of them: the core
	filled inside the first, fanned from the box's middle, each band a strip
	between two) */
	for (index = 0; index + 1 < count; index++)
	{
		real d0 = MAX(outset[index] * pixels, -half), d1 = MAX(outset[index + 1] * pixels, -half);
		pixel32 c0 = (color & 0xFFFFFFUL) | ((pixel32)(PIN(alpha[index], 0.0f, 1.0f) * 255.0f + 0.5f) << 24);
		pixel32 c1 = (color & 0xFFFFFFUL) | ((pixel32)(PIN(alpha[index + 1], 0.0f, 1.0f) * 255.0f + 0.5f) << 24);

		points = menu_shape_glow_path(left, top, right, bottom, d0, ax, ay);
		if (index == 0 && d0 > -half)
		{
			for (point = 0; point < points; point++)
			{
				real x[4], y[4];
				pixel32 colors[4] = { c0, c0, c0, c0 };
				short next = (short)((point + 1) % points);

				x[0] = 0.5f * (left + right);
				y[0] = 0.5f * (top + bottom);
				x[1] = ax[point];
				y[1] = ay[point];
				x[2] = x[3] = ax[next];
				y[2] = y[3] = ay[next];
				menu_shape_quad_turned(white, NULL, pixels, x, y, colors);
			}
		}
		if (d1 <= d0)
			continue;
		menu_shape_glow_path(left, top, right, bottom, d1, bx, by);
		for (point = 0; point < points; point++)
		{
			real x[4], y[4];
			pixel32 colors[4] = { c1, c1, c0, c0 };
			short next = (short)((point + 1) % points);

			x[0] = bx[point];
			y[0] = by[point];
			x[1] = bx[next];
			y[1] = by[next];
			x[2] = ax[next];
			y[2] = ay[next];
			x[3] = ax[point];
			y[3] = ay[point];
			menu_shape_quad_turned(white, NULL, pixels, x, y, colors);
		}
	}
}
