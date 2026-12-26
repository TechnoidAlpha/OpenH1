/*
HALO_KEYBOARD.H

The keyboard and mouse's own controls (port/linux/src/xinput_sdl.c): in the
game they do not drive the first controller, as they do in the menus, but
the player's actions themselves, by the bindings in config.toml's
[controls] (Settings > Controls Setup changes them). The game takes them
with the first controller's (source/input/input_abstraction.c), so the
profile's button layout is the controller's alone, and reloading has a key
of its own (source/game/player_control.c).
*/

#ifndef HALO_KEYBOARD_H
#define HALO_KEYBOARD_H

enum halo_keyboard_action
{
	HALO_KEYBOARD_MOVE_FORWARD,
	HALO_KEYBOARD_MOVE_BACKWARD,
	HALO_KEYBOARD_STRAFE_LEFT,
	HALO_KEYBOARD_STRAFE_RIGHT,
	HALO_KEYBOARD_JUMP,
	HALO_KEYBOARD_CROUCH,
	HALO_KEYBOARD_FIRE,
	HALO_KEYBOARD_THROW_GRENADE,
	HALO_KEYBOARD_MELEE,
	HALO_KEYBOARD_RELOAD,
	HALO_KEYBOARD_ZOOM,
	HALO_KEYBOARD_SWITCH_WEAPON,
	HALO_KEYBOARD_SWITCH_GRENADE,
	HALO_KEYBOARD_ACTION,
	HALO_KEYBOARD_FLASHLIGHT,
	/* (these two press the controller's Back and Start, which the menus
	read from it) */
	HALO_KEYBOARD_SCOREBOARD,
	HALO_KEYBOARD_PAUSE,
	HALO_KEYBOARD_SCREENSHOT,
	/* (Save Report's, which the game itself does not read: port/linux/src/
	report.c) */
	HALO_KEYBOARD_REPORT,
	/* (voice chat's, which the game itself does not read:
	halo_push_to_talk_held) */
	HALO_KEYBOARD_PUSH_TO_TALK,
	/* (the text chat's, which the game itself does not read: a line to
	everyone, or to the team: port/linux/game/network_chat.c) */
	HALO_KEYBOARD_CHAT,
	HALO_KEYBOARD_TEAM_CHAT,
	/* (a party invite's, which the game itself does not read: accepting
	the newest one a player of the game sent, port/linux/game/network_party.c) */
	HALO_KEYBOARD_PARTY_ACCEPT,
	/* (the players' votes', yes and no in the vote running: port/linux/game/
	network_votekick.c, read with the chat's keys) */
	HALO_KEYBOARD_VOTE_YES,
	HALO_KEYBOARD_VOTE_NO,
	/* (the clip key's, which the game itself does not read: the demo being
	recorded marked, port/linux/game/demo.c) */
	HALO_KEYBOARD_CLIP,
	/* (a ping's, which the game itself does not read: what the player aims
	at marked for their allies, port/linux/game/network_markers.c) */
	HALO_KEYBOARD_PING,
	/* (walking's: while it is held (or toggled on, input.walk), the movement
	keys push the player a part of the way, as a stick pushed a little does,
	at input.walk_speed, half a run by default (or slowly enough to stay off
	the enemies' motion trackers):
	source/input/input_abstraction.c, port/linux/game/keyboard_walk.c) */
	HALO_KEYBOARD_WALK,
	/* (the HUD's Spartan link's, which the game itself does not read: the
	teammates' feeds shown or hidden, port/linux/game/spartan_link.c) */
	HALO_KEYBOARD_SPARTAN_LINK,
	/* (Hide HUD's, which the game itself does not read: the HUD, the
	reticle and the clock hidden or shown, source/interface/hud.c) */
	HALO_KEYBOARD_HIDE_HUD,
	/* (Zoom In's and Zoom Out's, MCC's: a step of the weapon's zoom in, to
	its last level and no further, or out, to none, beside Zoom's cycle:
	source/input/input_abstraction.c, source/game/player_control.c) */
	HALO_KEYBOARD_ZOOM_IN,
	HALO_KEYBOARD_ZOOM_OUT,
	/* (a vehicle's second trigger's, Halo PC's right click: in a seat whose
	weapon has two triggers (the Scorpion's machine gun, the Banshee's fuel
	rod), its keys fire that trigger, as a controller's left trigger does,
	and press nothing else they are bound to (Zoom's right click); elsewhere
	they press only those others. It has no bit of halo_keyboard_actions'
	own, which are full: halo_keyboard_seat_actions holds it) */
	HALO_KEYBOARD_VEHICLE_SECONDARY,
	NUMBER_OF_HALO_KEYBOARD_ACTIONS
};

/* the actions with a bit of halo_keyboard_actions' (an unsigned long's 32) */
#define HALO_KEYBOARD_HELD_ACTIONS HALO_KEYBOARD_VEHICLE_SECONDARY

/* the actions the keyboard and mouse hold for the player on the controller
(a bit for each halo_keyboard_action): theirs is the first's; none while a
menu or the console is up, or a chat line is typed */
unsigned long halo_keyboard_actions(short controller_index);
/* the actions held as a seat whose weapon has a second trigger takes them:
the keys and buttons bound to Vehicle Secondary (controls.vehicle_secondary)
hold Throw Grenade (that trigger, source/game/player_control.c) and none of
the other actions they are bound to; the rest as halo_keyboard_actions */
unsigned long halo_keyboard_seat_actions(short controller_index);
/* Current binding label, slot 0/1; zero and empty for unbound or invalid inputs. */
int halo_keyboard_binding_label(int action, int slot, char *shown, unsigned int size);
/* whether voice chat's push to talk is held (controls.push_to_talk), in the
game and in the menus alike */
int halo_push_to_talk_held(void);
/* whether a binding setting's keys ("F5, Mouse 4", named as the controls.*
settings name them) are held now: the practice keys' (game.practice_*_key),
which are not keyboard actions */
int halo_named_binding_held(const char *setting);
/* whether keys named so ("F5", "F5, Mouse 4") are held now, from the raw
keyboard (the game's input_key_is_down sees keys only while a line is typed
or the console is up): the agent link's choices' F5 to F7 */
int halo_named_keys_held(const char *names);
/* whether the HUD's button prompts name the keyboard and mouse's bindings
in place of the controller's buttons (input.button_prompts: "auto" follows
the device the first player played with last); the first binding of an
action as a prompt shows it ("E", "Left Click", "Mouse 4"), 0 if it has none.
The name is Latin-1. */
int halo_keyboard_prompts(void);
int halo_keyboard_action_name(int action, char *name, unsigned long size);
/* the server browsers' keys in the menus (port/linux/game/menu_functions.c
says, each frame one is shown, that one is): Tab is X (their sort) and E is
RB alone (their next tab), where elsewhere Tab is Y (the Profiles screen's
new profile) and E is X too (Load Game's, Profiles' and the gametypes'
delete) as well as RB. Whether they are, for the keys and their prompts
(source/interface/ui_widget.c) */
void halo_keyboard_browser_keys(void);
int halo_keyboard_browser_keys_active(void);
/* a Settings screen's keys, the menu engine's (menu_functions.c says, each
frame one is shown, that one is; search: the search's own screen): W, A, S,
D, F, R and L type into its search (settings_search_keys), not the left
stick, Y and the triggers, and on the search's screen Backspace takes a
letter off, not Esc. Whether they are (for the keys) */
void halo_keyboard_settings_keys(int search);
int halo_keyboard_settings_keys_active(void);
/* a screen of the keyboard's own keys (a hand-written screen's
keys="extended": port/linux/game/menu_screen_tall.inc says, each frame it is
the top screen and nothing is typed, that it is): Tab, Page Up, Page Down,
Home and End, with Ctrl or Shift or neither, and Ctrl+1 to 9 reach the game
as keystrokes, for its tabs and rows, and Tab is not Y. Whether one is (for
the keys) */
void halo_keyboard_menu_keys(void);
int halo_keyboard_menu_keys_active(void);

/* the first controller's buttons (with the touch controls'), as the text
chat's on-screen keyboard reads them: a bit for each (port/linux/game/
network_chat.c). The game gets none of the controller while that keyboard is
up (network_chat_keyboard_open), nor the touch controls' stick and look */
enum halo_chat_pad_button
{
	HALO_CHAT_PAD_UP,
	HALO_CHAT_PAD_DOWN,
	HALO_CHAT_PAD_LEFT,
	HALO_CHAT_PAD_RIGHT,
	HALO_CHAT_PAD_A,
	HALO_CHAT_PAD_B,
	HALO_CHAT_PAD_X,
	HALO_CHAT_PAD_Y,
	HALO_CHAT_PAD_START,
	/* the left stick, pushed most of the way */
	HALO_CHAT_PAD_STICK_UP,
	HALO_CHAT_PAD_STICK_DOWN,
	HALO_CHAT_PAD_STICK_LEFT,
	HALO_CHAT_PAD_STICK_RIGHT,
	/* the bumpers (the on-screen keyboard's cursor: port/linux/game/keyboard.c) */
	HALO_CHAT_PAD_LB,
	HALO_CHAT_PAD_RB,
	NUMBER_OF_HALO_CHAT_PAD_BUTTONS
};

unsigned long halo_chat_pad_buttons(void);
/* the stock layouts' ping, D-pad Right, pressed on the port's controller
since it was last asked (a custom layout's is its PING:
port/linux/game/network_markers.c); while pings can be sent the game gets
none of that direction (network_markers_pad_open) */
int halo_ping_pad_pressed(short port);
/* Raw physical snapshot: suppress the button which opened controller chat. */
unsigned long halo_chat_pad_buttons_for_port(short port);

/* the scoreboard's player menu by controller and keyboard (source/game/
game_engine.c): each frame a local player's scoreboard shows its player menu
(a network game's), the game says how it holds that player's controller
(halo_scoreboard_pad), and has a bit for each of these pressed since it
last asked. While it is offered (the scoreboard held open with Back or the
scoreboard key) the scoreboard takes the D-pad and X of the controller, and
the arrow keys and Enter of the keyboard, from the game; while it holds the
controls (the scoreboard pinned open to pick a player, or the player menu
open) it takes everything but the screenshot and push to talk, and what is
held as it lets go stays the scoreboard's till let go of (no melee for the B
that closed it, no pause menu for the Escape). Only for the game: never
while a menu is up, nor once the game has not asked for a few frames (its
game over), when the presses are dropped and the next ask is told so
(HALO_SCOREBOARD_PAD_LAPSED). */
enum halo_scoreboard_pad_button
{
	/* the D-pad, the arrow keys */
	HALO_SCOREBOARD_PAD_UP,
	HALO_SCOREBOARD_PAD_DOWN,
	HALO_SCOREBOARD_PAD_LEFT,
	HALO_SCOREBOARD_PAD_RIGHT,
	/* the left stick pushed most of the way (moving the player but while
	the scoreboard holds the controls) */
	HALO_SCOREBOARD_PAD_STICK_UP,
	HALO_SCOREBOARD_PAD_STICK_DOWN,
	HALO_SCOREBOARD_PAD_STICK_LEFT,
	HALO_SCOREBOARD_PAD_STICK_RIGHT,
	/* X, Enter: the player menu opened */
	HALO_SCOREBOARD_PAD_OPEN,
	/* A, Enter: chosen */
	HALO_SCOREBOARD_PAD_ACCEPT,
	/* B, Escape, Backspace: back */
	HALO_SCOREBOARD_PAD_CANCEL,
	/* Back, the scoreboard's key (controls.scoreboard): closed */
	HALO_SCOREBOARD_PAD_CLOSE,
	/* (no button: the presses were dropped since the last ask) */
	HALO_SCOREBOARD_PAD_LAPSED,
	NUMBER_OF_HALO_SCOREBOARD_PAD_BITS
};

/* how the scoreboard holds a controller */
enum
{
	HALO_SCOREBOARD_PAD_FREE,
	HALO_SCOREBOARD_PAD_OFFERED,
	HALO_SCOREBOARD_PAD_HOLDS
};

unsigned long halo_scoreboard_pad(short controller_index, int hold);
/* whether the first player last used a controller (a button pressed, a
stick moved) rather than the keyboard and mouse: the vote's box shows the
D-pad's keys then (port/linux/game/network_votekick.c) */
int halo_gamepad_last_used(void);
/* the taps on the touchscreen outside the menus since the last call while
that keyboard is up, and where the latest was (0 to 1 across and down the
window) */
int halo_chat_taps(float *x, float *y);
/* whether the touch controls hold the screen's bottom left, where the chat
then goes at the top left: on Android and iOS */
int halo_chat_touch_layout(void);
/* the mouse wheel's notches turned while a chat line is typed, since the
last call (up positive): they scroll the lines, not the weapons */
int halo_chat_wheel_steps(void);

/* Path Tracing Photo Mode input snapshot (port/linux/src/xinput_sdl.c,
port/linux/game/photo_mode.c): polled once per frame. While photo_mode_active()
is nonzero, gameplay/menu inputs and the raw screenshot key are suppressed. */
struct halo_photo_mode_input
{
	float move_forward;
	float move_right;
	float move_up;
	float mouse_dx;
	float mouse_dy;
	float stick_rx;
	float stick_ry;
	float roll;
	float wheel;
	float sun_yaw;
	float sun_pitch;
	int fast;
	int slow;
	int fov_in;
	int fov_out;
	int toggle;
	int exit_key;
	int capture;
	int hide_hud;
	int reset_view;
	int cycle_bounces;
	int toggle_mode;
	int toggle_renderer;
	int cycle_dof;
	int gamepad_used;
};

void halo_photo_mode_input(struct halo_photo_mode_input *out);

/* Theater mode input snapshot (port/linux/src/xinput_sdl.c,
port/linux/game/theater.c): polled once per frame while demo_playing() is active
and neither menus, console, chat, nor Photo Mode are open. */
struct halo_theater_input
{
	float move_forward;
	float move_right;
	float move_up;
	float mouse_dx;
	float mouse_dy;
	float stick_rx;
	float stick_ry;
	float wheel;
	int fast;
	int slow;
	int play_pause;
	int seek_back;
	int seek_forward;
	int speed_down;
	int speed_up;
	int step_tick;
	int bookmark_prev;
	int bookmark_next;
	int camera_cycle;
	int player_prev;
	int player_next;
	int hide_hud;
	int zoom_in;
	int zoom_out;
	int gamepad_used;
	/* Interactive cursor / timeline scrubbing */
	int cursor_toggle;
	int cursor_hold;
	float mouse_norm_x;
	float mouse_norm_y;
	int mouse_left;
	/* SOTA Theater features */
	int highlight_prev;
	int highlight_next;
	int keyframe_add;
	int keyframe_clear;
	int spline_toggle;
	int dof_cycle;
	int classic_toggle;
	int clip_mark_in;
	int clip_mark_out;
	int clip_export;
	int export_spp_cycle;
};

void halo_theater_input(struct halo_theater_input *out);

/* CS2-style weapon inspect (controls.inspect, port/linux/src/xinput_sdl.c):
returns nonzero once per press edge for the local controller while in gameplay
(not while a menu, the console, chat, scoreboard hold, or Photo Mode is up). */
int halo_weapon_inspect_consume(short controller_index);

#endif
