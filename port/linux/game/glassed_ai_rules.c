/*
GLASSED_AI_RULES.C

The AI's settings and rules as plain data (glassed_ai_rules.h), for
glassed_ai.c and bots.c:

- HALO_GLASSED_AI_TEST: "off" keeps the AI off whatever the gametype says;
  "none" opens the AI's gate and places nothing; a
  name of 1 to 31 letters, digits and _ (an encounter of the level, looked
  up only at the placement) places that encounter, 5 seconds into PLAY or
  ":<delay>" whole seconds, 0 to 120.
- HALO_GLASSED_AI_KILL: whole seconds, 1 to 300.
- A player's team while the AI is on: 10 + slot, for slots 0 to 117.
- The match's squads of the Covenant: three of the island file's, drawn by
  the match's seed on the Covenant's own (as royale_vehicles.c draws its
  spots), so the game's shared random numbers do not move.
- A bot fights a living unit no player has on the Covenant's team, and
  only in a Glassed game whose Covenant is on.

Strict, so a slip in a test's start line is told and not guessed at: a
trailing colon, a delay or kill that is not all digits, out of its range or
empty, a space, an empty or overlong name are all refused. The checks are
written out by hand, with no call to the C library, so the harness and the
game read a value alike.
*/

#include "cseries.h"
#include "math/real_math.h"
#include "glassed_ai_rules.h"

static boolean glassed_ai_rules_name_character(
	char character)
{
	return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
		(character >= '0' && character <= '9') || character == '_';
}

/* text whole seconds, 0 to maximum: at least one digit and nothing else */
static boolean glassed_ai_rules_seconds(
	char const *text,
	long maximum,
	long *seconds)
{
	long value = 0;

	if (!*text)
		return FALSE;
	for (; *text; text++)
	{
		long digit;

		if (*text < '0' || *text > '9')
			return FALSE;
		digit = *text - '0';
		if (value > (maximum - digit) / 10)
			return FALSE;
		value = value * 10 + digit;
	}
	*seconds = value;
	return TRUE;
}

boolean glassed_ai_test_parse(
	char const *value,
	struct glassed_ai_test *out)
{
	struct glassed_ai_test test;
	long length = 0;

	if (!value)
		return FALSE;
	test.place = FALSE;
	test.encounter[0] = 0;
	test.delay_seconds = 0;
	test.off = FALSE;
	if (value[0] == 'n' && value[1] == 'o' && value[2] == 'n' && value[3] == 'e' && !value[4])
	{
		*out = test;
		return TRUE;
	}
	if (value[0] == 'o' && value[1] == 'f' && value[2] == 'f' && !value[3])
	{
		test.off = TRUE;
		*out = test;
		return TRUE;
	}
	for (; value[length] && value[length] != ':'; length++)
	{
		if (length >= GLASSED_AI_TEST_NAME_MAXIMUM || !glassed_ai_rules_name_character(value[length]))
			return FALSE;
		test.encounter[length] = value[length];
	}
	if (length == 0)
		return FALSE;
	test.encounter[length] = 0;
	test.place = TRUE;
	test.delay_seconds = GLASSED_AI_TEST_DEFAULT_DELAY;
	if (value[length] == ':')
	{
		if (!glassed_ai_rules_seconds(value + length + 1, GLASSED_AI_TEST_MAXIMUM_DELAY, &test.delay_seconds))
			return FALSE;
	}
	*out = test;
	return TRUE;
}

boolean glassed_ai_kill_parse(
	char const *value,
	long *seconds)
{
	long kill;

	if (!value || !glassed_ai_rules_seconds(value, GLASSED_AI_KILL_MAXIMUM, &kill) || kill < GLASSED_AI_KILL_MINIMUM)
		return FALSE;
	*seconds = kill;
	return TRUE;
}

long glassed_ai_player_team(
	long slot)
{
	if (slot < 0 || slot >= GLASSED_AI_TEAM_SLOTS)
		return NONE;
	return GLASSED_AI_PLAYER_TEAM_FIRST + slot;
}

short glassed_ai_squads_draw(
	unsigned long seed,
	short listed,
	short wanted,
	short *drawn)
{
	/* (the Covenant's own seed, from the match's: "covn") */
	unsigned long squads_seed = seed ^ 0x636F766EUL;
	short open[GLASSED_AI_SQUADS_LISTED_MAXIMUM];
	short open_count = 0;
	short count;

	for (; open_count < listed && open_count < GLASSED_AI_SQUADS_LISTED_MAXIMUM; open_count++)
		open[open_count] = open_count;
	for (count = 0; count < wanted && open_count > 0; count++)
	{
		short pick = seed_random_range(&squads_seed, 0, open_count);

		drawn[count] = open[pick];
		open[pick] = open[--open_count];
	}
	return count;
}

boolean glassed_ai_bot_may_fight(
	boolean covenant,
	boolean dead,
	long player_index,
	long team)
{
	return covenant && !dead && player_index == NONE && team == GLASSED_AI_TEAM_COVENANT;
}
