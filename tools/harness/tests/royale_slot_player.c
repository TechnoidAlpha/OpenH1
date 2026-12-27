/*
ROYALE_SLOT_PLAYER.C (test)

Who holds each Royale slot (port/linux/game/royale.c's royale_take_player):
a slot is a player's absolute index, which the next to join takes once its
player has left. After the lobby a new one there starts with nothing of the
leaver's; the player who had it all along is never touched.
test_royale_slot_player.py takes the rules' header (rules.inc) and the code
(under_test.inc).
*/

#include "harness.h"

#include "rules.inc"

static struct
{
	struct royale_rules rules;
	struct royale_rules_settings settings;
	long slot_player[ROYALE_RULES_MAXIMUM_SLOTS];
	boolean spawn_requested[ROYALE_RULES_MAXIMUM_SLOTS];
	long bled_unit[ROYALE_RULES_MAXIMUM_SLOTS];
	long unitless_ticks[ROYALE_RULES_MAXIMUM_SLOTS];
	long spawn_waited_ticks[ROYALE_RULES_MAXIMUM_SLOTS];
} royale;

static int cleared;
static long cleared_slot = NONE;

/* (its own rule is test_royale_rules.py's) */
void royale_rules_new_player(struct royale_rules *rules, struct royale_rules_settings const *settings, long slot)
{
	CHECK(rules == &royale.rules && settings == &royale.settings, "%s", "another game's rules");
	cleared++;
	cleared_slot = slot;
}

static void platform_log(char const *format, ...) { (void)format; }

#include "under_test.inc"

enum { SLOT = 5, FIRST = 0x00100005, SECOND = 0x00200005 };

static void in_play(void)
{
	long slot;

	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
		royale.slot_player[slot] = NONE;
	royale.rules.phase = ROYALE_RULES_PHASE_LOBBY;
	royale.rules.slots[SLOT].state = ROYALE_RULES_IN_PELICAN;
	royale_take_player(SLOT, FIRST);
	CHECK(!cleared && royale.slot_player[SLOT] == FIRST, "cleared %d times in the lobby", cleared);
	royale.rules.phase = ROYALE_RULES_PHASE_PLAY;
	royale.rules.slots[SLOT].state = ROYALE_RULES_ALIVE;
	royale.spawn_requested[SLOT] = TRUE;
	royale.bled_unit[SLOT] = 77;
	royale.unitless_ticks[SLOT] = 12;
	royale.spawn_waited_ticks[SLOT] = 34;
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	int tick;

	CASE("same-player")
	{
		in_play();
		for (tick = 0; tick < 100; tick++)
			royale_take_player(SLOT, FIRST);
		CHECK(!cleared, "a living player cleared %d times", cleared);
		CHECK(royale.spawn_requested[SLOT] && royale.bled_unit[SLOT] == 77 && royale.unitless_ticks[SLOT] == 12 &&
			royale.spawn_waited_ticks[SLOT] == 34, "%s", "a living player's counts touched");
		return 0;
	}
	CASE("another-player")
	{
		in_play();
		for (tick = 0; tick < 100; tick++)
			royale_take_player(SLOT, SECOND);
		CHECK(cleared == 1 && cleared_slot == SLOT, "cleared %d times, slot %ld", cleared, cleared_slot);
		CHECK(!royale.spawn_requested[SLOT] && royale.bled_unit[SLOT] == NONE && !royale.unitless_ticks[SLOT] &&
			!royale.spawn_waited_ticks[SLOT], "%s", "the leaver's counts kept for the new player");
		CHECK(royale.slot_player[SLOT] == SECOND, "%s", "the new player not remembered");
		return 0;
	}
	CASE("lobby")
	{
		in_play();
		royale.rules.phase = ROYALE_RULES_PHASE_LOBBY;
		royale_take_player(SLOT, SECOND);
		CHECK(!cleared, "%s", "a player who came in the lobby cleared");
		CHECK(royale.slot_player[SLOT] == SECOND, "%s", "a player who came in the lobby not remembered");
		royale.rules.phase = ROYALE_RULES_PHASE_INSERTION;
		royale_take_player(SLOT, SECOND);
		CHECK(!cleared, "%s", "a player who came in the lobby cleared at the drop");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
