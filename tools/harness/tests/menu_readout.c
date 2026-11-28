#include "harness.h"

#include <math.h>
#include <string.h>

#include "under_test.inc"

#define CLOSE(a, b) (fabs((double)((a) - (b))) < 0.001)

static float advance(void *data, unsigned long codepoint)
{
	(void)data;
	if (codepoint >= '0' && codepoint <= '9')
		return (float)(codepoint - '0' + 1);
	return codepoint == '.' ? 2.0f : 3.0f;
}

int main(int argc, char **argv)
{
	char const *case_name;
	char shown[64], spoken[64], tiny[4], message[128];
	float positions[8];
	double value;
	struct menu_readout_word const words[] = { { 0.0, "AUTO", "automatic" }, { -1.0, "OFF", NULL } };
	struct menu_readout_spec percent = { 1, "%", words, 2 };
	struct menu_readout_spec degrees = { 1, "\302\260", words, 2 };
	struct menu_readout_spec centimetres = { 2, "cm", words, 2 };
	struct menu_readout_spec plain = { 3, NULL, words, 2 };
	struct menu_readout_spec whole = { 0, NULL, words, 2 };
	struct menu_readout_spec bare = { 3, NULL, NULL, 0 };
	case_name = argc > 1 ? argv[1] : "";

	CASE("decimals")
	{
		CHECK(menu_readout_decimals(1.0, 0) == 0 && menu_readout_decimals(0.5, 0) == 1, "integer or half");
		CHECK(menu_readout_decimals(0.05, 0) == 2 && menu_readout_decimals(0.125, 0) == 3, "hundredth or eighth");
		CHECK(menu_readout_decimals(0.0001, 0) == 3 && menu_readout_decimals(0.5, 1) == 0, "cap or whole");
	}
	CASE("format")
	{
		CHECK(menu_readout_format(&percent, 0.0, shown, sizeof(shown), spoken, sizeof(spoken)) && !strcmp(shown, "AUTO") && !strcmp(spoken, "automatic"), "word %s %s", shown, spoken);
		menu_readout_format(&percent, 12.5, shown, sizeof(shown), spoken, sizeof(spoken));
		CHECK(!strcmp(shown, "12.5%") && !strcmp(spoken, "12.5 percent"), "percent %s %s", shown, spoken);
		menu_readout_format(&degrees, 12.5, shown, sizeof(shown), spoken, sizeof(spoken));
		CHECK(!strcmp(shown, "12.5\302\260") && !strcmp(spoken, "12.5 degrees"), "degrees %s %s", shown, spoken);
		menu_readout_format(&centimetres, 1.25, shown, sizeof(shown), spoken, sizeof(spoken));
		CHECK(!strcmp(shown, "1.25\302\240cm") && !strcmp(spoken, "1.25 cm"), "centimetres %s %s", shown, spoken);
		menu_readout_format(&bare, -0.0001, shown, sizeof(shown), NULL, 0);
		CHECK(strcmp(shown, "-0.000") && !strcmp(shown, "0.000"), "negative zero %s", shown);
		memset(tiny, 'X', sizeof(tiny));
		menu_readout_format(&centimetres, 1.25, tiny, sizeof(tiny), NULL, 0);
		CHECK(!strcmp(tiny, "1.2"), "small buffer %s", tiny);
		menu_readout_format(&centimetres, 1.25, shown, 7, NULL, 0);
		CHECK(!strcmp(shown, "1.25\302\240"), "a cut unit stays cut %s", shown);
		/* (the no-break space's two bytes never split: "1.25" and one byte left) */
		menu_readout_format(&centimetres, 1.25, shown, 6, NULL, 0);
		CHECK(!strcmp(shown, "1.25"), "never mid UTF-8 %s", shown);
		memset(spoken, 'X', sizeof(spoken));
		menu_readout_format(&centimetres, 1.25, NULL, 0, spoken, 0);
		CHECK(spoken[0] == 'X', "size 0 writes nothing");
	}
	CASE("typed")
	{
		value = 77.0; CHECK(menu_readout_typed("   ", &plain, 0, 10, -5, 20, &value) == MENU_READOUT_EMPTY && value == 77.0, "empty");
		CHECK(menu_readout_typed("abc", &plain, 0, 10, -5, 20, &value) == MENU_READOUT_INVALID, "abc");
		CHECK(menu_readout_typed("12abc", &plain, 0, 10, -5, 20, &value) == MENU_READOUT_INVALID && menu_readout_typed("1e3", &plain, 0, 10, -5, 20, &value) == MENU_READOUT_INVALID, "suffix or exponent");
		CHECK(menu_readout_typed(".5", &plain, -10, 10, -10, 10, &value) == MENU_READOUT_OK && CLOSE(value, .5), "leading dot");
		CHECK(menu_readout_typed("-3", &plain, -10, 10, -10, 10, &value) == MENU_READOUT_OK && CLOSE(value, -3), "negative");
		CHECK(menu_readout_typed("2*45", &plain, -100, 100, -100, 100, &value) == MENU_READOUT_OK && CLOSE(value, 90), "multiply");
		CHECK(menu_readout_typed("(10+5)/3", &plain, -10, 10, -10, 10, &value) == MENU_READOUT_OK && CLOSE(value, 5), "parentheses");
		CHECK(menu_readout_typed("1/0", &plain, -10, 10, -10, 10, &value) == MENU_READOUT_INVALID, "zero division");
		CHECK(menu_readout_typed("(((((((((((((((((((((((((((((((((1)))))))))))))))))))))))))))))))))", &plain, -10, 10, -10, 10, &value) == MENU_READOUT_INVALID, "deep parentheses");
		CHECK(menu_readout_typed("auto", &plain, -10, 10, -10, 10, &value) == MENU_READOUT_OK && value == 0, "case word");
		CHECK(menu_readout_typed("50%", &percent, 0, 60, 0, 100, &value) == MENU_READOUT_OK && value == 50, "percent input");
		CHECK(menu_readout_typed("70", &plain, 0, 60, 0, 100, &value) == MENU_READOUT_PAST_SOFT && value == 70, "past soft");
		CHECK(menu_readout_typed("101", &plain, 0, 60, 0, 100, &value) == MENU_READOUT_CORRECTED && value == 100, "corrected");
		CHECK(menu_readout_typed("1.2346", &plain, -10, 10, -10, 10, &value) == MENU_READOUT_OK && CLOSE(value, 1.235), "three decimals");
		CHECK(menu_readout_typed("1.8", &whole, -10, 10, -10, 10, &value) == MENU_READOUT_OK && value == 2, "whole rounding");
	}
	CASE("message")
	{
		menu_readout_message(MENU_READOUT_INVALID, &plain, 0, 1, message, sizeof(message)); CHECK(!strcmp(message, "Not a number."), "invalid %s", message);
		menu_readout_message(MENU_READOUT_PAST_SOFT, &plain, 0, 1, message, sizeof(message)); CHECK(!strcmp(message, "Past the usual range."), "past %s", message);
		menu_readout_message(MENU_READOUT_CORRECTED, &percent, 0, 100, message, sizeof(message)); CHECK(!strcmp(message, "Goes from AUTO to 100.0%."), "corrected %s", message);
		menu_readout_message(MENU_READOUT_OK, &plain, 0, 1, message, sizeof(message)); CHECK(!message[0], "ok message");
	}
	CASE("step")
	{
		CHECK(menu_readout_step(10, 1, 0, 10, 1, MENU_READOUT_NORMAL, 0) == 10 && menu_readout_step(0, 1, 0, 10, -1, MENU_READOUT_NORMAL, 0) == 0, "end wrap");
		CHECK(CLOSE(menu_readout_step(1, 1, 0, 20, 1, MENU_READOUT_FINE, 0), 1.1) && CLOSE(menu_readout_step(1, 1, 0, 20, 1, MENU_READOUT_NORMAL, 0), 2) && CLOSE(menu_readout_step(1, 1, 0, 30, 1, MENU_READOUT_COARSE, 0), 10), "scales");
		CHECK(CLOSE(menu_readout_step(1.2, 1, 0, 10, 1, MENU_READOUT_NORMAL, 0), 2) && CLOSE(menu_readout_step(1.2, 1, 0, 10, -1, MENU_READOUT_NORMAL, 0), 1), "off grid");
		CHECK(menu_readout_step(1, 1, 0, 10, 1, MENU_READOUT_FINE, 1) == 2, "whole fine");
	}
	CASE("input")
	{
		CHECK(!menu_readout_wheel_takes(0, 0) && !menu_readout_wheel_takes(0, 1) && !menu_readout_wheel_takes(1, 0) && menu_readout_wheel_takes(1, 1), "wheel truth table");
		CHECK(menu_readout_keypad(0) && menu_readout_keypad(3) && !menu_readout_keypad(-0.1), "keypad");
	}
	CASE("layout")
	{
		CHECK(CLOSE(menu_readout_width("18.", advance, NULL), 22), "width");
		CHECK(menu_readout_place("18.", advance, NULL, 20, positions, 8) == 3 && CLOSE(positions[0], 2) && CLOSE(positions[1], 8.5) && CLOSE(positions[2], 18), "place %g %g %g", positions[0], positions[1], positions[2]);
		CHECK(CLOSE(menu_readout_widest(&plain, 0, 99, advance, NULL), menu_readout_width("88.000", advance, NULL)), "widest");
	}
	return 0;
}
