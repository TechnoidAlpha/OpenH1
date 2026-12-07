/*
GOAT_HEADING_BACKS.C (test)

GOAT Settings' way back by a heading (goat_settings.inc's
goat_heading_backs): a click on a page section's page's crumb ("< DISPLAY")
goes back, as pre-PR af62ba7bd's goat_heading_click; a section's own heading
does not, nor the crumb once no section page is open. The generated
under_test.inc supplies goat_heading_backs.
*/

#include "harness.h"

#include <string.h>

#include "under_test.inc"

static char crumb[] = "\342\200\271 DISPLAY";
static char const hdr[] = "HDR";

static void crumb_backs(void)
{
	CHECK(goat_heading_backs(3, crumb, crumb), "a click on the crumb does not go back");
}

static void others(void)
{
	CHECK(!goat_heading_backs(3, hdr, crumb), "a section's own heading goes back");
	CHECK(!goat_heading_backs(3, NULL, crumb), "a row with no heading goes back");
}

static void closed(void)
{
	CHECK(!goat_heading_backs(0, crumb, crumb), "the crumb goes back with no section page open");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "crumb"))
		crumb_backs();
	else if (!strcmp(name, "others"))
		others();
	else if (!strcmp(name, "closed"))
		closed();
	else
		return 2;
	return 0;
}
