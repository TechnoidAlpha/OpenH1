/*
GLASSED_MAP_WORDS.C (test)

Glassed's map screen as it is drawn (port/linux/game/glassed_map_screen.c,
whole but for what puts a letter, a sprite or a quad on the screen, which is
written down here instead): its words over the whole match's clock, with
b30's own stages (port/assets/glassed/b30.toml) and the real fire
(royale_beam.c), for players all over the island and off it; its key; its
markers and their words; the arrow to the beam; its lines before the island
is made; what holding action would do, which it covers; and when it is said
to be up. test_glassed_map_words.py takes the code (fire.inc, b30.inc,
screen.inc).
*/

#include "harness.h"
#include <math.h>
#include <stddef.h>
#include <wchar.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define NUMBEROF(array) ((long)(sizeof(array) / sizeof((array)[0])))
#define MAXIMUM_LOCAL_PLAYERS 4
#define ROYALE_MAXIMUM_PLAYERS 16
#define ROYALE_MAXIMUM_BEAM_STAGES 8
#define ROYALE_BEAM_PI 3.14159265f
#define _pi 3.14159265f
#define csmemset memset

typedef unsigned int pixel32;
typedef struct { real x, y; } real_point2d;
typedef struct { real i, j; } real_vector2d;
typedef struct { short y0, x0, y1, x1; } rectangle2d;
typedef struct { real red, green, blue; } real_rgb_color;
typedef struct { real alpha, red, green, blue; } real_argb_color;
struct bitmap_data { short width, height; };
struct render_camera { rectangle2d viewport_bounds, window_bounds; };
struct player_datum { long unit_index; };

#include "fire.inc"
#include "b30.inc"

struct royale_map_config { char map_name[64]; struct royale_bounds bounds; };
struct royale_glassed_config { real land_minimum[2]; real land_maximum[2]; short gulag_closes_at_surge; };

/* ---------- the game */
static struct { struct render_camera camera; long frame_index; } render = { { { 0, 0, 480, 853 }, { 0, 0, 480, 853 } } };
static int fake_there, *hud_globals = &fake_there;
static struct royale_map_config const fake_map_config = { "b30", B30_BOUNDS };
static struct royale_glassed_config const fake_glassed_config = { B30_LAND_MINIMUM, B30_LAND_MAXIMUM, B30_GULAG_SURGE };
static struct player_datum fake_player;
static real_point3d fake_place;
static enum royale_player_state fake_state = ROYALE_PLAYER_ALIVE;
static enum royale_player_state fake_mate_state = ROYALE_PLAYER_ALIVE;
static short fake_phase = ROYALE_PHASE_PLAY;
static struct royale_map_config const *royale_map_config_get(void) { return &fake_map_config; }
static struct royale_glassed_config const *royale_glassed_config_get(void) { return &fake_glassed_config; }
static boolean fake_glassed = TRUE;
static boolean royale_glassed(void) { return fake_glassed; }
/* (the gametype's GULAG on, and an arena to fight in: royale_gulag.c's) */
static boolean fake_gulag = TRUE;
static boolean royale_gulag_played(void) { return fake_gulag; }
/* (a viewer with no squad-mate; the gametype's COVENANT off) */
static boolean fake_alone, fake_covenant_off;
static short royale_phase(void) { return fake_phase; }
static long fake_now = 1234;
static long royale_match_time(void) { return fake_now; }
static enum royale_player_state royale_player_state(long player_index)
{
	return player_index ? fake_mate_state : fake_state;
}
static long local_player_get_player_index(short local_player_index) { return 0; }
static struct player_datum *player_get(long player_index) { return &fake_player; }
static void object_get_origin(long object_index, real_point3d *origin) { *origin = fake_place; }
static long hud_get_font_index(void) { return 0; }
static unsigned long fake_milliseconds;
static unsigned long system_milliseconds(void) { return fake_milliseconds; }
static boolean fake_logs;
static long fake_log_lines, fake_clocks;
static char fake_log[4][256];
unsigned long long platform_shared_clock_microseconds(void) { return (unsigned long long)++fake_clocks * 10; }
void platform_log(char const *format, ...)
{
	va_list list;

	va_start(list, format);
	vsnprintf(fake_log[fake_log_lines++ & 3], sizeof(fake_log[0]), format, list);
	va_end(list);
}

/* the squad, and what holding action would do (royale.h's) */
static boolean fake_may_call, fake_in_reach, fake_callable;
static short fake_calling = NONE;
static real fake_call_progress, fake_revive;
static long royale_squadmate_of(long player_index) { return 1; }
static boolean royale_beacon_may_call(long player_index) { return fake_may_call; }
static boolean royale_hud_beacon_callable(long player_index) { return fake_callable; }
static short royale_beacon_calling(long player_index, real *progress)
{
	*progress = fake_call_progress;
	return fake_calling;
}
static short royale_beacon_in_reach(long player_index) { return fake_in_reach ? 2 : NONE; }
static real royale_revive_progress(long player_index) { return fake_revive; }
static long fake_downed_left = 100;
static long royale_downed_ticks_left(long player_index) { return fake_downed_left; }
static long royale_bleed_out_ticks(void) { return 30 * 30; }
static void royale_hud_player_name(long player_index, wchar_t *name, short count)
{
	static wchar_t const sam[] = L"SAM";

	memcpy(name, sam, sizeof(sam));
}
static void royale_hud_digit_size(short *width, short *height) { *width = 10; *height = 16; }
static void royale_hud_timer_digits(short local_player_index, short right, short top, short number, boolean flash,
	real size) { }

/* the game's printf for its wide characters: %s (wide), %d and %ld */
static void usnprintf(wchar_t *text, long count, wchar_t const *format, ...)
{
	va_list list;
	long at = 0;

	va_start(list, format);
	while (*format && at < count)
	{
		char number[32] = "", part[8] = "";
		short length = 0, index;

		if (*format != '%')
		{
			text[at++] = *format++;
			continue;
		}
		do
			part[length++] = (char)*format++;
		while (part[length - 1] != 's' && part[length - 1] != 'd' && length < 7);
		if (part[length - 1] == 's')
		{
			wchar_t const *word = va_arg(list, wchar_t const *);

			while (*word && at < count)
				text[at++] = *word++;
			continue;
		}
		if (strchr(part, 'l'))
			snprintf(number, sizeof(number), part, va_arg(list, long));
		else
			snprintf(number, sizeof(number), part, va_arg(list, int));
		for (index = 0; number[index] && at < count; index++)
			text[at++] = number[index];
	}
	va_end(list);
	if (at < count)
		text[at] = 0;
}

/* ---------- what is put on the screen, written down */
struct glassed_map_view;
struct glassed_map_sprite;
static struct { char text[96]; real x, y, width; short justification; pixel32 color; } fake_text[64];
static long fake_text_count;
static struct { struct glassed_map_sprite const *sprite; real x, y, turn, height; pixel32 color; unsigned long alpha; }
	fake_sprites[96];
static long fake_sprite_count;
static struct { struct bitmap_data *bitmap; real x[4], y[4]; pixel32 color; } fake_quads[4096];
static long fake_quad_count;
static struct { real x0, y0, x1, y1; pixel32 fill; } fake_boxes[64];
static long fake_box_count;
static real fake_triangle_x, fake_triangle_y;
static real glassed_map_text_height(real size) { return 18.0f * size; }
static real glassed_map_text_width(real size, wchar_t const *text) { return 60.0f * size; }
static void glassed_map_text(struct glassed_map_view const *view, real x, real y, real width, short justification,
	real size, pixel32 color, real alpha, wchar_t const *text)
{
	short index;

	if (fake_text_count >= NUMBEROF(fake_text))
		return;
	for (index = 0; index < 95 && text[index]; index++)
		fake_text[fake_text_count].text[index] = (char)text[index];
	fake_text[fake_text_count].text[index] = 0;
	fake_text[fake_text_count].x = x;
	fake_text[fake_text_count].y = y;
	fake_text[fake_text_count].width = width;
	fake_text[fake_text_count].justification = justification;
	fake_text[fake_text_count].color = color & 0xFFFFFF;
	fake_text_count++;
}
static void glassed_map_sprite_draw(struct glassed_map_sprite const *sprite, real x, real y, real size, real turn,
	pixel32 color)
{
	if (fake_sprite_count >= NUMBEROF(fake_sprites))
		return;
	fake_sprites[fake_sprite_count].sprite = sprite;
	fake_sprites[fake_sprite_count].x = x;
	fake_sprites[fake_sprite_count].y = y;
	fake_sprites[fake_sprite_count].turn = turn;
	fake_sprites[fake_sprite_count].color = color & 0xFFFFFF;
	fake_sprites[fake_sprite_count].height = size;
	fake_sprites[fake_sprite_count].alpha = color >> 24;
	fake_sprite_count++;
}
static void glassed_map_triangle(struct glassed_map_view const *view, real x, real y, real size)
{
	fake_triangle_x = x;
	fake_triangle_y = y;
}
static void glassed_map_quad(struct bitmap_data *bitmap, real const x[4], real const y[4], real const u[4],
	real const v[4], pixel32 color)
{
	if (fake_quad_count >= NUMBEROF(fake_quads))
		return;
	fake_quads[fake_quad_count].bitmap = bitmap;
	memcpy(fake_quads[fake_quad_count].x, x, sizeof(fake_quads[0].x));
	memcpy(fake_quads[fake_quad_count].y, y, sizeof(fake_quads[0].y));
	fake_quads[fake_quad_count].color = color & 0xFFFFFF;
	fake_quad_count++;
}
static void fake_screen_clear(void)
{
	fake_text_count = fake_sprite_count = fake_quad_count = fake_box_count = 0;
}

/* ---------- the HUD's own warning (royale_hud.c's), its arrow written down */
#define TICKS_PER_SECOND 30
struct hud_color_definition { pixel32 color; };
static struct { long warning_since[MAXIMUM_LOCAL_PLAYERS]; short nav_index; } royale_hud = { { NONE, NONE, NONE, NONE } };
static struct hud_color_definition const fake_colors;
static real_point3d fake_arrow;
static long fake_arrows, fake_metres, fake_metres_drawn, fake_warnings, fake_moves, fake_closings;
static long royale_hud_living_unit(long player_index) { return 5; }
static boolean royale_hud_font(long *font_index, short *line) { *font_index = 0; *line = 16; return TRUE; }
static void offset_rectangle2d(rectangle2d *rectangle, short x, short y) { }
static long game_time_get(void) { return fake_now; }
static void royale_hud_row(short row, short *top, short *bottom) { *top = 40; *bottom = 56; }
static struct hud_color_definition const *royale_hud_timer_colors(boolean time_up) { return &fake_colors; }
static real_argb_color royale_hud_text_color(real alpha) { real_argb_color color = { 1.0f, 1.0f, 1.0f, 1.0f }; return color; }
static real_argb_color royale_hud_flash_color(struct hud_color_definition const *colors, boolean flash, long since)
{
	return royale_hud_text_color(1.0f);
}
static void royale_hud_number_at(short local_player_index, short right, short top, short value, char digits, byte flags,
	struct hud_color_definition const *colors, boolean flash, long since, real scale)
{
	if (scale != 1.5f)
		return;
	fake_metres = value;
	fake_metres_drawn++;
}
static void royale_hud_text(rectangle2d const *bounds, short justification, wchar_t const *text, real_argb_color const *color)
{
	long length = 0;

	while (text[length])
		length++;
	fake_closings += !wcscmp(text, L"THE GULAG IS CLOSED");
	fake_warnings += text[0] == 'W' && text[1] == 'A';
	fake_moves += length > 4 && text[length - 4] == 'M' && text[length - 1] == 'E';
}
static short royale_hud_nav_index(void) { return 0; }
static void unit_get_head_position(long unit_index, real_point3d *head) { *head = fake_place; }
static boolean hud_render_nav_point_colored(short local_player_index, real_point3d const *position, short nav_index,
	short waypoint_type, real_rgb_color const *color, real alpha, real_point2d *drawn_position, real *half_height,
	short *drawn_type)
{
	fake_arrow = *position;
	fake_arrows++;
	return TRUE;
}

/* (how often the nearest safe ground is looked for) */
static long fake_searches;
static boolean searched(boolean target, real margin, real *x, real *y)
{
	fake_searches++;
	return royale_beam_refuge(target, margin, x, y);
}
#define royale_beam_refuge searched

#include "screen.inc"

#undef royale_beam_refuge

void menu_shape_rounded_box_band(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 fill,
	pixel32 color, real band_y0, real band_y1, real fade_low, real fade_high) { }
void menu_shape_shaded_box(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 top, pixel32 bottom,
	pixel32 color) { }
void menu_shape_rounded_box(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 fill, pixel32 color)
{
	if (fake_box_count >= NUMBEROF(fake_boxes))
		return;
	fake_boxes[fake_box_count].x0 = x0;
	fake_boxes[fake_box_count].y0 = y0;
	fake_boxes[fake_box_count].x1 = x1;
	fake_boxes[fake_box_count].y1 = y1;
	fake_boxes[fake_box_count].fill = fill & 0xFFFFFF;
	fake_box_count++;
}

/* glassed_map.c's: the textures, the island's made or not */
static struct bitmap_data fake_island, fake_line, fake_wash;
static boolean fake_island_made;
static struct glassed_screen_model fake_model;
static real const land_minimum[2] = B30_LAND_MINIMUM, land_maximum[2] = B30_LAND_MAXIMUM;
static struct glassed_map_box const fake_box = { .x0 = -85.5f, .y1 = 81.5f, .width = 193.0f,
	.height = 166.5f };
struct bitmap_data *glassed_map_island(struct glassed_map_box *box, real *across, real *down)
{
	*box = fake_box;
	*across = *down = 0.9f;
	return fake_island_made ? &fake_island : NULL;
}
struct bitmap_data *glassed_map_line_cut(real *top, real *bottom)
{
	*top = 0.1f;
	*bottom = 0.9f;
	return &fake_line;
}
struct bitmap_data *glassed_map_wash(boolean everything, real across, real down, real radius) { return &fake_wash; }
boolean glassed_map_logs(void) { return fake_logs; }
boolean glassed_screen_model_build(short local_player_index, struct glassed_screen_model *model)
{
	*model = fake_model;
	return TRUE;
}
static short fake_mate_count;
short glassed_screen_squad_others(long viewer_player_index, long *others, short maximum)
{
	others[0] = 1;
	return fake_mate_count;
}

/* ---------- the fire of a match, from the island file */
#define TICKS 30

/* the beam's point at a share of the way round, PLAY so many ticks old
(under 0: still to begin) */
static void fake_fire(real share, long ticks)
{
	static real const corners[4] = B30_LAND_CORNERS;
	struct bots_royale_box land = { land_minimum[0], land_minimum[1], land_maximum[0], land_maximum[1] };
	struct royale_bounds const bounds = B30_BOUNDS;

	memset(&royale_beam, 0, sizeof(royale_beam));
	royale_beam.running = TRUE;
	royale_beam.bounds = bounds;
	royale_beam.geometry.shape = ROYALE_BEAM_RING;
	royale_beam.geometry.box.minimum_x = bounds.minimum.x;
	royale_beam.geometry.box.minimum_y = bounds.minimum.y;
	royale_beam.geometry.box.maximum_x = bounds.maximum.x;
	royale_beam.geometry.box.maximum_y = bounds.maximum.y;
	bots_royale_land_from_box(&land, corners, &royale_beam.geometry.land);
	royale_beam_ring_place(&royale_beam.geometry, B30_RING_DISTANCE, share);
	royale_beam.stage_count = NUMBEROF(b30_stages);
	memcpy(royale_beam.stages, b30_stages, sizeof(b30_stages));
	royale_beam.surges = B30_SURGES;
	royale_beam.surge_count = B30_SURGE_COUNT;
	royale_beam.gulag_surge = B30_GULAG_SURGE;
	royale_beam.ticks_per_second = (real)TICKS;
	royale_beam.play_start = ticks < 0 ? NONE : 0;
	royale_beam.ticks = MAX(ticks, 0);
	royale_beam_ring_status_at(royale_beam.stages, royale_beam.stage_count, royale_beam.surges, (real)TICKS,
		royale_beam.ticks, &royale_beam.status);
}

/* the map's markers and fire as glassed_screen.c makes them of it */
static struct glassed_screen_input fake_input;
static void fake_model_make(void)
{
	memcpy(fake_input.land_minimum, land_minimum, sizeof(land_minimum));
	memcpy(fake_input.land_maximum, land_maximum, sizeof(land_maximum));
	fake_input.fire_running = fake_input.fire_ring = TRUE;
	fake_input.fire_done = royale_beam.status.front >= 1.0f;
	fake_input.ring_x = royale_beam.geometry.point.x;
	fake_input.ring_y = royale_beam.geometry.point.y;
	fake_input.ring_margin = -royale_beam_ring_reach(&royale_beam.geometry, royale_beam.status.front);
	fake_input.ring_target_margin = -royale_beam_ring_reach(&royale_beam.geometry, royale_beam.status.target);
	fake_input.have_gulag = fake_gulag;
	fake_input.have_squadmate = !fake_alone;
	fake_input.have_hunters = !fake_covenant_off;
	glassed_screen_model_make(&fake_input, &fake_model);
}

static struct glassed_map_view fake_drawn;
/* the words alone, the whole panel's */
static void fake_words(void)
{
	fake_screen_clear();
	fake_drawn.alpha = 1.0f;
	glassed_map_layout_make(853.0f, 480.0f, fake_box.width, fake_box.height, &fake_drawn.layout);
	glassed_map_words(&fake_drawn, &fake_model, 100.0f);
}
/* the whole screen drawn once, in a view of so many units */
static void fake_draw(real width, real height)
{
	struct glassed_map_view *view = &fake_drawn;

	fake_screen_clear();
	memset(view, 0, sizeof(*view));
	view->alpha = 1.0f;
	view->box = fake_box;
	view->island = fake_island_made ? &fake_island : NULL;
	memcpy(view->land_minimum, land_minimum, sizeof(land_minimum));
	memcpy(view->land_maximum, land_maximum, sizeof(land_maximum));
	glassed_map_layout_make(width, height, view->box.width, view->box.height, &view->layout);
	glassed_map_screen(view, &fake_model, 0.9f, 0.9f);
}

/* the scoreboard's control held by a local player long enough for the map */
static real fade;
static void fake_hold(short local_player_index)
{
	glassed_map_control(local_player_index, TRUE, 0.1f, &fade);
	glassed_map_control(local_player_index, TRUE, 1.0f, &fade);
}

/* the words that begin so (NONE: no such), and how often just these were */
static long fake_said(char const *words)
{
	long index;

	for (index = 0; index < fake_text_count; index++)
	{
		if (!strncmp(fake_text[index].text, words, strlen(words)))
			return index;
	}
	return NONE;
}
static long fake_times_said(char const *words)
{
	long index, count = 0;

	for (index = 0; index < fake_text_count; index++)
		count += !strcmp(fake_text[index].text, words);
	return count;
}

/* (the test's own arithmetic of the fire, from the island file) the front,
where the next surge lands and its number, so far into PLAY */
static void fire_at(long ticks, real *front, real *target, short *surge)
{
	real seconds = (real)ticks / (real)TICKS;
	short index;

	*front = *target = 1.0f;
	*surge = 0;
	for (index = 0; index < NUMBEROF(b30_stages); index++)
	{
		*surge += (B30_SURGES >> index) & 1;
		if (seconds < b30_stages[index].duration)
			break;
		seconds -= b30_stages[index].duration;
	}
	if (index >= NUMBEROF(b30_stages))
		return;
	*front = b30_stages[index].start + (b30_stages[index].end - b30_stages[index].start) * seconds /
		b30_stages[index].duration;
	if (!((B30_SURGES >> index) & 1))
	{
		index++;
		(*surge)++;
	}
	*target = b30_stages[index].end;
}

static real from_bounds(real x, real y)
{
	struct royale_bounds const bounds = B30_BOUNDS;
	real dx = MAX(MAX(bounds.minimum.x - x, x - bounds.maximum.x), 0.0f);
	real dy = MAX(MAX(bounds.minimum.y - y, y - bounds.maximum.y), 0.0f);

	return sqrtf(dx * dx + dy * dy);
}

/* the way said (0 east, counterclockwise) in a line of words */
static short way_said(char const *text)
{
	static char const *const said[8] = { "Safe ground is east.", "Safe ground is north-east.", "Safe ground is north.",
		"Safe ground is north-west.", "Safe ground is west.", "Safe ground is south-west.", "Safe ground is south.",
		"Safe ground is south-east." };
	short index;

	for (index = 0; index < 8 && strcmp(text, said[index]); index++)
		;
	CHECK(index < 8, "which way: %s", text);
	return index;
}

static struct glassed_map_sprite const *sprite_at(real x, real y, pixel32 *color)
{
	long index;

	for (index = fake_sprite_count - 1; index >= 0; index--)
	{
		if (fabsf(fake_sprites[index].x - x) < 0.5f && fabsf(fake_sprites[index].y - y) < 0.5f)
		{
			*color = fake_sprites[index].color;
			return fake_sprites[index].sprite;
		}
	}
	return NULL;
}

/* the land a surge that lands at a target leaves, a place every four units
(the test's own: the island file's box and its corners cut off) */
static real_point2d safe_places[4096];
static long safe_count;
static boolean on_land(real x, real y, real inside)
{
	static real const corners[4] = B30_LAND_CORNERS;

	return x >= land_minimum[0] + inside && x <= land_maximum[0] - inside && y >= land_minimum[1] + inside &&
		y <= land_maximum[1] - inside && x + y <= corners[0] - inside && y - x <= corners[1] - inside &&
		-x - y <= corners[2] - inside && x - y <= corners[3] - inside;
}
static boolean stays_safe(real x, real y, real target_reach)
{
	real from_x = x - royale_beam.geometry.point.x, from_y = y - royale_beam.geometry.point.y;

	return on_land(x, y, 0.0f) && sqrtf(from_x * from_x + from_y * from_y) > target_reach;
}
static void safe_places_find(real target_reach)
{
	real x, y;

	for (safe_count = 0, x = land_minimum[0]; x <= land_maximum[0]; x += 4.0f)
	{
		for (y = land_minimum[1]; y <= land_maximum[1]; y += 4.0f)
		{
			if (safe_count < NUMBEROF(safe_places) && stays_safe(x, y, target_reach))
			{
				safe_places[safe_count].x = x;
				safe_places[safe_count++].y = y;
			}
		}
	}
}
/* whether land that stays safe, no farther than it need be, is that way
from a place (a word's way: within an eighth of a turn) */
static boolean leads_to_safe(real x, real y, real way_x, real way_y)
{
	real nearest = 1.0e9f;
	long index;

	for (index = 0; index < safe_count; index++)
	{
		real dx = safe_places[index].x - x, dy = safe_places[index].y - y;

		nearest = MIN(nearest, sqrtf(dx * dx + dy * dy));
	}
	for (index = 0; index < safe_count; index++)
	{
		real dx = safe_places[index].x - x, dy = safe_places[index].y - y;
		real away = sqrtf(dx * dx + dy * dy);

		if (away < 12.0f || (away <= nearest * 1.25f + 12.0f && dx * way_x + dy * way_y > 0.9f * away))
			return TRUE;
	}
	return FALSE;
}

/* what is said of the fire to a player at x, y so many seconds into PLAY */
enum { SAID_NOWHERE, SAID_AWAY, SAID_HERE, SAID_OUTSIDE, SAID_GLASSED, NUMBER_OF_SAID };
static long said_count[NUMBER_OF_SAID];
static void check_words(long seconds, real front, real target, real x, real y)
{
	real from_x = x - royale_beam.geometry.point.x, from_y = y - royale_beam.geometry.point.y;
	real from = sqrtf(from_x * from_x + from_y * from_y);
	real reach = royale_beam_ring_reach(&royale_beam.geometry, front);
	real target_reach = royale_beam_ring_reach(&royale_beam.geometry, target);
	boolean outside = from_bounds(x, y) > 0.0f;
	real to_x, to_y;
	short index;
	long way;

	fake_place.x = x;
	fake_place.y = y;
	fake_now += TICKS;
	fake_words();
	way = fake_said("Safe ground is ");
	if (front >= 1.0f)
	{
		CHECK(fake_times_said("The whole island is on fire.") == 1, "%lds, all glassed, and said: %s", seconds,
			fake_text[0].text);
		CHECK(way == NONE && fake_said("You are") == NONE && fake_said("The fire") == NONE && fake_said("No safe") == NONE,
			"%lds, all glassed, and also said: %s", seconds, fake_text[1].text);
		said_count[SAID_GLASSED]++;
		return;
	}
	CHECK(fake_said("The whole island") == NONE, "%lds: all said to be glassed", seconds);
	/* (within a step of the front, or of where it lands, either may be said) */
	if (fabsf(from - reach) > 0.2f)
	{
		long metres = NONE;

		sscanf(fake_text[0].text, "The fire is %ldm from you.", &metres);
		CHECK(outside || from < reach ? fake_said("You are in the fire.") == 0 :
			fabsf((real)metres - (from - reach) * 3.048f) < 0.6f, "%lds at %.0f %.0f, the fire %.2f away: %s", seconds, x, y,
			from - reach, fake_text[0].text);
	}
	if (target >= 1.0f)
	{
		CHECK(fake_times_said("No safe ground is left.") == 1 && way == NONE, "%lds, the last surge takes it all: %s",
			seconds, fake_text[1].text);
		said_count[SAID_NOWHERE]++;
		return;
	}
	CHECK(fake_said("No safe ground") == NONE, "%lds: no safe ground said to be left", seconds);
	if (fabsf(from - target_reach) < 0.2f)
		return;
	if (!outside && from > target_reach)
	{
		CHECK(fake_times_said("You are safe from the next surge.") == 1 && way == NONE, "%lds at %.0f %.0f, safe: %s", seconds, x, y,
			fake_text[1].text);
		said_count[SAID_HERE]++;
		return;
	}
	CHECK(way != NONE, "%lds at %.0f %.0f: no way to safe ground", seconds, x, y);
	index = way_said(fake_text[way].text);
	to_x = cosf((real)index * 0.25f * 3.14159265f);
	to_y = sinf((real)index * 0.25f * 3.14159265f);
	if (outside)
	{
		CHECK(from_bounds(x + to_x, y + to_y) <= from_bounds(x, y) + 0.001f, "%lds at %.0f %.0f, off the play area: sent "
			"farther out: %s", seconds, x, y, fake_text[way].text);
		said_count[SAID_OUTSIDE]++;
	}
	else
		said_count[SAID_AWAY]++;
	CHECK(leads_to_safe(x, y, to_x, to_y), "%lds at %.0f %.0f, no safe ground that way: %s", seconds, x, y,
		fake_text[way].text);
}

/* a point of the world in the view drawn */
#define PLACE(world_x, world_y) (x = layout->map_x0 + ((world_x) - fake_box.x0) * layout->units_per_world, \
	y = layout->map_y0 + (fake_box.y1 - (world_y)) * layout->units_per_world)

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";

	CASE("clock")
	{
		/* every second of the match and the half minute after it, the beam
		at sixteen places round the island, a player at places all over it
		and off each side of it */
		short round;
		long seconds;

		for (round = 0; round < 16; round++)
		{
			for (seconds = 0; seconds <= B30_SECONDS + 30; seconds++)
			{
				char next[32], now[32];
				real front, target, x, y;
				short surge;

				fake_fire((real)round / 16.0f, seconds * TICKS);
				fake_model_make();
				fire_at(seconds * TICKS, &front, &target, &surge);
				safe_places_find(royale_beam_ring_reach(&royale_beam.geometry, target));
				for (x = -125.0f + (real)(seconds % 7); x < 140.0f; x += 43.0f)
				{
					for (y = -115.0f + (real)(seconds % 5); y < 110.0f; y += 37.0f)
						check_words(seconds, front, target, x, y);
				}
				/* the gulag, and the surge */
				CHECK((fake_said("The gulag is closed.") != NONE) == (seconds >= B30_GULAG_SECONDS) &&
					(fake_said("Surge 3 closes the gulag.") != NONE) == (seconds < B30_GULAG_SECONDS),
					"%lds: the gulag's words", seconds);
				snprintf(next, sizeof(next), "NEXT SURGE: %d OF 4", surge);
				snprintf(now, sizeof(now), "SURGE %d OF 4: NOW", surge);
				CHECK((fake_said(next) != NONE) + (fake_said(now) != NONE) == (seconds < B30_SECONDS), "%lds, surge %d: %s",
					seconds, surge, fake_text[fake_text_count - 1].text);
			}
		}
		for (round = 0; round < NUMBER_OF_SAID; round++)
			CHECK(said_count[round] > 1000, "words %d met only %ld times", round, said_count[round]);
		return 0;
	}
	CASE("walk")
	{
		/* a player who walks the way they are told, and asks again as they
		go, comes to land that stays safe, and by a way hardly longer than
		it need be: from all over the island and off it, before each surge
		that leaves any, the beam all the way round */
		static long const before[] = { 100, 200, 300, 380 };
		long walks = 0;
		short round, stage;

		for (round = 0; round < 24; round++)
		{
			for (stage = 0; stage < NUMBEROF(before); stage++)
			{
				real front, target, reach, start_x, start_y;
				short surge;

				fake_fire((real)round / 24.0f, before[stage] * TICKS);
				fake_model_make();
				fire_at(before[stage] * TICKS, &front, &target, &surge);
				if (target >= 1.0f)
					continue;
				reach = royale_beam_ring_reach(&royale_beam.geometry, target);
				for (start_x = -110.0f; start_x < 130.0f; start_x += 13.0f)
				{
					for (start_y = -110.0f; start_y < 105.0f; start_y += 13.0f)
					{
						real x = start_x, y = start_y, least = start_x, far_y = start_y, need, walked = 0.0f;

						bots_royale_ring_refuge(royale_beam.geometry.point.x, royale_beam.geometry.point.y, reach,
							&royale_beam.geometry.land, 3.0f, &least, &far_y);
						need = sqrtf((least - x) * (least - x) + (far_y - y) * (far_y - y));
						for (;; walked += 1.0f, fake_now += 12)
						{
							long way;
							real angle;

							fake_place.x = x;
							fake_place.y = y;
							fake_words();
							way = fake_said("Safe ground is ");
							if (way == NONE)
								break;
							CHECK(walked < need * 1.3f + 8.0f, "surge %d from %.0f %.0f, the beam at %.0f %.0f: no safe ground "
								"after %.0f, %.0f away at first; now at %.0f %.0f: %s", surge, start_x, start_y,
								royale_beam.geometry.point.x, royale_beam.geometry.point.y, walked, need, x, y, fake_text[way].text);
							angle = (real)way_said(fake_text[way].text) * 0.25f * 3.14159265f;
							x += cosf(angle);
							y += sinf(angle);
						}
						CHECK(fake_times_said("You are safe from the next surge.") == 1, "surge %d from %.0f %.0f: %s", surge, start_x, start_y,
							fake_text[1].text);
						if (walked > 0.0f)
						{
							walks++;
							/* (from the sea beside the land, where it is safe too, as near) */
							CHECK(!on_land(start_x, start_y, 0.0f) || on_land(x, y, -4.0f), "surge %d from %.0f %.0f, the beam at %.0f %.0f: sent off the land, to %.0f %.0f",
								surge, start_x, start_y, royale_beam.geometry.point.x, royale_beam.geometry.point.y, x, y);
						}
					}
				}
			}
		}
		CHECK(walks > 5000, "only %ld walks", walks);
		/* (a place it was wrong at: the beam to the south-west, the land
		left to the east) */
		memset(glassed_map_refuges, 0, sizeof(glassed_map_refuges));
		fake_fire(0.0f, 300 * TICKS);
		royale_beam.geometry.point.x = -95.0f;
		royale_beam.geometry.point.y = -135.0f;
		bots_royale_land_reach(&royale_beam.geometry.land, -95.0f, -135.0f, &royale_beam.geometry.nearest,
			&royale_beam.geometry.farthest);
		fake_model_make();
		fake_place.x = -80.0f;
		fake_place.y = -52.0f;
		fake_words();
		CHECK(fake_times_said("Safe ground is north-east.") == 1, "at -80 -52: %s", fake_text[1].text);
		return 0;
	}
	CASE("steady")
	{
		/* where two places are as near (a surge that goes farther in than the
		island file's third, which leaves one piece of land: two corners of it
		left), one way however the player stands about there; and the search run as they go, not a frame;
		another player's their own, and none kept from a match to the next */
		long places = 0;
		short round, last = 0;

		for (round = 0; round < 96 * 3; round++)
		{
			real x, y;

			fake_fire((real)(round / 3) / 96.0f, 300 * TICKS);
			royale_beam.status.target = 0.91f + 0.03f * (real)(round % 3);
			for (y = -70.0f; y < 70.0f; y += 10.0f)
			{
				for (x = -75.0f; x < 95.0f; x += 0.5f)
				{
					real one_x = x, one_y = y, two_x = x + 0.5f, two_y = y;
					struct royale_beam_hud_state beam;
					real_vector2d first;
					real apart, away;
					long step, changes = 0;

					royale_beam_refuge(TRUE, 3.0f, &one_x, &one_y);
					royale_beam_refuge(TRUE, 3.0f, &two_x, &two_y);
					apart = hypotf(one_x - two_x, one_y - two_y);
					away = hypotf(one_x - x, one_y - y);
					/* (another way: seven degrees and more to the side) */
					if (away < 15.0f || apart < 0.125f * away)
						continue;
					places++;
					last = round;
					fake_place.x = x;
					fake_place.y = y;
					glassed_map_screen_reset();
					for (step = 0; step < 40; step++, fake_now += 12)
					{
						real_point3d stand = { x + (step & 1 ? 0.5f : 0.0f), y, 0.0f };

						memset(&beam, 0, sizeof(beam));
						CHECK(glassed_map_safe_way(0, &stand, &beam), "no way at %.1f %.1f", x, y);
						changes += step && beam.safe.i * first.i + beam.safe.j * first.j < 0.995f;
						first.i = beam.safe.i;
						first.j = beam.safe.j;
					}
					CHECK(!changes, "standing about at %.1f %.1f, the way changed %ld times", x, y, changes);
				}
			}
		}
		CHECK(places > 20, "only %ld places with two as near", places);
		fake_fire((real)(last / 3) / 96.0f, 300 * TICKS);
		royale_beam.status.target = 0.91f + 0.03f * (real)(last % 3);
		fake_model_make();
		glassed_map_screen_reset();
		for (fake_searches = 0, round = 0; round < 120; round++)
		{
			fake_now += round & 1;
			fake_words();
		}
		CHECK(fake_searches == 1, "safe ground looked for %ld times in two seconds, standing still", fake_searches);
		fake_searches = 0;
		fake_drawn.local_player_index = 1;
		fake_words();
		CHECK(fake_searches == 1, "another player told the first one's");
		glassed_map_screen_reset();
		fake_words();
		CHECK(fake_searches == 2, "kept after the match");
		/* a surge that ends farther in than the last: what was safe from
		that is not kept, not for a frame */
		for (round = 0; round < 24; round++)
		{
			real_point3d stand = { 0.0f, 0.0f, 0.0f };
			struct royale_beam_hud_state beam;
			real front, target;
			short surge;

			fake_fire((real)round / 24.0f, 100 * TICKS);
			stand.x = 0.3f * royale_beam.geometry.point.x;
			stand.y = 0.3f * royale_beam.geometry.point.y;
			memset(&beam, 0, sizeof(beam));
			glassed_map_safe_way(0, &stand, &beam);
			fake_fire((real)round / 24.0f, 300 * TICKS);
			fire_at(300 * TICKS, &front, &target, &surge);
			glassed_map_safe_way(0, &stand, &beam);
			CHECK(stays_safe(stand.x + beam.safe.i * (beam.away + 3.0f), stand.y + beam.safe.j * (beam.away + 3.0f),
				royale_beam_ring_reach(&royale_beam.geometry, target)), "still sent where the last surge left safe");
		}
		return 0;
	}
	CASE("run")
	{
		/* a player who runs or drives along the fire, straight across the way
		to safe ground: the place they are sent to goes along with them, from
		any distance, for as long as the nearest land does (where it is another
		piece of the land all at once, the way may stay a while) */
		static real const speeds[] = { 0.075f, 0.3f };
		long frames = 0;
		short round, speed, side;

		for (round = 0; round < 48; round++)
		{
			for (speed = 0; speed < NUMBEROF(speeds) * 2; speed++)
			{
				for (side = 0; side < 12; side++)
				{
					real start_x = -60.0f + 40.0f * (real)(side % 4), start_y = -45.0f + 45.0f * (real)(side / 4);
					real_point3d stand = { start_x, start_y, 0.0f };
					real last_x = start_x, last_y = start_y, step = speeds[speed / 2] * (speed & 1 ? -1.0f : 1.0f);
					long frame;

					fake_fire((real)round / 48.0f, 200 * TICKS);
					glassed_map_screen_reset();
					for (frame = 0; frame < 600; frame++, fake_now++)
					{
						real x = stand.x, y = stand.y, away, sent_x, sent_y;
						struct royale_beam_hud_state beam;

						royale_beam_refuge(TRUE, 3.0f, &x, &y);
						away = hypotf(x - stand.x, y - stand.y);
						if (away < 2.0f || away > 50.0f || (frame && hypotf(x - last_x, y - last_y) > 4.0f * fabsf(step)))
							break;
						last_x = x;
						last_y = y;
						memset(&beam, 0, sizeof(beam));
						CHECK(glassed_map_safe_way(0, &stand, &beam), "no way at %.1f %.1f", stand.x, stand.y);
						sent_x = stand.x + beam.safe.i * (beam.away + 3.0f);
						sent_y = stand.y + beam.safe.j * (beam.away + 3.0f);
						CHECK(hypotf(sent_x - x, sent_y - y) < 1.6f, "running along the fire from %.0f %.0f, at %.1f %.1f: sent to "
							"%.1f %.1f, the nearest %.1f %.1f, left behind by %.1f", start_x, start_y, stand.x, stand.y, sent_x,
							sent_y, x, y, hypotf(sent_x - x, sent_y - y));
						frames++;
						/* (across the way) */
						sent_x = (x - stand.x) / away;
						sent_y = (y - stand.y) / away;
						stand.x -= step * sent_y;
						stand.y += step * sent_x;
					}
				}
			}
		}
		CHECK(frames > 20000, "only %ld frames of running", frames);
		/* looked for as they go, not every frame: a runner's three seconds */
		fake_fire(0.0f, 200 * TICKS);
		glassed_map_screen_reset();
		for (fake_searches = 0, round = 0; round < 90; round++)
		{
			real_point3d stand = { royale_beam.geometry.point.x * 0.3f + 0.075f * (real)round, royale_beam.geometry.point.y * 0.3f, 0.0f };
			struct royale_beam_hud_state beam;

			memset(&beam, 0, sizeof(beam));
			glassed_map_safe_way(0, &stand, &beam);
		}
		CHECK(fake_searches >= 10 && fake_searches <= 16, "a runner's way looked for %ld times in 90 frames", fake_searches);
		/* the map shut while they run on, or a respawn: the nearest at once,
		nothing of where they last looked from */
		for (frames = 0, round = 0; round < 48; round++)
		{
			for (side = 0; side < 12; side++)
			{
				for (speed = 0; speed < 8; speed++)
				{
					real_point3d stand = { -60.0f + 40.0f * (real)(side % 4), -45.0f + 45.0f * (real)(side / 4), 0.0f };
					struct royale_beam_hud_state beam;
					real x, y, sent_x, sent_y, gone = speed & 1 ? 15.0f : 4.0f;

					fake_fire((real)round / 48.0f, 200 * TICKS);
					glassed_map_screen_reset();
					memset(&beam, 0, sizeof(beam));
					glassed_map_safe_way(0, &stand, &beam);
					stand.x += gone * cosf((real)(speed / 2) * 1.5707963f);
					stand.y += gone * sinf((real)(speed / 2) * 1.5707963f);
					x = stand.x;
					y = stand.y;
					royale_beam_refuge(TRUE, 3.0f, &x, &y);
					if (hypotf(x - stand.x, y - stand.y) < 1.0f)
						continue;
					memset(&beam, 0, sizeof(beam));
					glassed_map_safe_way(0, &stand, &beam);
					sent_x = stand.x + beam.safe.i * (beam.away + 3.0f);
					sent_y = stand.y + beam.safe.j * (beam.away + 3.0f);
					CHECK(hypotf(sent_x - x, sent_y - y) < 0.01f, "looked again %.0f on, at %.1f %.1f: sent to %.1f %.1f, the nearest "
						"%.1f %.1f", gone, stand.x, stand.y, sent_x, sent_y, x, y);
					frames++;
				}
			}
		}
		CHECK(frames > 1000, "only %ld looks again", frames);
		return 0;
	}
	CASE("hud-arrow")
	{
		/* (royale_hud.c's) the HUD's arrow: to the land the map sends to,
		its metres the way there; none once there is none. Royale's as it
		ever was, straight from the beam, always */
		long seen = 0, none = 0, moves = 0, royale_moves = 0;
		short round;
		long seconds;

		for (round = 0; round < 16; round++)
		{
			for (seconds = 0; seconds < B30_SECONDS; seconds += 4)
			{
				real front, target, reach, x, y;
				short surge;

				fake_fire((real)round / 16.0f, seconds * TICKS);
				fake_model_make();
				fire_at(seconds * TICKS, &front, &target, &surge);
				reach = royale_beam_ring_reach(&royale_beam.geometry, target);
				for (x = -70.0f; x < 100.0f; x += 23.0f)
				{
					for (y = -70.0f; y < 75.0f; y += 23.0f)
					{
						struct royale_beam_hud_state beam;
						real dx, dy, away;

						fake_place.x = x;
						fake_place.y = y;
						fake_now += TICKS;
						fake_glassed = TRUE;
						fake_arrows = fake_metres_drawn = fake_warnings = fake_moves = 0;
						royale_hud_draw_beam(0, 0);
						CHECK(fake_arrows == fake_metres_drawn, "%ld arrows and %ld ways in metres", fake_arrows, fake_metres_drawn);
						CHECK(target < 1.0f || !fake_arrows, "%lds at %.0f %.0f: an arrow with no safe ground left", seconds, x, y);
						CHECK(target < 1.0f || !fake_moves, "%lds at %.0f %.0f: told to move, with no safe ground left", seconds, x, y);
						moves += fake_moves;
						none += target >= 1.0f && fake_warnings;
						CHECK(target >= 1.0f || fake_arrows == fake_warnings, "%lds at %.0f %.0f: %ld warnings, %ld arrows", seconds,
							x, y, fake_warnings, fake_arrows);
						if (fake_arrows)
						{
							dx = fake_arrow.x - x;
							dy = fake_arrow.y - y;
							away = sqrtf(dx * dx + dy * dy);
							CHECK(stays_safe(fake_arrow.x, fake_arrow.y, reach), "%lds at %.0f %.0f: the HUD's arrow to %.0f %.0f, which "
								"burns", seconds, x, y, fake_arrow.x, fake_arrow.y);
							CHECK(fabsf((real)fake_metres - away * 3.048f) <= 1.0f, "%ldm to ground %.0fm away", fake_metres, away * 3.048f);
							fake_words();
							CHECK(way_said(fake_text[fake_said("Safe ground is ")].text) == (glassed_screen_way(dx, dy) & 7),
								"%lds at %.0f %.0f: the HUD's arrow another way: %s", seconds, x, y,
								fake_text[fake_said("Safe ground is ")].text);
							seen++;
						}
						fake_glassed = FALSE;
						fake_arrows = fake_warnings = fake_moves = 0;
						royale_hud_draw_beam(0, 0);
						royale_beam_hud_state(&fake_place, &beam);
						royale_moves += target >= 1.0f && fake_moves;
						/* (to the last digits, which the compiler's rounding has) */
						CHECK(fake_arrows == fake_warnings && (!fake_arrows ||
							(fabsf(fake_arrow.x - (x + beam.safe.i * (beam.away + 3.0f))) < 0.001f &&
							fabsf(fake_arrow.y - (y + beam.safe.j * (beam.away + 3.0f))) < 0.001f)), "Royale's arrow moved");
					}
				}
			}
		}
		CHECK(seen > 1000 && none > 1000, "only %ld arrows, and %ld places with none left", seen, none);
		CHECK(moves > 100 && royale_moves > 100, "told to move %ld times, and in Royale's last sweep %ld", moves, royale_moves);
		return 0;
	}
	CASE("watching")
	{
		/* a player out of it: no way and no distance, the island's end said;
		and nobody is told of a fire that has not come */
		fake_state = ROYALE_PLAYER_SPECTATING;
		fake_fire(0.3f, 200 * TICKS);
		fake_model_make();
		fake_words();
		CHECK(fake_said("Safe ground") == NONE && fake_said("You are") == NONE && fake_said("The fire") == NONE,
			"told one watching: %s", fake_text[0].text);
		fake_fire(0.3f, (B30_SECONDS + 5) * TICKS);
		fake_model_make();
		fake_words();
		CHECK(fake_times_said("The whole island is on fire.") == 1, "the island's end not said to one watching");
		fake_state = ROYALE_PLAYER_ALIVE;
		fake_fire(0.3f, -1);
		memset(&fake_model, 0, sizeof(fake_model));
		fake_words();
		CHECK(fake_text_count == 1 && fake_times_said("The fire has not come yet.") == 1, "before PLAY: %s",
			fake_text[0].text);
		return 0;
	}
	CASE("key")
	{
		/* each row's picture is the map's own for what its words say */
		static struct { char const *words; struct glassed_map_sprite const *sprite; pixel32 color; } const rows[] =
		{
			{ "YOU", &glassed_map_arrow, GLASSED_MAP_BLUE }, { "SQUAD-MATE", NULL, 0 },
			{ "PELICAN BEACON", &glassed_map_beacon, GLASSED_MAP_BLUE }, { "GULAG", &glassed_map_skull, GLASSED_MAP_RED },
			{ "SUPPLY POD", &glassed_map_pod, GLASSED_MAP_NEXT }, { "HUNTERS", &glassed_map_crown, GLASSED_MAP_RED },
			{ "EDGE OF THE FIRE", NULL, GLASSED_MAP_RED }, { "NEXT SURGE", NULL, GLASSED_MAP_NEXT }, { "BURNING GROUND", NULL, 0 },
			{ "THE BEAM", &glassed_map_arrow, GLASSED_MAP_RED }
		};
		short index;

		fake_fire(0.0f, 100 * TICKS);
		fake_model_make();
		fake_draw(853.0f, 480.0f);
		for (index = 0; index < NUMBEROF(rows); index++)
		{
			long text = fake_said(rows[index].words), other, pieces = 0;
			pixel32 color = 0;
			real x, y;

			CHECK(text != NONE, "no %s in the key", rows[index].words);
			x = fake_text[text].x;
			y = fake_text[text].y + 0.5f * glassed_map_text_height(fake_drawn.layout.text);
			if (rows[index].sprite)
			{
				CHECK(sprite_at(x - 16.0f, y, &color) == rows[index].sprite && color == rows[index].color,
					"another picture beside %s, in %06X", rows[index].words, color);
			}
			else if (index == 1)
			{
				CHECK(fabsf(fake_triangle_y - y) < 0.5f && fabsf(fake_triangle_x - x + 16.0f) < 0.5f, "no triangle beside %s",
					rows[index].words);
			}
			else if (index == 8)
			{
				for (other = 0; other < fake_box_count; other++)
				{
					pieces += fabsf(0.5f * (fake_boxes[other].y0 + fake_boxes[other].y1) - y) < 0.5f &&
						fake_boxes[other].fill == GLASSED_MAP_GROUND;
				}
				CHECK(pieces == 1, "no ground beside %s", rows[index].words);
			}
			else
			{
				for (other = 0; other < fake_quad_count; other++)
				{
					if (fabsf(0.5f * (fake_quads[other].y[0] + fake_quads[other].y[2]) - y) > 0.5f ||
						fake_quads[other].x[0] < fake_drawn.layout.map_x1 || fake_quads[other].x[1] > x)
					{
						continue;
					}
					CHECK(fake_quads[other].color == rows[index].color, "%s in %06X", rows[index].words, fake_quads[other].color);
					pieces++;
				}
				CHECK(pieces == index - 5, "%s in %ld pieces", rows[index].words, pieces);
			}
		}
		return 0;
	}
	CASE("key-parts")
	{
		/* a row for what this match has for this player, and none for what it
		has not: no squad-mate, the gulag off, the Covenant off, each alone and
		together; the rest one under the other, each beside its own picture */
		enum { ALWAYS = 0, MATE = 1, GULAG = 2, COVENANT = 4 };
		static struct { char const *words; struct glassed_map_sprite const *sprite; short of; } const rows[] =
		{
			{ "YOU", &glassed_map_arrow, ALWAYS }, { "SQUAD-MATE", NULL, MATE }, { "PELICAN BEACON", &glassed_map_beacon, MATE },
			{ "GULAG", &glassed_map_skull, GULAG }, { "SUPPLY POD", &glassed_map_pod, ALWAYS },
			{ "HUNTERS", &glassed_map_crown, COVENANT }, { "EDGE OF THE FIRE", NULL, ALWAYS }, { "NEXT SURGE", NULL, ALWAYS },
			{ "BURNING GROUND", NULL, ALWAYS }, { "THE BEAM", &glassed_map_arrow, ALWAYS }
		};
		short off, index;

		for (off = 0; off < 8; off++)
		{
			real top = 0.0f;
			short row = 0;

			fake_alone = TEST_FLAG(off, 0);
			fake_gulag = !TEST_FLAG(off, 1);
			fake_covenant_off = TEST_FLAG(off, 2);
			fake_fire(0.0f, 100 * TICKS);
			fake_model_make();
			fake_draw(853.0f, 480.0f);
			for (index = 0; index < NUMBEROF(rows); index++)
			{
				boolean gone = (rows[index].of & off) != 0;
				pixel32 color = 0;
				long text;

				CHECK(fake_times_said(rows[index].words) == !gone, "%s in the key %ld times, with %s%s%s%s", rows[index].words,
					fake_times_said(rows[index].words), off & MATE ? "no squad-mate " : "", off & GULAG ? "no gulag " : "",
					off & COVENANT ? "no Covenant" : "", off ? "" : "all of it");
				if (gone)
					continue;
				text = fake_said(rows[index].words);
				if (!row)
					top = fake_text[text].y;
				CHECK(fabsf(fake_text[text].y - top - (real)row * GLASSED_MAP_KEY_ROW * fake_drawn.layout.scale) < 0.01f,
					"%s not in row %d of the key", rows[index].words, row);
				CHECK(!rows[index].sprite || sprite_at(fake_text[text].x - 16.0f, fake_text[text].y +
					0.5f * glassed_map_text_height(fake_drawn.layout.text), &color) == rows[index].sprite,
					"another picture beside %s in row %d", rows[index].words, row);
				row++;
			}
		}
		/* (alone, with a beacon called: it shows on the map, and the key says
		what it is) */
		fake_alone = TRUE;
		fake_gulag = TRUE;
		fake_covenant_off = FALSE;
		fake_fire(0.0f, 100 * TICKS);
		fake_input.beacon_count = 1;
		fake_input.beacon_x[0] = 60.0f;
		fake_input.beacon_called[0] = TRUE;
		fake_model_make();
		fake_draw(853.0f, 480.0f);
		CHECK(fake_times_said("PELICAN BEACON") == 1, "a called beacon in the key %ld times, alone",
			fake_times_said("PELICAN BEACON"));
		return 0;
	}
	CASE("gulag-off")
	{
		/* a match with the gametype's GULAG off: no marker, no row of the
		key, no line of the map's and none of the HUD's speaks of one, before
		its surge or after; the key's other rows close up, each still beside
		its own picture */
		static long const at[] = { 100, B30_GULAG_SECONDS + 1 };
		real pod_y[2];
		short off, index;

		for (off = 0; off < 2; off++)
		{
			long skulls, sprite, text;
			pixel32 color = 0;

			fake_gulag = !off;
			for (index = 0; index < NUMBEROF(at); index++)
			{
				fake_fire(0.0f, at[index] * TICKS);
				fake_input.gulag_closed = at[index] >= B30_GULAG_SECONDS;
				fake_model_make();
				fake_draw(853.0f, 480.0f);
				CHECK(fake_times_said("GULAG") == !off, "GULAG %s in the key %ld times", off ? "off" : "on",
					fake_times_said("GULAG"));
				CHECK(fake_times_said("The gulag is closed.") == (!off && index == 1) &&
					fake_times_said("Surge 3 closes the gulag.") == (!off && index == 0),
					"the map's words of a gulag %s, %lds in", off ? "off" : "on", at[index]);
				for (skulls = 0, sprite = 0; sprite < fake_sprite_count; sprite++)
					skulls += fake_sprites[sprite].sprite == &glassed_map_skull;
				CHECK(skulls == (off ? 0 : 2), "%ld skulls for a gulag %s", skulls, off ? "off" : "on");
			}
			pod_y[off] = fake_text[fake_said("SUPPLY POD")].y;
			text = fake_said("THE BEAM");
			CHECK(sprite_at(fake_text[text].x - 16.0f, fake_text[text].y + 0.5f * glassed_map_text_height(fake_drawn.layout.text),
				&color) == &glassed_map_arrow, "another picture beside THE BEAM, the gulag %s", off ? "off" : "on");
			/* (the HUD's, as its surge starts) */
			fake_fire(0.0f, B30_GULAG_SECONDS * TICKS);
			fake_closings = 0;
			royale_hud_draw_beam(0, 0);
			CHECK(fake_closings == !off, "the HUD says %ld times that a gulag %s is closed", fake_closings, off ? "off" : "on");
		}
		CHECK(fabsf(pod_y[0] - pod_y[1] - GLASSED_MAP_KEY_ROW * fake_drawn.layout.scale) < 0.01f,
			"SUPPLY POD %.1f higher with no GULAG over it", pod_y[0] - pod_y[1]);
		return 0;
	}
	CASE("beam")
	{
		/* the arrow: at the map's edge, pointing the way the beam is, its
		word beside it, the beam all the way round */
		struct glassed_map_layout const *layout = &fake_drawn.layout;
		short round;

		for (round = 0; round < 24; round++)
		{
			long word, index;
			real x, y, length, off_side;

			fake_fire((real)round / 24.0f, 60 * TICKS);
			fake_model_make();
			fake_draw(853.0f, 480.0f);
			for (index = fake_sprite_count - 1; index >= 0 && (fake_sprites[index].sprite != &glassed_map_arrow ||
				fake_sprites[index].x > layout->map_x1); index--)
				;
			CHECK(index >= 0, "no arrow to the beam");
			off_side = MIN(MIN(fake_sprites[index].x - layout->map_x0, layout->map_x1 - fake_sprites[index].x),
				MIN(fake_sprites[index].y - layout->map_y0, layout->map_y1 - fake_sprites[index].y));
			CHECK(off_side > 0.0f && off_side < 13.0f, "the arrow %.1f in from the map's edge", off_side);
			PLACE(royale_beam.geometry.point.x, royale_beam.geometry.point.y);
			x -= 0.5f * (layout->map_x0 + layout->map_x1);
			y -= 0.5f * (layout->map_y0 + layout->map_y1);
			length = sqrtf(x * x + y * y);
			/* (the sprite points down with no turn, and is turned clockwise) */
			CHECK(fabsf(-sinf(fake_sprites[index].turn) - x / length) < 0.01f &&
				fabsf(cosf(fake_sprites[index].turn) - y / length) < 0.01f, "the beam %.2f %.2f, the arrow points %.2f %.2f",
				x / length, y / length, -sinf(fake_sprites[index].turn), cosf(fake_sprites[index].turn));
			word = fake_said("BEAM");
			CHECK(word != NONE && (fake_text[word].justification ? fake_text[word].x + fake_text[word].width <
				fake_sprites[index].x : fake_text[word].x > fake_sprites[index].x), "its word not beside it");
		}
		return 0;
	}
	CASE("markers")
	{
		/* three beacons (lit, called, taken), the gulag open and closed,
		three pods (waiting, falling, landed), a downed squadmate */
		struct glassed_map_layout const *layout = &fake_drawn.layout;
		real x, y;
		pixel32 color = 0;
		long index, crosses;
		short closed;

		for (closed = 0; closed < 2; closed++)
		{
			fake_fire(0.0f, 100 * TICKS);
			fake_input.beacon_count = 3;
			fake_input.beacon_x[0] = 60.0f;
			fake_input.beacon_x[1] = 0.0f;
			fake_input.beacon_x[2] = -60.0f;
			fake_input.beacon_called[1] = TRUE;
			fake_input.beacon_taken[2] = TRUE;
			fake_input.have_gulag = TRUE;
			fake_input.gulag_x = 20.0f;
			fake_input.gulag_y = 40.0f;
			fake_input.gulag_closed = closed;
			fake_input.pod_count = 3;
			fake_input.pod_x[0] = -50.0f;
			fake_input.pod_x[1] = 0.0f;
			fake_input.pod_x[2] = 50.0f;
			fake_input.pod_y[0] = fake_input.pod_y[1] = fake_input.pod_y[2] = -40.0f;
			fake_input.now = 10000;
			fake_input.fall_ticks = 5 * TICKS;
			fake_input.ticks_per_second = TICKS;
			fake_input.pod_fall_start[0] = 10000 + 65 * TICKS;
			fake_input.pod_fall_start[1] = 10000 - TICKS;
			fake_input.pod_fall_start[2] = 10000 - 60 * TICKS;
			fake_input.viewer_slot = 0;
			fake_input.squad_count = 2;
			fake_input.squad_slot[1] = 1;
			fake_input.squad_living[1] = fake_input.squad_downed[1] = TRUE;
			fake_input.squad_x[1] = 30.0f;
			fake_input.squad_y[1] = -70.0f;
			fake_mate_count = 1;
			fake_model_make();
			fake_draw(853.0f, 480.0f);
			PLACE(60.0f, 0.0f);
			CHECK(sprite_at(x, y, &color) == &glassed_map_beacon && color == GLASSED_MAP_BLUE, "a lit beacon in %06X", color);
			PLACE(0.0f, 0.0f);
			CHECK(sprite_at(x, y, &color) == &glassed_map_beacon && color == GLASSED_MAP_BLUE,
				"a called beacon in %06X as its beat starts", color);
			PLACE(-60.0f, 0.0f);
			CHECK(sprite_at(x, y, &color) == &glassed_map_beacon && color == GLASSED_MAP_GREY,
				"a beacon the fire took in %06X", color);
			PLACE(20.0f, 40.0f);
			CHECK(sprite_at(x, y, &color) == &glassed_map_skull && color == (closed ? GLASSED_MAP_GREY : GLASSED_MAP_RED),
				"the gulag, closed %d, in %06X", closed, color);
			for (index = crosses = 0; index < fake_quad_count; index++)
			{
				real middle_x = 0.25f * (fake_quads[index].x[0] + fake_quads[index].x[1] + fake_quads[index].x[2] +
					fake_quads[index].x[3]);
				real middle_y = 0.25f * (fake_quads[index].y[0] + fake_quads[index].y[1] + fake_quads[index].y[2] +
					fake_quads[index].y[3]);

				crosses += fake_quads[index].bitmap == &fake_line && fabsf(middle_x - x) < 0.5f && fabsf(middle_y - y) < 0.5f &&
					fake_quads[index].color == GLASSED_MAP_RED;
			}
			CHECK(crosses == (closed ? 2 : 0), "the gulag, closed %d, crossed by %ld lines", closed, crosses);
			CHECK(fake_times_said("POD 1:05") == 1, "the pod to come's words");
			CHECK(fake_times_said("POD FALLING") == 1, "the falling pod's words");
			CHECK(fake_times_said("POD") == 1, "the landed pod's words");
			CHECK(fake_text[fake_said("POD 1:05")].x < fake_text[fake_said("POD FALLING")].x, "the pods' words swapped");
			CHECK(fake_times_said("SAM  DOWNED") == 1, "a downed squadmate not said to be");
		}
		return 0;
	}
	CASE("beacon-beat")
	{
		/* a called beacon swells by 35 percent and fades from blue to pale
		over 1.2 s; a quiet one and one the fire took are still */
		static unsigned long const times[] = { 0, 300, 600, 900, 1200 };
		static float const beats[] = { 0.0f, 0.5f, 1.0f, 0.5f, 0.0f };
		struct glassed_map_layout const *layout = &fake_drawn.layout;
		real base = 0.0f;
		real x, y;
		short time;

		fake_fire(0.0f, 100 * TICKS);
		fake_input.beacon_count = 3;
		fake_input.beacon_x[0] = 60.0f;
		fake_input.beacon_x[1] = 0.0f;
		fake_input.beacon_x[2] = -60.0f;
		fake_input.beacon_called[1] = fake_input.beacon_called[2] = TRUE;
		fake_input.beacon_taken[2] = TRUE;
		fake_model_make();
		for (time = 0; time < 5; time++)
		{
			long index, quiet = 0, called = 0, taken = 0;
			real called_height = 0.0f, taken_height = 0.0f;
			unsigned long pale = 0;

			fake_milliseconds = times[time];
			fake_draw(853.0f, 480.0f);
			for (index = 0; index < fake_sprite_count; index++)
			{
				if (fake_sprites[index].sprite != &glassed_map_beacon || fake_sprites[index].x >= layout->map_x1)
					continue;
				PLACE(60.0f, 0.0f);
				if (fabsf(fake_sprites[index].x - x) < 0.5f)
				{
					quiet++;
					base = fake_sprites[index].height;
				}
				PLACE(0.0f, 0.0f);
				if (fabsf(fake_sprites[index].x - x) < 0.5f)
				{
					called++;
					called_height = fake_sprites[index].height;
					if (fake_sprites[index].color == GLASSED_MAP_PALE)
						pale = fake_sprites[index].alpha;
				}
				PLACE(-60.0f, 0.0f);
				if (fabsf(fake_sprites[index].x - x) < 0.5f)
				{
					taken++;
					taken_height = fake_sprites[index].height;
					CHECK(fake_sprites[index].color == GLASSED_MAP_GREY, "a beacon the fire took beats at %lu ms", times[time]);
				}
			}
			CHECK(quiet == 1 && taken == 1, "%ld quiet and %ld taken at %lu ms", quiet, taken, times[time]);
			CHECK(fabsf(taken_height - base) < 0.01f, "a beacon the fire took beats at %lu ms", times[time]);
			CHECK(fabsf(called_height - base * (1.0f + 0.35f * beats[time])) < 0.05f, "a called beacon of height %f at %lu ms",
				called_height, times[time]);
			CHECK(fabsf((float)pale - 255.0f * beats[time]) < 2.0f, "a called beacon pale by %lu at %lu ms", pale, times[time]);
		}
		fake_milliseconds = 0;
		return 0;
	}
	CASE("prize")
	{
		/* their prize where it lies: one pale crown, PRIZE once on the map,
		HUNTERS' PRIZE in the key, and as many rows as before */
		struct glassed_map_layout const *layout = &fake_drawn.layout;
		long index, crowns = 0;
		real beam_row, x, y;
		pixel32 color = 0;

		fake_fire(0.0f, 100 * TICKS);
		fake_input.hunter_count = 2;
		fake_input.hunter_living[0] = fake_input.hunter_living[1] = FALSE;
		fake_model_make();
		fake_draw(853.0f, 480.0f);
		beam_row = fake_text[fake_said("THE BEAM")].y;
		CHECK(fake_times_said("PRIZE") == 0 && fake_times_said("HUNTERS' PRIZE") == 0 && fake_times_said("HUNTERS") == 1,
			"a prize said with none lying");
		fake_input.have_prize = TRUE;
		fake_input.prize_x = 20.0f;
		fake_input.prize_y = 0.0f;
		fake_model_make();
		fake_draw(853.0f, 480.0f);
		for (index = 0; index < fake_sprite_count; index++)
			crowns += fake_sprites[index].sprite == &glassed_map_crown && fake_sprites[index].x < layout->map_x1;
		CHECK(crowns == 1, "%ld crowns on the map", crowns);
		PLACE(20.0f, 0.0f);
		CHECK(sprite_at(x, y, &color) == &glassed_map_crown && color == GLASSED_MAP_NEXT, "the prize's crown in %06X", color);
		CHECK(fake_times_said("PRIZE") == 1, "PRIZE said %ld times", fake_times_said("PRIZE"));
		CHECK(fake_times_said("HUNTERS' PRIZE") == 1 && fake_times_said("HUNTERS") == 0, "the key's row not the prize's");
		for (index = 0; index < fake_sprite_count; index++)
		{
			if (fake_sprites[index].sprite == &glassed_map_crown && fake_sprites[index].x >= layout->map_x1)
				CHECK(fake_sprites[index].color == GLASSED_MAP_NEXT, "the key's crown in %06X", fake_sprites[index].color);
		}
		CHECK(fabsf(fake_text[fake_said("THE BEAM")].y - beam_row) < 0.01f, "the key grew a row");
		return 0;
	}
	CASE("hunters")
	{
		/* one word for the pair; the second's once the first is dead */
		short living;

		for (living = 1; living < 4; living++)
		{
			long crowns = 0, index;

			fake_fire(0.0f, 100 * TICKS);
			fake_input.hunter_count = 2;
			fake_input.hunter_x[0] = 20.0f;
			fake_input.hunter_x[1] = 50.0f;
			fake_input.hunter_living[0] = living & 1;
			fake_input.hunter_living[1] = living >> 1;
			fake_model_make();
			fake_draw(853.0f, 480.0f);
			for (index = 0; index < fake_sprite_count; index++)
				crowns += fake_sprites[index].sprite == &glassed_map_crown && fake_sprites[index].x < fake_drawn.layout.map_x1;
			CHECK(crowns == (living == 3 ? 2 : 1), "living %d: %ld crowns", living, crowns);
			/* (and the key's) */
			CHECK(fake_times_said("HUNTERS") == 2, "living %d: HUNTERS said %ld times", living,
				fake_times_said("HUNTERS") - 1);
		}
		return 0;
	}
	CASE("no-island")
	{
		/* the first second on the ground: the fire, the next surge and the
		glassed ground, the island still to come */
		long index, whole = 0, dashed = 0, filled = 0, washed = 0;

		fake_fire(0.1f, 60 * TICKS);
		fake_model_make();
		fake_draw(853.0f, 480.0f);
		for (index = 0; index < fake_quad_count; index++)
		{
			boolean line = fake_quads[index].bitmap == &fake_line && fake_quads[index].x[0] < fake_drawn.layout.map_x1;

			whole += line && fake_quads[index].color == GLASSED_MAP_RED;
			dashed += line && fake_quads[index].color == GLASSED_MAP_NEXT;
			filled += fake_quads[index].bitmap == &fake_island || !fake_quads[index].bitmap;
			washed += fake_quads[index].bitmap == &fake_wash;
		}
		CHECK(whole > 3 && dashed > 8, "no lines before the island is made: the fire in %ld pieces, the next surge in %ld",
			whole, dashed);
		CHECK(washed == 1, "the glassed ground not shown before the island is made");
		CHECK(!filled, "an island drawn that is not made");
		fake_island_made = TRUE;
		fake_draw(853.0f, 480.0f);
		CHECK(fake_quads[0].bitmap == &fake_island && fake_quads[1].bitmap == &fake_wash, "the island not under the red");
		return 0;
	}
	CASE("action")
	{
		/* what holding action would do, which the panel covers: said on it,
		clear of its other words, in the whole panel and the compact one */
		static struct { real width, height; } const views[] =
			{ { 853.0f, 480.0f }, { 1067.0f, 480.0f }, { 640.0f, 480.0f }, { 853.0f, 240.0f }, { 426.0f, 240.0f } };
		struct glassed_map_layout const *layout = &fake_drawn.layout;
		short index;

		fake_fire(0.0f, 100 * TICKS);
		fake_model_make();
		for (index = 0; index < NUMBEROF(views); index++)
		{
			long text, other, box;

			fake_may_call = fake_callable = fake_in_reach = FALSE;
			fake_calling = NONE;
			fake_draw(views[index].width, views[index].height);
			CHECK(fake_said("HOLD ACTION") == NONE && fake_said("CALLING") == NONE, "an action with nothing to do");
			/* (the footer: how to have the scores, in its place) */
			text = fake_said("TAP, THEN HOLD FOR SCORES");
			other = fake_said("LET GO TO CLOSE");
			CHECK((text == NONE) == layout->compact && (other == NONE) == layout->compact,
				"%.0f x %.0f: the footer does not say how to have the scores", views[index].width, views[index].height);
			/* (25 letters from its right edge, the other's fifteen from its left, each at most 11 units wide) */
			CHECK(text == NONE || (fake_text[text].y == fake_text[other].y && fake_text[text].justification == 1 &&
				fake_text[text].x + fake_text[text].width <= layout->x1 && fake_text[text].x + fake_text[text].width -
				25.0f * 11.0f * layout->text > fake_text[other].x + 15.0f * 11.0f * layout->text),
				"%.0f x %.0f: how to have the scores over the footer's words", views[index].width, views[index].height);
			fake_may_call = fake_callable = fake_in_reach = TRUE;
			fake_draw(views[index].width, views[index].height);
			text = fake_said("HOLD ACTION TO CALL A PELICAN");
			CHECK(text != NONE, "%.0f x %.0f: the call for a Pelican not said", views[index].width, views[index].height);
			CHECK(fake_said("TAP, THEN HOLD FOR SCORES") == NONE, "%.0f x %.0f: the scores' words under the call",
				views[index].width, views[index].height);
			CHECK(fake_text[text].x >= layout->x0 && fake_text[text].x + fake_text[text].width <= layout->x1 &&
				fake_text[text].y >= layout->y0 && fake_text[text].y + glassed_map_text_height(layout->text) <= layout->y1,
				"%.0f x %.0f: the call off the panel", views[index].width, views[index].height);
			/* (the footer's fifteen letters, each at most 11 units of the HUD's font wide) */
			other = fake_said("LET GO TO CLOSE");
			CHECK(layout->compact || fake_text[text].x > fake_text[other].x + 15.0f * 11.0f * layout->text,
				"%.0f x %.0f: the call over the footer's words", views[index].width, views[index].height);
			/* (held: how far along) */
			fake_calling = 2;
			fake_call_progress = 0.5f;
			fake_draw(views[index].width, views[index].height);
			CHECK(fake_said("CALLING A PELICAN FOR SAM") != NONE, "the call held not said");
			for (box = fake_box_count - 1; box > 0 && (fake_boxes[box].fill != GLASSED_MAP_PALE ||
				fake_boxes[box].y0 != fake_boxes[box - 1].y0); box--)
				;
			CHECK(box > 0 && fabsf((fake_boxes[box].x1 - fake_boxes[box].x0) /
				(fake_boxes[box - 1].x1 - fake_boxes[box - 1].x0) - 0.5f) < 0.01f && fake_boxes[box].y1 <= layout->y1,
				"%.0f x %.0f: no bar half along", views[index].width, views[index].height);
		}
		return 0;
	}
	CASE("downed")
	{
		/* a downed player's own line, in the same places: how long is left,
		red, then their revive, each with its bar */
		static struct { real width, height; } const views[] = { { 853.0f, 480.0f }, { 853.0f, 240.0f } };
		short index;

		fake_state = ROYALE_PLAYER_DOWNED;
		fake_may_call = fake_callable = TRUE;
		fake_fire(0.0f, 100 * TICKS);
		fake_model_make();
		for (index = 0; index < NUMBEROF(views); index++)
		{
			long text, box;

			fake_revive = 0.0f;
			fake_downed_left = 450;
			fake_draw(views[index].width, views[index].height);
			text = fake_said("DOWNED  -  HOLD ON FOR A REVIVE  16");
			CHECK(text != NONE && fake_text[text].color == GLASSED_MAP_RED, "a downed player not told how long is left");
			CHECK(fake_said("TAP, THEN") == NONE && fake_said("SAM IS") == NONE, "a downed player told another thing too");
			for (box = fake_box_count - 1; box > 0 && (fake_boxes[box].fill != GLASSED_MAP_RED ||
				fake_boxes[box].y0 != fake_boxes[box - 1].y0); box--)
				;
			CHECK(box > 0 && fabsf((fake_boxes[box].x1 - fake_boxes[box].x0) /
				(fake_boxes[box - 1].x1 - fake_boxes[box - 1].x0) - 0.5f) < 0.01f, "no bar of what is left");
			fake_revive = 0.25f;
			fake_draw(views[index].width, views[index].height);
			text = fake_said("BEING REVIVED");
			CHECK(text != NONE && fake_text[text].color == GLASSED_MAP_PALE && fake_said("DOWNED") == NONE,
				"a downed player not told of their revive");
			for (box = fake_box_count - 1; box > 0 && (fake_boxes[box].fill != GLASSED_MAP_PALE ||
				fake_boxes[box].y0 != fake_boxes[box - 1].y0); box--)
				;
			CHECK(box > 0 && fabsf((fake_boxes[box].x1 - fake_boxes[box].x0) /
				(fake_boxes[box - 1].x1 - fake_boxes[box - 1].x0) - 0.25f) < 0.01f, "no bar of the revive");
		}
		return 0;
	}
	CASE("action-words")
	{
		/* (royale_hud.c's: the HUD's and the map's are the same) */
		wchar_t text[96];
		real progress;

		fake_may_call = fake_callable = TRUE;
		CHECK(royale_hud_action_words(0, text, 96, &progress) && text[0] == 'S' && progress < 0.0f,
			"not told to call at a beacon");
		fake_callable = FALSE;
		CHECK(!royale_hud_action_words(0, text, 96, &progress), "told to call with no beacon lit");
		fake_may_call = FALSE;
		fake_mate_state = ROYALE_PLAYER_DOWNED;
		CHECK(royale_hud_action_words(0, text, 96, &progress) && progress < 0.0f && text[0] == 'S', "not told to revive");
		fake_revive = 0.25f;
		CHECK(royale_hud_action_words(0, text, 96, &progress) && progress == 0.25f && text[0] == 'R', "no revive's bar");
		fake_state = ROYALE_PLAYER_SPECTATING;
		CHECK(!royale_hud_action_words(0, text, 96, &progress), "told to one watching");
		return 0;
	}
	CASE("up")
	{
		/* up from its second frame to the one after its last, over half
		shown, in its own view alone; never under the results' scores; and
		nothing of it left after a match */
		fake_fire(0.0f, 100 * TICKS);
		fake_model_make();
		render.frame_index = 500;
		fake_hold(1);
		CHECK(!glassed_map_up(1), "up before it is held");
		CHECK(glassed_map_draw(1, 0.3f) && !glassed_map_up(1), "up while it is mostly clear");
		render.frame_index++;
		glassed_map_draw(1, 1.0f);
		render.frame_index++;
		CHECK(glassed_map_up(1), "not up while it is held");
		CHECK(!glassed_map_up(0), "up in another player's view");
		render.frame_index++;
		CHECK(!glassed_map_up(1), "up two frames after it was drawn");
		glassed_map_draw(1, 1.0f);
		fake_phase = ROYALE_PHASE_RESULTS;
		render.frame_index++;
		CHECK(!glassed_map_draw(1, 1.0f), "drawn over the results");
		render.frame_index++;
		CHECK(!glassed_map_up(1), "up over the results");
		fake_phase = ROYALE_PHASE_PLAY;
		glassed_map_draw(1, 1.0f);
		glassed_map_control(1, FALSE, 0.1f, &fade);
		glassed_map_let_go(1);
		CHECK(!glassed_map_up(1), "up once it is let go");
		fake_hold(1);
		glassed_map_draw(1, 1.0f);
		glassed_map_name_at[1][3] = 4;
		CHECK(!fake_clocks && !fake_log_lines, "timed with the log off");
		glassed_map_screen_reset();
		CHECK(!glassed_map_up(1) && !glassed_map_name_at[1][3] && !glassed_map_presses[1].held, "kept after the match");
		return 0;
	}
	CASE("log")
	{
		/* (a network test's) opened and closed, once each */
		short index;

		fake_fire(0.0f, 100 * TICKS);
		fake_model_make();
		fake_logs = TRUE;
		fake_hold(0);
		for (index = 0; index < 10; index++, render.frame_index++)
			glassed_map_draw(0, 1.0f);
		glassed_map_let_go(0);
		glassed_map_let_go(0);
		CHECK(fake_log_lines == 2 && strstr(fake_log[0], "open for local player 0 at match tick 1234") &&
			strstr(fake_log[1], "closed for local player 0 at match tick 1234: up for 10 frames"), "%ld lines: %s",
			fake_log_lines, fake_log[0]);
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
