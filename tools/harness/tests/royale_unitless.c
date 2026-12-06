/*
ROYALE_UNITLESS.C (test)

The no-unit rule's hold (port/linux/game/royale.c's royale_spawn_wait_holds):
a slot in the fight with no unit is not put out while a spawn asked for is
coming; in a Glassed game for no more than ROYALE_SPAWN_WAIT_SECONDS, so a
returned slot whose unit never comes goes out and its squad's place is
settled; in Royale for as long as it is asked, as before.
test_royale_unitless.py takes the code (under_test.inc).
*/

#include "harness.h"

#define TICKS_PER_SECOND 30

#include "under_test.inc"

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	long const limit = ROYALE_SPAWN_WAIT_SECONDS * TICKS_PER_SECOND;

	CASE("bound")
	{
		long waited = 0;
		long tick;
		long held = 0;

		/* (Glassed's) held off for the limit less a tick, then no more */
		for (tick = 1; tick <= limit + 30; tick++)
		{
			if (!royale_spawn_wait_holds(TRUE, TRUE, &waited))
				break;
			held++;
		}
		CHECK(held < limit + 30, "the slot never goes out: still held after %ld ticks", held);
		CHECK(held == limit - 1, "held %ld ticks, not %ld", held, limit - 1);
		/* (no spawn asked for: nothing held, the wait cleared) */
		CHECK(!royale_spawn_wait_holds(FALSE, TRUE, &waited) && waited == 0, "no spawn asked for held, or the wait kept");
		CHECK(royale_spawn_wait_holds(TRUE, TRUE, &waited) && waited == 1, "a new wait not counted from the start");
		return 0;
	}
	CASE("royale")
	{
		long waited = 0;
		long tick;

		/* (Royale's: held for as long as it is asked, the wait never counted) */
		for (tick = 0; tick < 100 * limit; tick++)
			CHECK(royale_spawn_wait_holds(TRUE, FALSE, &waited), "Royale's hold ended after %ld ticks", tick);
		CHECK(waited == 0, "Royale's wait counted (%ld)", waited);
		CHECK(!royale_spawn_wait_holds(FALSE, FALSE, &waited), "Royale held with no spawn asked for");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
