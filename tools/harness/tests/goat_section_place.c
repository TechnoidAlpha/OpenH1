/*
GOAT_SECTION_PLACE.C (test)

GOAT Settings' sections as goat_list reads them (goat_settings.inc): a page
section lists as one row; a section inside it (inside="true") lists nothing
on the tab and is a heading on that page alone; one inside no page section a
heading as any. The generated under_test.inc is the rule's functions.
*/

#include "harness.h"

#include <string.h>

#define GOAT_SECTION_NONE 0
#define GOAT_SECTION_HEADING 1
#define GOAT_SECTION_LINK 2

#include "under_test.inc"

/* QUALITY, ADVANCED GRAPHICS (page), DETAIL and LIGHTING (inside),
PERFORMANCE, PERFORMANCE TOOLS (page), TIMINGS (inside) */
static boolean const pages[] = { FALSE, TRUE, FALSE, FALSE, FALSE, TRUE, FALSE };
static boolean const insides[] = { FALSE, FALSE, TRUE, TRUE, FALSE, FALSE, TRUE };

static void read_sections(short open, short const *kinds, short const *regions, char const *name)
{
	short region = 0, at;
	boolean paged = FALSE;

	for (at = 1; at <= 7; at++)
	{
		short kind = goat_section_place(open, &region, &paged, at, pages[at - 1], insides[at - 1]);

		CHECK(kind == kinds[at - 1], "%s: section %d gives %d, not %d", name, at, kind, kinds[at - 1]);
		CHECK(region == regions[at - 1], "%s: section %d's rows under %d, not %d", name, at, region,
			regions[at - 1]);
	}
}

static short const regions[] = { 1, 2, 2, 2, 5, 6, 6 };

/* the tab: a page section a row, the sections inside it nothing */
static void tab(void)
{
	static short const kinds[] = { GOAT_SECTION_HEADING, GOAT_SECTION_LINK, GOAT_SECTION_NONE, GOAT_SECTION_NONE,
		GOAT_SECTION_HEADING, GOAT_SECTION_LINK, GOAT_SECTION_NONE };

	read_sections(0, kinds, regions, "tab");
}

/* a page open: it and the sections inside it headings, no others */
static void page(void)
{
	static short const advanced[] = { GOAT_SECTION_NONE, GOAT_SECTION_HEADING, GOAT_SECTION_HEADING,
		GOAT_SECTION_HEADING, GOAT_SECTION_NONE, GOAT_SECTION_NONE, GOAT_SECTION_NONE };
	static short const tools[] = { GOAT_SECTION_NONE, GOAT_SECTION_NONE, GOAT_SECTION_NONE, GOAT_SECTION_NONE,
		GOAT_SECTION_NONE, GOAT_SECTION_HEADING, GOAT_SECTION_HEADING };

	read_sections(2, advanced, regions, "advanced graphics");
	read_sections(6, tools, regions, "performance tools");
}

/* a section inside no page section: a heading of its own */
static void plain(void)
{
	short region = 0;
	boolean paged = FALSE;
	short kind;

	goat_section_place(0, &region, &paged, 1, FALSE, FALSE);
	kind = goat_section_place(0, &region, &paged, 2, FALSE, TRUE);
	CHECK(kind == GOAT_SECTION_HEADING && region == 2, "inside no page: %d under %d", kind, region);
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "tab"))
		tab();
	else if (!strcmp(name, "page"))
		page();
	else if (!strcmp(name, "plain"))
		plain();
	else
		return 2;
	return 0;
}
