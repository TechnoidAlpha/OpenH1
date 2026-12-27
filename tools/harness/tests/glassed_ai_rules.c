/*
GLASSED_AI_RULES.C (test)

The real reading of the AI test's settings (port/linux/game/glassed_ai_rules.c):
off turns the AI off; none places nothing; a name of 1 to 31 letters, digits
and _, with a delay of 0 to 120 whole seconds (5 if left out); a kill of 1
to 300 whole seconds; anything else refused, with nothing filled; a
player's team while the AI is on, 10 + slot for slots 0 to 117, none for any
other. The match's squads of the Covenant, drawn by its seed alone (the
Marines' squad first, with them on); the units a bot may fight; and the
Marines' rules: who is whose enemy, the AI's share of damage, the fight's
start, and their test's switch.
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
			glassed_ai_squads_draw(seed, 5, GLASSED_AI_SQUADS_DRAWN, NONE, drawn);
		CHECK(game_random_seed == 0x5EED5EEDUL, "the game's shared random moved, to %08lx", game_random_seed);
		glassed_ai_squads_draw(0, 5, GLASSED_AI_SQUADS_DRAWN, NONE, drawn);
		for (seed = 1; seed < 100 && !differ; seed++)
		{
			glassed_ai_squads_draw(seed, 5, GLASSED_AI_SQUADS_DRAWN, NONE, again);
			differ = again[0] != drawn[0] || again[1] != drawn[1] || again[2] != drawn[2];
		}
		CHECK(differ, "every seed draws alike");
		/* (a thousand matches' seeds, spread as a match's are) */
		for (index = 0; index < 1000; index++)
		{
			seed = ((unsigned long)index * 2654435761UL) & 0xFFFFFFFFUL;
			count = glassed_ai_squads_draw(seed, 5, GLASSED_AI_SQUADS_DRAWN, NONE, drawn);
			CHECK(count == 3, "seed %lu drew %d of five, not 3", seed, count);
			for (other = 0; other < count; other++)
			{
				short previous;

				CHECK(drawn[other] >= 0 && drawn[other] < 5, "seed %lu drew squad %d of five", seed, drawn[other]);
				for (previous = 0; previous < other; previous++)
					CHECK(drawn[previous] != drawn[other], "seed %lu drew squad %d twice", seed, drawn[other]);
				times[drawn[other]]++;
			}
			CHECK(glassed_ai_squads_draw(seed, 5, GLASSED_AI_SQUADS_DRAWN, NONE, again) == 3 && again[0] == drawn[0] &&
				again[1] == drawn[1] && again[2] == drawn[2], "seed %lu drew otherwise the second time", seed);
		}
		/* (each 600 of 3000 if all are as likely; a squad drawn less, as one
		left out of a draw's range, under 550) */
		for (index = 0; index < 5; index++)
			CHECK(times[index] > 550, "squad %d never drawn as often as the others (%ld of 3000)", index, times[index]);
		count = glassed_ai_squads_draw(7, 5, 4, NONE, drawn);
		CHECK(count == 4, "four wanted of five drew %d", count);
		count = glassed_ai_squads_draw(7, 2, GLASSED_AI_SQUADS_DRAWN, NONE, drawn);
		CHECK(count == 2 && drawn[0] != drawn[1] && drawn[0] >= 0 && drawn[0] < 2 && drawn[1] >= 0 && drawn[1] < 2,
			"two listed drew %d (%d %d), not both", count, drawn[0], drawn[1]);
		CHECK(glassed_ai_squads_draw(7, 0, GLASSED_AI_SQUADS_DRAWN, NONE, drawn) == 0, "none listed drew some");
		CHECK(glassed_ai_squads_draw(7, 5, 0, NONE, drawn) == 0, "none wanted drew some");
		count = glassed_ai_squads_draw(7, 40, 16, NONE, drawn);
		for (index = 0; index < count; index++)
			CHECK(drawn[index] < GLASSED_AI_SQUADS_LISTED_MAXIMUM, "a squad past the sixteenth drawn (%d)", drawn[index]);
		CHECK(count == 16, "sixteen of forty listed drew %d", count);
	}
	else CASE("squads_wanted")
	{
		short players;

		for (players = 1; players <= 128; players++)
		{
			short wanted = glassed_ai_squads_wanted(players);

			CHECK(wanted == (players <= 8 ? 3 : players <= 12 ? 4 : 5), "%d players want %d squads", players, wanted);
		}
		/* (a bigger game's first three squads are the smaller game's, with
		the Marines' forced and without) */
		for (players = 0; players < 400; players++)
		{
			short few[GLASSED_AI_SQUADS_LISTED_MAXIMUM];
			short many[GLASSED_AI_SQUADS_LISTED_MAXIMUM];
			unsigned long seed = ((unsigned long)players * 2654435761UL) & 0xFFFFFFFFUL;
			short forced = players & 1 ? 3 : NONE;
			short count = glassed_ai_squads_draw(seed, 5, glassed_ai_squads_wanted(8), forced, few);
			short index;

			CHECK(count == 3 && glassed_ai_squads_draw(seed, 5, glassed_ai_squads_wanted(16), forced, many) == 5,
				"16 players do not draw all five squads");
			for (index = 0; index < count; index++)
				CHECK(few[index] == many[index], "seed %lu: 16 players' squad %d is not 8 players'", seed, index);
		}
	}
	else CASE("bot_fight")
	{
		CHECK(glassed_ai_bot_may_fight(TRUE, FALSE, NONE, 3, FALSE), "a living Covenant unit not fought");
		CHECK(!glassed_ai_bot_may_fight(FALSE, FALSE, NONE, 3, FALSE), "fought with the Covenant off");
		CHECK(!glassed_ai_bot_may_fight(TRUE, TRUE, NONE, 3, FALSE), "a dead unit fought");
		CHECK(!glassed_ai_bot_may_fight(TRUE, FALSE, 0, 3, FALSE), "a player's unit fought");
		CHECK(!glassed_ai_bot_may_fight(TRUE, FALSE, NONE, 13, FALSE), "a unit of team 13 fought");
		CHECK(!glassed_ai_bot_may_fight(TRUE, FALSE, NONE, 2, FALSE), "a unit of team 2 fought");
	}
	else CASE("squads_forced")
	{
		short drawn[GLASSED_AI_SQUADS_LISTED_MAXIMUM];
		short plain[GLASSED_AI_SQUADS_LISTED_MAXIMUM];
		long times[5] = { 0 };
		unsigned long seed;
		short count;
		short index;
		short other;

		game_random_seed = 0x5EED5EEDUL;
		for (index = 0; index < 1000; index++)
		{
			seed = ((unsigned long)index * 2654435761UL) & 0xFFFFFFFFUL;
			count = glassed_ai_squads_draw(seed, 5, GLASSED_AI_SQUADS_DRAWN, 3, drawn);
			CHECK(count == 3, "seed %lu drew %d with the Marines' squad forced, not 3", seed, count);
			CHECK(drawn[0] == 3, "seed %lu: the Marines' squad (3) not drawn first (%d %d %d)", seed, drawn[0], drawn[1],
				drawn[2]);
			for (other = 1; other < count; other++)
			{
				CHECK(drawn[other] != 3, "seed %lu drew the Marines' squad twice", seed);
				CHECK(drawn[other] >= 0 && drawn[other] < 5, "seed %lu drew squad %d of five", seed, drawn[other]);
				CHECK(drawn[1] != drawn[2], "seed %lu drew squad %d twice", seed, drawn[1]);
				times[drawn[other]]++;
			}
		}
		CHECK(game_random_seed == 0x5EED5EEDUL, "the game's shared random moved, to %08lx", game_random_seed);
		/* (the other two each 500 of 2000 if all four are as likely) */
		for (index = 0; index < 5; index++)
		{
			if (index != 3)
				CHECK(times[index] > 430, "squad %d drawn beside the Marines' only %ld of 2000", index, times[index]);
		}
		/* (with none forced, the draw of before, seed for seed) */
		for (seed = 0; seed < 200; seed++)
		{
			short again[GLASSED_AI_SQUADS_LISTED_MAXIMUM];

			glassed_ai_squads_draw(seed, 5, GLASSED_AI_SQUADS_DRAWN, NONE, plain);
			glassed_ai_squads_draw(seed, 5, GLASSED_AI_SQUADS_DRAWN, 7, again);
			CHECK(plain[0] == again[0] && plain[1] == again[1] && plain[2] == again[2],
				"seed %lu: a squad past those listed forced changed the draw", seed);
		}
		count = glassed_ai_squads_draw(9, 5, 1, 3, drawn);
		CHECK(count == 1 && drawn[0] == 3, "one wanted with the Marines' forced drew %d (%d)", count, drawn[0]);
		CHECK(glassed_ai_squads_draw(9, 5, 0, 3, drawn) == 0, "none wanted with one forced drew some");
		count = glassed_ai_squads_draw(9, 1, GLASSED_AI_SQUADS_DRAWN, 0, drawn);
		CHECK(count == 1 && drawn[0] == 0, "one listed, forced, drew %d (%d)", count, drawn[0]);
	}
	else CASE("bot_marines")
	{
		CHECK(!glassed_ai_bot_may_fight(TRUE, FALSE, NONE, 2, FALSE), "a Marine fought that had not turned on the bot");
		CHECK(glassed_ai_bot_may_fight(TRUE, FALSE, NONE, 2, TRUE), "a Marine turned on the bot not fought");
		CHECK(!glassed_ai_bot_may_fight(TRUE, TRUE, NONE, 2, TRUE), "a dead Marine fought");
		CHECK(!glassed_ai_bot_may_fight(FALSE, FALSE, NONE, 2, TRUE), "a Marine fought with the Covenant off");
		CHECK(glassed_ai_bot_may_fight(TRUE, FALSE, NONE, 3, FALSE), "a Covenant unit not fought beside the Marines");
		CHECK(!glassed_ai_bot_may_fight(TRUE, FALSE, NONE, 13, TRUE), "a unit of team 13 fought as a turned Marine");
	}
	else CASE("marines_enemy")
	{
		unsigned char provoked[GLASSED_AI_PROVOKED_BYTES];
		short team;

		CHECK(GLASSED_AI_PROVOKED_BYTES == 15, "%d bytes of turned bits, not 15", (int)GLASSED_AI_PROVOKED_BYTES);
		memset(provoked, 0, sizeof(provoked));
		CHECK(glassed_ai_marines_enemy(2, 3, FALSE, provoked) == FALSE &&
			glassed_ai_marines_enemy(3, 2, FALSE, provoked) == FALSE, "the Marines and the Covenant enemies before the fight");
		CHECK(glassed_ai_marines_enemy(2, 3, TRUE, provoked) == TRUE &&
			glassed_ai_marines_enemy(3, 2, TRUE, provoked) == TRUE, "the Marines and the Covenant not enemies in the fight");
		for (team = 10; team < 128; team++)
		{
			CHECK(glassed_ai_marines_enemy(2, team, TRUE, provoked) == FALSE,
				"a Marine never targets an unprovoked player (team %d)", team);
			CHECK(glassed_ai_marines_enemy(team, 2, FALSE, provoked) == FALSE,
				"an unprovoked player sees the Marines as enemies (team %d)", team);
		}
		provoked[5 >> 3] |= 1 << (5 & 7);
		CHECK(glassed_ai_marines_enemy(2, 15, FALSE, provoked) == TRUE, "a Marine does not target the player who hurt one");
		CHECK(glassed_ai_marines_enemy(15, 2, FALSE, provoked) == TRUE, "the player who hurt one is not the Marines' enemy");
		CHECK(glassed_ai_marines_enemy(2, 14, FALSE, provoked) == FALSE &&
			glassed_ai_marines_enemy(2, 16, FALSE, provoked) == FALSE, "the Marines turned on another player too");
		provoked[117 >> 3] |= 1 << (117 & 7);
		CHECK(glassed_ai_marines_enemy(2, 127, FALSE, provoked) == TRUE, "slot 117 turned not taken");
		CHECK(glassed_ai_marines_enemy(3, 15, TRUE, provoked) == NONE, "a say in the Covenant and a player");
		CHECK(glassed_ai_marines_enemy(3, 13, FALSE, provoked) == NONE, "a say in the Covenant and team 13");
		CHECK(glassed_ai_marines_enemy(2, 2, TRUE, provoked) == NONE, "a say in the Marines and themselves");
		CHECK(glassed_ai_marines_enemy(2, 1, TRUE, provoked) == NONE && glassed_ai_marines_enemy(2, 9, TRUE, provoked) == NONE,
			"a say in the Marines and another AI team");
		CHECK(glassed_ai_marines_enemy(2, 128, TRUE, provoked) == NONE, "a say past the players' teams");
		CHECK(glassed_ai_marines_enemy(2, NONE, TRUE, provoked) == NONE, "a say in no team");
		CHECK(!glassed_ai_provoked(provoked, 118) && !glassed_ai_provoked(provoked, NONE), "a slot past the bits read");
	}
	else CASE("marines_damage")
	{
		CHECK(glassed_ai_marines_damage(2, 3, TRUE, 0.25f, FALSE) == 0.25f, "a Marine's hit on the Covenant not a quarter (%f)",
			glassed_ai_marines_damage(2, 3, TRUE, 0.25f, FALSE));
		CHECK(glassed_ai_marines_damage(3, 2, TRUE, 0.25f, FALSE) == 0.25f, "the Covenant's hit on a Marine not a quarter (%f)",
			glassed_ai_marines_damage(3, 2, TRUE, 0.25f, FALSE));
		CHECK(glassed_ai_marines_damage(10, 2, FALSE, 0.25f, FALSE) == 1.0f && glassed_ai_marines_damage(12, 3, NONE, 0.25f, FALSE) == 1.0f,
			"a player's hit on the AI scaled");
		CHECK(glassed_ai_marines_damage(2, 10, TRUE, 0.25f, FALSE) == 1.0f && glassed_ai_marines_damage(3, 11, NONE, 0.25f, FALSE) == 1.0f,
			"the AI's hit on a player scaled");
		CHECK(glassed_ai_marines_damage(2, 10, FALSE, 0.25f, FALSE) == 0.0f,
			"a Marine's stray hit on a player it has not turned on did damage");
		CHECK(glassed_ai_marines_damage(2, 3, FALSE, 0.25f, FALSE) == 0.0f, "a Marine's hit on the Covenant before the fight did damage");
		CHECK(glassed_ai_marines_damage(3, 3, NONE, 0.25f, FALSE) == 1.0f && glassed_ai_marines_damage(2, 2, NONE, 0.25f, FALSE) == 1.0f,
			"a side's hit on its own scaled");
		CHECK(glassed_ai_marines_damage(NONE, 2, NONE, 0.25f, FALSE) == 1.0f && glassed_ai_marines_damage(2, NONE, NONE, 0.25f, FALSE) == 1.0f,
			"a hit with no team scaled");
		CHECK(glassed_ai_marines_damage(2, 3, TRUE, 0.25f, TRUE) == 0.0f &&
			glassed_ai_marines_damage(3, 3, NONE, 0.25f, TRUE) == 0.0f, "a held hit did damage");
	}
	else CASE("marines_near")
	{
		CHECK(glassed_ai_marines_near(TRUE, TRUE, TRUE, 29.9f, 30.0f) &&
			glassed_ai_marines_near(TRUE, TRUE, TRUE, 30.0f, 30.0f), "a person at the radius not counted");
		CHECK(!glassed_ai_marines_near(TRUE, TRUE, TRUE, 30.1f, 30.0f), "a player past the radius counted");
		CHECK(!glassed_ai_marines_near(FALSE, TRUE, TRUE, 5.0f, 30.0f), "a player not on the ground counted");
		CHECK(!glassed_ai_marines_near(TRUE, TRUE, TRUE, -1.0f, 30.0f), "no distance counted");
		CHECK(!glassed_ai_marines_near(TRUE, FALSE, TRUE, 5.0f, 30.0f), "a bot counted in a match with people");
		CHECK(glassed_ai_marines_near(TRUE, FALSE, FALSE, 5.0f, 30.0f), "a bot not counted in a match with no people");
		CHECK(!glassed_ai_marines_near(TRUE, FALSE, FALSE, 30.1f, 30.0f), "a bot past the radius counted");
	}
	else CASE("marines_drop_start")
	{
		CHECK(!glassed_ai_marines_drop_start(TRUE, 0, 60) && !glassed_ai_marines_drop_start(TRUE, 59, 60),
			"started before the drop's two seconds");
		CHECK(glassed_ai_marines_drop_start(TRUE, 60, 60), "not started after the drop's two seconds");
		CHECK(glassed_ai_marines_drop_start(FALSE, 0, 60), "not started at once after the drop");
	}
	else CASE("marines_held")
	{
		CHECK(glassed_ai_marines_held(1000, NONE, 300), "not held with nobody yet");
		CHECK(!glassed_ai_marines_held(1000, 1000, 300), "held with a person near");
		CHECK(!glassed_ai_marines_held(1300, 1000, 300), "held within the linger");
		CHECK(glassed_ai_marines_held(1301, 1000, 300), "not held past the linger");
	}
	else CASE("marines_hit_held")
	{
		CHECK(glassed_ai_marines_hit_held(TRUE, 3, 2, TRUE) && glassed_ai_marines_hit_held(TRUE, 2, 3, TRUE),
			"a hit between the sides not held");
		CHECK(glassed_ai_marines_hit_held(TRUE, 3, 3, TRUE) && glassed_ai_marines_hit_held(TRUE, 2, 2, TRUE),
			"an AI's own side hurt");
		CHECK(glassed_ai_marines_hit_held(TRUE, 2, 3, FALSE), "a Marine's hit on a passing squad not held");
		CHECK(!glassed_ai_marines_hit_held(TRUE, 3, 3, FALSE), "another squad's hit held");
		CHECK(!glassed_ai_marines_hit_held(TRUE, 10, 2, TRUE) && !glassed_ai_marines_hit_held(TRUE, 12, 3, TRUE) &&
			!glassed_ai_marines_hit_held(TRUE, 127, 3, FALSE), "a player's hit held");
		CHECK(!glassed_ai_marines_hit_held(TRUE, 2, 10, FALSE) && !glassed_ai_marines_hit_held(TRUE, 3, 10, FALSE),
			"a hit on a player held");
		CHECK(!glassed_ai_marines_hit_held(TRUE, NONE, 2, TRUE), "the fire's hit held");
		CHECK(!glassed_ai_marines_hit_held(FALSE, 3, 2, TRUE) && !glassed_ai_marines_hit_held(FALSE, 2, 3, FALSE),
			"held with a person near");
	}
	else CASE("marines_retell")
	{
		CHECK(glassed_ai_marines_retell(150, 150, TRUE) && glassed_ai_marines_retell(900, 150, TRUE),
			"not told again after the quiet");
		CHECK(!glassed_ai_marines_retell(149, 150, TRUE), "told again while hits go on");
		CHECK(!glassed_ai_marines_retell(900, 150, FALSE), "told again with a side dead");
	}
	else CASE("marines_test")
	{
		struct glassed_ai_marines_test test;
		struct glassed_ai_marines_test const kept = { FALSE, 77, 77, 77, 77 };

		CHECK(glassed_ai_marines_test_parse("off", &test) && test.off, "off not taken");
		CHECK(glassed_ai_marines_test_parse("1:40:160:220", &test) && !test.off && test.slot == 1 &&
			test.watch_second == 40 && test.step_second == 160 && test.provoke_second == 220,
			"1:40:160:220 read as %ld %ld %ld %ld", test.slot, test.watch_second, test.step_second, test.provoke_second);
		CHECK(glassed_ai_marines_test_parse("0:30:150", &test) && test.slot == 0 && test.provoke_second == NONE,
			"no provoke not taken as none");
		CHECK(glassed_ai_marines_test_parse("117:0:900:900", &test) && test.slot == 117, "the bounds not taken");
#define MARINES_REFUSED(text, what) \
		test = kept; \
		CHECK(!glassed_ai_marines_test_parse(text, &test) && test.slot == 77 && test.watch_second == 77, what)
		MARINES_REFUSED("118:40:160", "slot 118 taken");
		MARINES_REFUSED("1:40:901", "a second past 900 taken");
		MARINES_REFUSED("1:160:40", "a step before the watch taken");
		MARINES_REFUSED("1:40:40", "a step at the watch taken");
		MARINES_REFUSED("1:40:160:100", "a provoke before the step taken");
		MARINES_REFUSED("1:40:160:", "a trailing colon taken");
		MARINES_REFUSED("1:40", "a watch with no step taken");
		MARINES_REFUSED("1:40:160:200:5", "a fifth field taken");
		MARINES_REFUSED("a:40:160", "a slot of letters taken");
		MARINES_REFUSED("1: 40:160", "a space taken");
		MARINES_REFUSED("", "nothing taken");
		MARINES_REFUSED("Off", "Off taken");
		CHECK(!glassed_ai_marines_test_parse(NULL, &test), "no value taken");
	}
	else CASE("sight_test")
	{
		struct glassed_ai_sight_test test;
		struct glassed_ai_sight_test const kept = { 77, 77, TRUE };

		CHECK(glassed_ai_sight_test_parse("0:60:open", &test) && test.slot == 0 && test.second == 60 && !test.cover,
			"0:60:open read as %ld %ld %d", test.slot, test.second, (int)test.cover);
		CHECK(glassed_ai_sight_test_parse("117:900:cover", &test) && test.slot == 117 && test.second == 900 &&
			test.cover, "cover read as open");
#define SIGHT_REFUSED(text, what) \
		test = kept; \
		CHECK(!glassed_ai_sight_test_parse(text, &test) && test.slot == 77 && test.second == 77 && test.cover, what)
		SIGHT_REFUSED("118:60:open", "slot 118 taken");
		SIGHT_REFUSED("1:901:open", "a second past 900 taken");
		SIGHT_REFUSED("1:60:opened", "a word past open taken");
		SIGHT_REFUSED("1:60:Open", "Open taken");
		SIGHT_REFUSED("1:60", "no open or cover taken");
		SIGHT_REFUSED("1:60:", "a trailing colon taken");
		SIGHT_REFUSED("1:60:open:5", "a fourth field taken");
		SIGHT_REFUSED("1: 60:open", "a space taken");
		SIGHT_REFUSED("", "nothing taken");
		CHECK(!glassed_ai_sight_test_parse(NULL, &test), "no value taken");
	}
	else CASE("sight_tell")
	{
		CHECK(glassed_ai_sight_tell(TRUE, TRUE, 10.0f, 20.0f, TRUE, FALSE, TRUE, 0.0f), "a player in plain view not told of");
		CHECK(glassed_ai_sight_tell(TRUE, TRUE, 20.0f, 20.0f, TRUE, FALSE, TRUE, 0.0f), "a player at the radius not told of");
		CHECK(!glassed_ai_sight_tell(TRUE, TRUE, 10.0f, 20.0f, FALSE, FALSE, TRUE, 0.0f), "a player behind cover told of");
		CHECK(!glassed_ai_sight_tell(TRUE, TRUE, 20.5f, 20.0f, TRUE, FALSE, TRUE, 0.0f), "a player past the radius told of");
		CHECK(!glassed_ai_sight_tell(TRUE, TRUE, 10.0f, 20.0f, TRUE, TRUE, TRUE, 0.0f), "a player already acknowledged told of again");
		CHECK(!glassed_ai_sight_tell(FALSE, TRUE, 10.0f, 20.0f, TRUE, FALSE, TRUE, 0.0f), "a friend told of");
		CHECK(!glassed_ai_sight_tell(TRUE, FALSE, 10.0f, 20.0f, TRUE, FALSE, TRUE, 0.0f), "a player not on the ground told of");
		CHECK(!glassed_ai_sight_tell(TRUE, TRUE, -1.0f, 20.0f, TRUE, FALSE, TRUE, 0.0f), "no distance told of");
		CHECK(!glassed_ai_sight_tell(TRUE, TRUE, 10.0f, 20.0f, TRUE, FALSE, FALSE, 0.0f), "a player behind the guard told of");
		CHECK(!glassed_ai_sight_tell(TRUE, TRUE, 10.0f, 20.0f, TRUE, FALSE, TRUE, 1.0f), "a camouflaged player told of");
		CHECK(glassed_ai_sight_tell(TRUE, TRUE, 10.0f, 20.0f, TRUE, FALSE, TRUE, 0.5f),
			"a player at the camouflage line not told of");
		CHECK(!glassed_ai_sight_tell(TRUE, TRUE, 10.0f, 20.0f, TRUE, FALSE, TRUE, 0.51f),
			"a player past the camouflage line told of");
	}
	else CASE("sight_in_front")
	{
		CHECK(glassed_ai_sight_in_front(1.0f, 0.0f, 5.0f, 0.0f), "a player straight ahead not in front");
		CHECK(glassed_ai_sight_in_front(1.0f, 0.0f, 1.0f, 4.0f), "a player ahead to one side not in front");
		CHECK(glassed_ai_sight_in_front(0.0f, -1.0f, -2.0f, -0.5f), "a player ahead, looking south, not in front");
		CHECK(!glassed_ai_sight_in_front(1.0f, 0.0f, 0.0f, 3.0f), "a player square to the side in front");
		CHECK(!glassed_ai_sight_in_front(1.0f, 0.0f, -5.0f, 0.1f), "a player behind in front");
		CHECK(!glassed_ai_sight_in_front(0.0f, 0.0f, 5.0f, 0.0f), "no looking way, in front");
		CHECK(!glassed_ai_sight_in_front(1.0f, 0.0f, 0.0f, 0.0f), "no way to the player, in front");
	}
	else CASE("boxes_out")
	{
		/* (a box 0 to 10 each way; a thin one west of it, from y 4.8; one
		west of it that sends a point straight back) */
		static real const boxes[3][6] =
		{
			{ 0.0f, 0.0f, 0.0f, 10.0f, 10.0f, 10.0f },
			{ -6.0f, 4.8f, 0.0f, -0.5f, 30.0f, 10.0f },
			{ -6.0f, -20.0f, 0.0f, -0.5f, 30.0f, 10.0f },
		};
		real x = 2.0f, y = 1.0f;

		CHECK(glassed_ai_boxes_out(boxes, 1, &x, &y, 1.0f) == 1 && x == 2.0f && y == -1.0f,
			"a body by the south side put out at (%f, %f)", x, y);
		x = 1.5f, y = 5.0f;
		CHECK(glassed_ai_boxes_out(boxes, 1, &x, &y, 1.0f) == 1 && x == -1.0f && y == 5.0f,
			"a body by the west side put out at (%f, %f)", x, y);
		x = 9.5f, y = 5.0f;
		CHECK(glassed_ai_boxes_out(boxes, 1, &x, &y, 1.0f) == 1 && x == 11.0f, "a body by the east side put out at %f", x);
		x = 2.0f, y = 5.0f;
		CHECK(glassed_ai_boxes_out(boxes, 2, &x, &y, 1.0f) == 2 && x == -1.0f && y > 3.79f && y < 3.81f,
			"a body put into a second box not put out of it too (%f, %f)", x, y);
		x = 2.0f, y = 5.0f;
		CHECK(glassed_ai_boxes_out(boxes + 1, 2, &x, &y, 1.0f) == 0 && x == 2.0f && y == 5.0f, "a body in no box moved");
		x = 2.0f, y = 5.0f;
		CHECK(glassed_ai_boxes_out(boxes, 1, &x, &y, 12.0f) == 0 && x == 2.0f, "a body above the box moved");
		x = 2.0f, y = 5.0f;
		CHECK(glassed_ai_boxes_out(boxes, 3, &x, &y, 1.0f) == NONE, "a body boxed in on every side said to be out");
		CHECK(glassed_ai_boxes_out(boxes, 0, &x, &y, 1.0f) == 0, "no boxes, a move");
	}
	else CASE("boss_test")
	{
		struct glassed_ai_boss_test test;
		struct glassed_ai_boss_test const kept = { 77, 77 };

		CHECK(glassed_ai_boss_test_parse("0:90", &test) && test.slot == 0 && test.second == 90,
			"0:90 read as %ld %ld", test.slot, test.second);
		CHECK(glassed_ai_boss_test_parse("117:900", &test) && test.slot == 117 && test.second == 900, "the bounds not taken");
		CHECK(glassed_ai_boss_test_parse("1:1", &test) && test.second == 1, "second 1 not taken");
#define BOSS_REFUSED(text, what) \
		test = kept; \
		CHECK(!glassed_ai_boss_test_parse(text, &test) && test.slot == 77 && test.second == 77, what)
		BOSS_REFUSED("1:0", "second 0 taken");
		BOSS_REFUSED("118:90", "slot 118 taken");
		BOSS_REFUSED("1:901", "a second past 900 taken");
		BOSS_REFUSED("1:90:", "a trailing colon taken");
		BOSS_REFUSED("1:90:5", "a third field taken");
		BOSS_REFUSED("1", "a slot with no second taken");
		BOSS_REFUSED("1: 90", "a space taken");
		BOSS_REFUSED("a:90", "a slot of letters taken");
		BOSS_REFUSED("", "nothing taken");
		CHECK(!glassed_ai_boss_test_parse(NULL, &test), "no value taken");
	}
	else CASE("boss_prize")
	{
		CHECK(glassed_ai_boss_prize_due(2, 2, FALSE, FALSE), "no prize when both Hunters are dead");
		CHECK(!glassed_ai_boss_prize_due(2, 1, FALSE, FALSE), "a prize placed while one Hunter lives");
		CHECK(!glassed_ai_boss_prize_due(2, 0, FALSE, FALSE), "a prize placed while both Hunters live");
		CHECK(!glassed_ai_boss_prize_due(2, 2, TRUE, FALSE), "a prize placed twice");
		CHECK(!glassed_ai_boss_prize_due(0, 0, FALSE, FALSE), "a prize placed with no boss");
		CHECK(!glassed_ai_boss_prize_due(2, 2, FALSE, TRUE), "a prize placed when the fire took the last Hunter");
	}
	else CASE("prize_marked")
	{
		int mix;

		for (mix = 0; mix < 16; mix++)
		{
			boolean placed = (mix & 1) != 0, taken = (mix & 2) != 0, here = (mix & 4) != 0, held = (mix & 8) != 0;
			boolean marked = glassed_ai_prize_marked(placed, taken, here, held);

			CHECK(!(marked && held), "marked while held (%d)", mix);
			CHECK(!(marked && taken), "marked once taken (%d)", mix);
			CHECK(marked == (mix == 5), "placed %d taken %d here %d held %d: marked %d", placed, taken, here, held, marked);
		}
	}
	else CASE("prize_line")
	{
		CHECK(!glassed_ai_prize_line_due(1029, 1000, TRUE, FALSE) && !glassed_ai_prize_line_due(1000, 1000, TRUE, FALSE),
			"a line before its second");
		CHECK(glassed_ai_prize_line_due(1030, 1000, TRUE, FALSE), "no line a second after");
		CHECK(!glassed_ai_prize_line_due(1030, 1000, FALSE, FALSE), "a line for a prize not marked");
		CHECK(!glassed_ai_prize_line_due(1031, 1000, TRUE, TRUE), "a line twice");
		CHECK(!glassed_ai_prize_line_due(5000, NONE, TRUE, FALSE), "a line with no number had");
		/* (the object late: as it arrives) */
		CHECK(glassed_ai_prize_line_due(1300, 1000, TRUE, FALSE), "no line for an object that came late");
	}
	else CASE("boss_fire_took")
	{
		/* (a client's, from the host's state: a fall, the killer's slot, the
		prize) only a fall by no player that left no prize is the fire's */
		CHECK(glassed_ai_boss_fire_took(TRUE, NONE, NONE), "the fire's fall not read");
		CHECK(!glassed_ai_boss_fire_took(TRUE, NONE, 0x00A3002BL), "a fall that left a prize read as the fire's");
		CHECK(!glassed_ai_boss_fire_took(TRUE, 0, NONE), "a player's kill read as the fire's");
		CHECK(!glassed_ai_boss_fire_took(TRUE, 5, 0x00A3002BL), "a player's kill with its prize read as the fire's");
		CHECK(!glassed_ai_boss_fire_took(FALSE, NONE, NONE), "a boss still standing read as the fire's");
	}
	else CASE("fire_share")
	{
		CHECK(glassed_ai_fire_share(TRUE) == GLASSED_AI_BOSS_FIRE_SHARE, "a boss's unit burnt at the plain rate");
		CHECK(glassed_ai_fire_share(FALSE) == 1.0f, "a squad's or a Marine's unit burnt at the boss's share");
		CHECK(GLASSED_AI_BOSS_FIRE_SHARE > 0.0f && GLASSED_AI_BOSS_FIRE_SHARE < 1.0f,
			"the boss's share %f, not between none and the plain rate", GLASSED_AI_BOSS_FIRE_SHARE);
	}
	else CASE("boss_feed")
	{
		CHECK(glassed_ai_boss_feed_due(TRUE, 2, 2, FALSE), "no feed line for the boss's fall");
		CHECK(!glassed_ai_boss_feed_due(FALSE, 2, 0, FALSE), "a feed line for an ordinary kill");
		CHECK(!glassed_ai_boss_feed_due(FALSE, 0, 0, FALSE), "a feed line for an ordinary kill with no boss");
		CHECK(!glassed_ai_boss_feed_due(TRUE, 2, 1, FALSE), "a feed line for the first Hunter");
		CHECK(!glassed_ai_boss_feed_due(TRUE, 2, 2, TRUE), "a feed line twice");
	}
	else CASE("boss_feed_taken")
	{
		/* (a client's, from the host's state) the fall shown when it comes
		in a later state; not when it was already in this machine's first
		(a late joiner's: old news), and only once */
		CHECK(glassed_ai_boss_feed_taken(TRUE, FALSE, TRUE), "no feed line for a fall in a later state");
		CHECK(!glassed_ai_boss_feed_taken(TRUE, FALSE, FALSE), "a feed line for a fall in the first state taken");
		CHECK(!glassed_ai_boss_feed_taken(FALSE, FALSE, TRUE), "a feed line with the boss standing");
		CHECK(!glassed_ai_boss_feed_taken(FALSE, FALSE, FALSE), "a feed line with the boss standing, first state");
		CHECK(!glassed_ai_boss_feed_taken(TRUE, TRUE, TRUE), "a feed line twice from the host's state");
	}
	else CASE("boss_killer")
	{
		long players[4] = { NONE, 3, 5, 7 };
		long times[4] = { 100, 95, 99, 60 };
		real damages[4] = { 5.0f, 5.0f, 0.0f, 5.0f };
		long stale_players[1] = { 7 };
		long stale_times[1] = { 80 };
		real stale_damages[1] = { 5.0f };
		long late_times[2] = { 101, 90 };
		long two_players[2] = { 3, 5 };
		long two_times[2] = { 90, 98 };
		real two_damages[2] = { 5.0f, 5.0f };

		CHECK(glassed_ai_boss_killer(players, times, damages, 4, 100) == 1, "the latest player's hit not the killer");
		CHECK(glassed_ai_boss_killer(two_players, two_times, two_damages, 2, 100) == 1, "an earlier hit named the killer");
		CHECK(glassed_ai_boss_killer(stale_players, stale_times, stale_damages, 1, 100) == NONE,
			"a stale hit named the killer");
		CHECK(glassed_ai_boss_killer(stale_players, stale_times, stale_damages, 1, 95) == 0, "a hit at the window's edge refused");
		CHECK(glassed_ai_boss_killer(two_players, late_times, two_damages, 2, 100) == 1, "a hit after the death named the killer");
		CHECK(glassed_ai_boss_killer(players, times, damages, 0, 100) == NONE, "a killer with no hits");
	}
	else CASE("drops")
	{
		CHECK(glassed_ai_drop_rounds(60, 32) == 32 && glassed_ai_drop_rounds(250, 4) == 4, "a drop over the loot's rounds");
		CHECK(glassed_ai_drop_rounds(10, 32) == 10, "a drop given rounds it did not hold");
		CHECK(glassed_ai_drop_rounds(0, 32) == 0 && glassed_ai_drop_rounds(-3, 32) == 0, "an empty drop given rounds");
		CHECK(glassed_ai_drop_age(0.0f) == 0.5f && glassed_ai_drop_age(0.2f) == 0.5f, "a full battery dropped");
		CHECK(glassed_ai_drop_age(0.8f) == 0.8f && glassed_ai_drop_age(1.0f) == 1.0f, "a spent battery given charge");
		CHECK(glassed_ai_drop_grenades(4) == 1 && glassed_ai_drop_grenades(2) == 1, "grenades over the loot's");
		CHECK(glassed_ai_drop_grenades(1) == 1 && glassed_ai_drop_grenades(0) == 0, "grenades given or lost");
	}
	else
		return 2;
	return 0;
}
