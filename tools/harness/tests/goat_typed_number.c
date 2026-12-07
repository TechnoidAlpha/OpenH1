/*
GOAT_TYPED_NUMBER.C (test)

GOAT Settings' typed slider numbers (goat_settings.inc's goat_click_types
and goat_typing_gate), as pre-PR af62ba7bd's: a double click on a slider's
bar, or Ctrl and a click, types its number (a choice's bar never); while it
is typed, B lets go of it, a tab drops it, APPLY keeps it, A or a click is
the row's, and the rest waits. The generated under_test.inc supplies them.
*/

#include "harness.h"

#include <string.h>

#define MENU_TABLE_CONTROL_TYPED (-2)

#include "under_test.inc"

static void clicks(void)
{
	CHECK(goat_click_types(TRUE, MENU_TABLE_CONTROL_TYPED, FALSE), "a double click on a slider's bar types nothing");
	CHECK(goat_click_types(TRUE, 500, TRUE), "Ctrl and a click on a slider's bar types nothing");
	CHECK(!goat_click_types(TRUE, 500, FALSE), "a click on a slider's bar types its number");
	CHECK(!goat_click_types(TRUE, NONE, TRUE), "Ctrl and a click off the bar types its number");
}

static void choices(void)
{
	CHECK(!goat_click_types(FALSE, MENU_TABLE_CONTROL_TYPED, FALSE), "a double click on a choice's bar types");
	CHECK(!goat_click_types(FALSE, 500, TRUE), "Ctrl and a click on a choice's bar types");
}

static void gate(void)
{
	CHECK(goat_typing_gate("goat cancel") == GOAT_TYPING_BACK, "B does not let go of the number");
	CHECK(goat_typing_gate("goat tab video") == GOAT_TYPING_DROP, "a tab keeps the field");
	CHECK(goat_typing_gate("goat apply") == GOAT_TYPING_KEEP, "APPLY does not keep the number first");
	CHECK(goat_typing_gate("goat row") == GOAT_TYPING_ROW, "A is not the row's");
	CHECK(goat_typing_gate("goat pick") == GOAT_TYPING_ROW, "a click is not the row's");
	CHECK(goat_typing_gate("goat reset") == GOAT_TYPING_WAIT, "RESET runs while a number is typed");
	CHECK(goat_typing_gate("goat changes") == GOAT_TYPING_WAIT, "the changes open while a number is typed");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "clicks"))
		clicks();
	else if (!strcmp(name, "choices"))
		choices();
	else if (!strcmp(name, "gate"))
		gate();
	else
		return 2;
	return 0;
}
