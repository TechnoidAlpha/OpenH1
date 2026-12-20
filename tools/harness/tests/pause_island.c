/*
PAUSE_ISLAND.C (test)

The screen a multiplayer game's pause menu opens as (menu_screen.c's
menu_screen_pause_name), on a multiplayer map, which has the Xbox's, and on a
campaign level, which has only the campaign's: Royale's and Glassed's
island. test_pause_island.py takes the function (under_test.inc).
*/

#include "harness.h"

#define NUMBEROF(array) ((int)(sizeof(array) / sizeof((array)[0])))
#define UI_WIDGET_DEFINITION_TAG 'DeLa'
#define SCREEN_PAUSE_GAME_FLAG 0x2

#define SOLO "ui\\shell\\solo_game\\pause_game\\pause_game"
#define MULTIPLAYER "ui\\shell\\multiplayer_game\\pause_game\\1p_pause_game"

static boolean campaign_map, looks = TRUE, stand_ins = TRUE, file_there = TRUE;

static struct { char const *screen; } const screen_places[] = { { "lobby" }, { "pause" } };
static struct { char focused[2][8]; } screens;

/* (the map's own pause screens, and the port's, which every map is given) */
static long tag_loaded(unsigned long group, char const *name)
{
	if (!strcmp(name, SOLO))
		return campaign_map ? 1 : NONE;
	if (!strcmp(name, MULTIPLAYER))
		return campaign_map ? NONE : 2;
	return stand_ins && !strncmp(name, "pc\\screens\\pause", 16) ? 3 : NONE;
}
/* (the campaign's pauses the game; a multiplayer game's does not) */
static long menu_tags_flags(long tag_index) { return tag_index == 1 ? SCREEN_PAUSE_GAME_FLAG : 0; }
static boolean menu_engine_looks(void) { return looks; }
static void screens_names_give(void) {}
static unsigned long ui_widget_port_milliseconds(void) { return 0; }
static void menu_screens_poll(unsigned long now) {}
static void const *menu_screens_find(char const *name) { return file_there ? name : NULL; }
static boolean screen_blocks_found(void) { return TRUE; }

#include "under_test.inc"

#define CHECK_OPENS(name, wanted, where) \
	CHECK(!strcmp(menu_screen_pause_name(name), wanted), "%s: %s", where, menu_screen_pause_name(name))

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("island")
	{
		campaign_map = TRUE;
		strcpy(screens.focused[1], "leave");
		CHECK_OPENS(MULTIPLAYER, "pc\\screens\\pause_live", "on the island");
		CHECK(!screens.focused[1][0], "not on its first row");
		/* (the port's not there: never the campaign's) */
		file_there = FALSE;
		CHECK_OPENS(MULTIPLAYER, MULTIPLAYER, "without its file");
		file_there = TRUE;
		stand_ins = FALSE;
		CHECK_OPENS(MULTIPLAYER, MULTIPLAYER, "without the port's screens");
		stand_ins = TRUE;
		looks = FALSE;
		CHECK_OPENS(MULTIPLAYER, MULTIPLAYER, "with the classic menus");
		return 0;
	}
	CASE("others")
	{
		CHECK_OPENS(MULTIPLAYER, "pc\\screens\\pause_live", "on a multiplayer map");
		CHECK(menu_screen_pause_name(NULL) == NULL, "no name");
		looks = FALSE;
		CHECK_OPENS(MULTIPLAYER, MULTIPLAYER, "a multiplayer map, the classic menus");
		looks = TRUE;
		campaign_map = TRUE;
		CHECK_OPENS(SOLO, "pc\\screens\\pause_campaign", "the campaign");
		looks = FALSE;
		CHECK_OPENS(SOLO, SOLO, "the campaign, the classic menus");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
