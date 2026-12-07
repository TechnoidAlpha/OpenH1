/*
SLIDER_UNIT.C (test)

A slider's number's unit (menu_functions.c's settings_slider_unit_add,
R648): "%" and "\xC2\xB0" next to the number, another a space apart, cut
short in a small buffer, never past it. The generated under_test.inc is
the rule's function.
*/

#include "harness.h"

#include <stdio.h>
#include <string.h>

#include "under_test.inc"

static char const *with(char const *number, char const *unit, unsigned int size)
{
	static char text[32];

	snprintf(text, sizeof(text), "%s", number);
	settings_slider_unit_add(text, size, unit);
	return text;
}

/* "%" and the degree sign next to the number */
static void next_to(void)
{
	CHECK(!strcmp(with("100", "%", 32), "100%"), "100 and %% gives %s", with("100", "%", 32));
	CHECK(!strcmp(with("90", "\xC2\xB0", 32), "90\xC2\xB0"), "90 and degrees gives %s", with("90", "\xC2\xB0", 32));
}

/* another unit a space apart */
static void apart(void)
{
	CHECK(!strcmp(with("-5.0", "cm", 32), "-5.0 cm"), "-5.0 and cm gives %s", with("-5.0", "cm", 32));
}

/* a small buffer: cut short, ended */
static void small(void)
{
	char text[8] = "100";

	text[5] = 'x';
	settings_slider_unit_add(text, 5, "cm");
	CHECK(!strcmp(text, "100 "), "a 5-byte buffer gives %s", text);
	CHECK(text[5] == 'x', "the unit was written past the buffer");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "next_to"))
		next_to();
	else if (!strcmp(name, "apart"))
		apart();
	else if (!strcmp(name, "small"))
		small();
	else
		return 2;
	return 0;
}
