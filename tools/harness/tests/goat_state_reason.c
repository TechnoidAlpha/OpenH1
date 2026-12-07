/*
GOAT_STATE_REASON.C (test)

A greyed-out GOAT Settings row's reason (goat_settings.inc): a term of the
game's state gives what it needs, or with "!" what it cannot be with; a term
of none (another row's value) gives none. A term of another row's value
gives that row's label and the value's word (goat_value_reason). The generated under_test.inc is
the rule's function.
*/

#include "harness.h"

#include <stdio.h>
#include <string.h>

#include "under_test.inc"

static char const *reason(char const *term, int not)
{
	char const *given = goat_state_reason(term, (unsigned long)strlen(term), not);

	return given ? given : "(none)";
}

/* a state term: its sentence */
static void needs(void)
{
	CHECK(!strcmp(reason("displays", 0), "Only one display is connected."), "displays gives %s",
		reason("displays", 0));
	CHECK(!strcmp(reason("in_game", 0), "Only during a game."), "in_game gives %s", reason("in_game", 0));
	CHECK(!strcmp(reason("mcc_subtitles", 0), "Only with MCC's subtitles found."), "mcc_subtitles gives %s",
		reason("mcc_subtitles", 0));
}

/* a state term after "!": what it cannot be with */
static void without(void)
{
	CHECK(!strcmp(reason("in_game", 1), "Main menu only."), "!in_game gives %s", reason("in_game", 1));
	CHECK(!strcmp(reason("vr", 1), "Not while playing in VR."), "!vr gives %s", reason("vr", 1));
}

/* a term of none, or one that only starts as a state term's: no reason */
static void none(void)
{
	CHECK(!goat_state_reason("display.vsync=true", 18, 0), "another row's value gives a reason");
	CHECK(!goat_state_reason("vrr_found", 9, 0), "a term with no reason gives one");
	CHECK(!goat_state_reason("vr", 1, 0), "a term's start (v) gives vr's reason");
	CHECK(!goat_state_reason("displays_extra", 14, 0), "a longer term gives displays' reason");
}

static char const *value_reason(char const *label, char const *word, int not)
{
	static char text[96];

	goat_value_reason(label, word, not, text, sizeof(text));
	return text;
}

/* a term of another row's value: that row's label and the value's word,
true and false as ON and OFF, "!" as "Not with" */
static void value(void)
{
	CHECK(!strcmp(value_reason("VSYNC", "ON", 0), "Only with VSYNC ON: change VSYNC to use this."), "VSYNC ON gives %s",
		value_reason("VSYNC", "ON", 0));
	CHECK(!strcmp(value_reason("VSYNC", "true", 0), "Only with VSYNC ON: change VSYNC to use this."), "vsync=true gives %s",
		value_reason("VSYNC", "true", 0));
	CHECK(!strcmp(value_reason("COLOR FILTER", "false", 1), "Not with COLOR FILTER OFF: change COLOR FILTER to use this."), "!filter=false gives %s",
		value_reason("COLOR FILTER", "false", 1));
	CHECK(!strcmp(value_reason("VRR", "AUTO", 0), "Only with VRR AUTO: change VRR to use this."), "VRR AUTO gives %s",
		value_reason("VRR", "AUTO", 0));
	CHECK(!strcmp(value_reason("X", "trueish", 0), "Only with X trueish: change X to use this."), "a word starting true gives %s",
		value_reason("X", "trueish", 0));
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "needs"))
		needs();
	else if (!strcmp(name, "without"))
		without();
	else if (!strcmp(name, "none"))
		none();
	else if (!strcmp(name, "value"))
		value();
	else
		return 2;
	return 0;
}
