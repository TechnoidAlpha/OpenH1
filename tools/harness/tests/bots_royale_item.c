/*
BOTS_ROYALE_ITEM.C (test)

The real rule for the items a Royale bot may set off for (port/linux/game/
bots_royale.c's bots_royale_item_allowed): a gulag fighter only the arena's,
and in a Glassed game, whose gulag is indoors, only those on its floor, not
the roof's over it; Royale's gulag by x and y alone, as before.
test_bots_royale_item.py takes the code (generated.inc).
*/

#include "harness.h"

enum royale_player_state
{
	ROYALE_PLAYER_ALIVE,
	ROYALE_PLAYER_GULAG,
};

struct royale_bounds
{
	real_point3d minimum;
	real_point3d maximum;
};

/* (only what the rule reads) */
struct royale_gulag_arena
{
	struct royale_bounds bounds;
};

struct royale_map_config
{
	struct royale_gulag_arena gulag;
};

static struct
{
	struct royale_map_config const *config;
} bots_royale;

static boolean glassed;
static enum royale_player_state state;

static boolean royale_active(void)
{
	return TRUE;
}

static boolean royale_glassed(void)
{
	return glassed;
}

static enum royale_player_state royale_player_state(long player_index)
{
	(void)player_index;
	return state;
}

/* (not under test: a player outside the gulag) */
static boolean bots_royale_point_safe(real_point3d const *point)
{
	(void)point;
	return TRUE;
}

#include "generated.inc"

/* Glassed's b30 arena, the wide room under the dome */
static struct royale_map_config const config =
{
	{ { { 0.25f, 13.25f, 9.5f }, { 15.75f, 27.25f, 18.5f } } },
};

static void case_floor(void)
{
	real_point3d floor = { 8.0f, 20.0f, 10.1f };
	real_point3d outside = { 20.0f, 20.0f, 10.1f };

	bots_royale.config = &config;
	state = ROYALE_PLAYER_GULAG;
	glassed = TRUE;
	CHECK(bots_royale_item_allowed(0, &floor), "%s", "Glassed: an item on the arena's floor refused");
	CHECK(!bots_royale_item_allowed(0, &outside), "%s", "Glassed: an item outside the arena allowed");
	glassed = FALSE;
	CHECK(bots_royale_item_allowed(0, &floor), "%s", "Royale: an item in the arena refused");
	CHECK(!bots_royale_item_allowed(0, &outside), "%s", "Royale: an item outside the arena allowed");
}

static void case_roof(void)
{
	/* the roof's loot over the arena, and pod spot 10 */
	real_point3d roof = { 14.5f, 17.5f, 19.94f };
	real_point3d pod = { 5.0f, 26.0f, 24.0f };
	/* (under its floor) */
	real_point3d below = { 8.0f, 20.0f, 2.0f };

	bots_royale.config = &config;
	state = ROYALE_PLAYER_GULAG;
	glassed = TRUE;
	CHECK(!bots_royale_item_allowed(0, &roof), "%s", "Glassed: the roof's loot over the arena allowed");
	CHECK(!bots_royale_item_allowed(0, &pod), "%s", "Glassed: the pod spot over the arena allowed");
	CHECK(!bots_royale_item_allowed(0, &below), "%s", "Glassed: an item under the arena allowed");
	/* (Royale's answer unchanged: x and y alone) */
	glassed = FALSE;
	CHECK(bots_royale_item_allowed(0, &roof), "%s", "Royale: its answer changed");
	CHECK(bots_royale_item_allowed(0, &pod), "%s", "Royale: its answer changed");
}

int main(int argc, char **argv)
{
	const char *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "floor")) case_floor();
	else if (!strcmp(name, "roof")) case_roof();
	else
	{
		fprintf(stderr, "no case %s\n", name);
		return 2;
	}
	return 0;
}
