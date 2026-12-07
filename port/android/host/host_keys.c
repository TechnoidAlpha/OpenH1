/*
HOST_KEYS.C

The system's own state of the keys and mouse buttons, beside SDL's, for
the keys and buttons the game holds (host_sdl_input_state, host_sdl.c;
sdl_platform.c: input_held_take): one state, chosen as the game starts and
read as the guest takes its input. SDL's state is built from its events, so
an event lost before SDL (macOS's release of a key that never came) leaves
it held; the system's is what the keyboard holds now, as the original game
polled it. The guest holds what it says, and compares SDL's with it only to
find where an event was lost (the input trace's cause ring):

	- macOS: CoreGraphics's state of a key by its virtual key code
	  (CGEventSourceKeyState) and of a mouse button (ButtonState): with
	  Input Monitoring granted (CGPreflightListenEventAccess, as the game
	  starts), the HID system's (kCGEventSourceStateHIDSystemState: the
	  keyboards themselves, a read of shared memory); without it, the
	  session's (kCGEventSourceStateCombinedSessionState: the HID system's
	  and the events programs post). Neither needs Input Monitoring to be
	  read: on macOS 27.2 an app without it (CGPreflightListenEventAccess
	  false), in the background, read a key held in both, as a program
	  with it did;
	- Linux under X11 (Xwayland too: the Steam Deck's Game Mode,
	  gamescope's): the X server's own key map (XQueryKeymap: an X key code
	  is the kernel's evdev code + 8) and its pointer's buttons
	  (XQueryPointer: the left, middle and right). libX11 is loaded at run
	  time, as SDL loads it, so that nothing links it; the display is SDL's
	  own (SDL_PROP_WINDOW_X11_DISPLAY_POINTER), read on the window's
	  thread, which is SDL's. Under native Wayland there is none: SDL's
	  state is the one read, which the protocol keeps exact (SDL 3.4's
	  keyboard_handle_leave lets every key go, SDL_ResetKeyboard; its
	  keyboard_handle_enter takes the modifiers held, and the guest ignores
	  the other keys down as the focus comes until they are let go of);
	- Windows: host_keys_win.c;
	- Android and iOS: none, SDL's state (Android's input dispatcher sends
	  the keys held their release as the focus goes).

Each system's key codes are SDL's scancodes by SDL's own tables
(src/events/scancodes_darwin.h, scancodes_linux.h; SDL 3.4.16, zlib
licence: Copyright (C) 1997-2026 Sam Lantinga), as its events name them,
with what SDL changes (macOS's ISO keyboards: the codes 10 and 50
exchanged, as Cocoa_HandleKeyEvent does).
*/

#include "host.h"
#include "host_input.h"

#include <SDL3/SDL.h>
#include <stdint.h>
#include <string.h>
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && !TARGET_OS_IPHONE
#define HOST_KEYS_MACOS 1
#elif defined(__linux__) && !defined(__ANDROID__)
#define HOST_KEYS_X11 1
#include <dlfcn.h>
#endif

#if defined(HOST_KEYS_MACOS) || defined(HOST_KEYS_X11)
/* a system's key code and SDL's scancode for it */
struct host_key_code
{
	uint16_t code;
	uint16_t scancode;
};
#endif

#ifdef HOST_KEYS_MACOS
/* CoreGraphics's (CGEventSource.h, whose headers host.h's names collide
with) and HIToolbox's (the keyboard's kind: SDL's test of an ISO
keyboard) */
typedef uint16_t CGKeyCode;
typedef uint32_t CGMouseButton;
typedef int32_t CGEventSourceStateID;
#define kCGEventSourceStateCombinedSessionState 0
#define kCGEventSourceStateHIDSystemState 1
extern bool CGEventSourceKeyState(CGEventSourceStateID state, CGKeyCode key);
extern bool CGEventSourceButtonState(CGEventSourceStateID state, CGMouseButton button);
extern bool CGPreflightListenEventAccess(void);
extern uint32_t KBGetLayoutType(int16_t keyboard_type);
extern uint8_t LMGetKbdType(void);
#define kKeyboardISO 0x49534f20u

/* scancodes_darwin.h: the virtual key codes */
static const struct host_key_code key_codes[] =
{
	{ 0, SDL_SCANCODE_A }, { 1, SDL_SCANCODE_S }, { 2, SDL_SCANCODE_D }, { 3, SDL_SCANCODE_F }, { 4, SDL_SCANCODE_H },
	{ 5, SDL_SCANCODE_G }, { 6, SDL_SCANCODE_Z }, { 7, SDL_SCANCODE_X }, { 8, SDL_SCANCODE_C }, { 9, SDL_SCANCODE_V },
	{ 10, SDL_SCANCODE_NONUSBACKSLASH }, { 11, SDL_SCANCODE_B }, { 12, SDL_SCANCODE_Q }, { 13, SDL_SCANCODE_W },
	{ 14, SDL_SCANCODE_E }, { 15, SDL_SCANCODE_R }, { 16, SDL_SCANCODE_Y }, { 17, SDL_SCANCODE_T },
	{ 18, SDL_SCANCODE_1 }, { 19, SDL_SCANCODE_2 }, { 20, SDL_SCANCODE_3 }, { 21, SDL_SCANCODE_4 },
	{ 22, SDL_SCANCODE_6 }, { 23, SDL_SCANCODE_5 }, { 24, SDL_SCANCODE_EQUALS }, { 25, SDL_SCANCODE_9 },
	{ 26, SDL_SCANCODE_7 }, { 27, SDL_SCANCODE_MINUS }, { 28, SDL_SCANCODE_8 }, { 29, SDL_SCANCODE_0 },
	{ 30, SDL_SCANCODE_RIGHTBRACKET }, { 31, SDL_SCANCODE_O }, { 32, SDL_SCANCODE_U },
	{ 33, SDL_SCANCODE_LEFTBRACKET }, { 34, SDL_SCANCODE_I }, { 35, SDL_SCANCODE_P }, { 36, SDL_SCANCODE_RETURN },
	{ 37, SDL_SCANCODE_L }, { 38, SDL_SCANCODE_J }, { 39, SDL_SCANCODE_APOSTROPHE }, { 40, SDL_SCANCODE_K },
	{ 41, SDL_SCANCODE_SEMICOLON }, { 42, SDL_SCANCODE_BACKSLASH }, { 43, SDL_SCANCODE_COMMA },
	{ 44, SDL_SCANCODE_SLASH }, { 45, SDL_SCANCODE_N }, { 46, SDL_SCANCODE_M }, { 47, SDL_SCANCODE_PERIOD },
	{ 48, SDL_SCANCODE_TAB }, { 49, SDL_SCANCODE_SPACE }, { 50, SDL_SCANCODE_GRAVE }, { 51, SDL_SCANCODE_BACKSPACE },
	{ 52, SDL_SCANCODE_KP_ENTER }, { 53, SDL_SCANCODE_ESCAPE }, { 54, SDL_SCANCODE_RGUI }, { 55, SDL_SCANCODE_LGUI },
	{ 56, SDL_SCANCODE_LSHIFT }, { 57, SDL_SCANCODE_CAPSLOCK }, { 58, SDL_SCANCODE_LALT }, { 59, SDL_SCANCODE_LCTRL },
	{ 60, SDL_SCANCODE_RSHIFT }, { 61, SDL_SCANCODE_RALT }, { 62, SDL_SCANCODE_RCTRL }, { 63, SDL_SCANCODE_RGUI },
	{ 64, SDL_SCANCODE_F17 }, { 65, SDL_SCANCODE_KP_PERIOD }, { 67, SDL_SCANCODE_KP_MULTIPLY },
	{ 69, SDL_SCANCODE_KP_PLUS }, { 71, SDL_SCANCODE_NUMLOCKCLEAR }, { 72, SDL_SCANCODE_VOLUMEUP },
	{ 73, SDL_SCANCODE_VOLUMEDOWN }, { 74, SDL_SCANCODE_MUTE }, { 75, SDL_SCANCODE_KP_DIVIDE },
	{ 76, SDL_SCANCODE_KP_ENTER }, { 78, SDL_SCANCODE_KP_MINUS }, { 79, SDL_SCANCODE_F18 }, { 80, SDL_SCANCODE_F19 },
	{ 81, SDL_SCANCODE_KP_EQUALS }, { 82, SDL_SCANCODE_KP_0 }, { 83, SDL_SCANCODE_KP_1 }, { 84, SDL_SCANCODE_KP_2 },
	{ 85, SDL_SCANCODE_KP_3 }, { 86, SDL_SCANCODE_KP_4 }, { 87, SDL_SCANCODE_KP_5 }, { 88, SDL_SCANCODE_KP_6 },
	{ 89, SDL_SCANCODE_KP_7 }, { 91, SDL_SCANCODE_KP_8 }, { 92, SDL_SCANCODE_KP_9 },
	{ 93, SDL_SCANCODE_INTERNATIONAL3 }, { 94, SDL_SCANCODE_INTERNATIONAL1 }, { 95, SDL_SCANCODE_KP_COMMA },
	{ 96, SDL_SCANCODE_F5 }, { 97, SDL_SCANCODE_F6 }, { 98, SDL_SCANCODE_F7 }, { 99, SDL_SCANCODE_F3 },
	{ 100, SDL_SCANCODE_F8 }, { 101, SDL_SCANCODE_F9 }, { 102, SDL_SCANCODE_LANG2 }, { 103, SDL_SCANCODE_F11 },
	{ 104, SDL_SCANCODE_LANG1 }, { 105, SDL_SCANCODE_PRINTSCREEN }, { 106, SDL_SCANCODE_F16 },
	{ 107, SDL_SCANCODE_SCROLLLOCK }, { 109, SDL_SCANCODE_F10 }, { 110, SDL_SCANCODE_APPLICATION },
	{ 111, SDL_SCANCODE_F12 }, { 113, SDL_SCANCODE_PAUSE }, { 114, SDL_SCANCODE_INSERT }, { 115, SDL_SCANCODE_HOME },
	{ 116, SDL_SCANCODE_PAGEUP }, { 117, SDL_SCANCODE_DELETE }, { 118, SDL_SCANCODE_F4 }, { 119, SDL_SCANCODE_END },
	{ 120, SDL_SCANCODE_F2 }, { 121, SDL_SCANCODE_PAGEDOWN }, { 122, SDL_SCANCODE_F1 }, { 123, SDL_SCANCODE_LEFT },
	{ 124, SDL_SCANCODE_RIGHT }, { 125, SDL_SCANCODE_DOWN }, { 126, SDL_SCANCODE_UP }, { 127, SDL_SCANCODE_POWER },
};

/* a key's scancode as SDL's events name it: on an ISO keyboard the codes
10 and 50 exchanged (SDL's Cocoa_HandleKeyEvent) */
static int key_scancode(const struct host_key_code *key, int iso)
{
	if (iso && key->code == 10)
		return SDL_SCANCODE_GRAVE;
	if (iso && key->code == 50)
		return SDL_SCANCODE_NONUSBACKSLASH;
	return key->scancode;
}

unsigned int host_keys_read(uint8_t *keys, int count, uint8_t *buttons, int button_count)
{
	/* the state read (chosen at the first reading, as the game starts) and
	its layer's bit */
	static CGEventSourceStateID state = -1;
	static unsigned int layer;
	/* SDL's buttons as CoreGraphics numbers them: the left, middle, right,
	back and forward (SDL_BUTTON_X1, X2) */
	static const CGMouseButton button_numbers[] = { 0, 2, 1, 3, 4 };
	int iso = KBGetLayoutType((int16_t)LMGetKbdType()) == kKeyboardISO;
	size_t index;
	int button;

	if (state < 0)
	{
		int granted = CGPreflightListenEventAccess();

		state = granted ? kCGEventSourceStateHIDSystemState : kCGEventSourceStateCombinedSessionState;
		layer = granted ? HOST_INPUT_HID : HOST_INPUT_SESSION;
		host_logf(HOST_LOG_INFO, "input: Input Monitoring %s: the keys held are the %s state",
			granted ? "granted" : "not granted", granted ? "HID system's" : "session's");
	}
	for (index = 0; index < sizeof(key_codes) / sizeof(key_codes[0]); index++)
	{
		int scancode = key_scancode(&key_codes[index], iso);

		if (scancode < count && CGEventSourceKeyState(state, key_codes[index].code))
			keys[scancode] |= (uint8_t)layer;
	}
	for (button = 1; button <= 5 && button < button_count; button++)
	{
		if (CGEventSourceButtonState(state, button_numbers[button - 1]))
			buttons[button] |= (uint8_t)layer;
	}
	/* (the left to X2) */
	return layer | layer << 8 | 0x1fu << 16;
}
#elif defined(HOST_KEYS_X11)
/* libX11's, as SDL loads it (Xlib.h's; nothing here links it) */
typedef struct _XDisplay Display;
typedef unsigned long Window;
#define X_BUTTON1_MASK (1u << 8)
#define X_BUTTON2_MASK (1u << 9)
#define X_BUTTON3_MASK (1u << 10)

static struct
{
	int tried;
	int (*query_keymap)(Display *display, char keys[32]);
	int (*query_pointer)(Display *display, Window window, Window *root, Window *child, int *root_x, int *root_y,
		int *x, int *y, unsigned int *mask);
} x11;

/* scancodes_linux.h: the kernel's evdev codes (an X key code is one + 8) */
static const struct host_key_code key_codes[] =
{
	{ 1, SDL_SCANCODE_ESCAPE }, { 2, SDL_SCANCODE_1 }, { 3, SDL_SCANCODE_2 }, { 4, SDL_SCANCODE_3 },
	{ 5, SDL_SCANCODE_4 }, { 6, SDL_SCANCODE_5 }, { 7, SDL_SCANCODE_6 }, { 8, SDL_SCANCODE_7 }, { 9, SDL_SCANCODE_8 },
	{ 10, SDL_SCANCODE_9 }, { 11, SDL_SCANCODE_0 }, { 12, SDL_SCANCODE_MINUS }, { 13, SDL_SCANCODE_EQUALS },
	{ 14, SDL_SCANCODE_BACKSPACE }, { 15, SDL_SCANCODE_TAB }, { 16, SDL_SCANCODE_Q }, { 17, SDL_SCANCODE_W },
	{ 18, SDL_SCANCODE_E }, { 19, SDL_SCANCODE_R }, { 20, SDL_SCANCODE_T }, { 21, SDL_SCANCODE_Y },
	{ 22, SDL_SCANCODE_U }, { 23, SDL_SCANCODE_I }, { 24, SDL_SCANCODE_O }, { 25, SDL_SCANCODE_P },
	{ 26, SDL_SCANCODE_LEFTBRACKET }, { 27, SDL_SCANCODE_RIGHTBRACKET }, { 28, SDL_SCANCODE_RETURN },
	{ 29, SDL_SCANCODE_LCTRL }, { 30, SDL_SCANCODE_A }, { 31, SDL_SCANCODE_S }, { 32, SDL_SCANCODE_D },
	{ 33, SDL_SCANCODE_F }, { 34, SDL_SCANCODE_G }, { 35, SDL_SCANCODE_H }, { 36, SDL_SCANCODE_J },
	{ 37, SDL_SCANCODE_K }, { 38, SDL_SCANCODE_L }, { 39, SDL_SCANCODE_SEMICOLON }, { 40, SDL_SCANCODE_APOSTROPHE },
	{ 41, SDL_SCANCODE_GRAVE }, { 42, SDL_SCANCODE_LSHIFT }, { 43, SDL_SCANCODE_BACKSLASH }, { 44, SDL_SCANCODE_Z },
	{ 45, SDL_SCANCODE_X }, { 46, SDL_SCANCODE_C }, { 47, SDL_SCANCODE_V }, { 48, SDL_SCANCODE_B },
	{ 49, SDL_SCANCODE_N }, { 50, SDL_SCANCODE_M }, { 51, SDL_SCANCODE_COMMA }, { 52, SDL_SCANCODE_PERIOD },
	{ 53, SDL_SCANCODE_SLASH }, { 54, SDL_SCANCODE_RSHIFT }, { 55, SDL_SCANCODE_KP_MULTIPLY },
	{ 56, SDL_SCANCODE_LALT }, { 57, SDL_SCANCODE_SPACE }, { 58, SDL_SCANCODE_CAPSLOCK }, { 59, SDL_SCANCODE_F1 },
	{ 60, SDL_SCANCODE_F2 }, { 61, SDL_SCANCODE_F3 }, { 62, SDL_SCANCODE_F4 }, { 63, SDL_SCANCODE_F5 },
	{ 64, SDL_SCANCODE_F6 }, { 65, SDL_SCANCODE_F7 }, { 66, SDL_SCANCODE_F8 }, { 67, SDL_SCANCODE_F9 },
	{ 68, SDL_SCANCODE_F10 }, { 69, SDL_SCANCODE_NUMLOCKCLEAR }, { 70, SDL_SCANCODE_SCROLLLOCK },
	{ 71, SDL_SCANCODE_KP_7 }, { 72, SDL_SCANCODE_KP_8 }, { 73, SDL_SCANCODE_KP_9 }, { 74, SDL_SCANCODE_KP_MINUS },
	{ 75, SDL_SCANCODE_KP_4 }, { 76, SDL_SCANCODE_KP_5 }, { 77, SDL_SCANCODE_KP_6 }, { 78, SDL_SCANCODE_KP_PLUS },
	{ 79, SDL_SCANCODE_KP_1 }, { 80, SDL_SCANCODE_KP_2 }, { 81, SDL_SCANCODE_KP_3 }, { 82, SDL_SCANCODE_KP_0 },
	{ 83, SDL_SCANCODE_KP_PERIOD }, { 85, SDL_SCANCODE_LANG5 }, { 86, SDL_SCANCODE_NONUSBACKSLASH },
	{ 87, SDL_SCANCODE_F11 }, { 88, SDL_SCANCODE_F12 }, { 89, SDL_SCANCODE_INTERNATIONAL1 },
	{ 90, SDL_SCANCODE_LANG3 }, { 91, SDL_SCANCODE_LANG4 }, { 92, SDL_SCANCODE_INTERNATIONAL4 },
	{ 93, SDL_SCANCODE_INTERNATIONAL2 }, { 94, SDL_SCANCODE_INTERNATIONAL5 }, { 95, SDL_SCANCODE_INTERNATIONAL5 },
	{ 96, SDL_SCANCODE_KP_ENTER }, { 97, SDL_SCANCODE_RCTRL }, { 98, SDL_SCANCODE_KP_DIVIDE },
	{ 99, SDL_SCANCODE_SYSREQ }, { 100, SDL_SCANCODE_RALT }, { 102, SDL_SCANCODE_HOME }, { 103, SDL_SCANCODE_UP },
	{ 104, SDL_SCANCODE_PAGEUP }, { 105, SDL_SCANCODE_LEFT }, { 106, SDL_SCANCODE_RIGHT }, { 107, SDL_SCANCODE_END },
	{ 108, SDL_SCANCODE_DOWN }, { 109, SDL_SCANCODE_PAGEDOWN }, { 110, SDL_SCANCODE_INSERT },
	{ 111, SDL_SCANCODE_DELETE }, { 113, SDL_SCANCODE_MUTE }, { 114, SDL_SCANCODE_VOLUMEDOWN },
	{ 115, SDL_SCANCODE_VOLUMEUP }, { 116, SDL_SCANCODE_POWER }, { 117, SDL_SCANCODE_KP_EQUALS },
	{ 118, SDL_SCANCODE_KP_PLUSMINUS }, { 119, SDL_SCANCODE_PAUSE }, { 121, SDL_SCANCODE_KP_COMMA },
	{ 122, SDL_SCANCODE_LANG1 }, { 123, SDL_SCANCODE_LANG2 }, { 124, SDL_SCANCODE_INTERNATIONAL3 },
	{ 125, SDL_SCANCODE_LGUI }, { 126, SDL_SCANCODE_RGUI }, { 127, SDL_SCANCODE_APPLICATION },
	{ 128, SDL_SCANCODE_STOP }, { 129, SDL_SCANCODE_AGAIN }, { 130, SDL_SCANCODE_AC_PROPERTIES },
	{ 131, SDL_SCANCODE_UNDO }, { 133, SDL_SCANCODE_COPY }, { 134, SDL_SCANCODE_AC_OPEN }, { 135, SDL_SCANCODE_PASTE },
	{ 136, SDL_SCANCODE_FIND }, { 137, SDL_SCANCODE_CUT }, { 138, SDL_SCANCODE_HELP }, { 139, SDL_SCANCODE_MENU },
	{ 142, SDL_SCANCODE_SLEEP }, { 143, SDL_SCANCODE_WAKE }, { 156, SDL_SCANCODE_AC_BOOKMARKS },
	{ 158, SDL_SCANCODE_AC_BACK }, { 159, SDL_SCANCODE_AC_FORWARD }, { 161, SDL_SCANCODE_MEDIA_EJECT },
	{ 162, SDL_SCANCODE_MEDIA_EJECT }, { 163, SDL_SCANCODE_MEDIA_NEXT_TRACK }, { 164, SDL_SCANCODE_MEDIA_PLAY_PAUSE },
	{ 165, SDL_SCANCODE_MEDIA_PREVIOUS_TRACK }, { 166, SDL_SCANCODE_MEDIA_STOP }, { 167, SDL_SCANCODE_MEDIA_RECORD },
	{ 168, SDL_SCANCODE_MEDIA_REWIND }, { 172, SDL_SCANCODE_AC_HOME }, { 173, SDL_SCANCODE_AC_REFRESH },
	{ 174, SDL_SCANCODE_AC_EXIT }, { 179, SDL_SCANCODE_KP_LEFTPAREN }, { 180, SDL_SCANCODE_KP_RIGHTPAREN },
	{ 181, SDL_SCANCODE_AC_NEW }, { 182, SDL_SCANCODE_AGAIN }, { 183, SDL_SCANCODE_F13 }, { 184, SDL_SCANCODE_F14 },
	{ 185, SDL_SCANCODE_F15 }, { 186, SDL_SCANCODE_F16 }, { 187, SDL_SCANCODE_F17 }, { 188, SDL_SCANCODE_F18 },
	{ 189, SDL_SCANCODE_F19 }, { 190, SDL_SCANCODE_F20 }, { 191, SDL_SCANCODE_F21 }, { 192, SDL_SCANCODE_F22 },
	{ 193, SDL_SCANCODE_F23 }, { 194, SDL_SCANCODE_F24 }, { 200, SDL_SCANCODE_MEDIA_PLAY },
	{ 201, SDL_SCANCODE_MEDIA_PAUSE }, { 206, SDL_SCANCODE_AC_CLOSE }, { 207, SDL_SCANCODE_MEDIA_PLAY },
	{ 208, SDL_SCANCODE_MEDIA_FAST_FORWARD }, { 210, SDL_SCANCODE_PRINTSCREEN }, { 217, SDL_SCANCODE_AC_SEARCH },
	{ 222, SDL_SCANCODE_ALTERASE }, { 223, SDL_SCANCODE_CANCEL }, { 226, SDL_SCANCODE_MEDIA_SELECT },
	{ 234, SDL_SCANCODE_AC_SAVE },
};

/* libX11's functions, loaded once; 0 where they are not */
static int x11_load(void)
{
	void *library;

	if (x11.tried)
		return x11.query_keymap != NULL;
	x11.tried = 1;
	library = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
	if (!library)
		return 0;
	*(void **)&x11.query_pointer = dlsym(library, "XQueryPointer");
	*(void **)&x11.query_keymap = dlsym(library, "XQueryKeymap");
	if (!x11.query_keymap || !x11.query_pointer)
	{
		x11.query_keymap = NULL;
		dlclose(library);
		return 0;
	}
	return 1;
}

unsigned int host_keys_read(uint8_t *keys, int count, uint8_t *buttons, int button_count)
{
	static int logged;
	/* SDL's window's X display and window, as last found (the guest holds
	nothing without the focus, whatever the X server holds) */
	static Display *display;
	static Window xwindow;
	SDL_Window *window = SDL_GetKeyboardFocus();
	Window root, child;
	char keymap[32];
	unsigned int mask = 0;
	int root_x, root_y, x, y;
	size_t index;

	if (window || !display)
	{
		SDL_Window **windows = NULL;
		SDL_PropertiesID properties;

		if (!window)
		{
			int window_count = 0;

			windows = SDL_GetWindows(&window_count);
			window = windows && window_count > 0 ? windows[0] : NULL;
		}
		if (window)
		{
			properties = SDL_GetWindowProperties(window);
			display = (Display *)SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
			xwindow = (Window)SDL_GetNumberProperty(properties, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
		}
		SDL_free(windows);
	}
	/* (native Wayland, or no window yet: SDL's state) */
	if (!display || !xwindow)
		return 0;
	if (!x11_load())
	{
		if (!logged)
			host_logf(HOST_LOG_WARN, "input: libX11 not loaded: the keys held are SDL's");
		logged = 1;
		return 0;
	}
	memset(keymap, 0, sizeof(keymap));
	x11.query_keymap(display, keymap);
	for (index = 0; index < sizeof(key_codes) / sizeof(key_codes[0]); index++)
	{
		int code = key_codes[index].code + 8;

		if (key_codes[index].scancode < count && (keymap[code >> 3] & (1 << (code & 7))))
			keys[key_codes[index].scancode] |= HOST_INPUT_X11;
	}
	if (x11.query_pointer(display, xwindow, &root, &child, &root_x, &root_y, &x, &y, &mask))
	{
		if ((mask & X_BUTTON1_MASK) && SDL_BUTTON_LEFT < button_count)
			buttons[SDL_BUTTON_LEFT] |= HOST_INPUT_X11;
		if ((mask & X_BUTTON2_MASK) && SDL_BUTTON_MIDDLE < button_count)
			buttons[SDL_BUTTON_MIDDLE] |= HOST_INPUT_X11;
		if ((mask & X_BUTTON3_MASK) && SDL_BUTTON_RIGHT < button_count)
			buttons[SDL_BUTTON_RIGHT] |= HOST_INPUT_X11;
	}
	/* (the left, middle and right: X's pointer has no state of its others) */
	return HOST_INPUT_X11 | HOST_INPUT_X11 << 8 | 0x7u << 16;
}
#else
unsigned int host_keys_read(uint8_t *keys, int count, uint8_t *buttons, int button_count)
{
	(void)keys;
	(void)count;
	(void)buttons;
	(void)button_count;
	return 0;
}
#endif
