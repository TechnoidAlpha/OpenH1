/* glassed_map_screen.c: Glassed's map screen, held to look: the panel, the markers and the words

The scoreboard's control (Tab, the controller's Back, the touch controls')
shows this in a Glassed game in the scoreboard's place, for as long as it
is held (source/game/game_engine.c, game_engine_post_rasterize_in_game),
over the player's own view, which goes on under it. A quick tap and then a
press that is held shows the scoreboard itself, so nothing is shown till a
press is too long for a tap. Each view of a split screen has its own.

Drawn with the HUD's own parts: its font, the waypoints' sprites, the
teammate triangle and the timer's digits, all of them the player's own
map's; the island is glassed_map.c's textures, the rest flat quads. The
markers are the map model's (glassed_screen.h), read fresh each frame.
Presentation only. */
#include "cseries.h"
#include "cseries_windows.h"
#include "bitmaps/bitmap_color_conversion.h"
#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmaps.h"
#include "cache/texture_cache.h"
#include "game/players.h"
#include "interface/hud.h"
#include "interface/hud_definitions.h"
#include "interface/hud_draw.h"
#include "interface/hud_messaging.h"
#include "interface/interface.h"
#include "math/real_math.h"
#include "memory/data.h"
#include "objects/objects.h"
#include "rasterizer/rasterizer.h"
#include "render/render.h"
#include "tag_files/tag_groups.h"
#include "text/draw_string.h"
#include "text/font_group.h"
#include "text/unicode.h"
#include "units/units.h"
#include "glassed_map.h"
#include "glassed_screen.h"
#include "royale.h"
#include "royale_beam.h"
#include "royale_hud.h"
#include <math.h>
#include <string.h>

void platform_log(char const *format, ...);
unsigned long long platform_shared_clock_microseconds(void);

/* hud_nav_points.c's, menu_shapes.c's (as the other files declare them) */
short hud_find_nav_point_quietly(char const *name);
void menu_shape_rounded_box_band(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 fill,
	pixel32 color, real band_y0, real band_y1, real fade_low, real fade_high);
void menu_shape_shaded_box(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 top, pixel32 bottom,
	pixel32 color);
void menu_shape_rounded_box(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 fill, pixel32 color);

/* ---------- constants */

/* the panel, in its own units (640 by 480): its box, its header's and its
footer's rules, the map's room, the words' column */
#define GLASSED_MAP_PANEL_X0 20.0f
#define GLASSED_MAP_PANEL_Y0 32.0f
#define GLASSED_MAP_PANEL_X1 620.0f
#define GLASSED_MAP_PANEL_Y1 448.0f
#define GLASSED_MAP_PANEL_HEADER 60.0f
#define GLASSED_MAP_PANEL_FOOTER 420.0f
#define GLASSED_MAP_ROOM_X0 26.0f
#define GLASSED_MAP_ROOM_Y0 64.0f
#define GLASSED_MAP_ROOM_X1 424.0f
#define GLASSED_MAP_ROOM_Y1 416.0f
#define GLASSED_MAP_COLUMN_X0 434.0f
#define GLASSED_MAP_COLUMN_X1 614.0f
#define GLASSED_MAP_COLUMN_Y 66.0f
#define GLASSED_MAP_ROW 23.0f
#define GLASSED_MAP_KEY_ROW 20.0f
#define GLASSED_MAP_RADIUS 8.0f
/* under this scale the panel is the compact one: the map as tall as the
view, the column so wide, in the HUD's units, its words so large */
#define GLASSED_MAP_COMPACT_UNDER 0.75f
#define GLASSED_MAP_COMPACT_MARGIN 8.0f
#define GLASSED_MAP_COMPACT_COLUMN 140.0f
#define GLASSED_MAP_COMPACT_TEXT 0.72f
#define GLASSED_MAP_COMPACT_SCALE 0.7f
#define GLASSED_MAP_COMPACT_KEY_TEXT 0.6f
#define GLASSED_MAP_COMPACT_KEY_ROW 12.0f

/* the markers' sizes, their longer side (the panel's units) */
#define GLASSED_MAP_YOU 22.0f
#define GLASSED_MAP_MATE 20.0f
#define GLASSED_MAP_SPRITE 17.0f
/* a called beacon's beat, and how much larger it grows at its height */
#define GLASSED_MAP_BEAT_MILLISECONDS 1200
#define GLASSED_MAP_BEAT_GROWTH 0.35f
/* a line's width, a dash and the gap after it, the room about a marker
that the lines leave */
#define GLASSED_MAP_LINE_WIDTH 2.0f
#define GLASSED_MAP_DASH 6.0f
#define GLASSED_MAP_DASH_GAP 4.0f
#define GLASSED_MAP_LINE_ROOM 2.0f
/* the words' sizes in the whole panel, 1 the HUD's font's own: the title's,
the column's; and the map's beside the column's */
#define GLASSED_MAP_TITLE_TEXT 1.1f
#define GLASSED_MAP_COLUMN_TEXT 0.74f
#define GLASSED_MAP_SMALL_TEXT 0.97f

#define GLASSED_MAP_PALE 0x00AAD5FFUL
#define GLASSED_MAP_TEXT 0x0075BAFFUL
#define GLASSED_MAP_RED 0x00FF552BUL
#define GLASSED_MAP_GREY 0x0092A8BCUL
#define GLASSED_MAP_DARK 0x00060C18UL
/* (the glassed ground as the red over the island comes out: the key's) */
#define GLASSED_MAP_GROUND 0x006B5A60UL
/* the panel's fill, its top to its foot; its header and footer, darker */
#define GLASSED_MAP_FILL_TOP 0xF4101E32UL
#define GLASSED_MAP_FILL_FOOT 0xF4060C18UL
#define GLASSED_MAP_FILL_BAND 0x90000000UL

/* a press let go of sooner is a tap (the map waits for so long), and the
next press comes this soon after one to have the scores up; seconds */
#define GLASSED_MAP_TAP_SECONDS 0.2f
#define GLASSED_MAP_TAP_AGAIN_SECONDS 0.3f

#define GLASSED_MAP_METRES 3.048f
/* a way to safe ground goes so far past the surge (world units, as the
HUD's) */
#define GLASSED_MAP_SAFE_MARGIN 3.0f
/* (a sweep that ends here takes the last of the land) */
#define GLASSED_MAP_LAST_TARGET 0.9999f
/* it is looked for again once the player has gone so far (world units), and
what is found then is the same place moved along with them if it is so close
to the last (world units, and a part of the way); one farther from it is
taken only when nearer by so much (a part of the way, and world units): the
way does not turn back and forth between two as near. A player farther than
so from where they last looked (the map shut for a while, a respawn) starts
afresh */
#define GLASSED_MAP_REFUGE_STEP 0.5f
#define GLASSED_MAP_REFUGE_AFRESH 1.5f
#define GLASSED_MAP_REFUGE_ALONG 0.05f
#define GLASSED_MAP_REFUGE_ALONG_BY 1.0f
#define GLASSED_MAP_REFUGE_NEARER 1.1f
#define GLASSED_MAP_REFUGE_NEARER_BY 2.0f
#define GLASSED_MAP_PI 3.14159265f

/* the waypoints' kinds (hud_nav_points.c): on the screen, off it (the
arrow, which points down) */
#define GLASSED_MAP_WAYPOINT_ON_SCREEN 0
#define GLASSED_MAP_WAYPOINT_OFF_SCREEN 1

/* the surge's clock flashes under this many seconds */
#define GLASSED_MAP_CLOCK_FLASH 10

/* the most places the lines leave room about: each marker, the beam and its
word */
#define GLASSED_MAP_GAPS (GLASSED_SCREEN_MAXIMUM_MARKERS + 2)

/* a place's name keeps so far from what stands on the map, and stays where
it is until it is touched; one that a player passes is this faint at the
least, clearing over so many units */
#define GLASSED_MAP_NAME_ROOM 3.0f
#define GLASSED_MAP_NAME_ALPHA 0.9f
#define GLASSED_MAP_NAME_PASSED 0.65f
#define GLASSED_MAP_NAME_CLEARING 12.0f
#define GLASSED_MAP_MOST_NAMES 16
#define GLASSED_MAP_LABELS (GLASSED_SCREEN_MAXIMUM_MARKERS + 1 + GLASSED_MAP_MOST_NAMES)

/* ---------- the islands' titles and their places' names (at world
places; in two lines where the second is given) */

struct glassed_map_name
{
	real x, y;
	wchar_t const *line;
	wchar_t const *line_below;
};

static struct glassed_map_name const glassed_map_b30[] =
{
	{ -62.0f, 22.0f, L"LANDING", L"BEACH" },
	{ -60.0f, -12.0f, L"THE OUTPOST", NULL },
	{ -24.0f, 58.0f, L"NORTH BEACH", NULL },
	{ -6.5f, 45.0f, L"SECURITY", L"DOME" },
	{ 4.0f, 3.0f, L"THE VALLEY", NULL },
	{ 27.0f, 31.0f, L"THE LID", NULL },
	{ -14.0f, -24.0f, L"THE MASSIF", NULL },
	{ 72.0f, 43.0f, L"NORTH-EAST", L"BEACH" },
	{ 90.0f, 1.0f, L"EAST", L"SPIT" },
	{ -28.0f, -67.0f, L"SOUTH BEACH", NULL },
	{ 52.0f, -13.0f, L"CARTOGRAPHER", L"GATE" },
};

static struct
{
	char const *map_name;
	wchar_t const *title;
	struct glassed_map_name const *names;
	short count;
} const glassed_map_islands[] =
{
	{ "b30", L"The Silent Cartographer", glassed_map_b30, NUMBEROF(glassed_map_b30) },
};

/* ---------- structures */

/* (hud_nav_points.c's; each HUD file keeps a copy of the HUD's own types) */
struct hud_waypoint_arrow
{
	char name[0x20];
	long unused0[2];
	unsigned long color;
	real opacity;
	real fade;
	short sequence_indices[3];
	short pad;
	long unused1[4];
	unsigned long flags;
	long unused2[6];
};

/* room taken on the map, the view's units: a marker's and its words', or a
name's */
struct glassed_map_label
{
	real x0, y0, x1, y1;
	boolean moves; /* a player's: a name under it stays */
};

/* what one view's drawing is done with */
struct glassed_map_view
{
	short local_player_index;
	real alpha;
	struct glassed_map_layout layout;
	struct glassed_map_box box;
	struct bitmap_data *island; /* NULL until it is made */
	real land_minimum[2];
	real land_maximum[2];
	/* the places the lines leave room about, and how much */
	short gap_count;
	real gap_x[GLASSED_MAP_GAPS];
	real gap_y[GLASSED_MAP_GAPS];
	real gap_radius[GLASSED_MAP_GAPS];
	short label_count;
	struct glassed_map_label labels[GLASSED_MAP_LABELS];
};

/* a waypoint's sprite: its arrow, its kind, and the part of its cell that
is drawn on (of 0 to 1: the cells have more room on one side than on the
other) */
struct glassed_map_sprite
{
	char const *name;
	short waypoint_type;
	real x0, y0, x1, y1;
};

static struct glassed_map_sprite const glassed_map_arrow =
	{ "default", GLASSED_MAP_WAYPOINT_OFF_SCREEN, 0.03f, 0.03f, 0.47f, 0.735f };
static struct glassed_map_sprite const glassed_map_beacon =
	{ "target_blue", GLASSED_MAP_WAYPOINT_ON_SCREEN, 0.09f, 0.09f, 0.91f, 0.853f };
static struct glassed_map_sprite const glassed_map_skull =
	{ "ball_red", GLASSED_MAP_WAYPOINT_ON_SCREEN, 0.09f, 0.118f, 0.91f, 0.823f };
static struct glassed_map_sprite const glassed_map_crown =
	{ "crown_red", GLASSED_MAP_WAYPOINT_ON_SCREEN, 0.09f, 0.059f, 0.91f, 0.706f };
static struct glassed_map_sprite const glassed_map_pod =
	{ "default", GLASSED_MAP_WAYPOINT_ON_SCREEN, 0.03f, 0.03f, 0.882f, 0.765f };

/* where a name may go from its own place (the panel's units), the nearest
first */
static real const glassed_map_name_moves[][2] =
{
	{ 0.0f, 0.0f }, { 0.0f, -12.0f }, { 0.0f, 12.0f }, { -14.0f, 0.0f }, { 14.0f, 0.0f }, { 0.0f, -20.0f },
	{ 0.0f, 20.0f }, { -18.0f, -14.0f }, { 18.0f, -14.0f }, { -18.0f, 14.0f }, { 18.0f, 14.0f }, { -28.0f, 0.0f },
	{ 28.0f, 0.0f }, { 0.0f, -28.0f }, { 0.0f, 28.0f }, { -30.0f, -20.0f }, { 30.0f, -20.0f }, { -30.0f, 20.0f },
	{ 30.0f, 20.0f }, { -42.0f, 0.0f }, { 42.0f, 0.0f }, { 0.0f, -38.0f }, { 0.0f, 38.0f }, { -44.0f, -28.0f },
	{ 44.0f, -28.0f }, { -44.0f, 28.0f }, { 44.0f, 28.0f }, { -56.0f, 0.0f }, { 56.0f, 0.0f },
};

/* ---------- globals */

/* where each view's names are (glassed_map_name_moves), so that they stay */
static short glassed_map_name_at[MAXIMUM_LOCAL_PLAYERS][GLASSED_MAP_MOST_NAMES];

/* each view's map while it is up: the frame it was last drawn in
(render.frame_index) and how far up; and, where the log has it
(glassed_map_logs), the frames it was up and what they took of the game's
thread */
static struct
{
	long frame_index;
	real alpha;
	unsigned long frames;
	unsigned long time; /* microseconds */
	unsigned long most;
} glassed_map_held[MAXIMUM_LOCAL_PLAYERS];

/* each local player's scoreboard control */
static struct glassed_map_press glassed_map_presses[MAXIMUM_LOCAL_PLAYERS];

/* each local player's nearest safe ground (glassed_map_safe_way): where they
stood when it was looked for, and the sweep's end it is safe from */
static struct
{
	boolean found;
	real target;
	real_point2d from;
	real_point2d place;
} glassed_map_refuges[MAXIMUM_LOCAL_PLAYERS];

/* ---------- the rules (pure) */

boolean glassed_map_shown(
	boolean glassed,
	short phase)
{
	return glassed && phase > ROYALE_PHASE_NONE && phase < ROYALE_PHASE_RESULTS;
}

short glassed_map_safety(
	boolean everything,
	real target,
	real depth,
	real target_depth)
{
	if (everything)
		return _glassed_map_safety_glassed;
	/* (the next surge lands on the last of the land) */
	if (target >= GLASSED_MAP_LAST_TARGET)
		return _glassed_map_safety_nowhere;
	/* (safe: past where the next surge lands) */
	return depth > 0.0f || target_depth > 0.0f ? _glassed_map_safety_away : _glassed_map_safety_here;
}

void glassed_map_press_update(
	struct glassed_map_press *press,
	boolean held,
	real seconds)
{
	if (held == press->held)
		press->seconds += seconds;
	else
	{
		/* (pressed: again soon after a tap, the scores; else the map once it
		is too long for a tap, or at once where the map is still up) */
		if (!held)
			press->tapped = press->seconds < GLASSED_MAP_TAP_SECONDS;
		else if (press->tapped && press->seconds + seconds <= GLASSED_MAP_TAP_AGAIN_SECONDS)
			press->shows = _glassed_map_shows_scores;
		else if (press->shows == _glassed_map_shows_scores)
			press->shows = _glassed_map_shows_nothing;
		press->held = held;
		press->seconds = 0.0f;
	}
	if (held && press->shows == _glassed_map_shows_nothing && press->seconds >= GLASSED_MAP_TAP_SECONDS)
		press->shows = _glassed_map_shows_map;
}

long glassed_map_fire_metres(
	real ring_x,
	real ring_y,
	real radius,
	real x,
	real y)
{
	real away = sqrtf((x - ring_x) * (x - ring_x) + (y - ring_y) * (y - ring_y)) - radius;

	return (long)(PIN(away, 0.0f, 3000.0f) * GLASSED_MAP_METRES + 0.5f);
}

void glassed_map_layout_make(
	real view_width,
	real view_height,
	real box_width,
	real box_height,
	struct glassed_map_layout *layout)
{
	real scale = MIN(view_width / 640.0f, view_height / 480.0f);
	real margin = GLASSED_MAP_COMPACT_MARGIN;
	real x, y, width, height;

	layout->compact = scale < GLASSED_MAP_COMPACT_UNDER;
	if (layout->compact)
	{
		layout->scale = GLASSED_MAP_COMPACT_SCALE;
		layout->text = GLASSED_MAP_COMPACT_TEXT;
		layout->units_per_world = MIN((view_width - GLASSED_MAP_COMPACT_COLUMN - 5.0f * margin) / box_width,
			(view_height - 4.0f * margin) / box_height);
		width = box_width * layout->units_per_world;
		height = box_height * layout->units_per_world;
		layout->x0 = 0.5f * (view_width - width - GLASSED_MAP_COMPACT_COLUMN - 3.0f * margin);
		layout->y0 = 0.5f * (view_height - height - 2.0f * margin);
		layout->x1 = layout->x0 + width + GLASSED_MAP_COMPACT_COLUMN + 3.0f * margin;
		layout->y1 = layout->y0 + height + 2.0f * margin;
		layout->map_x0 = layout->x0 + margin;
		layout->map_y0 = layout->y0 + margin;
		layout->column_x0 = layout->map_x0 + width + margin;
		layout->column_x1 = layout->column_x0 + GLASSED_MAP_COMPACT_COLUMN;
		layout->column_y = layout->map_y0;
	}
	else
	{
		x = 0.5f * (view_width - 640.0f * scale);
		y = 0.5f * (view_height - 480.0f * scale);
		layout->scale = scale;
		layout->text = GLASSED_MAP_COLUMN_TEXT * scale;
		layout->x0 = x + GLASSED_MAP_PANEL_X0 * scale;
		layout->y0 = y + GLASSED_MAP_PANEL_Y0 * scale;
		layout->x1 = x + GLASSED_MAP_PANEL_X1 * scale;
		layout->y1 = y + GLASSED_MAP_PANEL_Y1 * scale;
		layout->units_per_world = scale * MIN((GLASSED_MAP_ROOM_X1 - GLASSED_MAP_ROOM_X0) / box_width,
			(GLASSED_MAP_ROOM_Y1 - GLASSED_MAP_ROOM_Y0) / box_height);
		width = box_width * layout->units_per_world;
		height = box_height * layout->units_per_world;
		layout->map_x0 = x + 0.5f * ((GLASSED_MAP_ROOM_X0 + GLASSED_MAP_ROOM_X1) * scale - width);
		layout->map_y0 = y + 0.5f * ((GLASSED_MAP_ROOM_Y0 + GLASSED_MAP_ROOM_Y1) * scale - height);
		layout->column_x0 = x + GLASSED_MAP_COLUMN_X0 * scale;
		layout->column_x1 = x + GLASSED_MAP_COLUMN_X1 * scale;
		layout->column_y = y + GLASSED_MAP_COLUMN_Y * scale;
	}
	layout->map_x1 = layout->map_x0 + width;
	layout->map_y1 = layout->map_y0 + height;
}

/* ---------- drawing helpers: colours, quads, words, sprites */

/* a colour with an alpha, faded as the screen is */
static pixel32 glassed_map_color(
	struct glassed_map_view const *view,
	pixel32 color,
	real alpha)
{
	return ((pixel32)(PIN(alpha * view->alpha, 0.0f, 1.0f) * 255.0f + 0.5f) << 24) | (color & 0x00FFFFFFUL);
}

/* the same for a colour with an alpha of its own */
static pixel32 glassed_map_faded(
	struct glassed_map_view const *view,
	pixel32 color)
{
	return glassed_map_color(view, color, (real)(color >> 24) / 255.0f);
}

/* a quadrilateral of a texture (its corners clockwise from the top left,
the view's units, at u, v of it) */
static void glassed_map_quad(
	struct bitmap_data *bitmap,
	real const x[4],
	real const y[4],
	real const u[4],
	real const v[4],
	pixel32 color)
{
	struct rasterizer_dynamic_screen_geometry_parameters parameters;
	struct dynamic_screen_vertex vertices[4];
	short index;

	for (index = 0; index < 4; index++)
	{
		/* (where the screen's unit 0 falls is the Xbox's pixels' centres,
		menu_shapes.c) */
		vertices[index].position.x = x[index] + 0.5f;
		vertices[index].position.y = y[index] + 0.5f;
		vertices[index].texture_coordinates.x = u[index];
		vertices[index].texture_coordinates.y = v[index];
		vertices[index].color = color;
	}
	memset(&parameters, 0, sizeof(parameters));
	parameters.map[0] = bitmap;
	parameters.map_texture_scale[0].i = parameters.map_texture_scale[0].j = 1.0f;
	parameters.map_scale[0].i = parameters.map_scale[0].j = 1.0f;
	rasterizer_globals.current_lock_operation = _rasterizer_lock_cinematics;
	rasterizer_psuedo_dynamic_screen_quad_draw(&parameters, vertices);
	rasterizer_globals.current_lock_operation = _rasterizer_lock_none;
}

/* the map filled with a texture's part from its top left */
static void glassed_map_fill(
	struct glassed_map_view const *view,
	struct bitmap_data *bitmap,
	real across,
	real down)
{
	struct glassed_map_layout const *layout = &view->layout;
	real x[4], y[4], u[4], v[4];

	x[0] = x[3] = layout->map_x0;
	x[1] = x[2] = layout->map_x1;
	y[0] = y[1] = layout->map_y0;
	y[2] = y[3] = layout->map_y1;
	u[0] = u[3] = v[0] = v[1] = 0.0f;
	u[1] = u[2] = across;
	v[2] = v[3] = down;
	glassed_map_quad(bitmap, x, y, u, v, glassed_map_color(view, 0x00FFFFFFUL, 1.0f));
}

/* a straight line, its edges soft */
static void glassed_map_line(
	struct glassed_map_view const *view,
	real x0,
	real y0,
	real x1,
	real y1,
	pixel32 color)
{
	real top, bottom;
	struct bitmap_data *cut = glassed_map_line_cut(&top, &bottom);
	real dx = x1 - x0, dy = y1 - y0;
	real length = sqrtf(dx * dx + dy * dy);
	real x[4], y[4], u[4], v[4];
	real half;

	if (!cut || length <= 0.0f)
		return;
	/* (half its width to each side, and half its soft edge) */
	half = 0.6f * GLASSED_MAP_LINE_WIDTH * view->layout.scale / length;
	dx *= half;
	dy *= half;
	x[0] = x0 + dy;
	y[0] = y0 - dx;
	x[1] = x1 + dy;
	y[1] = y1 - dx;
	x[2] = x1 - dy;
	y[2] = y1 + dx;
	x[3] = x0 - dy;
	y[3] = y0 + dx;
	u[0] = u[1] = u[2] = u[3] = 0.5f;
	v[0] = v[1] = top;
	v[2] = v[3] = bottom;
	glassed_map_quad(cut, x, y, u, v, color);
}

/* the HUD's font's line's height at a size (1 its own) */
static real glassed_map_text_height(
	real size)
{
	struct font_header const *font = font_definition_get(hud_get_font_index());

	return (real)(font->ascending_height + font->descending_height) * size;
}

/* a line of words' width at a size */
static real glassed_map_text_width(
	real size,
	wchar_t const *text)
{
	static real_argb_color const white = { 1.0f, 1.0f, 1.0f, 1.0f };
	rectangle2d bounds, letters, cursor;

	set_rectangle2d(&bounds, 0, 0, 2000, 64);
	draw_string_set_draw_mode(hud_get_font_index(), NONE, 0, 0, &white);
	draw_unicode_string_compute_bounds(&bounds, text, &letters, &cursor);
	return (real)(letters.x1 - letters.x0) * size;
}

/* a line of words from x, y (the view's units) in so much width (smaller
where it would not fit), justified in it (0 left, 1 right, 2 centered) */
static void glassed_map_text(
	struct glassed_map_view const *view,
	real x,
	real y,
	real width,
	short justification,
	real size,
	pixel32 color,
	real alpha,
	wchar_t const *text)
{
	long font_index = hud_get_font_index();
	rectangle2d bounds, letters, cursor;
	real_argb_color text_color;

	if (!text[0] || width <= 0.0f)
		return;
	pixel32_to_real_argb_color(color | 0xFF000000UL, &text_color);
	text_color.alpha = alpha * view->alpha;
	bounds.x0 = (short)floorf(x + 0.5f);
	bounds.y0 = (short)floorf(y + 0.5f);
	bounds.x1 = (short)(bounds.x0 + 2000);
	bounds.y1 = (short)(bounds.y0 + 64);
	draw_string_set_draw_mode(font_index, NONE, 0, 0, &text_color);
	draw_unicode_string_compute_bounds(&bounds, text, &letters, &cursor);
	size = MIN(size, width / (real)MAX(letters.x1 - letters.x0 + 1, 1));
	bounds.x1 = (short)(bounds.x0 + (short)(width / size) + 1);
	draw_string_set_draw_mode(font_index, NONE, justification, 0, &text_color);
	rasterizer_text_set_scale(size, (real)bounds.x0, (real)bounds.y0);
	rasterizer_draw_unicode_string(&bounds, NULL, NULL, 0, text);
	rasterizer_text_set_scale(1.0f, 0.0f, 0.0f);
}

/* a waypoint's sprite, its middle at x, y, its longer side so long, turned
clockwise */
static void glassed_map_sprite_draw(
	struct glassed_map_sprite const *sprite,
	real x,
	real y,
	real size,
	real turn,
	pixel32 color)
{
	short nav_index = hud_find_nav_point_quietly(sprite->name);
	struct hud_waypoint_arrow *arrow;
	struct bitmap_data const *bitmap = NULL;
	real_rectangle2d const *clip = NULL;
	real width, height, scale, off_x, off_y;
	point2d corner;

	if (nav_index == NONE || hud_globals->waypoint.arrow_bitmap.index == NONE)
		return;
	arrow = TAG_BLOCK_GET_ELEMENT(&hud_globals->waypoint.arrows, nav_index, struct hud_waypoint_arrow);
	hud_retrieve_bitmap_and_bounding_rect(hud_globals->waypoint.arrow_bitmap.index,
		arrow->sequence_indices[sprite->waypoint_type], 0, &bitmap, &clip);
	if (!bitmap || !clip || !_texture_cache_bitmap_get_hardware_format((struct bitmap_data *)bitmap, FALSE, TRUE))
		return;
	width = bitmap->width * (clip->x1 - clip->x0);
	height = bitmap->height * (clip->y1 - clip->y0);
	if (width <= 0.0f || height <= 0.0f)
		return;
	scale = size / MAX(width * (sprite->x1 - sprite->x0), height * (sprite->y1 - sprite->y0));
	/* (turned about its cell's middle: what is drawn on it is put there) */
	off_x = (0.5f * (sprite->x0 + sprite->x1) - 0.5f) * width * scale;
	off_y = (0.5f * (sprite->y0 + sprite->y1) - 0.5f) * height * scale;
	hud_draw_mark_begin(x - off_x * cosf(turn) + off_y * sinf(turn), y - off_x * sinf(turn) - off_y * cosf(turn),
		&corner);
	hud_draw_bitmap_direct(bitmap, _hud_anchor_center, &corner, clip, scale, turn, color, FALSE);
	hud_draw_mark_end();
}

/* the teammate triangle, in its own green, its middle at x, y, so wide */
static void glassed_map_triangle(
	struct glassed_map_view const *view,
	real x,
	real y,
	real size)
{
	long bitmap_group = interface_get_tag_index(_interface_bitmap_multiplayer_hud);
	struct bitmap_data *bitmap = bitmap_group != NONE ? bitmap_group_get_bitmap_from_sequence(bitmap_group, 0, 0) : NULL;
	point2d corner;
	real scale;

	if (!bitmap || bitmap->width <= 0 || !_texture_cache_bitmap_get_hardware_format(bitmap, FALSE, TRUE))
		return;
	/* (the triangle is 36 of its picture's 64 across, its middle 11 of its
	32 down) */
	scale = size / (0.5625f * (real)bitmap->width);
	hud_draw_mark_begin(x - (0.516f * (real)bitmap->width - (real)bitmap->registration_point.x) * scale,
		y - (0.344f * (real)bitmap->height - (real)bitmap->registration_point.y) * scale, &corner);
	interface_draw_bitmap(bitmap, &corner, NULL, scale, 0.0f, view->alpha);
	hud_draw_mark_end();
}

/* the waypoints' arrow's turn to point a way over the map */
static real glassed_map_turn(
	real across,
	real down)
{
	return atan2f(down, across) - 0.5f * GLASSED_MAP_PI;
}

/* ---------- places in the view */

static void glassed_map_world_point(
	struct glassed_map_view const *view,
	real x,
	real y,
	real *view_x,
	real *view_y)
{
	*view_x = view->layout.map_x0 + (x - view->box.x0) * view->layout.units_per_world;
	*view_y = view->layout.map_y0 + (view->box.y1 - y) * view->layout.units_per_world;
}

/* (the map model's) the place itself, on the map or off it */
static void glassed_map_model_point(
	struct glassed_map_view const *view,
	real u,
	real v,
	real *view_x,
	real *view_y)
{
	real across, down;

	glassed_map_place(view->land_minimum, view->land_maximum, &view->box, u, v, &across, &down);
	*view_x = view->layout.map_x0 + across * (view->layout.map_x1 - view->layout.map_x0);
	*view_y = view->layout.map_y0 + down * (view->layout.map_y1 - view->layout.map_y0);
}

/* (a marker's) kept on the map: the Pelican comes from over the sea, and the
ride's player with it */
static void glassed_map_keep(
	struct glassed_map_view const *view,
	real *x,
	real *y)
{
	struct glassed_map_layout const *layout = &view->layout;
	real inset = 0.5f * GLASSED_MAP_SPRITE * layout->scale;

	*x = PIN(*x, layout->map_x0 + inset, layout->map_x1 - inset);
	*y = PIN(*y, layout->map_y0 + inset, layout->map_y1 - inset);
}

static void glassed_map_gap_add(
	struct glassed_map_view *view,
	real x,
	real y,
	real height)
{
	if (view->gap_count >= GLASSED_MAP_GAPS)
		return;
	view->gap_x[view->gap_count] = x;
	view->gap_y[view->gap_count] = y;
	view->gap_radius[view->gap_count] = (0.5f * height + GLASSED_MAP_LINE_ROOM) * view->layout.scale;
	view->gap_count++;
}

static void glassed_map_label_add(
	struct glassed_map_view *view,
	real x0,
	real y0,
	real x1,
	real y1,
	boolean moves)
{
	struct glassed_map_label *label = &view->labels[view->label_count];

	if (view->label_count >= GLASSED_MAP_LABELS)
		return;
	label->x0 = x0;
	label->y0 = y0;
	label->x1 = x1;
	label->y1 = y1;
	label->moves = moves;
	view->label_count++;
}

/* the least room between a name, its middle at x, y, and the labels that
move or those that do not (under 0: over one) */
static real glassed_map_name_room(
	struct glassed_map_view const *view,
	real x,
	real y,
	real half,
	real tall,
	boolean moves)
{
	real least = 1000.0f;
	short index;

	for (index = 0; index < view->label_count; index++)
	{
		struct glassed_map_label const *label = &view->labels[index];
		real across = MAX(label->x0 - (x + half), (x - half) - label->x1);
		real down = MAX(label->y0 - (y + tall), (y - tall) - label->y1);

		if (label->moves == moves)
			least = MIN(least, MAX(across, down));
	}
	return least;
}

/* where a name is put (glassed_map_name_moves), half and tall half its
size: where it was while nothing that stands touches it there, else the
nearest place with room about it; its middle moved there */
static short glassed_map_name_place(
	struct glassed_map_view const *view,
	short was,
	real *x,
	real *y,
	real half,
	real tall)
{
	struct glassed_map_layout const *layout = &view->layout;
	real scale = layout->scale;
	short result = was;
	short index;

	for (index = -1; index < (short)NUMBEROF(glassed_map_name_moves); index++)
	{
		short move = index < 0 ? was : index;
		real to_x = *x + glassed_map_name_moves[move][0] * scale;
		real to_y = *y + glassed_map_name_moves[move][1] * scale;

		if (to_x - half < layout->map_x0 || to_x + half > layout->map_x1 || to_y - tall < layout->map_y0 ||
			to_y + tall > layout->map_y1)
		{
			continue;
		}
		if (glassed_map_name_room(view, to_x, to_y, half, tall, FALSE) >= (index < 0 ? 0.0f : GLASSED_MAP_NAME_ROOM * scale))
		{
			result = move;
			break;
		}
	}
	*x += glassed_map_name_moves[result][0] * scale;
	*y += glassed_map_name_moves[result][1] * scale;
	return result;
}

/* ---------- the fire */

/* a line may be drawn here: on the map, and clear of the markers */
static boolean glassed_map_line_open(
	struct glassed_map_view const *view,
	real x,
	real y)
{
	struct glassed_map_layout const *layout = &view->layout;
	short index;

	if (x < layout->map_x0 || x > layout->map_x1 || y < layout->map_y0 || y > layout->map_y1)
		return FALSE;
	for (index = 0; index < view->gap_count; index++)
	{
		real dx = x - view->gap_x[index], dy = y - view->gap_y[index];

		if (dx * dx + dy * dy < view->gap_radius[index] * view->gap_radius[index])
			return FALSE;
	}
	return TRUE;
}

/* a ring's part on the map, whole or dashed: walked a unit at a time, and
drawn in straight pieces as long as its curve allows */
static void glassed_map_ring(
	struct glassed_map_view const *view,
	real center_x,
	real center_y,
	real radius,
	boolean dashed,
	pixel32 color)
{
	real scale = view->layout.scale;
	real longest = MAX(sqrtf(radius), 2.0f);
	real cosine, sine, way_x = 1.0f, way_y = 0.0f;
	real from_x = 0.0f, from_y = 0.0f, to_x = 0.0f, to_y = 0.0f;
	real run = -1.0f; /* the piece's length so far, under 0 for none begun */
	long count = (long)(2.0f * GLASSED_MAP_PI * radius) + 1;
	long index;

	if (radius < 1.0f)
		return;
	cosine = cosf(1.0f / radius);
	sine = sinf(1.0f / radius);
	for (index = 0; index <= count; index++)
	{
		real x = center_x + way_x * radius, y = center_y + way_y * radius;
		real next = way_x * cosine - way_y * sine;
		boolean open = index < count && glassed_map_line_open(view, x, y) && (!dashed ||
			fmodf((real)index, (GLASSED_MAP_DASH + GLASSED_MAP_DASH_GAP) * scale) < GLASSED_MAP_DASH * scale);

		way_y = way_x * sine + way_y * cosine;
		way_x = next;
		if (open && run >= 0.0f)
		{
			to_x = x;
			to_y = y;
			run += 1.0f;
		}
		if (run > 0.0f && (!open || run >= longest))
		{
			glassed_map_line(view, from_x, from_y, to_x, to_y, color);
			run = -1.0f;
		}
		if (!open)
			run = -1.0f;
		else if (run < 0.0f)
		{
			from_x = x;
			from_y = y;
			run = 0.0f;
		}
	}
}

/* the arrow to the beam, at the map's edge where its point is off the map */
static void glassed_map_beam_arrow(
	struct glassed_map_view const *view,
	real ring_x,
	real ring_y,
	real *arrow_x,
	real *arrow_y,
	real *turn)
{
	struct glassed_map_layout const *layout = &view->layout;
	real inset = 0.7f * GLASSED_MAP_SPRITE * layout->scale;
	real middle_x = 0.5f * (layout->map_x0 + layout->map_x1);
	real middle_y = 0.5f * (layout->map_y0 + layout->map_y1);
	real dx = ring_x - middle_x, dy = ring_y - middle_y;
	real part = 1.0f;

	if (fabsf(dx) > 0.0f)
		part = MIN(part, (0.5f * (layout->map_x1 - layout->map_x0) - inset) / fabsf(dx));
	if (fabsf(dy) > 0.0f)
		part = MIN(part, (0.5f * (layout->map_y1 - layout->map_y0) - inset) / fabsf(dy));
	*arrow_x = middle_x + dx * part;
	*arrow_y = middle_y + dy * part;
	*turn = glassed_map_turn(dx, dy);
}

/* ---------- the parts */

static void glassed_map_panel(
	struct glassed_map_view const *view)
{
	struct glassed_map_layout const *layout = &view->layout;
	real scale = layout->scale;
	real edge = 2.0f * scale;
	real header = layout->y0 + (GLASSED_MAP_PANEL_HEADER - GLASSED_MAP_PANEL_Y0) * scale;
	real footer = layout->y0 + (GLASSED_MAP_PANEL_FOOTER - GLASSED_MAP_PANEL_Y0) * scale;
	pixel32 blue = glassed_map_color(view, GLASSED_MAP_BLUE, 1.0f);
	pixel32 band = glassed_map_faded(view, GLASSED_MAP_FILL_BAND);

	menu_shape_shaded_box(layout->x0, layout->y0, layout->x1, layout->y1, GLASSED_MAP_RADIUS * scale, edge,
		glassed_map_faded(view, GLASSED_MAP_FILL_TOP), glassed_map_faded(view, GLASSED_MAP_FILL_FOOT), blue);
	if (layout->compact)
		return;
	menu_shape_rounded_box_band(layout->x0 + edge, layout->y0 + edge, layout->x1 - edge, layout->y1 - edge,
		GLASSED_MAP_RADIUS * scale - edge, 0.0f, band, 0, layout->y0, header, 0.0f, 0.0f);
	menu_shape_rounded_box_band(layout->x0 + edge, layout->y0 + edge, layout->x1 - edge, layout->y1 - edge,
		GLASSED_MAP_RADIUS * scale - edge, 0.0f, band, 0, footer, layout->y1, 0.0f, 0.0f);
	menu_shape_rounded_box(layout->x0 + edge, header, layout->x1 - edge, header + scale, 0.0f, 0.0f, blue, 0);
	menu_shape_rounded_box(layout->x0 + edge, footer, layout->x1 - edge, footer + scale, 0.0f, 0.0f, blue, 0);
}

/* the places' names: the glassed ones grey, each clear of what stands on
the map, and fainter while a player passes over it */
static void glassed_map_names(
	struct glassed_map_view *view,
	struct glassed_map_name const *names,
	short count,
	struct glassed_screen_model const *model,
	real ring_x,
	real ring_y)
{
	struct glassed_map_layout const *layout = &view->layout;
	real size = GLASSED_MAP_SMALL_TEXT * layout->text;
	real height = glassed_map_text_height(size);
	real radius = model->radius * layout->units_per_world;
	short index;

	for (index = 0; index < MIN(count, GLASSED_MAP_MOST_NAMES); index++)
	{
		struct glassed_map_name const *name = &names[index];
		real half = glassed_map_text_width(size, name->line);
		real tall = name->line_below ? height : 0.5f * height;
		short *at = &glassed_map_name_at[view->local_player_index][index];
		real alpha;
		boolean glassed;
		pixel32 color;
		real x, y;

		if (name->line_below)
			half = MAX(half, glassed_map_text_width(size, name->line_below));
		half = 0.5f * half + layout->scale;
		glassed_map_world_point(view, name->x, name->y, &x, &y);
		glassed = model->fire == GLASSED_SCREEN_FIRE_ALL || (model->fire == GLASSED_SCREEN_FIRE_RING &&
			(x - ring_x) * (x - ring_x) + (y - ring_y) * (y - ring_y) < radius * radius);
		color = glassed ? GLASSED_MAP_GREY : GLASSED_MAP_PALE;
		x = PIN(x, layout->map_x0 + half, layout->map_x1 - half);
		*at = glassed_map_name_place(view, *at, &x, &y, half, tall);
		alpha = glassed_map_name_room(view, x, y, half, tall, TRUE) / (GLASSED_MAP_NAME_CLEARING * layout->scale);
		alpha = GLASSED_MAP_NAME_PASSED + (GLASSED_MAP_NAME_ALPHA - GLASSED_MAP_NAME_PASSED) * PIN(alpha, 0.0f, 1.0f);
		glassed_map_label_add(view, x - half, y - tall, x + half, y + tall, FALSE);
		glassed_map_text(view, x - 150.0f, y - tall, 300.0f, 2, size, color, alpha, name->line);
		if (name->line_below)
			glassed_map_text(view, x - 150.0f, y, 300.0f, 2, size, color, alpha, name->line_below);
	}
}

/* where a called beacon is in its beat, 0 to 1 and back over
GLASSED_MAP_BEAT_MILLISECONDS */
static real glassed_map_beat(
	unsigned long milliseconds)
{
	real part = (real)(milliseconds % GLASSED_MAP_BEAT_MILLISECONDS) / (real)GLASSED_MAP_BEAT_MILLISECONDS;

	return 0.5f - 0.5f * cosf(2.0f * GLASSED_MAP_PI * part);
}

/* a marker's own picture, its middle at x, y */
static void glassed_map_marker(
	struct glassed_map_view const *view,
	struct glassed_screen_marker const *marker,
	real x,
	real y)
{
	real scale = view->layout.scale;
	real height = GLASSED_MAP_SPRITE * scale;
	pixel32 color;
	real beat;
	real turn;
	short index;

	switch (marker->kind)
	{
	case GLASSED_SCREEN_MARKER_YOU:
		/* (over anything: the sprite's inside is thin, so dark under it
		first, and its own colour twice) */
		turn = glassed_map_turn(cosf(marker->facing), -sinf(marker->facing));
		for (index = 0; index < 5; index++)
		{
			glassed_map_sprite_draw(&glassed_map_arrow, x, y, (index < 3 ? GLASSED_MAP_YOU + 3.0f : GLASSED_MAP_YOU) * scale,
				turn, glassed_map_color(view, index < 3 ? GLASSED_MAP_DARK : GLASSED_MAP_BLUE, 1.0f));
		}
		break;
	case GLASSED_SCREEN_MARKER_SQUAD:
		/* (downed: on and off, as the HUD's triangle over them) */
		if (!TEST_FLAG(marker->flags, GLASSED_SCREEN_SQUAD_DOWNED_BIT) || system_milliseconds() / 250 % 2 == 0)
			glassed_map_triangle(view, x, y, GLASSED_MAP_MATE * scale);
		break;
	case GLASSED_SCREEN_MARKER_BEACON:
		color = glassed_map_color(view, GLASSED_MAP_BLUE, 1.0f);
		beat = 0.0f;
		if (TEST_FLAG(marker->flags, GLASSED_SCREEN_BEACON_TAKEN_BIT))
			color = glassed_map_color(view, GLASSED_MAP_GREY, 0.8f);
		else if (TEST_FLAG(marker->flags, GLASSED_SCREEN_BEACON_CALLED_BIT))
			beat = glassed_map_beat(system_milliseconds());
		/* (a called beacon swells, and fades from blue to pale and back) */
		height *= 1.0f + GLASSED_MAP_BEAT_GROWTH * beat;
		glassed_map_sprite_draw(&glassed_map_beacon, x, y, height, 0.0f, color);
		if (beat > 0.0f)
			glassed_map_sprite_draw(&glassed_map_beacon, x, y, height, 0.0f, glassed_map_color(view, GLASSED_MAP_PALE, beat));
		break;
	case GLASSED_SCREEN_MARKER_GULAG:
		if (!TEST_FLAG(marker->flags, GLASSED_SCREEN_GULAG_CLOSED_BIT))
		{
			glassed_map_sprite_draw(&glassed_map_skull, x, y, height, 0.0f,
				glassed_map_color(view, GLASSED_MAP_RED, 1.0f));
			break;
		}
		/* (closed: crossed out) */
		color = glassed_map_color(view, GLASSED_MAP_RED, 1.0f);
		glassed_map_sprite_draw(&glassed_map_skull, x, y, height, 0.0f,
			glassed_map_color(view, GLASSED_MAP_GREY, 0.8f));
		glassed_map_line(view, x - 0.5f * height, y - 0.5f * height, x + 0.5f * height, y + 0.5f * height, color);
		glassed_map_line(view, x - 0.5f * height, y + 0.5f * height, x + 0.5f * height, y - 0.5f * height, color);
		break;
	case GLASSED_SCREEN_MARKER_POD:
		glassed_map_sprite_draw(&glassed_map_pod, x, y, height, 0.0f,
			glassed_map_color(view, GLASSED_MAP_NEXT, 1.0f));
		break;
	case GLASSED_SCREEN_MARKER_HUNTERS:
		glassed_map_sprite_draw(&glassed_map_crown, x, y, height, 0.0f,
			glassed_map_color(view, GLASSED_MAP_RED, 1.0f));
		break;
	case GLASSED_SCREEN_MARKER_PRIZE:
		/* (the pods' colour: a thing to take) */
		glassed_map_sprite_draw(&glassed_map_crown, x, y, height, 0.0f,
			glassed_map_color(view, GLASSED_MAP_NEXT, 1.0f));
		break;
	}
}

/* a marker's words go to its right, or its left by the map's east edge */
static boolean glassed_map_words_right(
	struct glassed_map_view const *view,
	real x)
{
	return x + (0.5f * GLASSED_MAP_SPRITE + 72.0f) * view->layout.scale < view->layout.map_x1;
}

/* the room a marker and its words take, the same whatever the words say */
static void glassed_map_marker_label(
	struct glassed_map_view *view,
	struct glassed_screen_marker const *marker,
	real x,
	real y)
{
	real scale = view->layout.scale;
	real half = 0.5f * GLASSED_MAP_SPRITE * scale;
	real words = 0.0f;
	boolean right = glassed_map_words_right(view, x);

	if (marker->kind == GLASSED_SCREEN_MARKER_POD || marker->kind == GLASSED_SCREEN_MARKER_HUNTERS ||
		marker->kind == GLASSED_SCREEN_MARKER_PRIZE || marker->kind == GLASSED_SCREEN_MARKER_SQUAD)
	{
		words = 62.0f * scale;
	}
	glassed_map_label_add(view, x - half - (right ? 0.0f : words), y - half, x + half + (right ? words : 0.0f), y + half,
		marker->kind == GLASSED_SCREEN_MARKER_YOU || marker->kind == GLASSED_SCREEN_MARKER_SQUAD);
}

/* the words beside a marker: a mate's name, a pod's count, the Hunters (the
first of its kind on the map, or not) */
static void glassed_map_marker_words(
	struct glassed_map_view const *view,
	struct glassed_screen_marker const *marker,
	wchar_t const *mate_name,
	boolean first,
	real x,
	real y)
{
	struct glassed_map_layout const *layout = &view->layout;
	real size = GLASSED_MAP_SMALL_TEXT * layout->text;
	real top = y - 0.5f * glassed_map_text_height(size);
	real beside = 0.5f * GLASSED_MAP_SPRITE * layout->scale + 2.0f;
	pixel32 color = GLASSED_MAP_TEXT;
	wchar_t text[40];

	switch (marker->kind)
	{
	case GLASSED_SCREEN_MARKER_SQUAD:
		usnprintf(text, NUMBEROF(text) - 1, L"%s", mate_name);
		if (TEST_FLAG(marker->flags, GLASSED_SCREEN_SQUAD_DOWNED_BIT))
		{
			usnprintf(text, NUMBEROF(text) - 1, L"%s  DOWNED", mate_name);
			color = GLASSED_MAP_RED;
		}
		break;
	case GLASSED_SCREEN_MARKER_POD:
		usnprintf(text, NUMBEROF(text) - 1, L"POD");
		if (marker->state == GLASSED_SCREEN_POD_FALLING)
			usnprintf(text, NUMBEROF(text) - 1, L"POD FALLING");
		else if (marker->state == GLASSED_SCREEN_POD_WAITING && marker->seconds != NONE)
			usnprintf(text, NUMBEROF(text) - 1, L"POD %d:%02d", marker->seconds / 60, marker->seconds % 60);
		color = GLASSED_MAP_NEXT;
		break;
	case GLASSED_SCREEN_MARKER_HUNTERS:
		/* (one word for the pair, the one's that lives) */
		if (!first)
			return;
		usnprintf(text, NUMBEROF(text) - 1, L"HUNTERS");
		color = GLASSED_MAP_RED;
		break;
	case GLASSED_SCREEN_MARKER_PRIZE:
		usnprintf(text, NUMBEROF(text) - 1, L"PRIZE");
		color = GLASSED_MAP_NEXT;
		break;
	default:
		return;
	}
	text[NUMBEROF(text) - 1] = 0;
	if (glassed_map_words_right(view, x))
		glassed_map_text(view, x + beside, top, layout->map_x1 - x - beside, 0, size, color, 1.0f, text);
	else
		glassed_map_text(view, layout->map_x0, top, x - beside - layout->map_x0, 1, size, color, 1.0f, text);
}

/* a row of the key is of something this match has for the viewer */
static boolean glassed_map_key_has(
	struct glassed_screen_model const *model,
	short kind)
{
	switch (kind)
	{
	case GLASSED_SCREEN_MARKER_SQUAD:
		return model->have_squadmate;
	case GLASSED_SCREEN_MARKER_BEACON:
	{
		/* (one with no squad-mate still has a called beacon on the map) */
		short index = 0;

		while (index < model->count && model->markers[index].kind != GLASSED_SCREEN_MARKER_BEACON)
			index++;
		return model->have_squadmate || index < model->count;
	}
	case GLASSED_SCREEN_MARKER_GULAG:
		return model->have_gulag;
	case GLASSED_SCREEN_MARKER_HUNTERS:
		return model->have_hunters;
	default:
		return TRUE;
	}
}

/* the key from y down: each picture as it is on the map, and what it is, for
what this match has for the viewer; how far down it goes */
static real glassed_map_key(
	struct glassed_map_view const *view,
	struct glassed_screen_model const *model,
	real y,
	real beam_turn)
{
	static struct
	{
		short kind;
		wchar_t const *name;
	} const rows[] =
	{
		{ GLASSED_SCREEN_MARKER_YOU, L"YOU" },
		{ GLASSED_SCREEN_MARKER_SQUAD, L"SQUAD-MATE" },
		{ GLASSED_SCREEN_MARKER_BEACON, L"PELICAN BEACON" },
		{ GLASSED_SCREEN_MARKER_GULAG, L"GULAG" },
		{ GLASSED_SCREEN_MARKER_POD, L"SUPPLY POD" },
		{ GLASSED_SCREEN_MARKER_HUNTERS, L"HUNTERS" },
		{ NONE, L"EDGE OF THE FIRE" },
		{ NONE, L"NEXT SURGE" },
		{ NONE, L"BURNING GROUND" },
		{ NONE, L"THE BEAM" },
	};
	struct glassed_map_layout const *layout = &view->layout;
	real scale = layout->scale;
	real size = layout->compact ? GLASSED_MAP_COMPACT_KEY_TEXT : layout->text;
	real tall = layout->compact ? GLASSED_MAP_COMPACT_KEY_ROW : GLASSED_MAP_KEY_ROW * scale;
	real half_height = 0.5f * glassed_map_text_height(size);
	real x = layout->column_x0;
	short count = 0;
	short index;

	for (index = 0; index < (short)NUMBEROF(rows); index++)
	{
		if (glassed_map_key_has(model, rows[index].kind))
			count++;
	}
	/* (none in a view too small for it: split screen's on a 4:3 screen) */
	if (y + tall * (real)count > layout->y1)
		return y;
	for (index = 0; index < (short)NUMBEROF(rows); index++)
	{
		real middle = y + 0.5f * tall;
		/* (while their prize lies there, the Hunters' row is the prize's) */
		boolean prize = rows[index].kind == GLASSED_SCREEN_MARKER_HUNTERS && model->have_prize;

		/* (the rows under one left out close up) */
		if (!glassed_map_key_has(model, rows[index].kind))
			continue;
		switch (index)
		{
		case 6:
			glassed_map_line(view, x + scale, middle, x + 17.0f * scale, middle,
				glassed_map_color(view, GLASSED_MAP_RED, 1.0f));
			break;
		case 7:
			glassed_map_line(view, x, middle, x + 7.0f * scale, middle, glassed_map_color(view, GLASSED_MAP_NEXT, 1.0f));
			glassed_map_line(view, x + 11.0f * scale, middle, x + 18.0f * scale, middle,
				glassed_map_color(view, GLASSED_MAP_NEXT, 1.0f));
			break;
		case 8:
			menu_shape_rounded_box(x + scale, middle - 6.0f * scale, x + 17.0f * scale, middle + 6.0f * scale, 0.0f, 0.0f,
				glassed_map_color(view, GLASSED_MAP_GROUND, 1.0f), 0);
			break;
		case 9:
			glassed_map_sprite_draw(&glassed_map_arrow, x + 9.0f * scale, middle,
				GLASSED_MAP_SPRITE * scale, beam_turn, glassed_map_color(view, GLASSED_MAP_RED, 1.0f));
			break;
		default:
			{
				struct glassed_screen_marker marker;

				memset(&marker, 0, sizeof(marker));
				marker.kind = prize ? GLASSED_SCREEN_MARKER_PRIZE : rows[index].kind;
				marker.facing = 0.25f * GLASSED_MAP_PI;
				glassed_map_marker(view, &marker, x + 9.0f * scale, middle);
			}
			break;
		}
		glassed_map_text(view, x + 25.0f * scale, middle - half_height, layout->column_x1 - x - 25.0f * scale, 0,
			size, GLASSED_MAP_PALE, 1.0f, prize ? L"HUNTERS' PRIZE" : rows[index].name);
		y += tall;
	}
	return y;
}

static real glassed_map_apart(
	real_point3d const *point,
	real x,
	real y)
{
	return sqrtf((x - point->x) * (x - point->x) + (y - point->y) * (y - point->y));
}

boolean glassed_map_safe_way(
	short local_player_index,
	real_point3d const *point,
	struct royale_beam_hud_state *beam)
{
	real target = royale_beam_target();
	real_point2d *from = &glassed_map_refuges[local_player_index].from;
	boolean kept = glassed_map_refuges[local_player_index].found &&
		glassed_map_refuges[local_player_index].target == target &&
		glassed_map_apart(point, from->x, from->y) < GLASSED_MAP_REFUGE_AFRESH;
	real_point2d *place = &glassed_map_refuges[local_player_index].place;
	real away;

	if (target >= GLASSED_MAP_LAST_TARGET)
		return FALSE;
	if (!kept || glassed_map_apart(point, from->x, from->y) >= GLASSED_MAP_REFUGE_STEP)
	{
		real x = point->x, y = point->y;
		real nearest;

		/* (no beam: the way as it is) */
		if (!royale_beam_refuge(TRUE, GLASSED_MAP_SAFE_MARGIN, &x, &y))
			return TRUE;
		nearest = glassed_map_apart(point, x, y);
		if (!kept || glassed_map_apart(point, place->x, place->y) >
				nearest * GLASSED_MAP_REFUGE_NEARER + GLASSED_MAP_REFUGE_NEARER_BY ||
			sqrtf((x - place->x) * (x - place->x) + (y - place->y) * (y - place->y)) <=
				nearest * GLASSED_MAP_REFUGE_ALONG + GLASSED_MAP_REFUGE_ALONG_BY)
		{
			place->x = x;
			place->y = y;
		}
		glassed_map_refuges[local_player_index].found = TRUE;
		from->x = point->x;
		from->y = point->y;
		glassed_map_refuges[local_player_index].target = target;
	}
	away = glassed_map_apart(point, place->x, place->y);
	if (away >= 0.001f)
	{
		beam->safe.i = (place->x - point->x) / away;
		beam->safe.j = (place->y - point->y) / away;
	}
	/* (the HUD goes the margin past it) */
	beam->away = away - GLASSED_MAP_SAFE_MARGIN;
	return TRUE;
}

/* a line of the column's words; the next line's top */
static real glassed_map_column_line(
	struct glassed_map_view const *view,
	real y,
	pixel32 color,
	wchar_t const *text)
{
	struct glassed_map_layout const *layout = &view->layout;

	glassed_map_text(view, layout->column_x0, y, layout->column_x1 - layout->column_x0 - 6.0f * layout->scale, 0,
		layout->text, color, 1.0f, text);
	return y + (layout->compact ? glassed_map_text_height(layout->text) + 3.0f : GLASSED_MAP_ROW * layout->scale);
}

/* the column's words from y down: how far the fire is, the way to safe
ground, the gulag's closing (in a match that has one), the next surge and
its clock; how far down they go */
static real glassed_map_words(
	struct glassed_map_view const *view,
	struct glassed_screen_model const *model,
	real y)
{
	static wchar_t const *const ways[8] = { L"east", L"north-east", L"north", L"north-west", L"west", L"south-west",
		L"south", L"south-east" };
	struct glassed_map_layout const *layout = &view->layout;
	struct royale_glassed_config const *glassed = royale_glassed_config_get();
	long player_index = local_player_get_player_index(view->local_player_index);
	long unit_index = player_get(player_index)->unit_index;
	enum royale_player_state state = royale_player_state(player_index);
	struct royale_beam_hud_state beam;
	real_point3d origin;
	real_point2d ring;
	boolean on_island = unit_index != NONE && (state == ROYALE_PLAYER_ALIVE || state == ROYALE_PLAYER_DOWNED);
	short safety;
	wchar_t text[64];

	text[NUMBEROF(text) - 1] = 0;
	if (on_island)
		object_get_origin(unit_index, &origin);
	if (!royale_beam_hud_state(on_island ? &origin : NULL, &beam))
		return glassed_map_column_line(view, y, GLASSED_MAP_TEXT, L"The fire has not come yet.");
	safety = glassed_map_safety(model->fire == GLASSED_SCREEN_FIRE_ALL, royale_beam_target(), beam.depth,
		beam.target_depth);
	if (safety == _glassed_map_safety_glassed)
		y = glassed_map_column_line(view, y, GLASSED_MAP_RED, L"The whole island is on fire.");
	else if (on_island)
	{
		if (beam.depth > 0.0f)
			y = glassed_map_column_line(view, y, GLASSED_MAP_RED, L"You are in the fire.");
		else if (royale_beam_ring_point(&ring))
		{
			usnprintf(text, NUMBEROF(text) - 1, L"The fire is %ldm from you.",
				glassed_map_fire_metres(ring.x, ring.y, model->radius, origin.x, origin.y));
			y = glassed_map_column_line(view, y, GLASSED_MAP_TEXT, text);
		}
		if (safety == _glassed_map_safety_nowhere)
			y = glassed_map_column_line(view, y, GLASSED_MAP_TEXT, L"No safe ground is left.");
		else if (safety == _glassed_map_safety_here)
			y = glassed_map_column_line(view, y, GLASSED_MAP_TEXT, L"You are safe from the next surge.");
		else
		{
			glassed_map_safe_way(view->local_player_index, &origin, &beam);
			usnprintf(text, NUMBEROF(text) - 1, L"Safe ground is %s.",
				ways[glassed_screen_way(beam.safe.i, beam.safe.j) & 7]);
			y = glassed_map_column_line(view, y, GLASSED_MAP_TEXT, text);
		}
	}
	if (model->have_gulag)
	{
		if (beam.gulag_closed_ticks != NONE)
			y = glassed_map_column_line(view, y, GLASSED_MAP_TEXT, L"The gulag is closed.");
		else if (glassed && glassed->gulag_closes_at_surge > 0)
		{
			usnprintf(text, NUMBEROF(text) - 1, L"Surge %d closes the gulag.", glassed->gulag_closes_at_surge);
			y = glassed_map_column_line(view, y, GLASSED_MAP_TEXT, text);
		}
	}
	if (beam.surge <= 0 || beam.surges <= 0)
		return y;
	usnprintf(text, NUMBEROF(text) - 1, beam.holding ? L"NEXT SURGE: %d OF %d" : L"SURGE %d OF %d: NOW", beam.surge,
		beam.surges);
	y = glassed_map_column_line(view, y + 8.0f * layout->scale, beam.holding ? GLASSED_MAP_PALE : GLASSED_MAP_RED, text);
	/* (the HUD's digits do not fade: up with the second half of the rest) */
	if (beam.holding && view->alpha >= 0.5f)
	{
		long hundredths = (long)((real)beam.ticks_to_move * 100.0f / MAX(beam.ticks_per_second, 1.0f));
		boolean flash = hundredths < GLASSED_MAP_CLOCK_FLASH * 100;
		real size = layout->compact ? 1.2f : 2.0f * layout->scale;
		short digit_width, digit_height;
		real right, group;

		/* (minutes, seconds, hundredths, as the campaign's timer) */
		royale_hud_digit_size(&digit_width, &digit_height);
		right = layout->column_x0 + 2.8f * (real)digit_width * size;
		group = 2.8f * (real)digit_width * size;
		royale_hud_timer_digits(view->local_player_index, (short)right, (short)y, (short)MIN(hundredths / 6000, 99),
			flash, size);
		royale_hud_timer_digits(view->local_player_index, (short)(right + group), (short)y,
			(short)(hundredths / 100 % 60), flash, size);
		royale_hud_timer_digits(view->local_player_index, (short)(right + 2.0f * group), (short)y,
			(short)(hundredths % 100), flash, size);
		y += (real)digit_height * size;
	}
	return y;
}

/* what holding action would do, or does, with its bar, or how long a downed
player has left: the HUD's own line, which the panel covers; to the right in
the footer, or over the map's foot where there is none; FALSE for nothing */
static boolean glassed_map_action(
	struct glassed_map_view const *view)
{
	struct glassed_map_layout const *layout = &view->layout;
	real scale = layout->scale;
	real height = glassed_map_text_height(layout->text);
	real x0 = layout->x0 + 140.0f * scale, x1 = layout->x1 - 12.0f * scale;
	real y = layout->y1 - 0.5f * (GLASSED_MAP_PANEL_Y1 - GLASSED_MAP_PANEL_FOOTER) * scale;
	real progress;
	pixel32 color = GLASSED_MAP_PALE;
	long player_index = local_player_get_player_index(view->local_player_index);
	wchar_t text[96];

	if (royale_player_state(player_index) == ROYALE_PLAYER_DOWNED)
	{
		long left = royale_downed_ticks_left(player_index);
		long bleed = royale_bleed_out_ticks();

		progress = royale_revive_progress(player_index);
		if (progress > 0.0f)
			usnprintf(text, NUMBEROF(text) - 1, L"BEING REVIVED");
		else
		{
			/* (the seconds as the HUD counts them) */
			color = GLASSED_MAP_RED;
			progress = bleed > 0 ? (real)left / (real)bleed : 0.0f;
			usnprintf(text, NUMBEROF(text) - 1, L"DOWNED  -  HOLD ON FOR A REVIVE  %ld",
				MIN(left / TICKS_PER_SECOND + 1, 99));
		}
		text[NUMBEROF(text) - 1] = 0;
	}
	else if (!royale_hud_action_words(player_index, text, (short)NUMBEROF(text), &progress))
		return FALSE;
	if (layout->compact)
	{
		x0 = layout->map_x0;
		x1 = layout->map_x1;
		y = layout->map_y1 - 0.5f * height - 4.0f;
		menu_shape_rounded_box(x0, y - 0.5f * height - 2.0f, x1, layout->map_y1, 0.0f, 0.0f,
			glassed_map_faded(view, GLASSED_MAP_FILL_FOOT), 0);
		x0 += 4.0f;
		x1 -= 4.0f;
	}
	if (progress >= 0.0f)
	{
		real bar = y + 0.5f * height;

		menu_shape_rounded_box(x0, bar, x1, bar + 2.0f, 0.0f, 0.0f, glassed_map_color(view, color, 0.25f), 0);
		if (progress > 0.0f)
		{
			menu_shape_rounded_box(x0, bar, x0 + MIN(progress, 1.0f) * (x1 - x0), bar + 2.0f, 0.0f, 0.0f,
				glassed_map_color(view, color, 1.0f), 0);
		}
		y -= 1.0f;
	}
	glassed_map_text(view, x0, y - 0.5f * height, x1 - x0, layout->compact ? 2 : 1, layout->text, color, 1.0f, text);
	return TRUE;
}

/* the whole screen; the island goes so far across and down its texture */
static void glassed_map_screen(
	struct glassed_map_view *view,
	struct glassed_screen_model const *model,
	real across,
	real down)
{
	struct glassed_map_layout const *layout = &view->layout;
	struct royale_map_config const *config = royale_map_config_get();
	real scale = layout->scale;
	real small = GLASSED_MAP_SMALL_TEXT * layout->text;
	real marker_x[GLASSED_SCREEN_MAXIMUM_MARKERS];
	real marker_y[GLASSED_SCREEN_MAXIMUM_MARKERS];
	long mates[GLASSED_SCREEN_MAXIMUM_SQUAD];
	short mate_count = glassed_screen_squad_others(local_player_get_player_index(view->local_player_index), mates,
		(short)NUMBEROF(mates));
	boolean ring = model->fire == GLASSED_SCREEN_FIRE_RING;
	real ring_x = 0.0f, ring_y = 0.0f;
	real arrow_x = 0.0f, arrow_y = 0.0f, beam_turn = 0.75f * GLASSED_MAP_PI;
	short island = NONE;
	short index;

	for (index = 0; config && index < (short)NUMBEROF(glassed_map_islands); index++)
	{
		if (!strcmp(config->map_name, glassed_map_islands[index].map_name))
			island = index;
	}
	for (index = 0; index < model->count; index++)
	{
		glassed_map_model_point(view, model->markers[index].u, model->markers[index].v, &marker_x[index],
			&marker_y[index]);
		glassed_map_keep(view, &marker_x[index], &marker_y[index]);
		glassed_map_gap_add(view, marker_x[index], marker_y[index],
			model->markers[index].kind == GLASSED_SCREEN_MARKER_YOU ? GLASSED_MAP_YOU : GLASSED_MAP_SPRITE);
		glassed_map_marker_label(view, &model->markers[index], marker_x[index], marker_y[index]);
	}
	if (ring)
	{
		glassed_map_model_point(view, model->ring_u, model->ring_v, &ring_x, &ring_y);
		glassed_map_beam_arrow(view, ring_x, ring_y, &arrow_x, &arrow_y, &beam_turn);
		glassed_map_gap_add(view, arrow_x, arrow_y, GLASSED_MAP_SPRITE);
		/* (and its word beside it) */
		glassed_map_gap_add(view, arrow_x + (arrow_x < 0.5f * (layout->map_x0 + layout->map_x1) ? 26.0f : -26.0f) * scale,
			arrow_y, 0.8f * GLASSED_MAP_SPRITE);
		if (arrow_x < 0.5f * (layout->map_x0 + layout->map_x1))
			glassed_map_label_add(view, arrow_x - 10.0f * scale, arrow_y - 9.0f * scale, arrow_x + 48.0f * scale,
				arrow_y + 9.0f * scale, FALSE);
		else
			glassed_map_label_add(view, arrow_x - 48.0f * scale, arrow_y - 9.0f * scale, arrow_x + 10.0f * scale,
				arrow_y + 9.0f * scale, FALSE);
	}

	glassed_map_panel(view);
	if (view->island)
		glassed_map_fill(view, view->island, across, down);
	if (model->fire != GLASSED_SCREEN_FIRE_NONE)
	{
		struct bitmap_data *wash = glassed_map_wash(model->fire == GLASSED_SCREEN_FIRE_ALL,
			(ring_x - layout->map_x0) / (layout->map_x1 - layout->map_x0),
			(ring_y - layout->map_y0) / (layout->map_y1 - layout->map_y0), model->radius);

		if (wash)
			glassed_map_fill(view, wash, across, down);
	}
	if (island != NONE && !layout->compact)
	{
		glassed_map_names(view, glassed_map_islands[island].names, glassed_map_islands[island].count, model, ring_x,
			ring_y);
	}
	if (ring)
	{
		if (model->target_radius > model->radius)
		{
			glassed_map_ring(view, ring_x, ring_y, model->target_radius * layout->units_per_world, TRUE,
				glassed_map_color(view, GLASSED_MAP_NEXT, 1.0f));
		}
		glassed_map_ring(view, ring_x, ring_y, model->radius * layout->units_per_world, FALSE,
			glassed_map_color(view, GLASSED_MAP_RED, 1.0f));
	}
	/* (the viewer, the model's first, the last drawn) */
	for (index = (short)(model->count - 1); index >= 0; index--)
	{
		struct glassed_screen_marker const *marker = &model->markers[index];
		wchar_t name[16];
		short mate;

		name[0] = 0;
		for (mate = 0; marker->kind == GLASSED_SCREEN_MARKER_SQUAD && mate < mate_count; mate++)
		{
			if ((long)DATUM_INDEX_TO_ABSOLUTE_INDEX(mates[mate]) == marker->index)
				royale_hud_player_name(mates[mate], name, (short)NUMBEROF(name));
		}
		/* (the second Hunter beside the first: one crown for the two) */
		if (marker->kind == GLASSED_SCREEN_MARKER_HUNTERS && index > 0 && model->markers[index - 1].kind == marker->kind &&
			fabsf(marker_x[index] - marker_x[index - 1]) < GLASSED_MAP_SPRITE * scale &&
			fabsf(marker_y[index] - marker_y[index - 1]) < GLASSED_MAP_SPRITE * scale)
		{
			continue;
		}
		glassed_map_marker(view, marker, marker_x[index], marker_y[index]);
		glassed_map_marker_words(view, marker, name, !index || model->markers[index - 1].kind != marker->kind,
			marker_x[index], marker_y[index]);
	}
	if (ring)
	{
		real beside = 0.6f * GLASSED_MAP_SPRITE * scale + 1.0f;
		real top = arrow_y - 0.5f * glassed_map_text_height(small);

		glassed_map_sprite_draw(&glassed_map_arrow, arrow_x, arrow_y, GLASSED_MAP_SPRITE * scale,
			beam_turn, glassed_map_color(view, GLASSED_MAP_RED, 1.0f));
		if (arrow_x < 0.5f * (layout->map_x0 + layout->map_x1))
			glassed_map_text(view, arrow_x + beside, top, 100.0f, 0, small, GLASSED_MAP_RED, 1.0f, L"BEAM");
		else
			glassed_map_text(view, arrow_x - beside - 100.0f, top, 100.0f, 1, small, GLASSED_MAP_RED, 1.0f, L"BEAM");
	}
	menu_shape_rounded_box(layout->map_x0, layout->map_y0, layout->map_x1, layout->map_y1, 0.0f, scale, 0,
		glassed_map_color(view, GLASSED_MAP_BLUE, 1.0f));
	if (layout->compact)
	{
		/* (the key under the words) */
		glassed_map_key(view, model, glassed_map_words(view, model, layout->column_y) + GLASSED_MAP_COMPACT_MARGIN, beam_turn);
		glassed_map_action(view);
		return;
	}
	{
		real title = GLASSED_MAP_TITLE_TEXT * scale;
		real header = layout->y0 + 0.5f * (GLASSED_MAP_PANEL_HEADER - GLASSED_MAP_PANEL_Y0) * scale -
			0.5f * glassed_map_text_height(title);
		real footer = layout->y1 - 0.5f * (GLASSED_MAP_PANEL_Y1 - GLASSED_MAP_PANEL_FOOTER) * scale -
			0.5f * glassed_map_text_height(layout->text);
		real y;

		glassed_map_text(view, layout->x0 + 12.0f * scale, header, 100.0f * scale, 0, title, GLASSED_MAP_BLUE, 1.0f,
			L"MAP");
		if (island != NONE)
		{
			glassed_map_text(view, layout->x1 - 412.0f * scale, header, 400.0f * scale, 1, title, GLASSED_MAP_TEXT, 1.0f,
				glassed_map_islands[island].title);
		}
		glassed_map_text(view, layout->x0 + 12.0f * scale, footer, 400.0f * scale, 0, layout->text, GLASSED_MAP_PALE, 1.0f,
			L"LET GO TO CLOSE");
		if (!glassed_map_action(view))
		{
			glassed_map_text(view, layout->x1 - 412.0f * scale, footer, 400.0f * scale, 1, layout->text, GLASSED_MAP_PALE,
				1.0f, L"TAP, THEN HOLD FOR SCORES");
		}
		y = glassed_map_key(view, model, layout->column_y, beam_turn) + 3.0f * scale;
		menu_shape_rounded_box(layout->column_x0, y, layout->column_x1, y + scale, 0.0f, 0.0f,
			glassed_map_color(view, GLASSED_MAP_BLUE, 1.0f), 0);
		glassed_map_words(view, model, y + 5.0f * scale);
	}
}

/* ---------- the module */

boolean glassed_map_control(
	short local_player_index,
	boolean held,
	real seconds,
	real *fade)
{
	if (!glassed_map_shown(royale_glassed(), (short)royale_phase()))
		return held;
	glassed_map_press_update(&glassed_map_presses[local_player_index], held, seconds);
	if (glassed_map_presses[local_player_index].shows != _glassed_map_shows_nothing)
		return held;
	*fade = 0.0f;
	return FALSE;
}

boolean glassed_map_draw(
	short local_player_index,
	real alpha)
{
	struct royale_glassed_config const *glassed = royale_glassed_config_get();
	unsigned long long began = glassed_map_logs() ? platform_shared_clock_microseconds() : 0;
	rectangle2d const *viewport = &render.camera.viewport_bounds;
	struct glassed_map_view view;
	struct glassed_screen_model model;
	real across, down;

	if (!glassed_map_shown(royale_glassed(), (short)royale_phase()) || !glassed || !hud_globals ||
		hud_get_font_index() == NONE || local_player_get_player_index(local_player_index) == NONE)
	{
		return FALSE;
	}
	if (glassed_map_presses[local_player_index].shows != _glassed_map_shows_map)
		return glassed_map_presses[local_player_index].shows == _glassed_map_shows_nothing;
	memset(&view, 0, sizeof(view));
	view.local_player_index = local_player_index;
	view.alpha = alpha;
	view.island = glassed_map_island(&view.box, &across, &down);
	if (!(view.box.width > 0.0f) || !glassed_screen_model_build(local_player_index, &model))
		return FALSE;
	view.land_minimum[0] = glassed->land_minimum[0];
	view.land_minimum[1] = glassed->land_minimum[1];
	view.land_maximum[0] = glassed->land_maximum[0];
	view.land_maximum[1] = glassed->land_maximum[1];
	glassed_map_layout_make((real)(viewport->x1 - viewport->x0), (real)(viewport->y1 - viewport->y0), view.box.width,
		view.box.height, &view.layout);
	glassed_map_screen(&view, &model, across, down);
	glassed_map_held[local_player_index].frame_index = render.frame_index;
	glassed_map_held[local_player_index].alpha = alpha;
	if (glassed_map_logs())
	{
		unsigned long took = (unsigned long)(platform_shared_clock_microseconds() - began);

		if (!glassed_map_held[local_player_index].frames++)
			platform_log("glassed map: open for local player %d at match tick %ld", local_player_index, royale_match_time());
		glassed_map_held[local_player_index].time += took;
		glassed_map_held[local_player_index].most = MAX(glassed_map_held[local_player_index].most, took);
	}
	return TRUE;
}

void glassed_map_let_go(
	short local_player_index)
{
	if (glassed_map_held[local_player_index].frames)
	{
		platform_log("glassed map: closed for local player %d at match tick %ld: up for %lu frames, %lu us a frame, %lu the "
			"most", local_player_index, royale_match_time(), glassed_map_held[local_player_index].frames,
			glassed_map_held[local_player_index].time / glassed_map_held[local_player_index].frames,
			glassed_map_held[local_player_index].most);
	}
	memset(&glassed_map_held[local_player_index], 0, sizeof(glassed_map_held[local_player_index]));
	if (!glassed_map_presses[local_player_index].held)
		glassed_map_presses[local_player_index].shows = _glassed_map_shows_nothing;
}

boolean glassed_map_up(
	short local_player_index)
{
	/* (the HUD is drawn before it: the frame before's) */
	return glassed_map_held[local_player_index].alpha >= 0.5f &&
		render.frame_index - glassed_map_held[local_player_index].frame_index <= 1;
}

void glassed_map_screen_reset(
	void)
{
	memset(glassed_map_held, 0, sizeof(glassed_map_held));
	memset(glassed_map_presses, 0, sizeof(glassed_map_presses));
	memset(glassed_map_refuges, 0, sizeof(glassed_map_refuges));
	memset(glassed_map_name_at, 0, sizeof(glassed_map_name_at));
}
