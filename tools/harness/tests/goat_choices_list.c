/*
GOAT_CHOICES_LIST.C (test)

GOAT Settings' choices' pop-up (screens/goat_choices.xml): which choices
open it, and its first row as it opens. The generated under_test.inc
supplies goat_choices_dropdown, goat_choices_lists and goat_choices_first from goat_settings.inc.
*/

#include "harness.h"

#include "under_test.inc"

static void lists(void)
{
	CHECK(goat_choices_lists(5, 0, 0), "a choice of 5 words does not open the pop-up");
	CHECK(goat_choices_lists(12, 0, 0), "a choice of 12 words does not open the pop-up");
	CHECK(!goat_choices_lists(4, 0, 0), "a choice of 4 words opens the pop-up");
	CHECK(!goat_choices_lists(2, 0, 0), "an on/off choice opens the pop-up");
	CHECK(!goat_choices_lists(8, 1, 0), "a choice drawn as a bar opens the pop-up");
	CHECK(goat_choices_lists(2, 0, 1), "a dropdown's choice of 2 does not open the pop-up");
	CHECK(!goat_choices_lists(1, 0, 1), "a dropdown's single value opens the pop-up");
	CHECK(!goat_choices_lists(8, 1, 1), "a dropdown's choice drawn as a bar opens the pop-up");
}

static void dropdown(void)
{
	CHECK(goat_choices_dropdown("monitor"), "Display is not a dropdown");
	CHECK(goat_choices_dropdown("resolution"), "Resolution is not a dropdown");
	CHECK(goat_choices_dropdown("refresh_rate"), "Refresh Rate is not a dropdown");
	CHECK(goat_choices_dropdown("subtitles_language"), "the last key is not a dropdown");
	CHECK(!goat_choices_dropdown("resolution_"), "a longer key matches a shorter one");
	CHECK(!goat_choices_dropdown("render"), "a key's start matches a longer one");
	CHECK(!goat_choices_dropdown("mode"), "Display Mode is a dropdown");
	CHECK(!goat_choices_dropdown(""), "an empty key is a dropdown");
	CHECK(!goat_choices_dropdown(NULL), "no key is a dropdown");
}

static void first(void)
{
	CHECK(goat_choices_first(0, 10, 30) == 0, "the first value is not at the top");
	CHECK(goat_choices_first(15, 10, 30) == 10, "a value in the middle is not in the middle of the rows");
	CHECK(goat_choices_first(29, 10, 30) == 20, "the last value leaves rows past the end");
	CHECK(goat_choices_first(3, 10, 6) == 0, "a list shorter than the rows does not start at its first");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "lists"))
		lists();
	else if (!strcmp(name, "dropdown"))
		dropdown();
	else if (!strcmp(name, "first"))
		first();
	else
		return 2;
	return 0;
}
