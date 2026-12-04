/*
HOST_KEYS_WIN.C

Windows's own state of the keys and mouse buttons, beside SDL's, for the
keys and buttons the game holds (port/android/host/host_keys.c says why;
host_sdl.c: host_sdl_input_state): GetAsyncKeyState, the state the keyboard
and mouse have now (with what SendInput sends: a remote desktop's), by the
key's virtual key, which its scancode is in the foreground window's
keyboard layout (MapVirtualKeyExW, MAPVK_VSC_TO_VK_EX: the left and right
modifiers told apart). The scancodes are SDL's by SDL's own table
(src/events/scancodes_windows.h, SDL 3.4.16, zlib licence: Copyright (C)
1997-2026 Sam Lantinga), as its events name them; a keypad's digit or point
is its VK_NUMPAD key while Num Lock is on, else the key it moves by (as
Windows gives it). The mouse's buttons are the left, right, middle, X1 and
X2, the left and right exchanged where Windows has them so (SM_SWAPBUTTON),
as SDL's events have them.
*/

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <SDL3/SDL.h>
#include <stdint.h>

#include "host_input.h"

/* scancodes_windows.h: a key's scancode (0xe0 before an extended one's)
and SDL's for it */
static const struct
{
	uint16_t code;
	uint16_t scancode;
} key_codes[] =
{
	{ 0x0001, SDL_SCANCODE_ESCAPE }, { 0x0002, SDL_SCANCODE_1 }, { 0x0003, SDL_SCANCODE_2 },
	{ 0x0004, SDL_SCANCODE_3 }, { 0x0005, SDL_SCANCODE_4 }, { 0x0006, SDL_SCANCODE_5 }, { 0x0007, SDL_SCANCODE_6 },
	{ 0x0008, SDL_SCANCODE_7 }, { 0x0009, SDL_SCANCODE_8 }, { 0x000a, SDL_SCANCODE_9 }, { 0x000b, SDL_SCANCODE_0 },
	{ 0x000c, SDL_SCANCODE_MINUS }, { 0x000d, SDL_SCANCODE_EQUALS }, { 0x000e, SDL_SCANCODE_BACKSPACE },
	{ 0x000f, SDL_SCANCODE_TAB }, { 0x0010, SDL_SCANCODE_Q }, { 0x0011, SDL_SCANCODE_W }, { 0x0012, SDL_SCANCODE_E },
	{ 0x0013, SDL_SCANCODE_R }, { 0x0014, SDL_SCANCODE_T }, { 0x0015, SDL_SCANCODE_Y }, { 0x0016, SDL_SCANCODE_U },
	{ 0x0017, SDL_SCANCODE_I }, { 0x0018, SDL_SCANCODE_O }, { 0x0019, SDL_SCANCODE_P },
	{ 0x001a, SDL_SCANCODE_LEFTBRACKET }, { 0x001b, SDL_SCANCODE_RIGHTBRACKET }, { 0x001c, SDL_SCANCODE_RETURN },
	{ 0x001d, SDL_SCANCODE_LCTRL }, { 0x001e, SDL_SCANCODE_A }, { 0x001f, SDL_SCANCODE_S }, { 0x0020, SDL_SCANCODE_D },
	{ 0x0021, SDL_SCANCODE_F }, { 0x0022, SDL_SCANCODE_G }, { 0x0023, SDL_SCANCODE_H }, { 0x0024, SDL_SCANCODE_J },
	{ 0x0025, SDL_SCANCODE_K }, { 0x0026, SDL_SCANCODE_L }, { 0x0027, SDL_SCANCODE_SEMICOLON },
	{ 0x0028, SDL_SCANCODE_APOSTROPHE }, { 0x0029, SDL_SCANCODE_GRAVE }, { 0x002a, SDL_SCANCODE_LSHIFT },
	{ 0x002b, SDL_SCANCODE_BACKSLASH }, { 0x002c, SDL_SCANCODE_Z }, { 0x002d, SDL_SCANCODE_X },
	{ 0x002e, SDL_SCANCODE_C }, { 0x002f, SDL_SCANCODE_V }, { 0x0030, SDL_SCANCODE_B }, { 0x0031, SDL_SCANCODE_N },
	{ 0x0032, SDL_SCANCODE_M }, { 0x0033, SDL_SCANCODE_COMMA }, { 0x0034, SDL_SCANCODE_PERIOD },
	{ 0x0035, SDL_SCANCODE_SLASH }, { 0x0036, SDL_SCANCODE_RSHIFT }, { 0x0037, SDL_SCANCODE_KP_MULTIPLY },
	{ 0x0038, SDL_SCANCODE_LALT }, { 0x0039, SDL_SCANCODE_SPACE }, { 0x003a, SDL_SCANCODE_CAPSLOCK },
	{ 0x003b, SDL_SCANCODE_F1 }, { 0x003c, SDL_SCANCODE_F2 }, { 0x003d, SDL_SCANCODE_F3 }, { 0x003e, SDL_SCANCODE_F4 },
	{ 0x003f, SDL_SCANCODE_F5 }, { 0x0040, SDL_SCANCODE_F6 }, { 0x0041, SDL_SCANCODE_F7 }, { 0x0042, SDL_SCANCODE_F8 },
	{ 0x0043, SDL_SCANCODE_F9 }, { 0x0044, SDL_SCANCODE_F10 }, { 0x0045, SDL_SCANCODE_NUMLOCKCLEAR },
	{ 0x0046, SDL_SCANCODE_SCROLLLOCK }, { 0x0047, SDL_SCANCODE_KP_7 }, { 0x0048, SDL_SCANCODE_KP_8 },
	{ 0x0049, SDL_SCANCODE_KP_9 }, { 0x004a, SDL_SCANCODE_KP_MINUS }, { 0x004b, SDL_SCANCODE_KP_4 },
	{ 0x004c, SDL_SCANCODE_KP_5 }, { 0x004d, SDL_SCANCODE_KP_6 }, { 0x004e, SDL_SCANCODE_KP_PLUS },
	{ 0x004f, SDL_SCANCODE_KP_1 }, { 0x0050, SDL_SCANCODE_KP_2 }, { 0x0051, SDL_SCANCODE_KP_3 },
	{ 0x0052, SDL_SCANCODE_KP_0 }, { 0x0053, SDL_SCANCODE_KP_PERIOD }, { 0x0056, SDL_SCANCODE_NONUSBACKSLASH },
	{ 0x0057, SDL_SCANCODE_F11 }, { 0x0058, SDL_SCANCODE_F12 }, { 0x0059, SDL_SCANCODE_KP_EQUALS },
	{ 0x005c, SDL_SCANCODE_INTERNATIONAL6 }, { 0x0064, SDL_SCANCODE_F13 }, { 0x0065, SDL_SCANCODE_F14 },
	{ 0x0066, SDL_SCANCODE_F15 }, { 0x0067, SDL_SCANCODE_F16 }, { 0x0068, SDL_SCANCODE_F17 },
	{ 0x0069, SDL_SCANCODE_F18 }, { 0x006a, SDL_SCANCODE_F19 }, { 0x006b, SDL_SCANCODE_F20 },
	{ 0x006c, SDL_SCANCODE_F21 }, { 0x006d, SDL_SCANCODE_F22 }, { 0x006e, SDL_SCANCODE_F23 },
	{ 0x0070, SDL_SCANCODE_INTERNATIONAL2 }, { 0x0071, SDL_SCANCODE_LANG2 }, { 0x0072, SDL_SCANCODE_LANG1 },
	{ 0x0073, SDL_SCANCODE_INTERNATIONAL1 }, { 0x0076, SDL_SCANCODE_F24 }, { 0x0077, SDL_SCANCODE_LANG4 },
	{ 0x0078, SDL_SCANCODE_LANG3 }, { 0x0079, SDL_SCANCODE_INTERNATIONAL4 }, { 0x007b, SDL_SCANCODE_INTERNATIONAL5 },
	{ 0x007d, SDL_SCANCODE_INTERNATIONAL3 }, { 0x007e, SDL_SCANCODE_KP_COMMA }, { 0xe007, SDL_SCANCODE_AGAIN },
	{ 0xe008, SDL_SCANCODE_UNDO }, { 0xe00a, SDL_SCANCODE_PASTE }, { 0xe010, SDL_SCANCODE_MEDIA_PREVIOUS_TRACK },
	{ 0xe017, SDL_SCANCODE_CUT }, { 0xe018, SDL_SCANCODE_COPY }, { 0xe019, SDL_SCANCODE_MEDIA_NEXT_TRACK },
	{ 0xe01c, SDL_SCANCODE_KP_ENTER }, { 0xe01d, SDL_SCANCODE_RCTRL }, { 0xe020, SDL_SCANCODE_MUTE },
	{ 0xe022, SDL_SCANCODE_MEDIA_PLAY_PAUSE }, { 0xe024, SDL_SCANCODE_MEDIA_STOP },
	{ 0xe02c, SDL_SCANCODE_MEDIA_EJECT }, { 0xe02e, SDL_SCANCODE_VOLUMEDOWN }, { 0xe030, SDL_SCANCODE_VOLUMEUP },
	{ 0xe032, SDL_SCANCODE_AC_HOME }, { 0xe035, SDL_SCANCODE_KP_DIVIDE }, { 0xe037, SDL_SCANCODE_PRINTSCREEN },
	{ 0xe038, SDL_SCANCODE_RALT }, { 0xe03b, SDL_SCANCODE_HELP }, { 0xe03e, SDL_SCANCODE_AC_NEW },
	{ 0xe03f, SDL_SCANCODE_AC_OPEN }, { 0xe040, SDL_SCANCODE_AC_CLOSE }, { 0xe045, SDL_SCANCODE_NUMLOCKCLEAR },
	{ 0xe046, SDL_SCANCODE_PAUSE }, { 0xe047, SDL_SCANCODE_HOME }, { 0xe048, SDL_SCANCODE_UP },
	{ 0xe049, SDL_SCANCODE_PAGEUP }, { 0xe04b, SDL_SCANCODE_LEFT }, { 0xe04d, SDL_SCANCODE_RIGHT },
	{ 0xe04f, SDL_SCANCODE_END }, { 0xe050, SDL_SCANCODE_DOWN }, { 0xe051, SDL_SCANCODE_PAGEDOWN },
	{ 0xe052, SDL_SCANCODE_INSERT }, { 0xe053, SDL_SCANCODE_DELETE }, { 0xe057, SDL_SCANCODE_AC_SAVE },
	{ 0xe058, SDL_SCANCODE_AC_PRINT }, { 0xe05b, SDL_SCANCODE_LGUI }, { 0xe05c, SDL_SCANCODE_RGUI },
	{ 0xe05d, SDL_SCANCODE_APPLICATION }, { 0xe05e, SDL_SCANCODE_POWER }, { 0xe05f, SDL_SCANCODE_SLEEP },
	{ 0xe063, SDL_SCANCODE_WAKE }, { 0xe065, SDL_SCANCODE_AC_SEARCH }, { 0xe066, SDL_SCANCODE_AC_BOOKMARKS },
	{ 0xe067, SDL_SCANCODE_AC_REFRESH }, { 0xe068, SDL_SCANCODE_AC_STOP }, { 0xe069, SDL_SCANCODE_AC_FORWARD },
	{ 0xe06a, SDL_SCANCODE_AC_BACK }, { 0xe06d, SDL_SCANCODE_MEDIA_SELECT },
};

#define KEY_CODE_COUNT (sizeof(key_codes) / sizeof(key_codes[0]))

/* a keypad's digit or point, by its scancode: its virtual key with Num
Lock on (0 for none) */
static UINT keypad_number(uint16_t code)
{
	switch (code)
	{
	case 0x47: return VK_NUMPAD7;
	case 0x48: return VK_NUMPAD8;
	case 0x49: return VK_NUMPAD9;
	case 0x4b: return VK_NUMPAD4;
	case 0x4c: return VK_NUMPAD5;
	case 0x4d: return VK_NUMPAD6;
	case 0x4f: return VK_NUMPAD1;
	case 0x50: return VK_NUMPAD2;
	case 0x51: return VK_NUMPAD3;
	case 0x52: return VK_NUMPAD0;
	case 0x53: return VK_DECIMAL;
	default: return 0;
	}
}

unsigned int host_keys_read(uint8_t *keys, int count, uint8_t *buttons, int button_count)
{
	/* each key's virtual key in the layout last read (made again as it
	changes) */
	static UINT virtual_keys[KEY_CODE_COUNT];
	static HKL layout_read;
	static int layout_made;
	HWND foreground = GetForegroundWindow();
	HKL layout = GetKeyboardLayout(foreground ? GetWindowThreadProcessId(foreground, NULL) : 0);
	int num_lock = (GetKeyState(VK_NUMLOCK) & 1) != 0;
	int swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0;
	const int mouse[][2] =
	{
		{ SDL_BUTTON_LEFT, swapped ? VK_RBUTTON : VK_LBUTTON },
		{ SDL_BUTTON_MIDDLE, VK_MBUTTON },
		{ SDL_BUTTON_RIGHT, swapped ? VK_LBUTTON : VK_RBUTTON },
		{ SDL_BUTTON_X1, VK_XBUTTON1 },
		{ SDL_BUTTON_X2, VK_XBUTTON2 },
	};
	size_t index;

	if (!layout_made || layout != layout_read)
	{
		for (index = 0; index < KEY_CODE_COUNT; index++)
		{
			uint16_t code = key_codes[index].code;

			/* (Pause and Num Lock, whose scancodes Windows maps to each
			other's keys) */
			if (code == 0xe046)
				virtual_keys[index] = VK_PAUSE;
			else if (code == 0x45 || code == 0xe045)
				virtual_keys[index] = VK_NUMLOCK;
			else
				virtual_keys[index] = MapVirtualKeyExW(code, MAPVK_VSC_TO_VK_EX, layout);
		}
		layout_read = layout;
		layout_made = 1;
	}
	for (index = 0; index < KEY_CODE_COUNT; index++)
	{
		UINT virtual_key = virtual_keys[index];
		UINT number = keypad_number(key_codes[index].code);

		if (number && num_lock)
			virtual_key = number;
		if (virtual_key && key_codes[index].scancode < count && (GetAsyncKeyState((int)virtual_key) & 0x8000))
			keys[key_codes[index].scancode] |= HOST_INPUT_WINDOWS;
	}
	for (index = 0; index < sizeof(mouse) / sizeof(mouse[0]); index++)
	{
		if (mouse[index][0] < button_count && (GetAsyncKeyState(mouse[index][1]) & 0x8000))
			buttons[mouse[index][0]] |= HOST_INPUT_WINDOWS;
	}
	/* (the left to X2) */
	return HOST_INPUT_WINDOWS | HOST_INPUT_WINDOWS << 8 | 0x1fu << 16;
}
