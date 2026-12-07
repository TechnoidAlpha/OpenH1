/*
SETTINGS_SLIDER_DECIMALS.C (test)

A slider's number as Settings shows it (menu_functions.c): to its step's
decimals, one at least and three at most, more for a value finer than its
step. The generated under_test.inc is the rule's function.
*/

#include "harness.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "under_test.inc"

static char const *shown(double step, double value)
{
	static char text[32];

	snprintf(text, sizeof(text), "%.*f", settings_slider_decimals(step, value), value);
	return text;
}

/* a step of 0.05 (BRIGHTNESS): two decimals, its whole values too */
static void hundredths(void)
{
	CHECK(!strcmp(shown(0.05, 1.0), "1.00"), "1 on a 0.05 step shows %s, not 1.00", shown(0.05, 1.0));
	CHECK(!strcmp(shown(0.05, 0.85), "0.85"), "0.85 on a 0.05 step shows %s", shown(0.05, 0.85));
	CHECK(!strcmp(shown(0.05, 2.0), "2.00"), "2 on a 0.05 step shows %s", shown(0.05, 2.0));
}

/* a step of tenths, or none: one decimal, as before */
static void tenths(void)
{
	CHECK(!strcmp(shown(0.1, 1.0), "1.0"), "1 on a 0.1 step shows %s, not 1.0", shown(0.1, 1.0));
	CHECK(!strcmp(shown(0.5, 1.5), "1.5"), "1.5 on a 0.5 step shows %s", shown(0.5, 1.5));
	CHECK(!strcmp(shown(0.0, 3.0), "3.0"), "3 with no step shows %s", shown(0.0, 3.0));
}

/* a value finer than its step (typed in): its own decimals, three at most */
static void finer(void)
{
	CHECK(!strcmp(shown(0.1, 1.25), "1.25"), "1.25 on a 0.1 step shows %s", shown(0.1, 1.25));
	CHECK(!strcmp(shown(0.05, 1.23456), "1.235"), "a value past three decimals shows %s", shown(0.05, 1.23456));
	CHECK(!strcmp(shown(0.001, 0.5), "0.500"), "0.5 on a 0.001 step shows %s", shown(0.001, 0.5));
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "hundredths"))
		hundredths();
	else if (!strcmp(name, "tenths"))
		tenths();
	else if (!strcmp(name, "finer"))
		finer();
	else
		return 2;
	return 0;
}
