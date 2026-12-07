/*
GOAT_EXPAND.C (test)

GOAT Settings' long groups (goat_settings.inc): a group of more than 12 rows
shows its first 8 and SHOW ALL (N) after them, or every row and SHOW FEWER
while it is open; a group of 12 or fewer shows every row. The generated
under_test.inc is the rule's functions.
*/

#include "harness.h"

#include <stdio.h>
#include <string.h>

#define GOAT_EXPAND_MOST 12
#define GOAT_EXPAND_SHOWN 8

#include "under_test.inc"

/* 12 rows or fewer: all shown, open or not */
static void short_group(void)
{
	CHECK(goat_expand_shown(12, FALSE) == 12, "a group of 12 shows %d, not all 12", goat_expand_shown(12, FALSE));
	CHECK(goat_expand_shown(3, FALSE) == 3, "a group of 3 shows %d", goat_expand_shown(3, FALSE));
}

/* 13 rows (GRAPHICS' QUALITY): 8 shut, all 13 open */
static void long_group(void)
{
	CHECK(goat_expand_shown(13, FALSE) == 8, "a shut group of 13 shows %d, not 8", goat_expand_shown(13, FALSE));
	CHECK(goat_expand_shown(13, TRUE) == 13, "an open group of 13 shows %d, not 13", goat_expand_shown(13, TRUE));
}

/* the expand row's words */
static void words(void)
{
	char text[32];

	goat_expand_words(13, FALSE, text, sizeof(text));
	CHECK(!strcmp(text, "SHOW ALL (13)"), "a shut group's row reads %s", text);
	goat_expand_words(13, TRUE, text, sizeof(text));
	CHECK(!strcmp(text, "SHOW FEWER"), "an open group's row reads %s", text);
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "short"))
		short_group();
	else if (!strcmp(name, "long"))
		long_group();
	else if (!strcmp(name, "words"))
		words();
	else
		return 2;
	return 0;
}
