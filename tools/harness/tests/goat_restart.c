/*
GOAT_RESTART.C (test)

GOAT Settings' changes that apply at restart (goat_settings.inc's
goat_pending_words and goat_restart_notice), as pre-PR af62ba7bd's: the band
counts the changes waiting and those that apply at restart; APPLY that saved
one says so. The generated under_test.inc supplies them.
*/

#include "harness.h"

#include <stdio.h>
#include <string.h>

#include "under_test.inc"

static void count(void)
{
	char value[64];

	goat_pending_words(0, 0, value, sizeof(value));
	CHECK(!value[0], "the band has words with no change waiting");
	goat_pending_words(1, 0, value, sizeof(value));
	CHECK(!strcmp(value, "1 CHANGE"), "one change is not 1 CHANGE");
	goat_pending_words(3, 0, value, sizeof(value));
	CHECK(!strcmp(value, "3 CHANGES"), "three changes are not 3 CHANGES");
}

static void restart(void)
{
	char value[64];

	goat_pending_words(3, 2, value, sizeof(value));
	CHECK(!strcmp(value, "3 CHANGES \302\267 2 AT RESTART"), "the restart changes are not counted");
	goat_pending_words(0, 2, value, sizeof(value));
	CHECK(!value[0], "restart changes counted with none waiting");
}

static void notice(void)
{
	CHECK(goat_restart_notice(0, TRUE) == NULL, "a notice with no restart change saved");
	CHECK(!strcmp(goat_restart_notice(1, TRUE), "SAVED: RESTART TO APPLY"), "it does not say to restart");
	CHECK(!strcmp(goat_restart_notice(2, FALSE), "SAVED: APPLIES AT NEXT START"),
		"it says to restart where the game may not start again now");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "count"))
		count();
	else if (!strcmp(name, "restart"))
		restart();
	else if (!strcmp(name, "notice"))
		notice();
	else
		return 2;
	return 0;
}
