/*
GOAT_WORD_UNMARKED.C (test)

A GOAT Settings choice's word without the model's best marker at its end
(goat_settings.inc): "SMAA (BEST)" reads SMAA, as the earlier Settings did;
other words, and the marker alone, are kept. The generated under_test.inc
is the rule's function.
*/

#include "harness.h"

#include <stdio.h>
#include <string.h>

#include "under_test.inc"

static int gives(char const *word, char const *wanted)
{
	char text[64];

	snprintf(text, sizeof(text), "%s", word);
	goat_word_unmarked(text);
	if (strcmp(text, wanted))
	{
		fprintf(stderr, "'%s' gives '%s', not '%s'\n", word, text, wanted);
		return 0;
	}
	return 1;
}

/* a marked word: the marker dropped */
static void marked(void)
{
	CHECK(gives("SMAA (BEST)", "SMAA"), "SMAA (BEST)");
	CHECK(gives("MSAA 2X (BEST)", "MSAA 2X"), "MSAA 2X (BEST)");
}

/* other words kept as they are */
static void plain(void)
{
	CHECK(gives("SMAA", "SMAA"), "SMAA");
	CHECK(gives("", ""), "empty");
	CHECK(gives(" (BEST)", " (BEST)"), "the marker alone");
	CHECK(gives("A (BEST) B", "A (BEST) B"), "the marker inside");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "marked"))
		marked();
	else if (!strcmp(name, "plain"))
		plain();
	else
		return 2;
	return 0;
}
