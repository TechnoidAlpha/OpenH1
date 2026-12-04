/* The keys and mouse buttons the game holds are what the system holds as it
takes its input (port/linux/src/sdl_platform.c: input_held_take and the
events' parts, taken whole), not what the events left held: a release lost
on its way leaves nothing held; a tap between two readings counts once; a
press counts at the reading after its event; nothing is held without the
focus, and a key down as the focus comes is ignored until let go of; a
layer that cannot be read (macOS's without Input Monitoring) is found and
left; the mouse's button that closes a menu fires nothing; a scripted run's
Return stays held. The input trace (input_trace.c, whole) records where the
events and the layer read disagree. */
#include "harness.h"

#include <pthread.h>
#include <stdbool.h>

typedef int BOOL;
typedef unsigned char BYTE;
typedef char CHAR;
typedef unsigned long long Uint64;
typedef int SDL_Scancode;
#define HALO_GUEST 1
#define SDL_SCANCODE_COUNT 512
#define SDL_SCANCODE_D 7
#define SDL_SCANCODE_W 26
#define SDL_SCANCODE_RETURN 40
#define SDL_SCANCODE_LCTRL 224
#define SDL_SCANCODE_LSHIFT 225
#define SDL_BUTTON_LEFT 1
#define SDL_BUTTON_MASK(button) (1u << ((button) - 1))
#define PLATFORM_MOUSE_BUTTON_COUNT 8
#define INPUT_MOUSE SDL_SCANCODE_COUNT

static unsigned long long now_ns = 5000000000ull;
unsigned long long input_trace_now_ns(void) { return now_ns; }
static Uint64 SDL_GetTicks(void) { return now_ns / 1000000ull; }
void halo_input_name(int input, char *name, size_t size)
{
	snprintf(name, size, "%s", input == SDL_SCANCODE_W ? "W" : input == SDL_SCANCODE_D ? "D" :
		input == SDL_SCANCODE_RETURN ? "Return" : input == SDL_SCANCODE_LSHIFT ? "Left Shift" :
		input == INPUT_MOUSE + 1 ? "Mouse Left" : "");
}
const char *halo_keyboard_action_setting(int action) { return action == 0 ? "move_forward" : "other"; }
static char logged[1 << 20];
void platform_log(const char *format, ...)
{
	va_list arguments;
	size_t used = strlen(logged);

	va_start(arguments, format);
	vsnprintf(logged + used, sizeof(logged) - used, format, arguments);
	va_end(arguments);
	strcat(logged, "\n");
}

#include "input_trace.h"
#include "input_trace.inc"

/* sdl_platform.c's world, as the take reads it */
static struct
{
	unsigned char keys[SDL_SCANCODE_COUNT];
	unsigned char mouse_buttons[PLATFORM_MOUSE_BUTTON_COUNT];
	BOOL focused;
	BOOL ui_pointer;
} input_state;
static unsigned char keys_pressed[SDL_SCANCODE_COUNT];
static unsigned char mouse_buttons_pressed[PLATFORM_MOUSE_BUTTON_COUNT];
static unsigned mouse_buttons_down;
static BOOL scoreboard_pointer_active;
static BOOL test_menu_run(void) { return FALSE; }
/* (test_menu_keys: debug.test_input "menu:...") */
static int test_enter_held;
static int scripted_enter;
static int platform_test_menu_keys(char *typed, int size, int *enter)
{
	(void)size;
	typed[0] = 0;
	*enter = scripted_enter;
	return 0;
}
static void queue_test_keystroke(BYTE virtual_key, CHAR ascii) { (void)virtual_key; (void)ascii; }

/* the host: what SDL's state and the system's (one layer, sources) hold */
static unsigned char sdl_keys[SDL_SCANCODE_COUNT], system_keys[SDL_SCANCODE_COUNT];
static unsigned char sdl_buttons[PLATFORM_MOUSE_BUTTON_COUNT], system_buttons[PLATFORM_MOUSE_BUTTON_COUNT];
static int system_source = INPUT_SOURCE_X11;
unsigned int host_sdl_input_state(unsigned char *keys, int count, unsigned char *buttons, int button_count)
{
	int index;

	for (index = 0; index < count; index++)
		keys[index] = (sdl_keys[index] ? INPUT_SOURCE_SDL : 0) | (system_source && system_keys[index] ? system_source : 0);
	for (index = 0; index < button_count; index++)
		buttons[index] = (sdl_buttons[index] ? INPUT_SOURCE_SDL : 0) |
			(system_source && system_buttons[index] ? system_source : 0);
	return INPUT_SOURCE_SDL | INPUT_SOURCE_SDL << 8 | (unsigned)system_source | (unsigned)system_source << 8 |
		(system_source ? 0x1fu << 16 : 0);
}

#include "under_test.inc"

/* the end of a pump of the window's events (platform_pump_events) */
static void pump(void)
{
	now_ns += 16000000ull;
	input_held_read();
	test_menu_keys();
}

/* a reading (platform_input_read): a key held, or pressed since the last */
static int read_key(int scancode)
{
	int held = input_state.keys[scancode] | keys_pressed[scancode];

	keys_pressed[scancode] = 0;
	return held;
}

static int read_button(int button)
{
	int held = input_state.mouse_buttons[button] | mouse_buttons_pressed[button];

	mouse_buttons_pressed[button] = 0;
	return held;
}

/* a key pressed, as the keyboard, SDL and the system have it */
static void key_down(int scancode)
{
	sdl_keys[scancode] = system_keys[scancode] = 1;
	input_held_key_event(scancode, 1, 0);
}

/* the focus, as the window's events bring it */
static void focus(void)
{
	input_state.focused = TRUE;
	input_held_focus_gained();
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	char *text;
	int index;

	focus();
	pump();
	CASE("lost_release")
	{
		/* D pressed: the X server's state is read once it holds a press */
		key_down(SDL_SCANCODE_D);
		pump();
		CHECK(read_key(SDL_SCANCODE_D), "D not held at the reading after its press");
		CHECK(strstr(logged, "input: the keys held are read from the X server's state"), "log: %s", logged);
		/* let go of; its release never reaches SDL (whose state holds it
		too, as macOS's did) */
		system_keys[SDL_SCANCODE_D] = 0;
		pump();
		CHECK(!read_key(SDL_SCANCODE_D), "D held after it was let go of");
		pump();
		CHECK(!read_key(SDL_SCANCODE_D), "D held after it was let go of");
		/* (logged once it has been so a while: a shorter while is a release
		on its way) */
		CHECK(!strstr(logged, "its release never came"), "logged at once: %s", logged);
		for (index = 0; index < 40; index++)
			pump();
		CHECK(!read_key(SDL_SCANCODE_D), "D held after it was let go of");
		CHECK(strstr(logged, "input: D held by its events, but the X server's state has it up: its release never came"),
			"log: %s", logged);
		text = input_trace_text(30, NULL);
		CHECK(text && strstr(text, "D: its events hold it, the X server's state has it up (its release never came)"),
			"trace: %s", text ? text : "");
		free(text);
		/* pressed again: held, and a release that comes lets it go */
		input_held_key_event(SDL_SCANCODE_D, 1, 1);
		system_keys[SDL_SCANCODE_D] = 1;
		pump();
		CHECK(read_key(SDL_SCANCODE_D), "D not held when pressed again");
		sdl_keys[SDL_SCANCODE_D] = system_keys[SDL_SCANCODE_D] = 0;
		input_held_key_event(SDL_SCANCODE_D, 0, 0);
		pump();
		CHECK(!read_key(SDL_SCANCODE_D), "D held after its release");
	}
	else CASE("lost_release_sdl")
	{
		/* no system layer (native Wayland): SDL's state, whose release the
		events lost on the way (its queue full) */
		system_source = 0;
		key_down(SDL_SCANCODE_W);
		pump();
		CHECK(read_key(SDL_SCANCODE_W), "W not held");
		sdl_keys[SDL_SCANCODE_W] = 0;
		pump();
		CHECK(!read_key(SDL_SCANCODE_W), "W held though SDL has it up");
	}
	else CASE("tap")
	{
		/* pressed and let go of between two readings: counts once */
		key_down(SDL_SCANCODE_W);
		pump();
		sdl_keys[SDL_SCANCODE_W] = system_keys[SDL_SCANCODE_W] = 0;
		input_held_key_event(SDL_SCANCODE_W, 0, 0);
		pump();
		input_held_key_event(SDL_SCANCODE_W, 1, 0);
		input_held_key_event(SDL_SCANCODE_W, 0, 0);
		pump();
		CHECK(read_key(SDL_SCANCODE_W), "a tap inside one reading not counted");
		CHECK(!read_key(SDL_SCANCODE_W), "a tap counted twice");
		pump();
		CHECK(!read_key(SDL_SCANCODE_W), "a tap held");
	}
	else CASE("focus_regained")
	{
		/* W held in another window as the focus comes back */
		input_state.focused = FALSE;
		input_state.keys[SDL_SCANCODE_W] = 0;
		input_held_forget();
		system_keys[SDL_SCANCODE_W] = sdl_keys[SDL_SCANCODE_W] = 1;
		pump();
		CHECK(!read_key(SDL_SCANCODE_W), "W held without the focus");
		focus();
		/* (and SDL's own press of a modifier held as the focus comes: X11) */
		sdl_keys[SDL_SCANCODE_LSHIFT] = system_keys[SDL_SCANCODE_LSHIFT] = 1;
		input_held_key_event(SDL_SCANCODE_LSHIFT, 1, 0);
		pump();
		CHECK(!read_key(SDL_SCANCODE_W), "W pressed elsewhere held as the focus came");
		CHECK(!read_key(SDL_SCANCODE_LSHIFT), "Shift held elsewhere counted as the focus came");
		pump();
		CHECK(!read_key(SDL_SCANCODE_W), "W pressed elsewhere held");
		text = input_trace_text(30, NULL);
		CHECK(text && strstr(text, "W ignored until let go of: down as the focus came"), "trace: %s", text ? text : "");
		free(text);
		/* let go of, then pressed: held */
		sdl_keys[SDL_SCANCODE_W] = system_keys[SDL_SCANCODE_W] = 0;
		input_held_key_event(SDL_SCANCODE_W, 0, 0);
		pump();
		CHECK(!read_key(SDL_SCANCODE_W), "W held once let go of");
		key_down(SDL_SCANCODE_W);
		pump();
		CHECK(read_key(SDL_SCANCODE_W), "W not held when pressed after the focus came");
	}
	else CASE("pressed_after_focus")
	{
		/* the focus comes, then W is pressed before the next take */
		input_state.focused = FALSE;
		input_held_forget();
		pump();
		focus();
		key_down(SDL_SCANCODE_W);
		pump();
		CHECK(read_key(SDL_SCANCODE_W), "W pressed after the focus came ignored");
	}
	else CASE("unfocused")
	{
		key_down(SDL_SCANCODE_W);
		pump();
		CHECK(read_key(SDL_SCANCODE_W), "W not held");
		input_state.focused = FALSE;
		input_held_forget();
		pump();
		CHECK(!read_key(SDL_SCANCODE_W), "W held without the focus");
	}
	else CASE("unreadable")
	{
		/* macOS's HID state without Input Monitoring: every key up */
		int press;

		system_source = INPUT_SOURCE_HID;
		for (press = 0; press < 5; press++)
		{
			sdl_keys[SDL_SCANCODE_W] = 1;
			input_held_key_event(SDL_SCANCODE_W, 1, 0);
			pump();
			CHECK(read_key(SDL_SCANCODE_W), "W (press %d) not held: the layer that cannot be read was", press);
			pump();
			CHECK(read_key(SDL_SCANCODE_W), "W (press %d) not held at the next reading", press);
			sdl_keys[SDL_SCANCODE_W] = 0;
			input_held_key_event(SDL_SCANCODE_W, 0, 0);
			pump();
			CHECK(!read_key(SDL_SCANCODE_W), "W held after its release");
		}
		CHECK(strstr(logged, "input: the HID system's state of the keys did not hold 4 presses SDL held: not read"),
			"log: %s", logged);
		CHECK(!strstr(logged, "read from the HID system's"), "log: %s", logged);
	}
	else CASE("menu_click")
	{
		/* the click that closes a menu, held as the game takes the mouse */
		input_state.ui_pointer = TRUE;
		sdl_buttons[SDL_BUTTON_LEFT] = system_buttons[SDL_BUTTON_LEFT] = 1;
		input_held_button_event(SDL_BUTTON_LEFT, 1);
		pump();
		CHECK(!read_button(SDL_BUTTON_LEFT), "the menus' click fired");
		input_state.ui_pointer = FALSE;
		pump();
		CHECK(!read_button(SDL_BUTTON_LEFT), "the click that closed the menu fired");
		sdl_buttons[SDL_BUTTON_LEFT] = system_buttons[SDL_BUTTON_LEFT] = 0;
		input_held_button_event(SDL_BUTTON_LEFT, 0);
		input_held_button_game_event(SDL_BUTTON_LEFT, 0);
		pump();
		sdl_buttons[SDL_BUTTON_LEFT] = system_buttons[SDL_BUTTON_LEFT] = 1;
		input_held_button_event(SDL_BUTTON_LEFT, 1);
		input_held_button_game_event(SDL_BUTTON_LEFT, 1);
		pump();
		CHECK(read_button(SDL_BUTTON_LEFT), "a click in the game not held");
		/* and its release lost: let go of as the system has it up */
		system_buttons[SDL_BUTTON_LEFT] = 0;
		pump();
		CHECK(!read_button(SDL_BUTTON_LEFT), "a button held after it was let go of");
	}
	else CASE("scripted")
	{
		/* debug.test_input "menu:...enter": Return held, which no keyboard
		holds */
		scripted_enter = 1;
		pump();
		CHECK(read_key(SDL_SCANCODE_RETURN), "the script's Return not held");
		pump();
		CHECK(read_key(SDL_SCANCODE_RETURN), "the script's Return let go of");
		scripted_enter = 0;
		pump();
		CHECK(!read_key(SDL_SCANCODE_RETURN), "the script's Return held after it ended");
	}
	else
	{
		fprintf(stderr, "no case %s\n", case_name);
		return 2;
	}
	return 0;
}
