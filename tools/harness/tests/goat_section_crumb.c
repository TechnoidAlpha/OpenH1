/*
GOAT_SECTION_CRUMB.C (test)

A page section's page in GOAT Settings (goat_settings.inc): its first
heading the way back, the tab's name after U+2039; its rows under their own
page's sections, each heading given once. The generated under_test.inc is
the rules' functions.
*/

#include "harness.h"

#include <stdio.h>
#include <string.h>

#include "under_test.inc"

/* the way back: the tab's name after the arrow */
static void crumb(void)
{
	char text[64];

	goat_section_crumb(text, sizeof(text), "DISPLAY");
	CHECK(!strcmp(text, "\xE2\x80\xB9 DISPLAY"), "the crumb reads %s", text);
	goat_section_crumb(text, sizeof(text), "");
	CHECK(!strcmp(text, "\xE2\x80\xB9 BACK"), "a tab with no name gives %s", text);
}

/* a row's own section: a heading where it changes, none where it is the same */
static void headings(void)
{
	CHECK(goat_section_heading(NULL, "HDR") && !strcmp(goat_section_heading(NULL, "HDR"), "HDR"),
		"the first row's section not a heading");
	CHECK(!goat_section_heading("HDR", "HDR"), "the same section headed again");
	CHECK(goat_section_heading("HDR", "DISPLAY") && !strcmp(goat_section_heading("HDR", "DISPLAY"), "DISPLAY"),
		"a new section not a heading");
	CHECK(!goat_section_heading("HDR", NULL), "a row under no section headed");
	CHECK(!goat_section_heading(NULL, ""), "an empty title headed");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "crumb"))
		crumb();
	else if (!strcmp(name, "headings"))
		headings();
	else
		return 2;
	return 0;
}
