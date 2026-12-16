/*
GLASSED_AI_RULES.C (test)

The real reading of the AI test's settings (port/linux/game/glassed_ai_rules.c):
off turns the AI off; none places nothing; a name of 1 to 31 letters, digits
and _, with a delay of 0 to 120 whole seconds (5 if left out); a kill of 1
to 300 whole seconds; anything else refused, with nothing filled; a
player's team while the AI is on, 10 + slot for slots 0 to 117, none for any
other. The match's squads of the Covenant, drawn by its seed alone; and the
units a bot may fight.
test_glassed_ai_rules.py takes the code (under_test.inc).
*/

#include "harness.h"

/* the game's shared random numbers, which the draw must not take */
static unsigned long game_random_seed = 0x5EED5EEDUL;
unsigned long *get_global_random_seed_address(void);
unsigned long *get_global_random_seed_address(void)
{
	return &game_random_seed;
}

#include "under_test.inc"

static struct glassed_ai_test const untouched = { TRUE, "untouched", 77, TRUE };

/* the value refused, and out left as it was */
static boolean refused(char const *value)
{
	struct glassed_ai_test test = untouched;

	return !glassed_ai_test_parse(value, &test) && test.place == untouched.place &&
		!strcmp(test.encounter, untouched.encounter) && test.delay_seconds == untouched.delay_seconds &&
		test.off == untouched.off;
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
		CHECK(!test.off, "none is not off");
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
	else CASE("off")
	{
		test = untouched;
		test.off = FALSE;
		CHECK(glassed_ai_test_parse("off", &test), "off taken");
		CHECK(test.off && !test.place, "off turns the AI off and places nothing (%d %d)", test.off, test.place);
		CHECK(glassed_ai_test_parse("off:5", &test) && test.place && !test.off && !strcmp(test.encounter, "off") &&
			test.delay_seconds == 5, "off with a delay is an encounter's name (%d %d %s)", test.place, test.off,
			test.encounter);
		CHECK(glassed_ai_test_parse("Off", &test) && test.place && !test.off, "Off is an encounter's name, not off");
		CHECK(glassed_ai_test_parse("offshore", &test) && test.place && !test.off,
			"a name that only starts with off is a name");
		CHECK(refused("off "), "off with a space refused");
	}
	else CASE("squads_draw")
	{
		short drawn[GLASSED_AI_SQUADS_LISTED_MAXIMUM];
		short again[GLASSED_AI_SQUADS_LISTED_MAXIMUM];
		long times[5] = { 0 };
		boolean differ = FALSE;
		unsigned long seed;
		short count;
		short index;
		short other;

		CHECK(GLASSED_AI_SQUADS_DRAWN == 3, "a match draws %d squads, not 3", GLASSED_AI_SQUADS_DRAWN);
		game_random_seed = 0x5EED5EEDUL;
		for (seed = 0; seed < 100; seed++)
			glassed_ai_squads_draw(seed, 5, GLASSED_AI_SQUADS_DRAWN, drawn);
		CHECK(game_random_seed == 0x5EED5EEDUL, "the game's shared random moved, to %08lx", game_random_seed);
		glassed_ai_squads_draw(0, 5, GLASSED_AI_SQUADS_DRAWN, drawn);
		for (seed = 1; seed < 100 && !differ; seed++)
		{
			glassed_ai_squads_draw(seed, 5, GLASSED_AI_SQUADS_DRAWN, again);
			differ = again[0] != drawn[0] || again[1] != drawn[1] || again[2] != drawn[2];
		}
		CHECK(differ, "every seed draws alike");
		/* (a thousand matches' seeds, spread as a match's are) */
		for (index = 0; index < 1000; index++)
		{
			seed = ((unsigned long)index * 2654435761UL) & 0xFFFFFFFFUL;
			count = glassed_ai_squads_draw(seed, 5, GLASSED_AI_SQUADS_DRAWN, drawn);
			CHECK(count == 3, "seed %lu drew %d of five, not 3", seed, count);
			for (other = 0; other < count; other++)
			{
				short previous;

				CHECK(drawn[other] >= 0 && drawn[other] < 5, "seed %lu drew squad %d of five", seed, drawn[other]);
				for (previous = 0; previous < other; previous++)
					CHECK(drawn[previous] != drawn[other], "seed %lu drew squad %d twice", seed, drawn[other]);
				times[drawn[other]]++;
			}
			CHECK(glassed_ai_squads_draw(seed, 5, GLASSED_AI_SQUADS_DRAWN, again) == 3 && again[0] == drawn[0] &&
				again[1] == drawn[1] && again[2] == drawn[2], "seed %lu drew otherwise the second time", seed);
		}
		/* (each 600 of 3000 if all are as likely; a squad drawn less, as one
		left out of a draw's range, under 550) */
		for (index = 0; index < 5; index++)
			CHECK(times[index] > 550, "squad %d never drawn as often as the others (%ld of 3000)", index, times[index]);
		count = glassed_ai_squads_draw(7, 5, 4, drawn);
		CHECK(count == 4, "four wanted of five drew %d", count);
		count = glassed_ai_squads_draw(7, 2, GLASSED_AI_SQUADS_DRAWN, drawn);
		CHECK(count == 2 && drawn[0] != drawn[1] && drawn[0] >= 0 && drawn[0] < 2 && drawn[1] >= 0 && drawn[1] < 2,
			"two listed drew %d (%d %d), not both", count, drawn[0], drawn[1]);
		CHECK(glassed_ai_squads_draw(7, 0, GLASSED_AI_SQUADS_DRAWN, drawn) == 0, "none listed drew some");
		CHECK(glassed_ai_squads_draw(7, 5, 0, drawn) == 0, "none wanted drew some");
		count = glassed_ai_squads_draw(7, 40, 16, drawn);
		for (index = 0; index < count; index++)
			CHECK(drawn[index] < GLASSED_AI_SQUADS_LISTED_MAXIMUM, "a squad past the sixteenth drawn (%d)", drawn[index]);
		CHECK(count == 16, "sixteen of forty listed drew %d", count);
	}
	else CASE("bot_fight")
	{
		CHECK(glassed_ai_bot_may_fight(TRUE, FALSE, NONE, 3), "a living Covenant unit not fought");
		CHECK(!glassed_ai_bot_may_fight(FALSE, FALSE, NONE, 3), "fought with the Covenant off");
		CHECK(!glassed_ai_bot_may_fight(TRUE, TRUE, NONE, 3), "a dead unit fought");
		CHECK(!glassed_ai_bot_may_fight(TRUE, FALSE, 0, 3), "a player's unit fought");
		CHECK(!glassed_ai_bot_may_fight(TRUE, FALSE, NONE, 13), "a unit of team 13 fought");
		CHECK(!glassed_ai_bot_may_fight(TRUE, FALSE, NONE, 2), "a unit of team 2 fought");
	}
	else
		return 2;
	return 0;
}
