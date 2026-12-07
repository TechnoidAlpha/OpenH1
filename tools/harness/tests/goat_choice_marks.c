/*
GOAT_CHOICE_MARKS.C (test)

GOAT Settings' choice pop-up's shield color swatches (goat_settings.inc's
goat_swatch), as pre-PR af62ba7bd's: 0xRRGGBBAA from 0 to 1 channels, opaque,
each channel held to 0 to 255. The generated under_test.inc supplies it.
*/

#include "harness.h"

#include <string.h>

#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))

#include "under_test.inc"

static void swatch(void)
{
	CHECK(goat_swatch(1.0f, 0.0f, 0.0f) == 0xFF0000FFUL, "red is not 0xFF0000FF");
	CHECK(goat_swatch(0.0f, 0.0f, 1.0f) == 0x0000FFFFUL, "blue is not 0x0000FFFF");
	CHECK(goat_swatch(0.5f, 0.5f, 0.5f) == 0x808080FFUL, "half grey is not 0x808080FF");
}

static void clamped(void)
{
	CHECK(goat_swatch(0.0f, 2.0f, 0.0f) == 0x00FF00FFUL, "a green past 1 is not held to 255");
	CHECK(goat_swatch(0.0f, -1.0f, 0.0f) == 0x000000FFUL, "a green under 0 is not held to 0");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "swatch"))
		swatch();
	else if (!strcmp(name, "clamped"))
		clamped();
	else
		return 2;
	return 0;
}
