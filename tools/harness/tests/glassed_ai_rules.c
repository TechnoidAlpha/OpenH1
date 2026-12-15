/*
GLASSED_AI_RULES.C (test)

The real reading of the AI test's settings (port/linux/game/glassed_ai_rules.c):
none places nothing; a name of 1 to 31 letters, digits and _, with a delay
of 0 to 120 whole seconds (5 if left out); a kill of 1 to 300 whole seconds;
anything else refused, with nothing filled; a player's team while the test
is on, 10 + slot for slots 0 to 117, none for any other.
test_glassed_ai_rules.py takes the code (under_test.inc).
*/

#include "harness.h"

#include "under_test.inc"

static struct glassed_ai_test const untouched = { TRUE, "untouched", 77 };

/* the value refused, and out left as it was */
static boolean refused(char const *value)
{
	struct glassed_ai_test test = untouched;

	return !glassed_ai_test_parse(value, &test) && test.place == untouched.place &&
		!strcmp(test.encounter, untouched.encounter) && test.delay_seconds == untouched.delay_seconds;
}

static boolean kill_refused(char const *value)
{
	long seconds = 77;

	return !glassed_ai_kill_parse(value, &seconds) && seconds == 77;
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	struct glassed_ai_test test;

	CASE("names")
	{
		static char const longest[] = "abcdefghijklmnopqrstuvwxyz_0123";

		CHECK(glassed_ai_test_parse("beach_pass", &test) && test.place && !strcmp(test.encounter, "beach_pass") &&
			test.delay_seconds == 5, "beach_pass, 5 seconds in (%d %s %ld)", test.place, test.encounter,
			test.delay_seconds);
		CHECK(glassed_ai_test_parse("valley_mouth:0", &test) && test.place &&
			!strcmp(test.encounter, "valley_mouth") && test.delay_seconds == 0, "valley_mouth at once (%ld)",
			test.delay_seconds);
		CHECK(glassed_ai_test_parse("Beach_Crack2:12", &test) && !strcmp(test.encounter, "Beach_Crack2") &&
			test.delay_seconds == 12, "letters of both cases and digits (%s %ld)", test.encounter,
			test.delay_seconds);
		CHECK(sizeof(longest) - 1 == 31, "the longest name is 31 characters");
		CHECK(glassed_ai_test_parse(longest, &test) && !strcmp(test.encounter, longest), "a 31-character name");
		CHECK(glassed_ai_test_parse("x", &test) && !strcmp(test.encounter, "x"), "a 1-character name");
		CHECK(glassed_ai_test_parse("none_of_them", &test) && test.place && !strcmp(test.encounter, "none_of_them"),
			"a name that only starts with none is a name");
	}
	else CASE("strict")
	{
		CHECK(refused("beach_pass:"), "a trailing colon refused");
		CHECK(refused("beach_pass:abc"), "a delay of letters refused");
		CHECK(refused("beach_pass:-1"), "a negative delay refused");
		CHECK(refused("beach_pass:5s"), "a delay with a unit refused");
		CHECK(refused("beach_pass:5:5"), "two delays refused");
		CHECK(refused("beach_pass: 5"), "a space before the delay refused");
		CHECK(refused("beach pass"), "a space in the name refused");
		CHECK(refused("beach-pass"), "a dash in the name refused");
		CHECK(refused(""), "an empty value refused");
		CHECK(refused(":5"), "an empty name refused");
		CHECK(refused("abcdefghijklmnopqrstuvwxyz_01234"), "a 32-character name refused");
		CHECK(refused("abcdefghijklmnopqrstuvwxyz_01234:5"), "a 32-character name with a delay refused");
		CHECK(refused(NULL), "no value refused");
	}
	else CASE("bounds")
	{
		CHECK(glassed_ai_test_parse("beach_pass:120", &test) && test.delay_seconds == 120, "120 taken (%ld)",
			test.delay_seconds);
		CHECK(glassed_ai_test_parse("beach_pass:007", &test) && test.delay_seconds == 7, "leading zeros taken (%ld)",
			test.delay_seconds);
		CHECK(refused("beach_pass:121"), "121 refused");
		CHECK(refused("beach_pass:1000"), "1000 refused");
		CHECK(refused("beach_pass:99999999999999999999"), "a delay past any long refused");
	}
	else CASE("none")
	{
		test = untouched;
		CHECK(glassed_ai_test_parse("none", &test), "none taken");
		CHECK(!test.place, "none places nothing (%d %s)", test.place, test.encounter);
		CHECK(glassed_ai_test_parse("none:5", &test) && test.place && !strcmp(test.encounter, "none") &&
			test.delay_seconds == 5, "none with a delay is an encounter's name (%d %s %ld)", test.place,
			test.encounter, test.delay_seconds);
		CHECK(glassed_ai_test_parse("None", &test) && test.place && !strcmp(test.encounter, "None"),
			"None is an encounter's name, not none");
	}
	else CASE("kill")
	{
		long seconds = 0;

		CHECK(glassed_ai_kill_parse("20", &seconds) && seconds == 20, "20 taken (%ld)", seconds);
		CHECK(glassed_ai_kill_parse("1", &seconds) && seconds == 1, "1 taken (%ld)", seconds);
		CHECK(kill_refused("0"), "0 refused");
		CHECK(kill_refused("20s"), "20s refused");
		CHECK(kill_refused(""), "an empty kill refused");
		CHECK(kill_refused("-5"), "a negative kill refused");
		CHECK(kill_refused(" 20"), "a space refused");
		CHECK(kill_refused(NULL), "no kill refused");
	}
	else CASE("kill_bounds")
	{
		long seconds = 0;

		CHECK(glassed_ai_kill_parse("300", &seconds) && seconds == 300, "300 taken (%ld)", seconds);
		CHECK(kill_refused("301"), "301 refused");
		CHECK(kill_refused("99999999999999999999"), "a kill past any long refused");
	}
	else CASE("teams")
	{
		long slot;

		CHECK(glassed_ai_player_team(0) == 10, "slot 0 on team 10 (%ld)", glassed_ai_player_team(0));
		CHECK(glassed_ai_player_team(3) == 13, "slot 3 on team 13, not the Covenant's 3 (%ld)",
			glassed_ai_player_team(3));
		CHECK(glassed_ai_player_team(117) == 127, "slot 117 on team 127 (%ld)", glassed_ai_player_team(117));
		for (slot = 0; slot < 118; slot++)
		{
			long team = glassed_ai_player_team(slot);

			CHECK(team >= 10, "no slot on a team of the allegiance table (slot %ld on %ld)", slot, team);
			CHECK(team <= 127, "no team past 127 (slot %ld on %ld)", slot, team);
			CHECK(slot == 0 || team > glassed_ai_player_team(slot - 1), "each slot on a team of its own (slot %ld)",
				slot);
		}
	}
	else CASE("team_slots")
	{
		CHECK(glassed_ai_player_team(118) == NONE, "slot 118 refused (%ld)", glassed_ai_player_team(118));
		CHECK(glassed_ai_player_team(127) == NONE, "slot 127 refused (%ld)", glassed_ai_player_team(127));
		CHECK(glassed_ai_player_team(-1) == NONE, "no slot refused (%ld)", glassed_ai_player_team(-1));
	}
	else
		return 2;
	return 0;
}
