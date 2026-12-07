/*
GOAT_MODEL_SHOWN.C (test)

Whether GOAT Settings lists a row its condition (when=) hides
(goat_settings.inc's goat_model_shown): a row only another row's value or
the game's state hides is listed, dimmed; one a platform hides is not. The
generated under_test.inc is the rule's function; the game's state terms
and the platform's terms are the test's own.
*/

#include "harness.h"

#include <string.h>

/* the game's state terms: touch and in_game */
static char const *goat_state_reason(char const *term, unsigned long length, boolean not)
{
	(void)not;
	if ((length == 5 && !strncmp(term, "touch", 5)) || (length == 7 && !strncmp(term, "in_game", 7)))
		return "a reason";
	return NULL;
}

/* the platform: windows holds, linux does not */
static boolean settings_condition_term(void *list, char const *term, unsigned long length)
{
	(void)list;
	return length == 7 && !strncmp(term, "windows", 7);
}

#include "under_test.inc"

/* no condition, or only another row's value or the game's state: listed */
static void listed(void)
{
	CHECK(goat_model_shown(NULL), "a row of no condition is hidden");
	CHECK(goat_model_shown("vsync=false"), "a row another row's value hides is hidden");
	CHECK(goat_model_shown("!vsync=true"), "a row another row's value hides (\"!\") is hidden");
	CHECK(goat_model_shown("touch"), "a row the game's state hides is hidden");
	CHECK(goat_model_shown("!in_game"), "a row the game's state hides (\"!\") is hidden");
	CHECK(goat_model_shown("windows+touch+vsync=false"), "a row of the platform, the state and a value is hidden");
}

/* a platform's hiding it: not listed, whatever else it has */
static void platform(void)
{
	CHECK(!goat_model_shown("linux"), "another platform's row is listed");
	CHECK(!goat_model_shown("!windows"), "a row this platform cannot have is listed");
	CHECK(!goat_model_shown("linux+touch"), "another platform's touch row is listed");
}

/* either of a condition's alternatives (space-separated) lists it */
static void either(void)
{
	CHECK(goat_model_shown("linux windows"), "a row of either platform is hidden");
	CHECK(goat_model_shown("linux vsync=false"), "a row of another platform or a value is hidden");
	CHECK(!goat_model_shown("linux !windows"), "a row of neither platform is listed");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "listed"))
		listed();
	else if (!strcmp(name, "platform"))
		platform();
	else if (!strcmp(name, "either"))
		either();
	else
		return 2;
	return 0;
}
