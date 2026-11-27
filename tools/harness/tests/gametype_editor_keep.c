/*
GAMETYPE_EDITOR_KEEP.C (test)

The gametype editor's OK (port/linux/game/menu_functions.c's
gametype_option_shown and gametype_option_kept): a value its spinner does
not offer (Glassed's MODE, a MODE hidden with its setting off, a value a
file wrote) is kept while the player leaves the spinner where it showed it,
and a choice the player made is written. test_gametype_editor_keep.py takes
the code (under_test.inc).
*/

#include "harness.h"

#include "under_test.inc"

/* OPENCE OPTIONS' MODE: none, SWAT, Infection, Gun Game, Royale */
static struct gametype_option const mode = { "oce_mode_spinner", 0, 0, 0, 5, { 0, 1, 2, 3, 4 } };
/* a respawn time's: 0, 5, 10 and 15 seconds */
static struct gametype_option const respawn = { "respawn_time_spinner", 0, 0, 0, 4, { 0, 150, 300, 450 } };

/* OK on a spinner as the editor loaded it (shown), or moved to selected */
static boolean kept_untouched(struct gametype_option const *option, short offered, long value)
{
	return gametype_option_kept(option, offered, gametype_option_shown(option, offered, value), value);
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("not-offered")
	{
		/* (Glassed, 5: past the list; Royale, 4, with game.royale off: hidden) */
		CHECK(kept_untouched(&mode, 5, 5), "Glassed's mode lost on OK");
		CHECK(kept_untouched(&mode, 4, 4), "Royale's mode lost on OK with its setting off");
		CHECK(gametype_option_shown(&mode, 4, 4) == 0, "a hidden mode not shown as NONE");
		CHECK(kept_untouched(&respawn, 4, 200), "a respawn time off the list lost on OK");
		return 0;
	}
	CASE("chosen")
	{
		/* (the player's choice is written: away from where it showed) */
		CHECK(!gametype_option_kept(&mode, 5, 0, 5), "NONE chosen over Glassed not written");
		CHECK(!gametype_option_kept(&mode, 5, 2, 5), "Infection chosen over Glassed not written");
		CHECK(!gametype_option_kept(&mode, 4, 1, 4), "SWAT chosen over a hidden Royale not written");
		/* (a value the spinner offers: written as ever) */
		CHECK(!kept_untouched(&mode, 5, 4), "an offered mode kept rather than written");
		CHECK(!kept_untouched(&respawn, 4, 300), "an offered respawn time kept rather than written");
		CHECK(!gametype_option_kept(&respawn, 4, 3, 300), "a chosen respawn time not written");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
