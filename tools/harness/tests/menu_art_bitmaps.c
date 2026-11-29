/*
MENU_ART_BITMAPS.C (test)

The bitmaps of the screens' <art>s (port/linux/game/menu_tags.c's
art_bitmaps_collect and art_bitmap_name): each SVG at each size once, in
the order the screens have them; past the most, the rest logged and not
drawn; each bitmap's tag named as the screens find it. test_menu_art_bitmaps.py
takes the code (under_test.inc) and the screens' header (menu_screens.h).

The world: the screens read (menu_screens_at), each a list of blocks, and
the platform's log.
*/

#include "harness.h"

#include <stdarg.h>

#include "menu_screens.h"

/* the platform's log: its last line, and how many */
static char logged[512];
static int log_count;

static void platform_log(char const *format, ...)
{
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(logged, sizeof(logged), format, arguments);
	va_end(arguments);
	log_count++;
}

#include "under_test.inc"

/* the screens read */
static struct menu_screen screens[3];
static int screen_count;

static struct menu_screen const *screen_at(int index)
{
	return index >= 0 && index < screen_count ? &screens[index] : NULL;
}

static void block_put(struct menu_screen *screen, int kind, char const *art, short width, short height)
{
	struct menu_screen_block *block = &screen->blocks[screen->block_count++];

	memset(block, 0, sizeof(*block));
	block->kind = kind;
	block->art = art;
	block->box_width = width;
	block->box_height = height;
	block->parent = -1;
	block->line = screen->block_count;
}

static void world(void)
{
	memset(screens, 0, sizeof(screens));
	screens[0].name = "a";
	screens[0].file = "screens/a.xml";
	block_put(&screens[0], MENU_SCREEN_ART, "art/plate.svg", 320, 96);
	block_put(&screens[0], MENU_SCREEN_LIST, NULL, 0, 0);
	block_put(&screens[0], MENU_SCREEN_ART, "art/ring.svg", 24, 24);
	screens[1].name = "b";
	screens[1].file = "screens/b.xml";
	/* (the same SVG at the same size: one bitmap; at another: its own) */
	block_put(&screens[1], MENU_SCREEN_ART, "art/plate.svg", 320, 96);
	block_put(&screens[1], MENU_SCREEN_ART, "art/plate.svg", 160, 48);
	screen_count = 2;
	logged[0] = 0;
	log_count = 0;
}

static void each_once(void)
{
	struct menu_art_bitmap bitmaps[8];
	long count;

	world();
	count = art_bitmaps_collect(screen_at, bitmaps, 8);
	CHECK(count == 3, "%ld bitmaps", count);
	CHECK(!strcmp(bitmaps[0].src, "art/plate.svg") && bitmaps[0].width == 320 && bitmaps[0].height == 96,
		"the first: %s", bitmaps[0].src);
	CHECK(!strcmp(bitmaps[1].src, "art/ring.svg") && bitmaps[1].width == 24, "the second: %s", bitmaps[1].src);
	CHECK(!strcmp(bitmaps[2].src, "art/plate.svg") && bitmaps[2].width == 160 && bitmaps[2].height == 48,
		"the third: %s at %d", bitmaps[2].src, bitmaps[2].width);
	CHECK(!strcmp(bitmaps[2].file, "screens/b.xml") && bitmaps[2].line == 2, "its file and line");
	CHECK(!log_count, "logged: %s", logged);
}

static void most(void)
{
	struct menu_art_bitmap bitmaps[2];
	long count;

	world();
	count = art_bitmaps_collect(screen_at, bitmaps, 2);
	CHECK(count == 2, "%ld bitmaps", count);
	CHECK(log_count == 1 && strstr(logged, "art/plate.svg is not drawn"), "logged: %s", logged);
}

static void named(void)
{
	struct menu_art_bitmap art = { "art/main/plate.svg", 320, 96, "screens/a.xml", 1 };
	char name[64];

	art_bitmap_name(&art, name, sizeof(name));
	CHECK(!strcmp(name, "art/art/main/plate@320x96"), "named %s", name);
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "each-once"))
		each_once();
	else if (!strcmp(name, "most"))
		most();
	else if (!strcmp(name, "named"))
		named();
	else
		return 2;
	return 0;
}
