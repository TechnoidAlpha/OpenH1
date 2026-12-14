/*
GLASSED_AI.C

The level's own AI in a Glassed game, as a test on one machine
(glassed_ai.h). A campaign level played as a multiplayer map has no AI:
game.c's gate keeps ai_update (the host) and network_actors_drive (a
client) off in the Royale map mode (royale_map.c). Here that gate,
royale_map_ai_off, opens for a Glassed game whose test is on, and only
then. The level's scripts and its own placement (ai_place) stay off in
every game.

Tests (a network test's run alone: royale_test_setting, read at the new
map in a Glassed game only, so a Royale game reads neither):
HALO_GLASSED_AI_TEST=none|<encounter>[:<delay>] turns the test on (none:
the gate opens and nothing is placed); HALO_GLASSED_AI_KILL=<seconds> is
read with it (nothing acts on it yet). A value glassed_ai_rules.c refuses
logs one line and leaves the test off.

Each log line starts "glassed ai: ", and none holds a Royale lane's own
prefix, so the lines the Royale logs are compared by stay as they are.
*/

#include "cseries.h"
#include "royale.h"
#include "royale_map.h"
#include "glassed_ai_rules.h"
#include "glassed_ai.h"

void platform_log(char const *format, ...);

/* the most of a refused value a log line shows */
#define GLASSED_AI_SHOWN_MAXIMUM 40

static struct
{
	/* the test's switch taken at the new map */
	boolean on;
	struct glassed_ai_test test;
	/* seconds from the placement to the test kill, 0 for none */
	long kill_seconds;
} glassed_ai;

static void glassed_ai_clear(
	void)
{
	csmemset(&glassed_ai, 0, sizeof(glassed_ai));
}

/* a refused value as a log line shows it: letters, digits, _ and : as they
are, anything else as ?, so no line can hold another lane's prefix; TRUE
when it was cut short */
static boolean glassed_ai_shown(
	char const *value,
	char *shown)
{
	short length;

	for (length = 0; value[length] && length < GLASSED_AI_SHOWN_MAXIMUM; length++)
	{
		char character = value[length];

		shown[length] = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
			(character >= '0' && character <= '9') || character == '_' || character == ':' ? character : '?';
	}
	shown[length] = 0;
	return value[length] != 0;
}

boolean royale_map_ai_off(
	void)
{
	return royale_map_mode() && !(royale_glassed() && glassed_ai.on);
}

void glassed_ai_new_map(
	void)
{
	char const *test_value;
	char const *kill_value;
	struct glassed_ai_test test;
	long kill_seconds = 0;
	char shown[GLASSED_AI_SHOWN_MAXIMUM + 1];
	boolean cut;

	glassed_ai_clear();
	if (!royale_glassed())
		return;
	test_value = royale_test_setting("HALO_GLASSED_AI_TEST");
	kill_value = royale_test_setting("HALO_GLASSED_AI_KILL");
	if (!test_value)
		return;
	if (!glassed_ai_test_parse(test_value, &test))
	{
		cut = glassed_ai_shown(test_value, shown);
		platform_log("glassed ai: HALO_GLASSED_AI_TEST refused (%s%s): none, or a name of 1 to %d letters, digits and"
			" _ with :<0 to %d seconds> if wanted; the test is off", shown, cut ? "..." : "",
			GLASSED_AI_TEST_NAME_MAXIMUM, GLASSED_AI_TEST_MAXIMUM_DELAY);
		return;
	}
	if (kill_value && !glassed_ai_kill_parse(kill_value, &kill_seconds))
	{
		cut = glassed_ai_shown(kill_value, shown);
		platform_log("glassed ai: HALO_GLASSED_AI_KILL refused (%s%s): whole seconds %d to %d; the test is off", shown,
			cut ? "..." : "", GLASSED_AI_KILL_MINIMUM, GLASSED_AI_KILL_MAXIMUM);
		return;
	}
	glassed_ai.on = TRUE;
	glassed_ai.test = test;
	glassed_ai.kill_seconds = kill_seconds;
	if (test.place && kill_seconds)
	{
		platform_log("glassed ai: test on: encounter %s %ld s into play, kill %ld s after the placement",
			test.encounter, test.delay_seconds, kill_seconds);
	}
	else if (test.place)
		platform_log("glassed ai: test on: encounter %s %ld s into play, kill off", test.encounter, test.delay_seconds);
	else
	{
		platform_log("glassed ai: test on: none (the gate open, nothing placed), kill %s",
			kill_seconds ? "set, unused" : "off");
	}
}

void glassed_ai_reset(
	void)
{
	glassed_ai_clear();
}

void glassed_ai_tick(
	void)
{
	if (!glassed_ai.on)
		return;
}
