/*
GLASSED_HUD_SPOTS.C (test)

What Glassed's HUD has in the world at a supply pod and at a beacon
(port/linux/game/royale_hud.c): a pod's pale arrow with POD, a beacon's blue
target ring; on the screen, behind something, and off it, where each still
has the arrow that points the way. test_glassed_hud_spots.py takes the code
(generated.inc).
*/

#include "harness.h"
#include <math.h>
#include <string.h>
#include <wchar.h>

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define GLASSED_SCREEN_MAXIMUM_PODS 8

typedef unsigned int pixel32;
typedef struct { short x0, y0, x1, y1; } rectangle2d;
typedef struct { short x, y; } point2d;
typedef struct { real x, y; } real_point2d;
typedef struct { real red, green, blue; } real_rgb_color;
typedef struct { real alpha, red, green, blue; } real_argb_color;

static struct { struct { rectangle2d viewport_bounds; } camera; } render = { { { 100, 50, 953, 530 } } };
static struct { short nav_index; } royale_hud;

/* ---------- the match: one player, three beacons, three pods */
enum { FAKE_DEFAULT = 0, FAKE_TARGET = 4 };
static boolean fake_glassed = TRUE, fake_may_call = TRUE, fake_alive = TRUE, fake_target_there = TRUE;
static boolean fake_hidden, fake_off;
static boolean royale_glassed(void) { return fake_glassed; }
static boolean royale_beacon_may_call(long player_index) { return fake_glassed && fake_may_call; }
static short royale_glassed_beacon_count(void) { return 3; }
static boolean royale_beacon_lit(short index) { return index != 1; }
static boolean royale_glassed_beacon(short index, real_point3d *position)
{
	position->x = (real)index;
	position->y = position->z = 0.0f;
	return TRUE;
}
static boolean glassed_screen_pod_arrow_shown(short local_player_index, short pod, real_point3d *position)
{
	position->x = 10.0f + (real)pod;
	position->y = position->z = 0.0f;
	return pod == 2;
}
static long royale_hud_living_unit(long player_index) { return fake_alive ? 7 : NONE; }
static void unit_get_head_position(long unit_index, real_point3d *head) { memset(head, 0, sizeof(*head)); }
static boolean royale_hud_font(long *font_index, short *line) { *font_index = 1; *line = 16; return TRUE; }
static short hud_find_nav_point_quietly(char const *name) { return !strcmp(name, "target_blue") && fake_target_there ? FAKE_TARGET : NONE; }
static short royale_hud_nav_index(void) { return royale_hud.nav_index = FAKE_DEFAULT; }
static short hud_get_nav_point_render_type(short local_player_index, real_point3d const *head, real_point3d const *position,
	long reference_index) { return fake_hidden ? 2 : 0; }
static void pixel32_to_real_argb_color(pixel32 pixel, real_argb_color *color)
{
	color->alpha = (real)(pixel >> 24) / 255.0f;
	color->red = (real)(pixel >> 16 & 255) / 255.0f;
	color->green = (real)(pixel >> 8 & 255) / 255.0f;
	color->blue = (real)(pixel & 255) / 255.0f;
}
static real square_root(real x) { return sqrtf(x); }

/* ---------- what is drawn */
static struct { real_point3d position; short nav_index, type; pixel32 color; } fake_points[8];
static struct { short nav_index, type; real x, y, height; pixel32 color; } fake_arrows[8];
static struct { wchar_t words[32]; real x, y; pixel32 color; } fake_texts[8];
static long fake_point_count, fake_arrow_count, fake_text_count;
/* (where the next waypoint is drawn, in the viewport: its middle at 426.5, 240) */
static real_point2d fake_drawn = { 300.0f, 200.0f };
static real_point2d fake_mark;
static pixel32 fake_pixel(real red, real green, real blue)
{
	return (pixel32)(red * 255.0f + 0.5f) << 16 | (pixel32)(green * 255.0f + 0.5f) << 8 | (pixel32)(blue * 255.0f + 0.5f);
}
static boolean hud_render_nav_point_colored(short local_player_index, real_point3d const *position, short nav_index,
	short waypoint_type, real_rgb_color const *color, real alpha, real_point2d *drawn_position, real *half_height,
	short *drawn_type)
{
	fake_points[fake_point_count].position = *position;
	fake_points[fake_point_count].nav_index = nav_index;
	fake_points[fake_point_count].type = fake_off ? 1 : waypoint_type;
	fake_points[fake_point_count++].color = fake_pixel(color->red, color->green, color->blue);
	*drawn_position = fake_drawn;
	*half_height = 12.0f;
	*drawn_type = fake_off ? 1 : waypoint_type;
	return TRUE;
}
static boolean hud_render_nav_point_arrow(short nav_index, short waypoint_type, real_point2d const *center, real height,
	real_rgb_color const *color, real alpha)
{
	fake_arrows[fake_arrow_count].nav_index = nav_index;
	fake_arrows[fake_arrow_count].type = waypoint_type;
	fake_arrows[fake_arrow_count].x = center->x;
	fake_arrows[fake_arrow_count].y = center->y;
	fake_arrows[fake_arrow_count].height = height;
	fake_arrows[fake_arrow_count++].color = fake_pixel(color->red, color->green, color->blue);
	return TRUE;
}
static void hud_draw_mark_begin(real x, real y, point2d *whole)
{
	whole->x = (short)floorf(x);
	whole->y = (short)floorf(y);
	fake_mark.x = x - whole->x;
	fake_mark.y = y - whole->y;
}
static void hud_draw_mark_end(void) { fake_mark.x = fake_mark.y = 0.0f; }
static void royale_hud_text(rectangle2d const *bounds, short justification, wchar_t const *text, real_argb_color const *color)
{
	wcsncpy(fake_texts[fake_text_count].words, text, 31);
	fake_texts[fake_text_count].x = 0.5f * (bounds->x0 + bounds->x1) + fake_mark.x;
	fake_texts[fake_text_count].y = 0.5f * (bounds->y0 + bounds->y1) + fake_mark.y;
	fake_texts[fake_text_count++].color = fake_pixel(color->red, color->green, color->blue);
}

/* ---------- the rest of the HUD, counted */
#define GLASSED_SCREEN_MAXIMUM_SQUAD 4
#define NUMBEROF(a) ((long)(sizeof(a) / sizeof((a)[0])))
enum royale_phase { ROYALE_PHASE_NONE, ROYALE_PHASE_INSERTION, ROYALE_PHASE_RESULTS };
enum { ROYALE_PLAYER_ALIVE, ROYALE_PLAYER_GULAG };
static void *hud_globals = &render;
static boolean fake_map_up;
static long fake_words_count;
static long local_player_get_player_index(short local_player_index) { return local_player_index; }
static boolean royale_active(void) { return TRUE; }
static enum royale_phase royale_phase(void) { return ROYALE_PHASE_INSERTION; }
static short royale_player_state(long player_index) { return ROYALE_PLAYER_ALIVE; }
static long royale_squadmate_of(long player_index) { return 1; }
static short glassed_screen_squad_others(long player_index, long *others, short maximum) { others[0] = 1; return 1; }
static boolean glassed_map_up(short local_player_index) { return fake_map_up; }
static void royale_hud_draw_mate(short local_player_index, long player_index, long mate_index) { }
static void royale_hud_draw_state(short local_player_index, long player_index) { fake_words_count++; }
static void royale_hud_draw_counts(short local_player_index, long player_index) { fake_words_count++; }
static void royale_hud_draw_beam(short local_player_index, long player_index) { fake_words_count++; }

#include "generated.inc"

static void fake_frame(void)
{
	fake_point_count = fake_arrow_count = fake_text_count = fake_words_count = 0;
	royale_hud_draw(0);
}

static boolean near_to(real a, real b, real within) { return fabsf(a - b) <= within; }

/* beside a mark drawn at fake_drawn and nearer the view's middle, clear of the arrow there (12 either way) */
static boolean fake_inward(real x, real y)
{
	real from_x = fake_drawn.x - 426.5f, from_y = fake_drawn.y - 240.0f;
	real to_x = x - 426.5f, to_y = y - 240.0f;
	real apart = sqrtf((x - fake_drawn.x) * (x - fake_drawn.x) + (y - fake_drawn.y) * (y - fake_drawn.y));

	return sqrtf(to_x * to_x + to_y * to_y) < sqrtf(from_x * from_x + from_y * from_y) && apart > 18.0f && apart < 48.0f;
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";

	CASE("seen")
	{
		/* two beacons lit of three, one pod's arrow up: each its own look, whether or not something is in the way */
		short hidden;

		for (hidden = 0; hidden < 2; hidden++)
		{
			fake_hidden = (boolean)hidden;
			fake_frame();
			CHECK(fake_point_count == 3 && !fake_arrow_count, "%ld waypoints and %ld more", fake_point_count, fake_arrow_count);
			CHECK(fake_points[0].position.x == 0.0f && fake_points[1].position.x == 2.0f && fake_points[2].position.x == 12.0f,
				"a waypoint at another place");
			CHECK(fake_points[0].nav_index == FAKE_TARGET && fake_points[0].type == 0, "a beacon has not the target ring: %d, %d",
				fake_points[0].nav_index, fake_points[0].type);
			CHECK(fake_points[0].color == 0x2896FF, "a beacon in %06X", fake_points[0].color);
			CHECK(fake_points[2].nav_index == FAKE_DEFAULT && fake_points[2].type == (hidden ? 2 : 0),
				"a pod has not the arrow: %d, %d", fake_points[2].nav_index, fake_points[2].type);
			CHECK(fake_points[2].color == 0xFFE6E6, "a pod in %06X", fake_points[2].color);
			CHECK(fake_text_count == 1 && !wcscmp(fake_texts[0].words, L"POD") && fake_texts[0].color == 0xFFE6E6,
				"%ld words at a pod", fake_text_count);
			CHECK(near_to(fake_texts[0].x, fake_drawn.x, 0.1f) && near_to(fake_texts[0].y, fake_drawn.y - 20.0f, 0.1f),
				"POD at %.1f, %.1f, not over its arrow", fake_texts[0].x, fake_texts[0].y);
		}
		return 0;
	}
	CASE("off")
	{
		/* off the screen, all about its edge: the arrow that points the way, the ring or POD beside it on the inside */
		static real_point2d const places[] = { { 40.0f, 240.0f }, { 813.0f, 240.0f }, { 426.0f, 30.0f }, { 426.0f, 450.0f },
			{ 120.0f, 80.0f }, { 730.0f, 400.0f } };
		short index;

		fake_off = TRUE;
		for (index = 0; index < (short)(sizeof(places) / sizeof(places[0])); index++)
		{
			fake_drawn = places[index];
			fake_frame();
			CHECK(fake_point_count == 3 && fake_arrow_count == 2 && fake_text_count == 1, "%ld arrows, %ld rings, %ld words",
				fake_point_count, fake_arrow_count, fake_text_count);
			CHECK(fake_arrows[0].nav_index == FAKE_TARGET && fake_arrows[0].type == 0 && fake_arrows[0].color == 0x2896FF,
				"no ring beside a beacon's arrow");
			CHECK(fake_inward(fake_arrows[0].x, fake_arrows[0].y), "the ring at %.1f, %.1f for an arrow at %.1f, %.1f",
				fake_arrows[0].x, fake_arrows[0].y, fake_drawn.x, fake_drawn.y);
			CHECK(fake_inward(fake_texts[0].x, fake_texts[0].y), "POD at %.1f, %.1f for an arrow at %.1f, %.1f",
				fake_texts[0].x, fake_texts[0].y, fake_drawn.x, fake_drawn.y);
		}
		return 0;
	}
	CASE("none")
	{
		/* no beacon's while there is no call to be had, none in Royale, and nothing for the dead; a map without the target
		ring has the arrow */
		fake_may_call = FALSE;
		fake_frame();
		CHECK(fake_point_count == 1, "beacons with no call to be had: %ld", fake_point_count - 1);
		fake_may_call = TRUE;
		fake_glassed = FALSE;
		fake_frame();
		CHECK(!fake_point_count, "waypoints in Royale: %ld", fake_point_count);
		fake_glassed = TRUE;
		fake_alive = FALSE;
		fake_frame();
		CHECK(!fake_point_count, "waypoints for the dead: %ld", fake_point_count);
		fake_alive = TRUE;
		fake_target_there = FALSE;
		fake_frame();
		CHECK(fake_point_count == 3 && fake_points[0].nav_index == FAKE_DEFAULT, "no beacons on a map without the ring");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
