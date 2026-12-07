/* The keys and mouse buttons the game holds are what the system's state
holds as it takes its input (port/linux/src/sdl_platform.c: input_held_take
and the events' parts, taken whole), one state, not what SDL's events or
state left held: a release lost on its way leaves nothing held; SDL's state
decides only where the system has none; a tap between two readings counts
once; a press counts at the reading after its event; nothing is held
without the focus, and a key down as the focus comes is ignored until let
go of; the mouse's button that closes a menu fires nothing; a scripted
run's Return stays held. Where the system's state and SDL's disagree a
while, the cause ring (input_trace.c, whole: SDL's last key, button, focus
and text input events) is written into the trace once, naming the key. */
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
/* (SDL_Keymod's) */
#define SDL_KMOD_LSHIFT 0x0001

static unsigned long long now_ns = 5000000000ull;
unsigned long long input_trace_now_ns(void) { return now_ns; }
static Uint64 SDL_GetTicks(void) { return now_ns / 1000000ull; }
static Uint64 SDL_GetTicksNS(void) { return now_ns; }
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
/* SDL's text input */
static BOOL text_input;
static BOOL screen_keyboard_active(void) { return text_input; }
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

/* the host: what SDL's state and the system's (one state, system_source;
none, 0) hold */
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

/* a key's event as SDL brings it (the cause ring has it: input_trace_event) */
static void key_event(int scancode, int down, int repeat, int modifiers)
{
	input_trace_cause(now_ns, INPUT_CAUSE_KEY, scancode, down, repeat, modifiers);
	input_held_key_event(scancode, down, repeat);
}

/* a key pressed, as the keyboard, SDL and the system have it */
static void key_down(int scancode)
{
	sdl_keys[scancode] = system_keys[scancode] = 1;
	key_event(scancode, 1, 0, 0);
}

/* the focus, as the window's events bring it */
static void focus(void)
{
	input_trace_cause(now_ns, INPUT_CAUSE_FOCUS_GAINED, 0, 0, 0, 0);
	input_state.focused = TRUE;
	input_held_focus_gained();
}

static int count_of(const char *text, const char *what)
{
	int count = 0;

	for (text = strstr(text, what); text; text = strstr(text + 1, what))
		count++;
	return count;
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
		/* D pressed: the X server's state, the one read */
		key_down(SDL_SCANCODE_D);
		pump();
		CHECK(read_key(SDL_SCANCODE_D), "D not held at the reading after its press");
		CHECK(strstr(logged, "input: the keys held are read from the X server's state"), "log: %s", logged);
		/* let go of; its release never reaches SDL, whose state holds it (as
		macOS's did) */
		system_keys[SDL_SCANCODE_D] = 0;
		pump();
		CHECK(!read_key(SDL_SCANCODE_D), "D held after it was let go of");
		pump();
		CHECK(!read_key(SDL_SCANCODE_D), "D held after it was let go of");
		/* (written once it has been so a while: a shorter while is a
		release on its way) */
		CHECK(!strstr(logged, "input: D:"), "logged at once: %s", logged);
		for (index = 0; index < 40; index++)
			pump();
		CHECK(!read_key(SDL_SCANCODE_D), "D held after it was let go of");
		CHECK(count_of(logged, "input: D: SDL's state holds it, the X server's state lets go of it for 100 ms: SDL's "
			"last events are in the input trace") == 1, "log: %s", logged);
		text = input_trace_text(30, NULL);
		CHECK(text && strstr(text, "D: SDL's state holds it, the X server's has it up (its release never reached SDL), "
			"a while: the last events SDL took, oldest first"), "trace: %s", text ? text : "");
		CHECK(text && strstr(text, ": focus gained, modifiers -\n") && strstr(text, ": key D down, modifiers -\n"),
			"trace: %s", text ? text : "");
		CHECK(text && count_of(text, "a while: the last events") == 1, "the ring written more than once: %s", text);
		free(text);
		/* pressed again: held, and its release (which comes) lets it go */
		key_event(SDL_SCANCODE_D, 1, 1, 0);
		system_keys[SDL_SCANCODE_D] = 1;
		pump();
		CHECK(read_key(SDL_SCANCODE_D), "D not held when pressed again");
		sdl_keys[SDL_SCANCODE_D] = system_keys[SDL_SCANCODE_D] = 0;
		key_event(SDL_SCANCODE_D, 0, 0, 0);
		pump();
		CHECK(!read_key(SDL_SCANCODE_D), "D held after its release");
		text = input_trace_text(30, NULL);
		CHECK(text && strstr(text, "D: SDL's state and the X server's agree again (held)"), "trace: %s", text ? text : "");
		free(text);
	}
	else CASE("press_missed")
	{
		/* the system holds W, whose press never reached SDL: held, the one
		state read */
		system_keys[SDL_SCANCODE_W] = 1;
		key_event(SDL_SCANCODE_LSHIFT, 1, 0, SDL_KMOD_LSHIFT);
		pump();
		CHECK(read_key(SDL_SCANCODE_W), "W the system holds not held");
		for (index = 0; index < 10; index++)
			pump();
		CHECK(read_key(SDL_SCANCODE_W), "W the system holds not held");
		CHECK(strstr(logged, "input: W: SDL's state lets go of it, the X server's state holds it for 100 ms"),
			"log: %s", logged);
		text = input_trace_text(30, NULL);
		CHECK(text && strstr(text, "W: the X server's state holds it, SDL's has it up (its press never reached SDL)"),
			"trace: %s", text ? text : "");
		CHECK(text && strstr(text, ": key Left Shift down, modifiers lshift\n"), "trace: %s", text ? text : "");
		free(text);
	}
	else CASE("session")
	{
		/* macOS without Input Monitoring: the session's state, which SDL's
		does not outvote */
		system_source = INPUT_SOURCE_SESSION;
		sdl_keys[SDL_SCANCODE_W] = 1;
		key_event(SDL_SCANCODE_W, 1, 0, 0);
		pump();
		CHECK(read_key(SDL_SCANCODE_W), "W pressed not counted");
		pump();
		CHECK(!read_key(SDL_SCANCODE_W), "W held by SDL's state alone");
		CHECK(strstr(logged, "input: the keys held are read from the session's state"), "log: %s", logged);
		CHECK(strstr(logged, "input: the mouse's buttons held are read from the session's state"), "log: %s", logged);
	}
	else CASE("lost_release_sdl")
	{
		/* no system state (native Wayland, Android): SDL's */
		system_source = 0;
		key_down(SDL_SCANCODE_W);
		pump();
		CHECK(read_key(SDL_SCANCODE_W), "W not held");
		CHECK(strstr(logged, "input: the keys held are read from SDL's state"), "log: %s", logged);
		sdl_keys[SDL_SCANCODE_W] = 0;
		pump();
		CHECK(!read_key(SDL_SCANCODE_W), "W held though SDL has it up");
	}
	else CASE("dropped_release")
	{
		/* debug.drop_key_releases: SDL's state taken to hold D, the system's
		has it up */
		key_down(SDL_SCANCODE_D);
		pump();
		CHECK(read_key(SDL_SCANCODE_D), "D not held");
		sdl_keys[SDL_SCANCODE_D] = system_keys[SDL_SCANCODE_D] = 0;
		input_held_release_dropped(SDL_SCANCODE_D);
		for (index = 0; index < 10; index++)
			pump();
		CHECK(!read_key(SDL_SCANCODE_D), "D held after it was let go of");
		CHECK(strstr(logged, "input: D: SDL's state holds it, the X server's state lets go of it"), "log: %s", logged);
		/* pressed again: no longer dropped */
		key_down(SDL_SCANCODE_D);
		pump();
		sdl_keys[SDL_SCANCODE_D] = system_keys[SDL_SCANCODE_D] = 0;
		key_event(SDL_SCANCODE_D, 0, 0, 0);
		pump();
		text = input_trace_text(30, NULL);
		CHECK(text && strstr(text, "D: SDL's state and the X server's agree again (held)"), "trace: %s", text ? text : "");
		free(text);
	}
	else CASE("cause_ring")
	{
		/* the ring's last INPUT_TRACE_CAUSES events, text input too, oldest
		first; a key repeating; written again only after a while */
		text_input = TRUE;
		pump();
		text_input = FALSE;
		pump();
		for (index = 0; index < INPUT_TRACE_CAUSES - 3; index++)
			input_trace_cause(now_ns, INPUT_CAUSE_BUTTON, SDL_BUTTON_LEFT, index & 1, 0, 0);
		key_event(SDL_SCANCODE_D, 1, 1, SDL_KMOD_LSHIFT);
		system_keys[SDL_SCANCODE_W] = 1;
		for (index = 0; index < 10; index++)
			pump();
		text = input_trace_text(30, NULL);
		CHECK(text && !strstr(text, "focus gained"), "the ring kept more than its events: %s", text ? text : "");
		CHECK(text && strstr(text, ": text input started, modifiers -\n") &&
			strstr(text, ": text input stopped, modifiers -\n"), "trace: %s", text ? text : "");
		CHECK(text && strstr(text, ": key D down (repeat), modifiers lshift\n"), "trace: %s", text ? text : "");
		CHECK(text && strstr(text, ": text input started") < strstr(text, ": key D down"), "not oldest first: %s",
			text ? text : "");
		CHECK(text && count_of(text, "  event at ") == INPUT_TRACE_CAUSES, "trace: %s", text ? text : "");
		free(text);
		/* another key at once: logged, the ring not written again */
		system_keys[SDL_SCANCODE_RETURN] = 1;
		for (index = 0; index < 10; index++)
			pump();
		CHECK(strstr(logged, "input: Return: SDL's state lets go of it, the X server's state holds it for 100 ms\n"),
			"log: %s", logged);
		text = input_trace_text(30, NULL);
		CHECK(text && count_of(text, "a while: the last events") == 1, "the ring written twice at once: %s", text);
		free(text);
	}
	else CASE("load")
	{
		/* W held as a map's load starts; no events are taken during it, and
		W is let go of then: the first take after it reads the system's
		state, before the queued release reaches the game or SDL */
		key_down(SDL_SCANCODE_W);
		pump();
		CHECK(read_key(SDL_SCANCODE_W), "W not held before the load");
		system_keys[SDL_SCANCODE_W] = 0;
		now_ns += 2800000000ull;
		pump();
		CHECK(!read_key(SDL_SCANCODE_W), "W let go of during the load held after it");
		/* the release's burst, late */
		sdl_keys[SDL_SCANCODE_W] = 0;
		key_event(SDL_SCANCODE_W, 0, 0, 0);
		pump();
		CHECK(!read_key(SDL_SCANCODE_W), "W held after its late release");
		/* a tap during the load counts once after it */
		now_ns += 2800000000ull;
		key_event(SDL_SCANCODE_W, 1, 0, 0);
		key_event(SDL_SCANCODE_W, 0, 0, 0);
		pump();
		CHECK(read_key(SDL_SCANCODE_W), "a tap during the load lost");
		pump();
		CHECK(!read_key(SDL_SCANCODE_W), "a tap during the load held");
	}
	else CASE("tap")
	{
		/* pressed and let go of between two readings: counts once */
		key_down(SDL_SCANCODE_W);
		pump();
		sdl_keys[SDL_SCANCODE_W] = system_keys[SDL_SCANCODE_W] = 0;
		key_event(SDL_SCANCODE_W, 0, 0, 0);
		pump();
		key_event(SDL_SCANCODE_W, 1, 0, 0);
		key_event(SDL_SCANCODE_W, 0, 0, 0);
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
		key_event(SDL_SCANCODE_LSHIFT, 1, 0, SDL_KMOD_LSHIFT);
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
		key_event(SDL_SCANCODE_W, 0, 0, 0);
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
