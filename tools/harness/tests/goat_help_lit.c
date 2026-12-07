/*
GOAT_HELP_LIT.C (test)

GOAT Settings' help (goat_settings.inc): each pair of stars about words, the
first before a letter and the second after one, becomes the mark that lights
the words white (U+E000 in UTF-8); a star alone, or one with a space after
it, stays a star. The generated under_test.inc is the rule's function.
*/

#include "harness.h"

#include <stdio.h>
#include <string.h>

#include "under_test.inc"

#define LIT "\xEE\x80\x80"

static char const *lit(char const *text)
{
	/* (goat_help_lit's own size: smaller, gcc warns its copy back may be cut) */
	static char value[1024];

	snprintf(value, sizeof(value), "%s", text);
	goat_help_lit(value, sizeof(value));
	return value;
}

/* the default's and the player's value's words, lit */
static void marked(void)
{
	CHECK(!strcmp(lit("Default: *1.00*."), "Default: " LIT "1.00" LIT "."), "the default not lit: %s",
		lit("Default: *1.00*."));
	CHECK(!strcmp(lit("Default: *ON*. Set by you: *OFF*."), "Default: " LIT "ON" LIT ". Set by you: " LIT "OFF" LIT "."),
		"two values not each lit: %s", lit("Default: *ON*. Set by you: *OFF*."));
	CHECK(!strcmp(lit("*MAIN DISPLAY*"), LIT "MAIN DISPLAY" LIT), "words with a space between not lit");
}

/* stars that light nothing stay as they are */
static void stars(void)
{
	CHECK(!strcmp(lit("5 * 3 = 15"), "5 * 3 = 15"), "a star with spaces about it lit: %s", lit("5 * 3 = 15"));
	CHECK(!strcmp(lit("one *star"), "one *star"), "a star alone lit: %s", lit("one *star"));
	CHECK(!strcmp(lit("a * b*"), "a * b*"), "a pair opened before a space lit: %s", lit("a * b*"));
	CHECK(!strcmp(lit("a *word * b"), "a *word * b"), "a pair closed after a space lit: %s", lit("a *word * b"));
	CHECK(!strcmp(lit("**"), "**"), "two stars with nothing between lit: %s", lit("**"));
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "marked"))
		marked();
	else if (!strcmp(name, "stars"))
		stars();
	else
		return 2;
	return 0;
}
