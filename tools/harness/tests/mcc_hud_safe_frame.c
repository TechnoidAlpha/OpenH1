#include "harness.h"

/* port/linux/game/mcc_hud_draw.c's MCC HUD frame kept inside the view's safe
rectangle (display.safe_area, hud_draw.c's hud_safe_area_begin) */

typedef struct { short x, y; } point2d;
typedef struct { short y0, x0, y1, x1; } rectangle2d;
struct hud_placement_definition { point2d offset; short pad; };
struct bitmap_data { point2d registration_point; short width, height; };
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#define MCC_HUD_NATIVE_FRAME 1
static int mcc_cache_tags_loaded(void) { return 1; }
static long halo_screen_width(void) { return 853; }
static short mcc_weapon_frame = NONE;
static boolean mcc_native_view;
static boolean mcc_hud_safe_active;
static rectangle2d mcc_hud_safe_window, mcc_hud_safe_bounds;
#include "under_test.inc"

static int failures;

static void expect(char const *what, short anchor, rectangle2d const *window, short x, short y)
{
	static rectangle2d const viewport = {0, 0, 480, 853};
	struct hud_placement_definition placement = {{0, 0}, 0};
	point2d point = {0, 0};

	if (!mcc_hud_anchor_point(anchor, &placement, NULL, 1.0f, window, &viewport, &point) ||
		point.x != x || point.y != y)
	{
		printf("FAIL %s: anchor %d at %d,%d, wanted %d,%d\n", what, anchor, point.x, point.y, x, y);
		failures++;
	}
}

int main(void)
{
	/* the game's own window, 64 and 36 in from a 853 by 480 view; MCC's frame
	pushed out from it (by 42 across, 24 down: 22, 12) */
	rectangle2d const game = {36, 64, 444, 789};
	/* the safe rectangles at 90% (43, 24 in) and 85% (64, 36 in) */
	rectangle2d const safe90 = {24, 43, 456, 810};
	rectangle2d const safe85 = {36, 64, 444, 789};

	mcc_hud_safe_area(NULL, NULL);
	expect("100%", 0, &game, 22, 12);
	expect("100%", 3, &game, 831, 468);
	/* (the HUD's window as hud_safe_area_begin leaves it: the game's, kept
	inside the safe rectangle; the frame still measured from the game's) */
	mcc_hud_safe_area(&game, &safe90);
	expect("90%", 0, &game, 43, 24);
	expect("90%", 3, &game, 810, 456);
	expect("90% top middle", 5, &game, 426, 24);
	mcc_hud_safe_area(&game, &safe85);
	expect("85%", 0, &safe85, 64, 36);
	expect("85%", 3, &safe85, 789, 444);
	mcc_hud_safe_area(NULL, NULL);
	expect("100% again", 0, &game, 22, 12);
	if (failures)
		return 1;
	printf("safe frame ok\n");
	return 0;
}
