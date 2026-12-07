#include "harness.h"

#include "config.inc"
#include "under_test.inc"

/* (a keystroke of the key, with the flags) */
static struct platform_keystroke stroke(BYTE key, BYTE flags)
{
	struct platform_keystroke keystroke;

	memset(&keystroke, 0, sizeof(keystroke));
	keystroke.virtual_key = key;
	keystroke.flags = flags;
	return keystroke;
}

static BOOL passed(BYTE key, BYTE flags)
{
	struct platform_keystroke keystroke = stroke(key, flags);

	return menu_keys_keystroke(&keystroke);
}

int main(int argc, char **argv)
{
	char const *case_name;
	short key;
	case_name = argc > 1 ? argv[1] : "";

	CASE("keystrokes")
	{
		/* (Tab, Page Up, Page Down, End and Home, with Ctrl or Shift or neither) */
		CHECK(passed(0x09, 0) && passed(0x09, XINPUT_DEBUG_KEYSTROKE_FLAG_SHIFT) &&
			passed(0x09, XINPUT_DEBUG_KEYSTROKE_FLAG_CTRL | XINPUT_DEBUG_KEYSTROKE_FLAG_SHIFT), "Tab is not passed");
		CHECK(passed(0x21, 0) && passed(0x22, XINPUT_DEBUG_KEYSTROKE_FLAG_CTRL) && passed(0x23, 0) && passed(0x24, 0),
			"Page Up, Page Down, End or Home is not passed");
		/* (a digit with Ctrl alone: typed digits stay the game's) */
		CHECK(passed('1', XINPUT_DEBUG_KEYSTROKE_FLAG_CTRL) && passed('9', XINPUT_DEBUG_KEYSTROKE_FLAG_CTRL),
			"Ctrl and a digit is not passed");
		CHECK(!passed('1', 0) && !passed('0', XINPUT_DEBUG_KEYSTROKE_FLAG_CTRL) && !passed('5', XINPUT_DEBUG_KEYSTROKE_FLAG_SHIFT),
			"a digit without Ctrl, or 0, is passed");
		/* (Alt's Tab the system's; other keys the controller's) */
		CHECK(!passed(0x09, XINPUT_DEBUG_KEYSTROKE_FLAG_ALT) &&
			!passed('2', XINPUT_DEBUG_KEYSTROKE_FLAG_ALT | XINPUT_DEBUG_KEYSTROKE_FLAG_CTRL), "a key with Alt is passed");
		CHECK(!passed('A', 0) && !passed(0x0D, 0) && !passed(0x25, 0) && !passed(0x20, 0) && !passed(0x1B, 0),
			"a key of the controller's is passed");
	}
	CASE("x-key")
	{
		unsigned char k[128];

		memset(k, 0, sizeof(k));
		k[SDL_SCANCODE_E] = 1;
		CHECK(keyboard_x_pressed(k, FALSE, FALSE), "E is not X off a screen of the keyboard's own keys");
		CHECK(!keyboard_x_pressed(k, FALSE, TRUE), "E is X on a screen of the keyboard's own keys, as well as RB");
		CHECK(!keyboard_x_pressed(k, TRUE, FALSE), "E is X in a server browser");
		k[SDL_SCANCODE_E] = 0;
		k[SDL_SCANCODE_TAB] = 1;
		CHECK(keyboard_x_pressed(k, TRUE, FALSE), "Tab is not X in a server browser");
		CHECK(!keyboard_x_pressed(k, TRUE, TRUE) && !keyboard_x_pressed(k, FALSE, FALSE),
			"Tab is X on a screen of the keyboard's own keys, or off a browser");
		k[SDL_SCANCODE_TAB] = 0;
		k[SDL_SCANCODE_DELETE] = 1;
		CHECK(keyboard_x_pressed(k, FALSE, TRUE) && keyboard_x_pressed(k, FALSE, FALSE) && keyboard_x_pressed(k, TRUE, TRUE),
			"Delete is not X everywhere");
	}
	CASE("names")
	{
		CHECK(tall_nav_key(_key_tab) == MENU_NAV_KEY_TAB && tall_nav_key(_key_page_up) == MENU_NAV_KEY_PAGE_UP &&
			tall_nav_key(_key_page_down) == MENU_NAV_KEY_PAGE_DOWN, "Tab or a page key is named wrong");
		for (key = _key_1; key <= _key_9; key++)
			CHECK(tall_nav_key(key) == MENU_NAV_KEY_DIGIT_1 + (key - _key_1), "a digit is named wrong: %d", key - _key_1 + 1);
		CHECK(tall_nav_key(_key_home) == MENU_NAV_KEY_OTHER && tall_nav_key(_key_end) == MENU_NAV_KEY_OTHER &&
			tall_nav_key(_key_0) == MENU_NAV_KEY_OTHER, "another key is named as a tab's or a page's");
	}
	return 0;
}
