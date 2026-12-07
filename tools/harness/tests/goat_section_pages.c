/*
GOAT_SECTION_PAGES.C (test)

GOAT Settings' page sections (goat_settings.inc, page="true" in the model):
a tab lists such a section as one row opening a page; on that page its rows
alone, under its title as a heading; B back to the row that opened it. The
generated under_test.inc is the rule's functions.
*/

#include "harness.h"

#include <string.h>

#define TRUE 1
#define FALSE 0

#include "under_test.inc"

/* a tab: rows before any section, a section, a page section (3), another
section (5); what is listed with none open and with the page open */
static void lists(void)
{
	CHECK(goat_section_kind(0, 1, FALSE) == GOAT_SECTION_HEADING, "a section is not a heading");
	CHECK(goat_section_kind(0, 3, TRUE) == GOAT_SECTION_LINK, "a page section is not one row opening its page");
	CHECK(goat_section_lists(0, 0, FALSE) && goat_section_lists(0, 1, FALSE), "a tab's rows not listed");
	CHECK(!goat_section_lists(0, 3, TRUE), "a page section's rows listed in its tab");
	CHECK(goat_section_lists(0, 5, FALSE), "a section after a page section not listed");
}

static void page(void)
{
	CHECK(goat_section_kind(3, 3, TRUE) == GOAT_SECTION_HEADING, "the page's title is not its heading");
	CHECK(goat_section_kind(3, 1, FALSE) == GOAT_SECTION_NONE && goat_section_kind(3, 5, FALSE) == GOAT_SECTION_NONE,
		"another section's heading on a page section's page");
	CHECK(goat_section_lists(3, 3, TRUE), "a page section's rows not on its page");
	CHECK(!goat_section_lists(3, 0, FALSE) && !goat_section_lists(3, 1, FALSE) && !goat_section_lists(3, 5, FALSE),
		"another row on a page section's page");
}

static void back(void)
{
	short open = 3, jump = 0;

	CHECK(goat_section_back(&open, &jump), "B on a page section's page not back");
	CHECK(open == 0 && jump == 3, "back on %d choosing %d, not the tab choosing 3", open, jump);
	CHECK(!goat_section_back(&open, &jump), "B in the tab kept by its page");
	CHECK(jump == 3, "B in the tab moved the row to choose");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "lists"))
		lists();
	else if (!strcmp(name, "page"))
		page();
	else if (!strcmp(name, "back"))
		back();
	else
		return 2;
	return 0;
}
