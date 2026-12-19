/*
ROYALE_DOWNED.C (test)

A downed player's controls (port/linux/game/royale.c's
royale_downed_controls): crawling, with no shots, jumps, equipment or
action, but the action let through in a vehicle's seat, so the one downed in
it can get out. test_royale_downed.py takes the code (under_test.inc).
*/

#include "harness.h"

typedef unsigned short word;

#include "under_test.inc"

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	word const all = (word)(UNIT_CONTROL_GUNNER_MASK | FLAG(_unit_control_jump_bit) |
		FLAG(_unit_control_use_equipment_bit) | FLAG(_unit_control_action_bit));
	word const crouch = FLAG(_unit_control_crouch_modifier_bit);

	CASE("on_foot")
	{
		CHECK(royale_downed_controls(all, FALSE) == crouch, "on foot %x let through", royale_downed_controls(all, FALSE));
		return 0;
	}
	CASE("seated")
	{
		word flags = royale_downed_controls(all, TRUE);

		CHECK(TEST_FLAG(flags, _unit_control_action_bit), "no way out of the seat");
		CHECK(flags == (crouch | FLAG(_unit_control_action_bit)), "in a seat %x let through", flags);
		CHECK(!TEST_FLAG(royale_downed_controls(0, TRUE), _unit_control_action_bit), "an action nobody pressed");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
