/*
TOUCH_INPUT.C

The touchscreen of the Android build. SDL's finger events become the
menus' pointer (touch_menu.c) while a menu is up, as the desktop mouse
does (sdl_platform.c, platform_ui_pointer_read). Sizes are in dp, from the
display density the app passes (HALO_DISPLAY_DENSITY, host_main.c). The edges
of the screen where Android keeps its gestures are asked of the host at every
finger down (host_gesture_insets).
*/

#include "touch_input.h"
#include "touch_menu.h"
#include "port_config.h"
#include "gyro_aim.h"

#include <SDL3/SDL_timer.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef HALO_TOUCH_CONTROLS
/* port/android/guest/runtime/guest_host.h (on iOS too,
port/android/host/host_touch.c in the host) */
void host_gesture_insets(int *insets);
void host_touch_read(int *state);
void host_touch_look_read(float *delta);
void host_touch_rumble(unsigned int low, unsigned int high);
void host_touch_scene(int scene);
void host_touch_bindings(const int *controls);

/* the SDL gamepads in connection order, at most one per port
(xinput_sdl.c); the touch controls are port 0's controller */
#define TOUCH_PORTS 4
struct SDL_Gamepad;
int sdl_gamepads(struct SDL_Gamepad **gamepads);
#endif
#ifdef HALO_ANDROID
int host_touch_devices(void);
#endif

/* the game's (port/linux/game/touch_game.c) */
int touch_game_cinematic_skippable(void);
int touch_game_cinematic_playing(void);
int touch_game_playing(void);
void touch_game_button_controls(int *controls);
int touch_game_context(void);
/* ... and its skip button during a cinematic (port/linux/game/touch_cinematic.c) */
int touch_cinematic_tap(float x, float y);

/* the gamepad's buttons (input.h), which the touch controls are named by */
#define TOUCH_BUTTONS 16

/* a tap moves at most this far; a drag of this length is one wheel step */
#define TOUCH_TAP_SLOP_DP 12.0f
#define TOUCH_SCROLL_STEP_DP 40.0f
/* the menus post one press a frame and drop presses beyond their queue
(ui_widget.c): one step a read keeps up with them without losing any */
#define TOUCH_STEPS_PER_READ 1

static struct touch_menu menu;
static int menu_ready;
static int menu_active;
/* polls left to hold A: a tap is shorter than the game's poll, and the
game must see the press */
static int skip_polls;
#define TOUCH_PRESS_POLLS 2

/* returns pixels per dp; 0 only while neither the density
(HALO_DISPLAY_DENSITY) nor the window's size is known */
static float pixels_per_dp(void)
{
	const char *density = getenv("HALO_DISPLAY_DENSITY");
	int width = 0, height = 0;

	if (density && atof(density) > 0.0)
		return (float)atof(density);
	platform_video_drawable_size(&width, &height);
	/* a phone held in landscape is about 360 dp high, whatever its density */
	return height > 0 ? (float)height / 360.0f : 0.0f;
}

/* sets up gesture sizes once they can be known; tries again until they are */
static void menu_setup(void)
{
	if (!menu_ready)
	{
		struct touch_menu_settings settings;
		float dp = pixels_per_dp();
		int width = 0, height = 0;

		platform_video_drawable_size(&width, &height);

		settings.slop = TOUCH_TAP_SLOP_DP * (dp > 0.0f ? dp : 1.0f);
		settings.step = TOUCH_SCROLL_STEP_DP * (dp > 0.0f ? dp : 1.0f);
		settings.steps_per_read = TOUCH_STEPS_PER_READ;
		/* no zones until a finger goes down: touch_input_event reads them */
		settings.edge_left = settings.edge_top = settings.edge_right = settings.edge_bottom = 0.0f;
		settings.width = (float)width;
		settings.height = (float)height;
		touch_menu_init(&menu, &settings);
		menu_ready = dp > 0.0f && width > 0 && height > 0;
	}
}

/* updates gesture zones at every finger down: the phone rotates after startup
and zones matter only at a down, so changing them between two fingers is safe */
static void refresh_zones(int width, int height)
{
#ifdef HALO_ANDROID
	int insets[4];

	host_gesture_insets(insets);
	menu.settings.edge_left = (float)insets[0];
	menu.settings.edge_top = (float)insets[1];
	menu.settings.edge_right = (float)insets[2];
	menu.settings.edge_bottom = (float)insets[3];
#endif
	menu.settings.width = (float)width;
	menu.settings.height = (float)height;
}

void touch_input_event(unsigned int type, const SDL_TouchFingerEvent *finger)
{
	int width = 0, height = 0;
	float x, y;

	menu_setup();
	/* SDL gives 0..1 of the window; the window is its pixels on Android */
	platform_video_drawable_size(&width, &height);
	x = finger->x * (float)width;
	y = finger->y * (float)height;
	switch (type)
	{
	case SDL_EVENT_FINGER_DOWN:
		refresh_zones(width, height);
		touch_menu_down(&menu, finger->fingerID, x, y);
		break;
	case SDL_EVENT_FINGER_MOTION:
		touch_menu_move(&menu, finger->fingerID, x, y);
		break;
	case SDL_EVENT_FINGER_UP:
		touch_menu_up(&menu, finger->fingerID, x, y);
		break;
	case SDL_EVENT_FINGER_CANCELED:
		touch_menu_cancel(&menu);
		break;
	}
}

void touch_input_cancel(void)
{
	menu_setup();
	touch_menu_cancel(&menu);
}

void touch_input_menu_set_active(int active)
{
	/* what a finger began before the menu opened or closed must not
	click in it */
	menu_setup();
	touch_menu_reset(&menu);
	menu_active = active;
}

void touch_input_menu_read(struct platform_ui_pointer *pointer)
{
	struct touch_menu_output output;

	menu_setup();
	touch_menu_read(&menu, &output);
	pointer->x = output.x;
	pointer->y = output.y;
	pointer->click_x = output.click_x;
	pointer->click_y = output.click_y;
	pointer->moved = output.moved ? TRUE : FALSE;
	pointer->left_clicks = output.clicks;
	pointer->right_clicks = 0;
	pointer->middle_clicks = 0;
	pointer->wheel_steps = output.wheel_steps;
	pointer->downs = output.downs;
	pointer->down_x = output.down_x;
	pointer->down_y = output.down_y;
	pointer->touch = TRUE;
	pointer->left_held = FALSE;
	pointer->finger_held = output.held ? TRUE : FALSE;
	if (output.held && !output.moved)
	{
		pointer->x = output.held_x;
		pointer->y = output.held_y;
	}
}

/* port/linux/game/network_chat.c: its on-screen keyboard is up, which
takes the taps outside the menus */
extern short network_chat_controller(void);

/* the taps for that keyboard since it last took them, and the latest's
place (0 to 1 of the window) */
static int chat_taps;
static float chat_tap_x, chat_tap_y;

int touch_input_chat_taps(float *x, float *y)
{
	int taps = chat_taps;

	*x = chat_tap_x;
	*y = chat_tap_y;
	chat_taps = 0;
	return taps;
}

void touch_input_gamepad(XINPUT_GAMEPAD *pad)
{
	/* outside the menus the touchscreen only skips a cinematic that can be
	skipped (or votes to, in network co-op): a tap there presses A, on its
	skip button where one shows (touch_cinematic_tap) */
	if (!menu_active)
	{
		struct touch_menu_output output;
		int width = 0, height = 0;
		float x = 0.0f, y = 0.0f;

		menu_setup();
		touch_menu_read(&menu, &output);
		/* (the tap's place, 0 to 1 of the window) */
		if (output.clicks)
		{
			platform_video_drawable_size(&width, &height);
			x = width > 0 ? output.click_x / (float)width : 0.0f;
			y = height > 0 ? output.click_y / (float)height : 0.0f;
		}
		/* (or, while the text chat's on-screen keyboard is up, its keys) */
		if (output.clicks && (network_chat_controller() == 0))
		{
			chat_taps += output.clicks;
			chat_tap_x = x;
			chat_tap_y = y;
		}
		else if (output.clicks && touch_game_cinematic_skippable() && touch_cinematic_tap(x, y))
		{
			skip_polls = TOUCH_PRESS_POLLS;
			platform_log("touch: A pressed to skip a cinematic");
		}
	}
	if (skip_polls > 0)
	{
		pad->bAnalogButtons[XINPUT_GAMEPAD_A] = 0xff;
		skip_polls--;
	}
}

#ifdef HALO_TOUCH_CONTROLS
/* ---------- the on-screen touch controls

The overlay (port/android/app/.../TouchControls.java) draws and reads its
own fingers on Android's UI thread; port/android/host/host_touch.c hands
its state over. On iOS the overlay is port/ios/touch_controls.m, a UIKit
view over SDL's, through the same host_touch.c. These bits tell it when to
show: */
enum
{
	/* the game has read its controller: the other bits are known */
	_touch_scene_known = 1 << 0,
	/* a menu or a cinematic is up: the overlay hides and lets the fingers
	through to the menus' pointer above */
	_touch_scene_menus = 1 << 1,
	/* input.touch_controls: "on" and "off" (none: "auto", shown when the
	device has a touchscreen and no controller) */
	_touch_scene_on = 1 << 2,
	_touch_scene_off = 1 << 3,
	/* the game reads a controller (SDL_GetGamepads): "auto" hides the
	controls, and on Android the overlay's own input device list did not
	show every controller (a Bluetooth pad arrived after it looked) */
	_touch_scene_controller = 1 << 4,
	/* display.hud_button_style, which the Android overlay draws the
	controller's buttons in: 0 "classic", 1 "gems", 2 "menu_gems" */
	_touch_scene_style_shift = 5,
	_touch_scene_style = 3 << _touch_scene_style_shift,
	/* input.touch_captions: each controller button's game control written
	under it */
	_touch_scene_captions = 1 << 7,
	/* player 1's state, which the overlay's buttons show (touch_game.c's
	_touch_context_* bits: an action prompted, a magazine to reload, no
	grenades, in a vehicle, alive), in bits 8 to 15 */
	_touch_scene_context_shift = 8,
	/* the portrait frame's look, display.frame_style (Android): 0 "plain",
	1 "halo", 2 "xbox"; and display.picture_shape "16:9", which the overlay
	places the picture by */
	_touch_scene_frame_shift = 16,
	_touch_scene_wide_picture = 1 << 18,
	/* input.touch_crouch "toggle": a tap on Crouch crouches until the next
	(none: "hold") */
	_touch_scene_crouch_toggle = 1 << 19,
};

/* the touch controls' stick at port 0's last read, -1..1, y down */
static float move_x, move_y;

/* the settings the overlay reads: input.touch_controls as
_touch_scene_on, _touch_scene_off or 0, display.hud_button_style,
input.touch_captions, input.touch_crouch, and on Android display.frame_style
and display.picture_shape */
static int touch_controls_setting(void)
{
	static int setting;
	static unsigned long read_at = (unsigned long)-1;

	if (read_at != config_changes())
	{
		const char *value = config_string("input.touch_controls");

		read_at = config_changes();
		setting = 0;
		if (value && !strcmp(value, "on"))
			setting = _touch_scene_on;
		else if (value && !strcmp(value, "off"))
			setting = _touch_scene_off;
		/* (player 1's: their profile's) */
		value = config_player_string(0, "display.hud_button_style");
		if (value && !strcmp(value, "gems"))
			setting |= 1 << _touch_scene_style_shift;
		else if (value && !strcmp(value, "menu_gems"))
			setting |= 2 << _touch_scene_style_shift;
		if (config_boolean("input.touch_captions"))
			setting |= _touch_scene_captions;
#ifdef HALO_ANDROID
		value = config_string("display.frame_style");
		if (value && !strcmp(value, "halo"))
			setting |= 1 << _touch_scene_frame_shift;
		else if (value && !strcmp(value, "xbox"))
			setting |= 2 << _touch_scene_frame_shift;
		value = config_string("display.picture_shape");
		if (value && !strcmp(value, "16:9"))
			setting |= _touch_scene_wide_picture;
#endif
		value = config_string("input.touch_crouch");
		if (!value || strcmp(value, "hold"))
			setting |= _touch_scene_crouch_toggle;
	}
	return setting;
}

/* whether the controllers in connection order include one that is not
port 0's alone (xinput_sdl.c, sdl_gamepads): the touch controls are port
0's controller, so `count` of 1 is the overlay's own absence besides them */
static int touch_controller_connected(void)
{
	struct SDL_Gamepad *gamepads[TOUCH_PORTS];

	return sdl_gamepads(gamepads) > 1;
}
#ifdef HALO_ANDROID
/* the overlay's devices (port/android/host/host_touch.c's
HOST_TOUCH_DEVICE_*) */
#define TOUCH_DEVICE_TOUCHSCREEN 1
#define TOUCH_DEVICE_CONTROLLER 2

int touch_input_screen_buttons(void)
{
	int devices = host_touch_devices();
	int setting = touch_controls_setting();

	/* (TouchControls.java's shown(), but for the scene) */
	if (setting == _touch_scene_off || !(devices & TOUCH_DEVICE_TOUCHSCREEN))
		return FALSE;
	return setting == _touch_scene_on || !(devices & TOUCH_DEVICE_CONTROLLER);
}
#endif

void touch_input_controls(XINPUT_GAMEPAD *pad, int menus)
{
	/* SDL's gamepad buttons, in order (SDL_GamepadButton); the first four
	are the analog A, B, X and Y */
	static const WORD digital[] =
	{
		0, 0, 0, 0, XINPUT_GAMEPAD_BACK, 0, XINPUT_GAMEPAD_START,
		XINPUT_GAMEPAD_LEFT_THUMB, XINPUT_GAMEPAD_RIGHT_THUMB,
		0, 0, XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_DOWN,
		XINPUT_GAMEPAD_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_RIGHT
	};
	static const int analog[] =
	{
		XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y
	};
	static int bindings_sent[TOUCH_BUTTONS];
	static int bindings_known;
	int bindings[TOUCH_BUTTONS];
	int state[7];
	int index;
	int controller;
	int playing;

	/* a gamepad that is not the touch controls' own: the controls' state
	goes to port 0 only, and the overlay's device list has left some
	controllers out (it looked before a Bluetooth pad was paired) */
	controller = touch_controller_connected();
	/* (the controls show only in a game: not while it starts, at the main
	menu, in a menu or during a cinematic; nor while the text chat's
	on-screen keyboard is up, whose keys the fingers then tap) */
	playing = touch_game_playing();
	host_touch_scene(_touch_scene_known | touch_controls_setting() |
		(controller ? _touch_scene_controller : 0) |
		(menus || !playing || touch_game_cinematic_playing() || network_chat_controller() == 0 ?
			_touch_scene_menus : 0) |
		(playing ? touch_game_context() << _touch_scene_context_shift : 0));
	/* (the profile's mapping, for the buttons' names; only when it changes) */
	touch_game_button_controls(bindings);
	if (!bindings_known || memcmp(bindings, bindings_sent, sizeof(bindings)))
	{
		memcpy(bindings_sent, bindings, sizeof(bindings));
		bindings_known = TRUE;
		host_touch_bindings(bindings);
	}
	host_touch_read(state);
	/* the stick moves the player through the game's input state, whatever
	the profile's sticks do (touch_input_move), not as the left stick */
	move_x = state[0] / 32767.0f;
	move_y = state[1] / 32767.0f;
	for (index = 0; index < 4; index++)
	{
		if (state[6] & (1 << index))
			pad->bAnalogButtons[analog[index]] = 0xff;
	}
	for (index = 0; index < (int)(sizeof(digital) / sizeof(digital[0])); index++)
	{
		if (state[6] & (1 << index))
			pad->wButtons |= digital[index];
	}
	/* the shoulders are white and black, as a DualSense's L1 and R1 */
	if (state[6] & (1 << 9))
		pad->bAnalogButtons[XINPUT_GAMEPAD_WHITE] = 0xff;
	if (state[6] & (1 << 10))
		pad->bAnalogButtons[XINPUT_GAMEPAD_BLACK] = 0xff;
	if (state[4])
		pad->bAnalogButtons[XINPUT_GAMEPAD_LEFT_TRIGGER] = 0xff;
	if (state[5])
		pad->bAnalogButtons[XINPUT_GAMEPAD_RIGHT_TRIGGER] = 0xff;
}

int touch_input_move(float *forward, float *strafe)
{
	float x = move_x;
	float y = move_y;
	float largest = fabsf(x) > fabsf(y) ? fabsf(x) : fabsf(y);

	if (largest == 0.0f)
	{
		*forward = 0.0f;
		*strafe = 0.0f;
		return FALSE;
	}
	/* the overlay's circle onto the square a controller's stick gives
	(input_abstraction_update): a full diagonal is full on both axes */
	{
		float scale = sqrtf(x * x + y * y) / largest;

		x *= scale;
		y *= scale;
		x = x < -1.0f ? -1.0f : x > 1.0f ? 1.0f : x;
		y = y < -1.0f ? -1.0f : y > 1.0f ? 1.0f : y;
	}
	/* (SDL's y runs down; strafe is positive to the left) */
	*forward = -y;
	*strafe = -x;
	return TRUE;
}

/* the touch controls' gyroscope (the phone's or the tablet's own): its turn
since the last read (radians of yaw to the left and pitch up, the overlay's
GyroscopeAim.java or touch_controls.m) made the player's as a controller's
is (gyro_aim_turned: input.touch_gyro_sensitivity and the rest), in place */
static void touch_gyro_turn(float turn[2])
{
	static struct gyro_aim_settings settings;
	static unsigned long read_at = (unsigned long)-1;
	static float smoothed[2];
	static Uint64 last_ns;
	Uint64 now = SDL_GetTicksNS();
	float seconds = last_ns && now > last_ns ? (float)((double)(now - last_ns) * 1e-9) : 0.0f;
	float turned[2];

	last_ns = now;
	if (read_at != config_changes())
	{
		read_at = config_changes();
		settings.sensitivity = (float)config_real("input.touch_gyro_sensitivity");
		if (!(settings.sensitivity > 0.0f))
			settings.sensitivity = 1.0f;
		settings.vertical_sensitivity = (float)config_real("input.touch_gyro_vertical_sensitivity");
		if (!(settings.vertical_sensitivity > 0.0f))
			settings.vertical_sensitivity = 1.0f;
		/* (the overlay turns the device's axes to the screen's itself) */
		settings.player_space = 0;
		settings.smoothing = gyro_aim_smoothing(config_string("input.touch_gyro_smoothing"), 0.0f);
	}
	turned[0] = turn[0];
	turned[1] = turn[1];
	gyro_aim_turned(turned, smoothed, seconds, &settings, turn);
}

/* the swipe since the last read, in the overlay's logical pixels, then the
gyroscope's turn, the player's (touch_gyro_turn) */
static void touch_look_read(float delta[4])
{
	host_touch_look_read(delta);
	touch_gyro_turn(delta + 2);
}

/* the swipe's and the gyroscope's turn read late in a frame, for the drawn
view (touch_input_look_late), which the next frame's input takes as its own */
static float look_carried[4];

void touch_input_look(float scale, float *yaw, float *pitch, float *gyro_yaw, float *gyro_pitch)
{
	float delta[4];
	int index;

	touch_look_read(delta);
	for (index = 0; index < 4; index++)
	{
		delta[index] += look_carried[index];
		look_carried[index] = 0.0f;
	}
	*yaw -= delta[0] * scale;
	*pitch -= delta[1] * scale;
	*gyro_yaw += delta[2];
	*gyro_pitch += delta[3];
}

void touch_input_look_late(float scale, float *yaw, float *pitch, float *gyro_yaw, float *gyro_pitch)
{
	float delta[4];
	int index;

	touch_look_read(delta);
	for (index = 0; index < 4; index++)
		look_carried[index] += delta[index];
	*yaw = -look_carried[0] * scale;
	*pitch = -look_carried[1] * scale;
	*gyro_yaw = look_carried[2];
	*gyro_pitch = look_carried[3];
}

int touch_input_aim_assist(void)
{
	static int assisted;
	static unsigned long read_at = (unsigned long)-1;

	if (read_at != config_changes())
	{
		read_at = config_changes();
		assisted = config_boolean("input.touch_aim_assist") != 0;
	}
	return assisted;
}

void touch_input_rumble(unsigned int left, unsigned int right)
{
	host_touch_rumble(left, right);
}
#endif
