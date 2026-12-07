/*
GOAT_SECTION_HELP.C (test)

A page section's row's help in GOAT Settings (goat_settings.inc): its
section's own, else "Opens" and its title. The generated under_test.inc is
the rule's function.
*/

#include "harness.h"

#include <stdio.h>
#include <string.h>

#include "under_test.inc"

static char const *help(char const *own, char const *title)
{
	static char value[128];

	snprintf(value, sizeof(value), "(unset)");
	goat_section_help(own, title, value, sizeof(value));
	return value;
}

/* no help of its own: what it opens */
static void opens(void)
{
	CHECK(!strcmp(help(NULL, "HDR CALIBRATION"), "Opens HDR CALIBRATION."), "no help gives %s",
		help(NULL, "HDR CALIBRATION"));
	CHECK(!strcmp(help("", "HDR CALIBRATION"), "Opens HDR CALIBRATION."), "an empty help gives %s",
		help("", "HDR CALIBRATION"));
}

/* its own help, and nothing for neither */
static void own(void)
{
	CHECK(!strcmp(help("Tunes HDR.", "HDR CALIBRATION"), "Tunes HDR."), "its own help gives %s",
		help("Tunes HDR.", "HDR CALIBRATION"));
	CHECK(!strcmp(help(NULL, NULL), ""), "neither gives %s", help(NULL, NULL));
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "opens"))
		opens();
	else if (!strcmp(name, "own"))
		own();
	else
		return 2;
	return 0;
}
