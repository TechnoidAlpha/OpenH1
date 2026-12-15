/* glassed_ai_rules.h: the AI test's settings read as plain data
(port/linux/game/glassed_ai_rules.c)

What glassed_ai.c's two test settings may hold, and what they mean:
HALO_GLASSED_AI_TEST (none, <encounter> or <encounter>:<delay>) and
HALO_GLASSED_AI_KILL (<seconds>). Strict: a value is taken whole or not at
all. And the players' teams while the test is on. Only basic types (boolean, char, long, NONE), so the asset-free harness
compiles it (tools/harness/tests/test_glassed_ai_rules.py). */
#ifndef HALO_GLASSED_AI_RULES_H
#define HALO_GLASSED_AI_RULES_H

/* an encounter's name, as the level's encounters are named (TAG_STRING_LENGTH) */
#define GLASSED_AI_TEST_NAME_MAXIMUM 31
/* seconds from PLAY's start to the placement */
#define GLASSED_AI_TEST_DEFAULT_DELAY 5
#define GLASSED_AI_TEST_MAXIMUM_DELAY 120
/* seconds from the placement to the test kill */
#define GLASSED_AI_KILL_MINIMUM 1
#define GLASSED_AI_KILL_MAXIMUM 300
/* the players' teams while the test is on: 10 + slot, past the ten teams of
the allegiance table (game_allegiance.c's NUMBER_OF_GAME_TEAMS), so no
player is on the Covenant's team (3) or any other AI's, and every player
stays every other's enemy; for slots 0 to 117 only, so a team stays at 127
at most (a player's team is a signed char, Slayer's team_score has 128, and
a client takes an object's owner team in 0 to 127 alone) */
#define GLASSED_AI_PLAYER_TEAM_FIRST 10
#define GLASSED_AI_TEAM_SLOTS 118

struct glassed_ai_test
{
	/* FALSE for none: the AI's gate opens and nothing is placed */
	boolean place;
	/* the encounter placed (letters, digits and _), when placing */
	char encounter[GLASSED_AI_TEST_NAME_MAXIMUM + 1];
	/* seconds after PLAY begins, when placing */
	long delay_seconds;
};

/* HALO_GLASSED_AI_TEST's value: TRUE, out filled, only for none,
<encounter> or <encounter>:<delay> (the name 1 to 31 letters, digits and _,
the delay whole seconds 0 to 120, 5 if left out); FALSE, out untouched, for
anything else */
boolean glassed_ai_test_parse(char const *value, struct glassed_ai_test *out);
/* HALO_GLASSED_AI_KILL's value: TRUE, seconds filled, only for whole
seconds 1 to 300; FALSE, seconds untouched, for anything else */
boolean glassed_ai_kill_parse(char const *value, long *seconds);
/* a player's team while the test is on: 10 + slot for slots 0 to 117, NONE
for any other slot */
long glassed_ai_player_team(long slot);

#endif
