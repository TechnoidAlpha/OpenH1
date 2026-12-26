/*
PLAYER_CONTROL.C

symbols in this file:
000A56F0 0050:
	_player_control_get (0000)
000A5740 0020:
	_player_control_initialize (0000)
000A5760 0010:
	_player_control_dispose (0000)
000A5770 0010:
	_player_control_dispose_from_old_map (0000)
000A5780 0020:
	_player_control_camera_control_is_active (0000)
000A57A0 0030:
	_scripted_player_control_set_camera_control (0000)
000A57D0 0060:
	_player_control_inhibit_buttons (0000)
000A5830 00f0:
	_evaluate_piecewise_linear_function (0000)
000A5920 0010:
	_player_action_clear (0000)
000A5930 0060:
	_player_control_get_aiming_unit_index (0000)
000A5990 0070:
	_player_control_get_target_object_index (0000)
000A5A00 00b0:
	_player_control_get_field_of_view (0000)
000A5AB0 0130:
	_player_control_get_unit_camera_info (0000)
000A5BE0 0050:
	_player_control_get_unit_index (0000)
000A5C30 0080:
	_player_control_get_desired_weapon (0000)
000A5CB0 0050:
	_player_control_get_autoaim_level (0000)
000A5D00 0040:
	_unit_get_local_player_index (0000)
000A5D40 0050:
	_players_unzoom_all (0000)
000A5D90 0050:
	_player_control_unzoom (0000)
000A5DE0 0020:
	_player_control_get_zoom_level (0000)
000A5E00 0020:
	_player_control_action_test_reset (0000)
000A5E20 0020:
	_player_control_action_test_accept (0000)
000A5E40 0020:
	_player_control_action_test_back (0000)
000A5E60 0020:
	_player_control_action_test_action (0000)
000A5E80 0010:
	_player_control_action_test_jump (0000)
000A5E90 0010:
	_player_control_action_test_primary_trigger (0000)
000A5EA0 0010:
	_player_control_action_test_grenade_trigger (0000)
000A5EB0 0010:
	_player_control_action_test_zoom (0000)
000A5EC0 0020:
	_player_control_action_test_move_relative_all_directions (0000)
000A5EE0 0020:
	_player_control_action_test_look_relative_all_directions (0000)
000A5F00 0010:
	_player_control_action_test_look_relative_left (0000)
000A5F10 0010:
	_player_control_action_test_look_relative_right (0000)
000A5F20 0010:
	_player_control_action_test_look_relative_up (0000)
000A5F30 0010:
	_player_control_action_test_look_relative_down (0000)
000A5F40 0200:
	_player_control_action_test_check_reset_input_blob (0000)
000A6140 0040:
	_signed_angular_difference (0000)
000A6180 0050:
	_limit2d (0000)
000A61D0 0040:
	_interpolate_scalar (0000)
000A6210 0120:
	_player_control_set_facing (0000)
000A6330 00f0:
	_player_control_new_unit (0000)
000A6420 0d80:
	_get_local_player_input_blob (0000)
000A71A0 00e0:
	_player_control_get_facing_angles (0000)
000A7280 0030:
	_player_control_get_facing_direction (0000)
000A72B0 0050:
	_player_control_set_desired_weapon (0000)
000A7300 0630:
	_player_control_modify_desired_angles (0000)
000A7930 0090:
	_player_control_initialize_for_new_map (0000)
000A79C0 0620:
	_handle_one_player_input (0000)
000A7FE0 0080:
	_player_control_update (0000)
000A8060 0040:
	_player_control_permanent_impulse (0000)
0025C614 0016:
	??_C@_0BG@KLOMMKO@player_control_update?$AA@ (0000)
0025C62C 000c:
	_MOUSE_YAW_SCALE (0000)
	_MOUSE_PITCH_SCALE (0004)
0025C638 0025:
	??_C@_0CF@CDJDDDIC@c?3?2halo?2SOURCE?2game?2player_contr@ (0000)
0025C660 0017:
	??_C@_0BH@GDMLDNGJ@player?5control?5globals?$AA@ (0000)
0025C678 0046:
	??_C@_0EG@FFIEHMMD@function?5?$CG?$CG?5low_index?$DO?$DN0?5?$CG?$CG?5low_@ (0000)
0025C6C0 0004:
	__real@3f9c61aa (0000)
0025C6C4 000c:
	??_C@_0M@KHNJLLND@camera_info?$AA@ (0000)
0025C6D0 0004:
	__real@c0490fdb (0000)
0025C6D4 0023:
	??_C@_0CD@PHGHILFD@player_control?9?$DOdesired_angles?4y@ (0000)
0025C6F8 0025:
	??_C@_0CF@JIDICGJ@player_control?9?$DOdesired_angles?4p@ (0000)
0025C720 0017:
	??_C@_0BH@BJMHFMPG@input?9?$DOprimary_trigger?$AA@ (0000)
0025C738 0004:
	__real@3f75dcc7 (0000)
0025C73C 0004:
	__real@3d567750 (0000)
0025C740 0004:
	__real@bd567750 (0000)
0025C744 0004:
	__real@3dd67750 (0000)
0025C748 0004:
	__real@bdd67750 (0000)
0025C74C 0027:
	??_C@_0CH@OIFLGJJD@constants?9?$DOlook_acceleration_tim@ (0000)
0025C774 0021:
	??_C@_0CB@KGNPCEEG@constants?9?$DOlook_function?4count?$DO1@ (0000)
0025C798 002e:
	??_C@_0CO@HHADHJPE@valid_euler_angles2d?$CI?$CGplayer?9?$DOde@ (0000)
0025C7C8 0004:
	__real@bfbf0243 (0000)
0025C7CC 0004:
	__real@3fbf0243 (0000)
0025C7D0 0004:
	__real@3c490fdb (0000)
0025C7D4 0004:
	__real@bc490fdb (0000)
0025C7D8 0004:
	__real@3da3d70a (0000)
0025C7DC 001d:
	??_C@_0BN@JFNDAOJI@player?9?$DOdesired_angles?4pitch?$AA@ (0000)
0025C800 0008:
	__real@3fe45f3060000000 (0000)
0025C808 001a:
	??_C@_0BK@GKNPAGDI@action?4desired_facing?4yaw?$AA@ (0000)
0025C824 001c:
	??_C@_0BM@BMIDFCCA@action?4desired_facing?4pitch?$AA@ (0000)
0025C840 0018:
	??_C@_0BI@OPEALALJ@player?9?$DOprimary_trigger?$AA@ (0000)
0025C858 001b:
	??_C@_0BL@MOACFICP@player?9?$DOdesired_angles?4yaw?$AA@ (0000)
0025C874 0006:
	??_C@_05NCGEDJPM@delta?$AA@ (0000)
002DE808 0600:
	_player_autoaim_flag (0000)
	_player_magnetism_flag (0001)
	_controls_swapped (0002)
	_player_look_zoomed_scale (0004)
0043EE30 002b:
	_player_control_globals (0000)
	_debug_input_target (0004)
	_player_look_yaw_rate (0008)
	_player_look_pitch_rate (0018)
	_controls_enable_crouch (0028)
	_controls_enable_doubled_spin (0029)
	_controls_swap_doubled_spin_state (002a)
*/

/* ---------- headers */

#include "cseries.h"
#define limit2d limit2d_inline
#include "game/game.h"
#undef limit2d
#include "game/player_control_runtime.h"
#include "players.h"
#include "player_queues_new.h"

#include "game/aim_assist.h"
#include "game/game_globals.h"
#include "camera/director.h"
#include "cseries/profile.h"
#include "cutscene/cinematics.h"
#include "input/input.h"
#include "input/input_abstraction.h"
#include "interface/ui_widget.h"
#include "interface/player_ui.h"
#include "items/weapons.h"
#include "main/main.h"
#include "objects/objects.h"
#include "physics/collision_usage.h"
#include "saved games/game_state.h"
#include "scenario/scenario.h"
#include "units/bipeds.h"
#include "units/unit_definitions.h"
#include "units/units.h"
#include "units/vehicle_definitions.h"
#include "units/vehicles.h"
#include "mcc_seats.h" /* port: port/linux/game/mcc_seats.c */

#include "real_math.h"
#include "passenger_camera.h" /* port: port/linux/game/passenger_camera.c; after the limit2d alias above */
#include "network_coop.h" /* port: port/linux/game/network_coop.c */
#include "sim_rate.h" /* port: port/linux/game/sim_rate.c */
#include "network_substeps.h" /* port: port/linux/game/network_substeps.c */
#include "view_fov.h" /* port: port/linux/game/view_fov.c */
#include "demo.h" /* port: port/linux/game/demo.c */
#include "vehicle_hijack.h" /* port: port/linux/game/vehicle_hijack.c */

/* ---------- constants */

enum control_button
{
	_button_jump = 0,
	_button_switch_grenade,
	_button_action_reload,
	_button_switch_weapon,
	_button_melee_attack,
	_button_flashlight,
	_button_throw_grenade,
	_button_fire,
	_button_start,
	_button_back,
	_button_crouch,
	_button_scope_zoom,
	NUMBER_OF_ACTION_CONTROL_BUTTONS,
};

enum mouse_button
{
	_mouse_button_left = 0,
	_mouse_button_middle,
	_mouse_button_right,
	NUMBER_OF_MOUSE_BUTTONS = 4,
};

real const MOUSE_YAW_SCALE = 0.0031415927f;
real const MOUSE_PITCH_SCALE = 0.0031415927f;

enum
{
	_player_control_action_bit,
	_player_control_jump_bit,
	_player_control_accept_bit,
	_player_control_back_bit,
	_player_control_primary_trigger_bit,
	_player_control_grenade_trigger_bit,
	_player_control_zoom_bit,
	_player_control_look_relative_up_bit,
	_player_control_look_relative_down_bit,
	_player_control_look_relative_left_bit,
	_player_control_look_relative_right_bit,
	_player_control_move_relative_forward_bit,
	_player_control_move_relative_backward_bit,
	_player_control_move_relative_right_bit,
	_player_control_move_relative_left_bit,
};

enum
{
	_player_control_camera_control_disabled_bit,
	_player_control_look_relative_all_directions_flags = 0x780,
	_player_control_move_relative_all_directions_flags = 0x7800,
};

enum
{
	_player_control_rotate_weapons_bit,
	_player_control_rotate_grenades_bit,
	_player_control_input_zoom_bit,
	_player_control_debug_rotate_units_bit,
	_player_control_debug_rotate_all_units_bit,
	_player_control_debug_ninja_rope_bit,
	/* port: MCC's Zoom In and Zoom Out (player_control_zoom_input) */
	_player_control_input_zoom_in_bit,
	_player_control_input_zoom_out_bit,
};

/* ---------- macros */

#define valid_euler_angles2d(angles) ( \
	valid_real((angles)->pitch) && \
	(angles)->pitch <= DEGREES_TO_RADIANS(85.5f) && \
	(angles)->pitch >= -DEGREES_TO_RADIANS(85.5f) && \
	valid_real((angles)->yaw) && \
	(angles)->yaw <= _pi * 2.f && \
	(angles)->yaw >= 0.f)

/* ---------- structures */

struct input_blob
{
	real_vector2d throttle;
	real primary_trigger;
	real_euler_angles2d facing_delta;
	boolean accept;
	boolean back;
	byte pad16[2];
	unsigned long unit_control_flags;
	unsigned long player_control_flags;
};

struct game_input_state
{
	byte buttons[12];
	real forward_movement;
	real strafe;
	real yaw;
	real pitch;
};

struct mouse_state
{
	long x;
	long y;
	long wheel;
	byte buttons[NUMBER_OF_MOUSE_BUTTONS];
};

typedef char input_blob_size_assert[
	sizeof(struct input_blob) == sizeof(struct player_action) ? 1 : -1];
typedef char game_input_state_size_assert[
	sizeof(struct game_input_state) == 0x1C ? 1 : -1];
typedef char mouse_state_size_assert[
	sizeof(struct mouse_state) == 0x10 ? 1 : -1];
typedef char mouse_state_buttons_offset_assert[
	offsetof(struct mouse_state, buttons) == 0xC ? 1 : -1];

struct player_control_globals_data
{
	unsigned long action_flags;
	unsigned long action_test_flags;
	unsigned long suppressed_action_flags;
	unsigned long flags;
	struct player_control players[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];
};

typedef char player_control_globals_size_assert[
	sizeof(struct player_control_globals_data) == 0x110 ? 1 : -1];
typedef char player_control_globals_players_offset_assert[
	offsetof(struct player_control_globals_data, players) == 0x10 ? 1 : -1];
typedef char player_control_globals_action_test_flags_offset_assert[
	offsetof(struct player_control_globals_data, action_test_flags) == 0x4 ? 1 : -1];
typedef char player_control_globals_suppressed_action_flags_offset_assert[
	offsetof(struct player_control_globals_data, suppressed_action_flags) == 0x8 ? 1 : -1];
typedef char player_control_globals_flags_offset_assert[
	offsetof(struct player_control_globals_data, flags) == 0xC ? 1 : -1];

/* ---------- prototypes */

struct player_control *player_control_get(
	short local_player_index);
void player_control_dispose_from_old_map(
	void);
static void player_control_modify_desired_angles(
	short local_player_index,
	real delta_yaw,
	real delta_pitch);
static void player_action_clear(
	struct input_blob *input);
static void player_control_action_test_check_reset_input_blob(
	struct input_blob *input);
static void get_local_player_input_blob(
	short local_player_index,
	real time_delta_sec,
	struct input_blob *input);
static void handle_one_player_input(
	short local_player_index,
	real time_delta_sec);
long player_control_get_desired_weapon(
	short local_player_index,
	long unit_index);
static boolean player_control_camera_control_is_active(
	void);
static void player_control_substep(
	short substep_index,
	short substep_count,
	real seconds);

/* ---------- globals */

/* port: the rate the stick turned each local player this frame (radians a
second): player_control_stick_look_late */
static real_euler_angles2d player_control_stick_rates[MAXIMUM_LOCAL_PLAYERS];

boolean player_autoaim_flag = TRUE;
boolean player_magnetism_flag = TRUE;
boolean controls_swapped = TRUE;
real player_look_zoomed_scale = 0.5f;

static struct profile_section player_control_update_section = {"player_control_update", NONE, TRUE};

static struct player_control_globals_data *player_control_globals;
short debug_input_target = 0;
real player_look_yaw_rate[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS] = {0};
real player_look_pitch_rate[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS] = {0};
boolean controls_enable_crouch = FALSE;
boolean controls_enable_doubled_spin = FALSE;
boolean controls_swap_doubled_spin_state = FALSE;
/* The native builds read input once a frame and draw several frames per
30 Hz tick (port/linux/game/render_interpolation.c). The pitch autolevel and
limits were stepped once per input update, a tick on the Xbox, so they step
by the ticks the frame lasted; an impulse applied from a tick steps by one. */
static real player_control_angle_step_ticks = 1.f;
static real player_control_autolevel_time[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];
/* port: the blob's input before the director's inhibit zeroes it, which
moves the debug camera (director.c) */
real_vector2d player_control_port_debug_throttle[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];
real_euler_angles2d player_control_port_debug_facing[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];

/* ---------- public code */

short unit_get_local_player_index(
	long unit_index)
{
	long player_index = unit_get(unit_index)->unit.player_index;

	if (player_index!=NONE)
		return player_get(player_index)->local_player_index;

	return NONE;
}


void player_control_initialize(
	void)
{
	player_control_globals = game_state_malloc(
		"player control globals",
		NULL,
		sizeof(*player_control_globals));
	/* port: the players' input read again in each of a tick's sub-steps */
	sim_substep_register(_sim_substep_player_control, player_control_substep);
	return;
}

struct player_control *player_control_get(
	short local_player_index)
{
	match_assert("c:\\halo\\SOURCE\\game\\player_control.c", 0xB1,
		local_player_index>=0 && local_player_index<MAXIMUM_NUMBER_OF_LOCAL_PLAYERS);
	return &player_control_globals->players[local_player_index];
}

void player_control_dispose(
	void)
{
	return;
}

void player_control_dispose_from_old_map(
	void)
{
	return;
}

static boolean player_control_camera_control_is_active(
	void)
{
	return (boolean)(!TEST_FLAG(
		player_control_globals->flags,
		_player_control_camera_control_disabled_bit) &&
		!game_time_get_paused());
}

boolean scripted_player_control_set_camera_control(
	boolean camera_control)
{
	SET_FLAG(
		player_control_globals->flags,
		_player_control_camera_control_disabled_bit,
		!camera_control);
	return camera_control;
}

void player_control_inhibit_buttons(
	short local_player_index,
	word action_flags,
	boolean persistent)
{
	struct player_control *control = player_control_get(local_player_index);

	control->inhibited_button_bit_vector |= action_flags;
	if (persistent)
	{
		control->reset_button_when_released_bit_vector |= action_flags;
	}
	return;
}

long player_control_get_target_object_index(
	short local_player_index)
{
	struct player_control *control = player_control_get(local_player_index);

	if (object_try_and_get(control->target_object_index))
	{
		return control->target_object_index;
	}
	return NONE;
}

real player_control_get_field_of_view(
	short local_player_index)
{
	struct player_control *control = player_control_get(local_player_index);
	real field_of_view = DEGREES_TO_RADIANS(70.f);

	if (control->unit_index != NONE)
	{
		struct unit_datum *unit = unit_get(control->unit_index);
		struct unit_definition *definition = unit_definition_get(unit->definition_index);
		long weapon_index = unit_inventory_get_weapon(
			control->unit_index,
			unit->unit.current_weapon_index);

		if (weapon_index != NONE)
		{
			field_of_view = weapon_get_field_of_view(
				weapon_index,
				definition->unit.camera_field_of_view,
				control->zoom_level);
		}
		else
		{
			field_of_view = definition->unit.camera_field_of_view;
		}
	}
	return field_of_view;
}

void player_control_get_unit_camera_info(
	short local_player_index,
	struct player_control_unit_camera_info *camera_info)
{
	struct player_control *control;
	struct unit_datum *unit;

	match_assert("c:\\halo\\SOURCE\\game\\player_control.c", 0x402, camera_info);
	camera_info->camera = NULL;
	control = player_control_get(local_player_index);
	camera_info->unit_index = control->unit_index;
	camera_info->seat_index = NONE;

	if (camera_info->unit_index != NONE)
	{
		/* port: guard against stale/deleted unit handles during demo/Theater playback
		 * before player_control refreshes. */
		unit = (struct unit_datum *)object_try_and_get_and_verify_type(
			camera_info->unit_index,
			_object_mask_unit);
		if (unit == NULL)
		{
			camera_info->unit_index = NONE;
			return;
		}
		unit_get_camera_position(camera_info->unit_index, &camera_info->position);

		if (unit->object.parent_object_index != NONE)
		{
			struct unit_datum *vehicle = vehicle_try_and_get(
				unit->object.parent_object_index);

			if (vehicle)
			{
				struct unit_definition *definition = vehicle_definition_get(
					vehicle->definition_index);
				struct unit_seat *seat = TAG_BLOCK_GET_ELEMENT(
					&definition->unit.seats,
					unit->unit.parent_seat_index,
					struct unit_seat);

				camera_info->unit_index = unit->object.parent_object_index;
				camera_info->camera = &seat->camera;
				camera_info->seat_index = unit->unit.parent_seat_index;
				unit = unit_get(camera_info->unit_index);
			}
		}

		/* port: MCC biped seats carry the same authored camera as vehicles. */
		mcc_seat_camera(camera_info);
		if (camera_info->seat_index == NONE)
		{
			camera_info->camera = &unit_definition_get(unit->definition_index)->unit.camera;
		}
	}
	return;
}

real evaluate_piecewise_linear_function(
	short count,
	real const *function,
	real input)
{
	boolean negate = TRUE;
	short low_index;
	short high_index;
	real result;

	if (!(input < 0.f))
	{
		negate = FALSE;
	}
	input = PIN(fabs(input) * (count - 1), 0.0, (real)count - 1.f);
	low_index = PIN((short)input, 0, count - 1);
	high_index = MIN(low_index + 1, count - 1);
	match_assert("c:\\halo\\SOURCE\\game\\player_control.c", 0x14B,
		function && low_index>=0 && low_index<=high_index && high_index<count);
	result = (function[high_index] - function[low_index]) *
		(input - low_index) + function[low_index];
	if (negate)
	{
		result = -result;
	}
	return result;
}

static void player_action_clear(
	struct input_blob *input)
{
	csmemset(
		input,
		0,
		sizeof(*input));

	return;
}

/* port: the zoom's controls, the original's cycle and MCC's Zoom In and
Zoom Out (controls.zoom_in and zoom_out, a custom controller layout's
ZOOM IN and ZOOM OUT: input_abstraction_port_zoom_step) */
#define PLAYER_CONTROL_INPUT_ZOOM_FLAGS ( \
	FLAG(_player_control_input_zoom_bit) | \
	FLAG(_player_control_input_zoom_in_bit) | \
	FLAG(_player_control_input_zoom_out_bit))

/* port: the zoom level the player's control has after a frame's presses of
them: the cycle's, as the original's, else a step in or out (to the last
level and no further, or to none). Only the player's control's zoom level
changes, which the player's action carries (desired_zoom_level) as it does
the cycle's: the levels are the cycle's own, so the unit, the network's
messages and the other machines see a zoom as the cycle could make it. */
static short player_control_zoom_input(
	long weapon_index,
	short zoom_level,
	unsigned long player_control_flags)
{
	if (TEST_FLAG(player_control_flags, _player_control_input_zoom_bit))
		return weapon_rotate_zoom_level(weapon_index, zoom_level);
	if (TEST_FLAG(player_control_flags, _player_control_input_zoom_in_bit))
		return weapon_step_zoom_level(weapon_index, zoom_level, 1);
	if (TEST_FLAG(player_control_flags, _player_control_input_zoom_out_bit))
		return weapon_step_zoom_level(weapon_index, zoom_level, -1);
	return zoom_level;
}

/* port: whether a menu of the player's own is up (a network game's pause
menu, which pauses nothing): its controller drives the menu, not the player,
whose D-pad and sticks would otherwise move them as they move about it. The
buttons still held as it closes are let go of first (ui_widget_delete). */
static boolean player_control_port_menu_has_controller(
	short local_player_index)
{
	long player_index = local_player_get_player_index(local_player_index);
	short gamepad_index;

	if (player_index == NONE)
		return FALSE;
	gamepad_index = player_get(player_index)->local_player_index;
	return gamepad_index >= 0 && gamepad_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS &&
		ui_widgets_active_for_local_player(gamepad_index);
}

static void handle_one_player_input(
	short local_player_index,
	real time_delta_sec)
{
	struct player_control *player = player_control_get(local_player_index);
	struct game_globals_player_control *constants = TAG_BLOCK_GET_ELEMENT(
		&scenario_get_game_globals()->player_control,
		0,
		struct game_globals_player_control);
	struct input_blob input;
	long current_weapon_index;

	csmemset(
		&input,
		0xFA,
		sizeof(input));
	get_local_player_input_blob(
		local_player_index,
		time_delta_sec,
		&input);
	/* port: for the debug camera (player_control_port_debug_throttle) */
	player_control_port_debug_throttle[local_player_index] = input.throttle;
	player_control_port_debug_facing[local_player_index] = input.facing_delta;
	if (local_player_get_player_index(local_player_index) != NONE)
	{
		match_assert_valid_real(
			"c:\\halo\\SOURCE\\game\\player_control.c",
			0x2CE,
			player->desired_angles.pitch);
		match_assert_valid_real(
			"c:\\halo\\SOURCE\\game\\player_control.c",
			0x2CF,
			player->desired_angles.yaw);
	}

	if (director_inhibited_input(local_player_index) ||
		player_control_port_menu_has_controller(local_player_index))
	{
		csmemset(&input, 0, sizeof(input));
	}

	if (game_connection() == _game_connection_local)
	{
		if (TEST_FLAG(input.player_control_flags, _player_control_debug_rotate_units_bit) ||
			TEST_FLAG(input.player_control_flags, _player_control_debug_rotate_all_units_bit))
		{
			long unit_index = TEST_FLAG(
				input.player_control_flags,
				_player_control_debug_rotate_all_units_bit)
				? units_debug_get_next_unit(player->unit_index)
				: units_debug_get_closest_unit(player->unit_index);

			if (unit_index != NONE)
			{
				players_set_local_player_unit(local_player_index, unit_index);
			}
		}
		if (TEST_FLAG(input.player_control_flags, _player_control_debug_ninja_rope_bit) &&
			player->unit_index != NONE)
		{
			unit_debug_ninja_rope(player->unit_index);
		}
	}

	if (player->unit_index != NONE)
	{
		struct unit_datum *unit = unit_get(player->unit_index);
		short must_be_readied_weapon;

		unit_definition_get(unit->definition_index);
		current_weapon_index = unit_inventory_get_weapon(
			player->unit_index,
			unit->unit.current_weapon_index);
		if (player->desired_weapon_index == NONE ||
			unit_inventory_get_weapon(
				player->unit_index,
				player->desired_weapon_index) == NONE)
		{
			player->desired_weapon_index = unit->unit.desired_weapon_index;
		}

		if (TEST_FLAG(input.player_control_flags, _player_control_rotate_weapons_bit) ||
			unit_inventory_get_weapon(
				player->unit_index,
				player->desired_weapon_index) == NONE ||
			player->desired_weapon_index == NONE)
		{
			player->desired_weapon_index = unit_inventory_next_weapon(
				player->unit_index,
				player->desired_weapon_index,
				TEST_FLAG(input.player_control_flags, _player_control_rotate_weapons_bit));
			player->zoom_level = NONE;
		}

		must_be_readied_weapon = unit_inventory_get_must_be_readied_weapon(
			player->unit_index);
		if (must_be_readied_weapon != NONE &&
			player->desired_weapon_index != must_be_readied_weapon)
		{
			player->desired_weapon_index = must_be_readied_weapon;
			player->zoom_level = NONE;
		}

		if (player->desired_grenade_index == NONE ||
			!unit_get_grenade_count(
				player->unit_index,
				player->desired_grenade_index))
		{
			player->desired_grenade_index = unit->unit.desired_grenade_index;
		}
		if (TEST_FLAG(input.player_control_flags, _player_control_rotate_grenades_bit) ||
			!unit_get_grenade_count(
				player->unit_index,
				player->desired_grenade_index) ||
			player->desired_grenade_index == NONE)
		{
			player->desired_grenade_index = unit_inventory_next_grenade(
				player->unit_index,
				player->desired_grenade_index,
				1);
		}

		/* port: this local passenger view has no weapon zoom, including a
		scope held before entering the seat or enabling the setting. */
		if (passenger_camera_enabled(local_player_index))
		{
			player->zoom_level = NONE;
			if (unit->unit.current_zoom_level != NONE || unit->unit.desired_zoom_level != NONE)
				unit_unzoom(player->unit_index);
		}
		else if ((input.player_control_flags & PLAYER_CONTROL_INPUT_ZOOM_FLAGS) &&
			player_control_camera_control_is_active() &&
			current_weapon_index != NONE &&
			!cinematic_in_progress())
		{
			player->zoom_level = player_control_zoom_input(
				current_weapon_index,
				player->zoom_level,
				input.player_control_flags);
		}

		if (!director_inhibited_facing(local_player_index))
		{
			player_control_angle_step_ticks = time_delta_sec * TICKS_PER_SECOND;
			player_control_modify_desired_angles(
				local_player_index,
				input.facing_delta.yaw,
				input.facing_delta.pitch);
			player_control_angle_step_ticks = 1.f;
		}
#ifdef HALO_VR
		{
			/* the VR mode: the first player's aim follows the head
			(port/linux/src/vr.c), so the reticle is in the middle of the view
			and the netcode sends an ordinary player's facing */
			extern int halo_vr_aim(float current_yaw, int long_gun, float *yaw, float *pitch);
			extern void halo_vr_aim_release(void);
			extern boolean vr_render_long_gun(long weapon_index);
			float vr_yaw, vr_pitch;
			int vr_aim = 0;

			/* (a long gun held on foot may be aimed with both hands; with
			vr.aim = "gamepad" the stick aims as on the flat screen, and the
			facing is left as it is: 2) */
			if (local_player_index == 0 && !director_inhibited_facing(local_player_index) &&
				!cinematic_in_progress())
			{
				vr_aim = halo_vr_aim(player->desired_angles.yaw,
					unit->object.parent_object_index == NONE && vr_render_long_gun(current_weapon_index),
					&vr_yaw, &vr_pitch);
			}
			/* (the controller's aim from the game's eye to where its line
			meets the world, where the reticle is: port/linux/game/vr_aim.c) */
			if (local_player_index == 0)
			{
				extern void vr_aim_converge(long unit_index, boolean aiming, real *yaw, real *pitch);

				vr_aim_converge(player->unit_index, vr_aim == 1, &vr_yaw, &vr_pitch);
			}
			/* (a grenade thrown with the left hand: whether the game would
			throw one, and while the hand throws, the facing along the throw,
			so that the netcode's copies of it go the same way:
			port/linux/game/vr_grenade.c) */
			if (local_player_index == 0)
			{
				extern boolean vr_grenade_facing(long unit_index, boolean aiming, real *yaw, real *pitch);
				real throw_yaw, throw_pitch;

				if (vr_grenade_facing(player->unit_index, vr_aim == 1, &throw_yaw, &throw_pitch))
				{
					vr_yaw = throw_yaw;
					vr_pitch = throw_pitch;
				}
			}
			/* (a control pressed by a hand: the facing at it until the
			game, and a client's host, offers it: port/linux/game/
			vr_grab.c) */
			if (local_player_index == 0 && vr_aim == 1)
			{
				extern boolean vr_grab_facing(long unit_index, real *yaw, real *pitch);
				real control_yaw, control_pitch;

				if (vr_grab_facing(player->unit_index, &control_yaw, &control_pitch))
				{
					vr_yaw = control_yaw;
					vr_pitch = control_pitch;
				}
			}
			/* (the weapon not in hand, in its holster on the body:
			port/linux/game/vr_holster.c) */
			if (local_player_index == 0)
			{
				extern void vr_holster_update(long unit_index, boolean aiming);

				vr_holster_update(player->unit_index, vr_aim == 1);
			}
			/* (whether the head's crouch may crouch the player: on foot,
			alive, the VR mode aiming; port/linux/src/vr.c) */
			if (local_player_index == 0)
			{
				extern void halo_vr_crouch_able(int able);

				halo_vr_crouch_able(vr_aim != 0 && unit->object.type == _object_type_biped &&
					unit->object.parent_object_index == NONE &&
					!TEST_FLAG(unit->object.damage_flags, _object_dead_bit));
			}
			/* (with the controller aiming, a scope at the eye zooms while it
			is raised to an eye, in its own view, and not otherwise; smart-
			linked, the game's zoom stands: the netcode sees an ordinary
			zoom; port/linux/game/vr_scope.c) */
			if (local_player_index == 0)
			{
				extern short vr_scope_zoom(long unit_index, long weapon_index, short zoom_level, boolean pressed,
					boolean aiming);

				player->zoom_level = vr_scope_zoom(player->unit_index, current_weapon_index, player->zoom_level,
					TEST_FLAG(input.player_control_flags, _player_control_input_zoom_bit), vr_aim == 1);
			}
			/* (the reload by hand: the weapon in hand, and the magazines
			pushed home: port/linux/game/vr_reload.c) */
			if (local_player_index == 0)
			{
				extern void vr_reload_update(long unit_index, boolean aiming);

				vr_reload_update(player->unit_index, vr_aim == 1);
			}
			/* (in a vehicle's seat whose facing the game turns with the
			vehicle, the facing in the world turned back so: port/linux/game/
			vr_vehicle.c) */
			if (local_player_index == 0 && vr_aim == 1)
			{
				extern void vr_vehicle_facing(long unit_index, real *yaw, real *pitch);

				vr_vehicle_facing(player->unit_index, &vr_yaw, &vr_pitch);
			}
			if (vr_aim == 1)
			{
				while (vr_yaw < 0.f)
					vr_yaw += _pi * 2.f;
				while (vr_yaw >= _pi * 2.f)
					vr_yaw -= _pi * 2.f;
				player->desired_angles.yaw = vr_yaw;
				player->desired_angles.pitch = PIN(vr_pitch, -DEGREES_TO_RADIANS(85.f), DEGREES_TO_RADIANS(85.f));
			}
			else if (local_player_index == 0 && vr_aim == 0)
			{
				halo_vr_aim_release();
			}
		}
#endif

		if (unit->object.parent_object_index == NONE)
		{
			if (player_ui_autolevel_enabled(local_player_index) &&
				fabs(player->throttle.i) > 0.5 &&
				input.facing_delta.pitch < 0.0001f &&
				player->magnetism_level < 0.0001f)
			{
				/* count ticks, not frames (see player_control_angle_step_ticks) */
				long ticks;

				player_control_autolevel_time[local_player_index] += time_delta_sec * TICKS_PER_SECOND;
				ticks = (long)player_control_autolevel_time[local_player_index];
				player_control_autolevel_time[local_player_index] -= (real)ticks;
				player->autolevel_ticks = (char)PIN(
					player->autolevel_ticks + ticks,
					0,
					127);
				player->use_autolevel =
					player->autolevel_ticks > constants->minimum_autolevel_enabled_ticks;
			}
			else
			{
				player_control_autolevel_time[local_player_index] = 0.f;
				player->autolevel_ticks = 0;
				player->use_autolevel = FALSE;
			}
		}
		else
		{
			player->use_autolevel = FALSE;
		}
	}

	player->control_flags = input.unit_control_flags;
	player->throttle = input.throttle;
	player->primary_trigger = input.primary_trigger;
	match_assert_valid_real(
		"c:\\halo\\SOURCE\\game\\player_control.c",
		0x351,
		player->primary_trigger);

	if (local_player_get_player_index(local_player_index) != NONE)
	{
		struct player_action action;

		match_assert_valid_real(
			"c:\\halo\\SOURCE\\game\\player_control.c",
			0x35D,
			player->desired_angles.pitch);
		match_assert_valid_real(
			"c:\\halo\\SOURCE\\game\\player_control.c",
			0x35E,
			player->desired_angles.yaw);
		match_assert_valid_real(
			"c:\\halo\\SOURCE\\game\\player_control.c",
			0x35F,
			player->primary_trigger);

		action.desired_facing = player->desired_angles;
		action.control_flags = player->control_flags;
		action.desired_weapon_index = player->desired_weapon_index;
		action.desired_grenade_index = player->desired_grenade_index;
		action.desired_zoom_level = player->zoom_level;
		action.throttle = player->throttle;
		action.primary_trigger = player->primary_trigger;

		match_assert_valid_real(
			"c:\\halo\\SOURCE\\game\\player_control.c",
			0x369,
			action.desired_facing.pitch);
		match_assert_valid_real(
			"c:\\halo\\SOURCE\\game\\player_control.c",
			0x36A,
			action.desired_facing.yaw);
		update_client_queue(&action);
	}

	return;
}

boolean player_control_update(
	real time_delta_sec)
{
	short local_player_index;

	profile_enter(player_control_update_section);
	collision_log_begin_period(2);
	update_client_queue_push();
	for (local_player_index = 0;
		local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS;
		local_player_index++)
	{
		handle_one_player_input(local_player_index, time_delta_sec);
	}
	collision_log_end_period();
	profile_exit(player_control_update_section);

	return FALSE;
}

long player_control_get_aiming_unit_index(
	short local_player_index)
{
	struct player_control *control = player_control_get(local_player_index);

	return unit_get_aiming_unit_index(control->unit_index);
}

long player_control_get_unit_index(
	short local_player_index)
{
	match_assert("c:\\halo\\SOURCE\\game\\player_control.c", 0xB1,
		local_player_index>=0 && local_player_index<MAXIMUM_NUMBER_OF_LOCAL_PLAYERS);
	return player_control_globals->players[local_player_index].unit_index;
}

short player_control_get_zoom_level(
	short local_player_index)
{
	short zoom_level = NONE;

	if (local_player_index != NONE)
	{
		zoom_level = player_control_get(local_player_index)->zoom_level;
	}
	return zoom_level;
}

real player_control_get_autoaim_level(
	short local_player_index)
{
	match_assert("c:\\halo\\SOURCE\\game\\player_control.c", 0xB1,
		local_player_index>=0 && local_player_index<MAXIMUM_NUMBER_OF_LOCAL_PLAYERS);
	return player_control_globals->players[local_player_index].autoaim_level;
}

long player_control_get_desired_weapon(
	short local_player_index,
	long unit_index)
{
	struct player_control *control = player_control_get(local_player_index);
	long weapon_index = NONE;

	if (control->unit_index != unit_index ||
		(weapon_index = unit_inventory_get_weapon(
			unit_index,
			control->desired_weapon_index)) == NONE)
	{
		weapon_index = unit_inventory_get_weapon(
			unit_index,
			unit_get(unit_index)->unit.current_weapon_index);
	}
	return weapon_index;
}

void players_unzoom_all(
	void)
{
	short local_player_index;

	for (local_player_index = 0;
		local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS;
		local_player_index++)
	{
		player_control_get(local_player_index)->zoom_level = NONE;
	}
	return;
}

void player_control_unzoom(
	long unit_index)
{
	struct unit_datum *unit = unit_get(unit_index);
	long player_index = unit->unit.player_index;

	if (player_index != NONE)
	{
		struct player_datum *player = player_get(player_index);

		if (player->local_player_index != NONE)
		{
			player_control_get(player->local_player_index)->zoom_level = NONE;
		}
	}
	return;
}

real_euler_angles2d const *player_control_get_facing_angles(
	short local_player_index)
{
	struct player_control *player = player_control_get(local_player_index);

	match_assert(
		"c:\\halo\\SOURCE\\game\\player_control.c",
		0x3C0,
		valid_euler_angles2d(&player->desired_angles));
	return &player->desired_angles;
}

real_vector3d *player_control_get_facing_direction(
	short local_player_index,
	real_vector3d *facing_direction)
{
	player_aiming_vector_from_facing(
		local_player_get_player_index(local_player_index),
		facing_direction,
		player_control_get_facing_angles(local_player_index));
	return facing_direction;
}

void player_control_set_desired_weapon(
	long unit_index,
	short desired_weapon_index)
{
	struct unit_datum *unit = unit_get(unit_index);

	if (unit->unit.player_index != NONE)
	{
		struct player_datum *player = player_get(unit->unit.player_index);

		if (player->local_player_index != NONE)
		{
			player_control_get(player->local_player_index)->desired_weapon_index =
				desired_weapon_index;
		}
	}
	return;
}

boolean limit2d(
	real_vector2d *vector,
	real length)
{
	real dot = vector->i * vector->i + vector->j * vector->j;

	if (dot > length * length)
	{
		scale_vector2d(
			vector,
			length / square_root(dot),
			vector);

		return TRUE;
	}

	return FALSE;
}

void player_control_set_facing(
	short local_player_index,
	real_vector3d const *facing_direction)
{
	struct player_control *player_control = player_control_get(local_player_index);

	euler_angles2d_from_vector3d(
		&player_control->desired_angles,
		facing_direction);
	match_assert_valid_real(
		"c:\\halo\\SOURCE\\game\\player_control.c",
		0xBB,
		player_control->desired_angles.pitch);
	match_assert_valid_real(
		"c:\\halo\\SOURCE\\game\\player_control.c",
		0xBC,
		player_control->desired_angles.yaw);
	if (player_control->desired_angles.yaw < 0.f)
	{
		player_control->desired_angles.yaw += _pi * 2.f;
	}
	return;
}

void player_control_new_unit(
	short local_player_index,
	long unit_index)
{
	struct player_control *control = player_control_get(local_player_index);

	csmemset(control, 0, sizeof(*control));
	control->unit_index = unit_index;
	control->desired_weapon_index = NONE;
	control->desired_grenade_index = NONE;
	control->zoom_level = NONE;
	control->use_autolevel = FALSE;
	control->target_object_index = NONE;
	control->pitch_maximum = DEGREES_TO_RADIANS(85.5f);
	control->pitch_minimum = -DEGREES_TO_RADIANS(85.5f);
	control->inhibited_button_bit_vector = 0;
	control->reset_button_when_released_bit_vector = 0;

	if (unit_index != NONE)
	{
		struct unit_datum *unit = unit_get(unit_index);

		euler_angles2d_from_vector3d(
			&control->desired_angles,
			&unit->unit.desired_facing_vector);
		if (control->desired_angles.yaw < 0.f)
		{
			control->desired_angles.yaw += _pi * 2.f;
		}
		control->desired_weapon_index = unit->unit.desired_weapon_index;
		control->desired_grenade_index = unit->unit.desired_grenade_index;
		control->zoom_level = unit->unit.desired_zoom_level;
	}
	return;
}

/* port: a local player's turn a tick at a full stick (radians), by the
player's preferences or the seat the player's unit sits in
(get_local_player_input_blob's, and a sub-step's: player_control_substep) */
static void player_control_look_rates(
	short local_player_index,
	long unit_index,
	real *look_yaw_rate,
	real *look_pitch_rate)
{
	*look_yaw_rate = 0.f;
	*look_pitch_rate = 0.f;
	if (unit_index != NONE)
	{
		struct unit_datum *unit = unit_get(unit_index);

		*look_yaw_rate = DEGREES_TO_RADIANS(
			player_look_yaw_rate[local_player_index]) *
			(1.f / TICKS_PER_SECOND);
		*look_pitch_rate = DEGREES_TO_RADIANS(
			player_look_pitch_rate[local_player_index]) *
			(1.f / TICKS_PER_SECOND);
		if (unit->object.parent_object_index != NONE &&
			unit->unit.parent_seat_index != NONE)
		{
			struct unit_datum *parent_unit = unit_get(
				unit->object.parent_object_index);
			struct unit_definition *parent_definition = unit_definition_get(
				parent_unit->definition_index);
			struct unit_seat *seat = TAG_BLOCK_GET_ELEMENT(
				&parent_definition->unit.seats,
				unit->unit.parent_seat_index,
				struct unit_seat);

			if (seat->yaw_rate > 0.f)
			{
				*look_yaw_rate = DEGREES_TO_RADIANS(seat->yaw_rate) *
					(1.f / TICKS_PER_SECOND);
			}
			if (seat->pitch_rate > 0.f)
			{
				*look_pitch_rate = DEGREES_TO_RADIANS(seat->pitch_rate) *
					(1.f / TICKS_PER_SECOND);
			}
		}
	}

	return;
}

/* port: the look stick's yaw and pitch, a diagonal's scaled out to the
square and each clamped to 1 (Classic aim's: player_control_stick_aim) */
static void player_control_clamp_look(
	real yaw,
	real pitch,
	real *clamped_yaw,
	real *clamped_pitch)
{
	real absolute_pitch = fabs(pitch);
	real absolute_yaw = fabs(yaw);
	real look_scale = 1.f;

	if (absolute_pitch > 0.1f && absolute_yaw > 0.1f)
	{
		if (absolute_pitch > absolute_yaw)
		{
			absolute_yaw /= absolute_pitch;
			absolute_pitch = 1.f;
		}
		else
		{
			absolute_pitch /= absolute_yaw;
			absolute_yaw = 1.f;
		}
		look_scale = square_root(
			absolute_pitch * absolute_pitch +
			absolute_yaw * absolute_yaw);
	}
	*clamped_yaw = PIN(yaw * look_scale, -1.f, 1.f);
	*clamped_pitch = PIN(pitch * look_scale, -1.f, 1.f);

	return;
}

/* port: a controller's aim (input.aim_style: port/linux/src/xinput_sdl.c's
halo_aim_modern), Classic's or Modern's and Modern's tunables */
struct player_control_aim
{
	boolean modern;
	/* Modern: the tangent of the widest angle from side to side at which the
	stick accelerates the turn */
	real acceleration_tangent;
	/* Modern: the push, 0 to 1, at which it does; below 0 the globals' own
	look_pegging_threshold */
	real acceleration_threshold;
};

/* port: the look stick's push (yaw and pitch, as input_abstraction.c gives
them: the circle the stick moves in stretched out to the square) made its
turn, through the globals' look curve, before the spin, the rate and the rest
act on it: curved_yaw and curved_pitch, of the curve's own units; the push
each way, for what else asks whether the stick is pushed (clamped_yaw and
clamped_pitch); and whether the turn accelerates, by the globals' ramp
(get_local_player_input_blob's, and a sub-step's, alike: player_control_stick_look).

Classic, the original's: each direction curved on its own, a diagonal
stretched to the square's corner (player_control_clamp_look), so a diagonal
turns up to half again faster than straight across; and it accelerates
whenever the side to side alone is at the pegging threshold, a full diagonal
too.

Modern, as MCC's: the push taken as its length and direction. The length is
the circle's (the square's largest direction undoes input_abstraction.c's
stretch: a point at r on the circle is at r on the square's larger axis),
at most 1; the curve is taken of it alone and then split by the direction, so
the turn's speed is the same whichever way the stick points, and straight
across is exactly Classic's. It accelerates only with the push at the
threshold and the stick within the acceleration angle of side to side
(|pitch| <= |yaw| * its tangent), so a diagonal never does. */
static boolean player_control_stick_aim(
	struct player_control_aim const *aim,
	short look_function_count,
	real const *look_function,
	real pegging_threshold,
	real yaw,
	real pitch,
	real *curved_yaw,
	real *curved_pitch,
	real *clamped_yaw,
	real *clamped_pitch)
{
	real absolute_yaw;
	real absolute_pitch;
	real length;
	real push;
	real speed;

	if (!aim->modern)
	{
		player_control_clamp_look(yaw, pitch, clamped_yaw, clamped_pitch);
		*curved_yaw = evaluate_piecewise_linear_function(look_function_count, look_function, *clamped_yaw);
		*curved_pitch = evaluate_piecewise_linear_function(look_function_count, look_function, *clamped_pitch);
		return fabs(*clamped_yaw) >= pegging_threshold;
	}
	absolute_yaw = fabs(yaw);
	absolute_pitch = fabs(pitch);
	length = square_root(yaw * yaw + pitch * pitch);
	if (!(length > _real_epsilon))
	{
		*curved_yaw = 0.f;
		*curved_pitch = 0.f;
		*clamped_yaw = 0.f;
		*clamped_pitch = 0.f;
		return FALSE;
	}
	push = MIN(MAX(absolute_yaw, absolute_pitch), 1.f);
	speed = evaluate_piecewise_linear_function(look_function_count, look_function, push);
	*curved_yaw = speed * (yaw / length);
	*curved_pitch = speed * (pitch / length);
	*clamped_yaw = push * (yaw / length);
	*clamped_pitch = push * (pitch / length);
	if (aim->acceleration_threshold >= 0.f)
	{
		pegging_threshold = aim->acceleration_threshold;
	}
	return push >= pegging_threshold && absolute_pitch <= absolute_yaw * aim->acceleration_tangent;
}

/* port: Modern aim's acceleration angle, in degrees, at its widest */
#define AIM_ACCELERATION_ANGLE_MAXIMUM 45

/* port: whether a local player's controller aims as Modern does
(input.aim_style "modern": player_control_stick_aim), and Modern's tunables:
the tangent of the widest angle from side to side at which the stick
accelerates (input.modern_aim_acceleration_angle, degrees) and the push at
which it does, of the stick's travel, or -1 for the game's own
look_pegging_threshold (input.modern_aim_acceleration_threshold, percent).
Each the player's own (port_config.c's _scope_player), read again as the
settings change (the local player's gamepad is theirs: input_xbox.c asks by
it too) */
int player_control_aim_modern(
	short local_player_index,
	float *acceleration_tangent,
	float *acceleration_threshold)
{
	extern unsigned long config_changes(void);
	extern long config_player_integer(int local_player, const char *name);
	extern const char *config_player_string(int local_player, const char *name);
	static struct
	{
		boolean modern;
		float tangent;
		float threshold;
	} aims[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];
	static unsigned long read_at = (unsigned long)-1;

	if (read_at != config_changes())
	{
		short player;

		read_at = config_changes();
		for (player = 0; player < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; player++)
		{
			long angle = config_player_integer(player, "input.modern_aim_acceleration_angle");
			long threshold = config_player_integer(player, "input.modern_aim_acceleration_threshold");

			aims[player].modern = !strcmp(config_player_string(player, "input.aim_style"), "modern");
			angle = PIN(angle, 0, AIM_ACCELERATION_ANGLE_MAXIMUM);
			aims[player].tangent = (float)tan((double)angle * M_PI / 180.0);
			aims[player].threshold = threshold < 0 || threshold > 100 ? -1.f : (float)threshold / 100.f;
		}
	}
	if (local_player_index < 0 || local_player_index >= MAXIMUM_NUMBER_OF_LOCAL_PLAYERS ||
		!aims[local_player_index].modern)
	{
		return FALSE;
	}
	*acceleration_tangent = aims[local_player_index].tangent;
	*acceleration_threshold = aims[local_player_index].threshold;
	return TRUE;
}

/* port: the most of input.look_acceleration_strength, and the least and the
most of input.look_acceleration_time */
#define LOOK_ACCELERATION_STRENGTH_MAXIMUM 2.f
#define LOOK_ACCELERATION_TIME_MINIMUM 0.25f
#define LOOK_ACCELERATION_TIME_MAXIMUM 2.f

/* port: a local player's look acceleration, for either aim style: its
strength, times the globals' extra speed (input.look_acceleration_strength,
0 none, 1 the map's own), and its time, times the globals' ramp time
(input.look_acceleration_time, 1 the map's own). Each the player's own,
read again as the settings change, as player_control_aim_modern's */
static void player_control_look_acceleration_tuning(
	short local_player_index,
	real *strength,
	real *time)
{
	extern unsigned long config_changes(void);
	extern double config_player_real(int local_player, const char *name);
	static struct
	{
		real strength;
		real time;
	} tunings[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];
	static unsigned long read_at = (unsigned long)-1;

	if (read_at != config_changes())
	{
		short player;

		read_at = config_changes();
		for (player = 0; player < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; player++)
		{
			double read_strength = config_player_real(player, "input.look_acceleration_strength");
			double read_time = config_player_real(player, "input.look_acceleration_time");

			/* (anything out of range, or not a number, the map's own) */
			tunings[player].strength = read_strength >= 0.0 && read_strength <= LOOK_ACCELERATION_STRENGTH_MAXIMUM ?
				(real)read_strength : 1.f;
			tunings[player].time = read_time >= LOOK_ACCELERATION_TIME_MINIMUM &&
				read_time <= LOOK_ACCELERATION_TIME_MAXIMUM ? (real)read_time : 1.f;
		}
	}
	if (local_player_index < 0 || local_player_index >= MAXIMUM_NUMBER_OF_LOCAL_PLAYERS)
	{
		*strength = 1.f;
		*time = 1.f;
		return;
	}
	*strength = tunings[local_player_index].strength;
	*time = tunings[local_player_index].time;
}

/* port: how much the look's acceleration has turned the side to side up,
by the globals' ramp: its scale reached over its time
(get_local_player_input_blob's, and a sub-step's). The player's strength
times the ramp's extra speed, and their time times its time
(player_control_look_acceleration_tuning): at 1 and 1, the defaults, each is
multiplied by exactly 1, so the turn is the original's to the bit, on any
map's globals */
static real player_control_look_acceleration(
	struct game_globals_player_control const *constants,
	struct player_control const *control,
	short gamepad_index)
{
	real strength;
	real time;
	real acceleration;

	player_control_look_acceleration_tuning(gamepad_index, &strength, &time);
	acceleration = PIN(control->look_acceleration_time / (constants->look_acceleration_time * time), 0.f, 1.f);

	return (constants->look_acceleration_scale - 1.f) * strength * acceleration + 1.f;
}

/* port: the look stick's turn a tick, before the zoom, the stun, the
acceleration and the magnetism act on it, by the controller's aim
(player_control_stick_aim): its push each way (clamped_yaw and
clamped_pitch), and whether the turn accelerates (get_local_player_input_blob's,
and a sub-step's) */
static boolean player_control_stick_look(
	struct game_globals_player_control const *constants,
	short gamepad_index,
	struct game_input_state const *input_state,
	real look_yaw_rate,
	real look_pitch_rate,
	real_euler_angles2d *look_delta,
	real *clamped_yaw,
	real *clamped_pitch)
{
	long doubled_spin;
	real yaw_spin_scale;
	real pitch_spin_scale;
	struct player_control_aim aim;
	real curved_yaw;
	real curved_pitch;
	boolean accelerating;

	if (input_state->buttons[_button_scope_zoom] &&
		controls_enable_doubled_spin)
	{
		doubled_spin = !controls_swap_doubled_spin_state;
	}
	else
	{
		doubled_spin = controls_swap_doubled_spin_state;
	}
	pitch_spin_scale = (real)(doubled_spin + 1);
	if (!input_state->buttons[_button_scope_zoom] ||
		!controls_enable_doubled_spin)
	{
		doubled_spin = controls_swap_doubled_spin_state;
	}
	else
	{
		doubled_spin = !controls_swap_doubled_spin_state;
	}
	yaw_spin_scale = (real)(doubled_spin + 1);
	match_assert(
		"c:\\halo\\SOURCE\\game\\player_control.c",
		0x1C8,
		constants->look_function.count>1);
	{
		float acceleration_tangent;
		float acceleration_threshold;

		aim.modern = player_control_aim_modern(gamepad_index, &acceleration_tangent, &acceleration_threshold) != 0;
		aim.acceleration_tangent = aim.modern ? acceleration_tangent : 0.f;
		aim.acceleration_threshold = aim.modern ? acceleration_threshold : -1.f;
	}
	accelerating = player_control_stick_aim(&aim, constants->look_function.count,
		constants->look_function.address, constants->look_pegging_threshold, input_state->yaw,
		input_state->pitch, &curved_yaw, &curved_pitch, clamped_yaw, clamped_pitch);
	/* port: a player's look acceleration at strength 0
	(input.look_acceleration_strength) never accelerates: its ramp's clock
	stays at 0, as with the stick short of its edge */
	{
		real strength;
		real time;

		player_control_look_acceleration_tuning(gamepad_index, &strength, &time);
		if (!(strength > 0.f))
		{
			accelerating = FALSE;
		}
	}
	look_delta->yaw = curved_yaw * yaw_spin_scale * look_yaw_rate;
	/* port: up and down times the player's own vertical sensitivity
	(input.look_vertical_sensitivity), 1 the original's */
	look_delta->pitch = curved_pitch * pitch_spin_scale * look_pitch_rate *
		halo_look_vertical_sensitivity(gamepad_index);

	return accelerating;
}

/* port: the look stick's turn zoomed in times its player's stick zoom
sensitivity (input.stick_zoom_sensitivity), on top of the zoom's own slowing
(player_control_scale_look); 1, the default, the original's. The touch
controls' swipe and the gyroscope are not changed */
static void player_control_stick_zoom_look(
	short gamepad_index,
	long unit_index,
	short zoom_level,
	real_euler_angles2d *look_delta)
{
	if (unit_index != NONE && zoom_level != NONE)
	{
		real scale = halo_stick_zoom_sensitivity(gamepad_index);

		look_delta->yaw *= scale;
		look_delta->pitch *= scale;
	}

	return;
}

/* port: a turn slowed by the zoom and by the unit's stun
(get_local_player_input_blob's, and a sub-step's) */
static void player_control_scale_look(
	long unit_index,
	short zoom_level,
	real_euler_angles2d *look_delta)
{
	if (unit_index != NONE && zoom_level != NONE)
	{
		real inverse_zoom = 1.f / unit_get_zoom_magnification(
			unit_index,
			zoom_level);

		look_delta->yaw *= inverse_zoom;
		look_delta->pitch *= inverse_zoom;
	}
	if (unit_index != NONE)
	{
		struct game_globals_player_information *player_information =
			TAG_BLOCK_GET_ELEMENT(
				&scenario_get_game_globals()->player_information,
				0,
				struct game_globals_player_information);
		struct unit_datum *unit = unit_get(unit_index);
		real stun_scale = 1.f - unit->unit.body_stun *
			player_information->stun_turning_penalty;

		look_delta->yaw *= stun_scale;
		look_delta->pitch *= stun_scale;
	}

	return;
}

/* port: the touch controls' swipe and gyroscope come since this frame's
input took them, for the drawn view's own late reading
(port/linux/game/render_interpolation.c, display.direct_camera): radians of
yaw and pitch, as the next frame's input turns the player by them (the
swipe inverted as the stick is, the zoom's and the stun's scale), which only
the view drawn takes now. FALSE, and nothing read, while the camera takes no
input, or the aim assist's magnetism or the stick's look acceleration would
turn the player otherwise (the view would step back) */
boolean player_control_touch_look_late(
	short local_player_index,
	real *yaw,
	real *pitch)
{
	extern int halo_linux_touch_look_late(short gamepad_index, real *yaw, real *pitch, real *gyro_yaw,
		real *gyro_pitch);
	long player_index = local_player_get_player_index(local_player_index);
	struct player_control *control;
	struct player_datum *player;
	short gamepad_index;
	real_euler_angles2d look_delta;
	real touch_yaw;
	real touch_pitch;
	real gyro_yaw;
	real gyro_pitch;

	*yaw = 0.f;
	*pitch = 0.f;
	if (player_index == NONE || !player_control_camera_control_is_active())
		return FALSE;
	control = player_control_get(local_player_index);
	player = player_get(player_index);
	gamepad_index = player->local_player_index;
	if (gamepad_index == NONE || (player_magnetism_flag && control->magnetism_level > 0.f) ||
		control->look_acceleration_time > 0.f ||
		!halo_linux_touch_look_late(gamepad_index, &touch_yaw, &touch_pitch, &gyro_yaw, &gyro_pitch))
	{
		return FALSE;
	}
	if (input_abstraction_port_look_inverted(gamepad_index))
	{
		touch_pitch = -touch_pitch;
	}
	look_delta.yaw = touch_yaw + gyro_yaw;
	look_delta.pitch = touch_pitch + gyro_pitch;
	player_control_scale_look(player->unit_index, control->zoom_level, &look_delta);
	*yaw = look_delta.yaw;
	*pitch = look_delta.pitch;
	return TRUE;
}

/* port: the stick's turn at the rate this frame's input turned the player
(player_control_stick_rates), over seconds more: the drawn view's turn on
from the frame's time to when it is drawn (render_interpolation.c's
render_interpolation_look_late, main_frame_lead_seconds). FALSE, and
nothing, while the camera takes no input or the stick turns nothing */
boolean player_control_stick_look_late(
	short local_player_index,
	real seconds,
	real *yaw,
	real *pitch)
{
	real_euler_angles2d const *rate;

	*yaw = 0.f;
	*pitch = 0.f;
	if (local_player_index < 0 || local_player_index >= MAXIMUM_LOCAL_PLAYERS || !(seconds > 0.f) ||
		!player_control_camera_control_is_active())
	{
		return FALSE;
	}
	rate = &player_control_stick_rates[local_player_index];
	if (rate->yaw == 0.f && rate->pitch == 0.f)
		return FALSE;
	*yaw = rate->yaw * seconds;
	*pitch = rate->pitch * seconds;
	return TRUE;
}

/* port: the gyroscope's turn come since this frame's input took it, for the
drawn view's own late reading (port/linux/game/render_interpolation.c,
display.direct_camera): radians of yaw and pitch, zoomed as the input turns
the player by it, which only the view drawn takes now. FALSE, and nothing
read, while the camera takes no input or none has come */
boolean player_control_gyro_look_late(
	short local_player_index,
	real *yaw,
	real *pitch)
{
	extern int halo_linux_gyro_look_late(short gamepad_index, real *yaw, real *pitch);
	long player_index = local_player_get_player_index(local_player_index);
	struct player_control *control;
	struct player_datum *player;
	short gamepad_index;

	*yaw = 0.f;
	*pitch = 0.f;
	if (player_index == NONE || !player_control_camera_control_is_active())
		return FALSE;
	control = player_control_get(local_player_index);
	player = player_get(player_index);
	gamepad_index = player->local_player_index;
	if (gamepad_index == NONE || !halo_linux_gyro_look_late(gamepad_index, yaw, pitch))
		return FALSE;
	if (player->unit_index != NONE && control->zoom_level != NONE)
	{
		real zoom_scale = mouse_zoom_look_scale(local_player_index, player->unit_index, control->zoom_level);

		*yaw *= zoom_scale;
		*pitch *= zoom_scale;
	}
	return TRUE;
}

static void get_local_player_input_blob(
	short local_player_index,
	real time_delta_sec,
	struct input_blob *input)
{
	long player_index = local_player_get_player_index(local_player_index);

	player_action_clear(input);
	if (player_index != NONE)
	{
		struct player_control *control = player_control_get(local_player_index);
		struct player_datum *player = player_get(player_index);
		short gamepad_index = player->local_player_index;
		boolean is_primary_player = gamepad_index == debug_input_target;

		/* port: none turned until the stick's input below (player_control_stick_rates) */
		if (local_player_index >= 0 && local_player_index < MAXIMUM_LOCAL_PLAYERS)
		{
			player_control_stick_rates[local_player_index].yaw = 0.f;
			player_control_stick_rates[local_player_index].pitch = 0.f;
		}
		if (gamepad_index != NONE && input_has_gamepad(gamepad_index))
		{
			struct game_globals_player_control *constants = TAG_BLOCK_GET_ELEMENT(
				&scenario_get_game_globals()->player_control,
				0,
				struct game_globals_player_control);
			struct gamepad_state const *gamepad = input_get_gamepad_state(gamepad_index);
			struct game_input_state *input_state = input_abstraction_get_input_state(gamepad_index);
			real look_yaw_rate;
			real look_pitch_rate;

			player_control_look_rates(local_player_index, player->unit_index, &look_yaw_rate, &look_pitch_rate);
			input->throttle.i = input_state->forward_movement;
			input->throttle.j = input_state->strafe;
			{
				real clamped_yaw;
				real clamped_pitch;

				if (player_control_camera_control_is_active())
				{
					real_euler_angles2d look_delta;
					/* port: the touch controls' swipe or gyroscope this frame */
					boolean touching = FALSE;
					/* port: the stick's turn accelerating, by the controller's
					aim (player_control_stick_aim) */
					boolean accelerating = player_control_stick_look(constants, gamepad_index, input_state,
						look_yaw_rate, look_pitch_rate, &look_delta, &clamped_yaw, &clamped_pitch);

					player_control_stick_zoom_look(gamepad_index, player->unit_index, control->zoom_level,
						&look_delta);

					{
						/* port: the touch controls' swipe (port/linux/src/xinput_sdl.c),
						a turn this frame, made a rate as the stick's look is: the
						zoom, the stun and the magnetism below act on it as on the
						stick's, so that it slows over a target and follows a moving
						one (input.touch_aim_assist); the swipe inverted as the stick
						is, the gyroscope as the phone turns */
						extern int halo_linux_touch_look(short gamepad_index, real *yaw, real *pitch, real *gyro_yaw,
							real *gyro_pitch);
						real touch_yaw;
						real touch_pitch;
						real gyro_yaw;
						real gyro_pitch;
						real touch_scale = time_delta_sec * TICKS_PER_SECOND;

						if (halo_linux_touch_look(gamepad_index, &touch_yaw, &touch_pitch, &gyro_yaw, &gyro_pitch) &&
							touch_scale > _real_epsilon)
						{
							touching = TRUE;
							if (input_abstraction_port_look_inverted(gamepad_index))
							{
								touch_pitch = -touch_pitch;
							}
							look_delta.yaw += (touch_yaw + gyro_yaw) / touch_scale;
							look_delta.pitch += (touch_pitch + gyro_pitch) / touch_scale;
						}
					}

					player_control_scale_look(player->unit_index, control->zoom_level, &look_delta);

					match_assert(
						"c:\\halo\\SOURCE\\game\\player_control.c",
						0x1E3,
						constants->look_acceleration_time>0.0f);
					if (accelerating)
					{
						look_delta.yaw *= player_control_look_acceleration(constants, control, gamepad_index);
						control->look_acceleration_time += time_delta_sec;
					}
					else
					{
						control->look_acceleration_time = 0.f;
					}
					/* port: the input trace (port/linux/src/input_trace.c) */
					{
						float acceleration_tangent;
						float acceleration_threshold;

						input_trace_aim(gamepad_index,
							player_control_aim_modern(gamepad_index, &acceleration_tangent, &acceleration_threshold),
							accelerating, control->look_acceleration_time);
					}

					{
						real_euler_angles2d target_angular_position;
						real_euler_angles2d target_angular_velocity;

						control->target_object_index = local_player_aim_assist(
							local_player_index,
							&control->autoaim_level,
							&control->magnetism_level,
							&target_angular_position,
							&target_angular_velocity);
						{
							/* no magnetism for the mouse (port/linux/src/xinput_sdl.c),
							nor for the touch controls without their aim assist */
							extern int halo_linux_mouse_aiming(short gamepad_index);
							extern int halo_linux_touch_aiming(short gamepad_index);

							if (halo_linux_mouse_aiming(gamepad_index) || halo_linux_touch_aiming(gamepad_index))
							{
								control->magnetism_level = 0.f;
							}
						}
						if (player_magnetism_flag && control->magnetism_level > 0.f &&
							(touching ||
							fabs(clamped_yaw) > _real_epsilon ||
							fabs(clamped_pitch) > _real_epsilon ||
							fabs(input->throttle.i) > _real_epsilon ||
							fabs(input->throttle.j) > _real_epsilon))
						{
							real game_speed = game_time_get_speed();
							real input_scale = 1.f - control->magnetism_level *
								PIN(constants->magnetism_friction, 0.f, 1.f);
							real magnetism_scale = control->magnetism_level *
								PIN(constants->magnetism_adhesion, 0.f, 1.f);

							if (game_players_are_double_speed())
							{
								game_speed *= 0.5f;
							}
							target_angular_velocity.yaw *= game_speed;
							target_angular_velocity.pitch *= game_speed;
							target_angular_velocity.yaw = PIN(
								target_angular_velocity.yaw,
								-DEGREES_TO_RADIANS(6.f),
								DEGREES_TO_RADIANS(6.f));
							target_angular_velocity.pitch = PIN(
								target_angular_velocity.pitch,
								-DEGREES_TO_RADIANS(3.f),
								DEGREES_TO_RADIANS(3.f));
							look_delta.yaw = target_angular_velocity.yaw * magnetism_scale +
								look_delta.yaw * input_scale;
							look_delta.pitch = target_angular_velocity.pitch * magnetism_scale +
								look_delta.pitch * input_scale;
						}
					}

					{
						real facing_scale = time_delta_sec * TICKS_PER_SECOND;

						input->facing_delta.yaw = facing_scale * look_delta.yaw;
						input->facing_delta.pitch = facing_scale * look_delta.pitch;
						/* port: the rate the stick (and the touch controls'
						swipe) turned the player this frame, radians a second,
						for the drawn view's turn on to when it is drawn
						(player_control_stick_look_late) */
						player_control_stick_rates[local_player_index].yaw = look_delta.yaw * TICKS_PER_SECOND;
						player_control_stick_rates[local_player_index].pitch = look_delta.pitch * TICKS_PER_SECOND;
					}
					{
						/* direct mouse aim (port/linux/src/xinput_sdl.c) */
						extern int halo_linux_mouse_look(short gamepad_index, real *yaw, real *pitch);
						real mouse_yaw;
						real mouse_pitch;

						if (halo_linux_mouse_look(gamepad_index, &mouse_yaw, &mouse_pitch))
						{
							/* port: the zoom's scaling as input.zoom_sensitivity
							chooses (view_fov.c): CS2's, or the game's one over
							the magnification */
							if (player->unit_index != NONE && control->zoom_level != NONE)
							{
								real zoom_scale = mouse_zoom_look_scale(
									local_player_index,
									player->unit_index,
									control->zoom_level);

								mouse_yaw *= zoom_scale;
								mouse_pitch *= zoom_scale;
							}
							input->facing_delta.yaw += mouse_yaw;
							input->facing_delta.pitch += mouse_pitch;
						}
					}
					{
						/* port: the gyroscope's and the flick stick's turns
						(port/linux/src/xinput_sdl.c), direct as the mouse's
						and after the magnetism, which leaves them be: the
						aim assist's is the stick's alone. The gyroscope's
						zoomed as the mouse's is; the flick stick's not, which
						turns the player to where it points */
						extern int halo_linux_gyro_look(short gamepad_index, real *yaw, real *pitch);
						extern int halo_linux_flick_look(short gamepad_index, real *yaw);
						real gyro_yaw;
						real gyro_pitch;
						real flick_yaw;

						if (halo_linux_gyro_look(gamepad_index, &gyro_yaw, &gyro_pitch))
						{
							if (player->unit_index != NONE && control->zoom_level != NONE)
							{
								real zoom_scale = mouse_zoom_look_scale(
									local_player_index,
									player->unit_index,
									control->zoom_level);

								gyro_yaw *= zoom_scale;
								gyro_pitch *= zoom_scale;
							}
							input->facing_delta.yaw += gyro_yaw;
							input->facing_delta.pitch += gyro_pitch;
						}
						if (halo_linux_flick_look(gamepad_index, &flick_yaw) &&
							input_abstraction_port_flick_stick(gamepad_index))
						{
							input->facing_delta.yaw += flick_yaw;
						}
					}
				}
				else
				{
					input->facing_delta.yaw = 0.f;
					input->facing_delta.pitch = 0.f;
				}
			}

			{
				byte effective_buttons[NUMBER_OF_ACTION_CONTROL_BUTTONS] = {0};
				word buttons_to_reset =
					control->inhibited_button_bit_vector &
					control->reset_button_when_released_bit_vector;
				long button_index;

				if (buttons_to_reset)
				{
					for (button_index = 0;
						button_index < NUMBER_OF_ACTION_CONTROL_BUTTONS;
						button_index++)
					{
						if (TEST_FLAG(buttons_to_reset, button_index) &&
							!input_state->buttons[button_index])
						{
							SET_FLAG(
								control->inhibited_button_bit_vector,
								button_index,
								FALSE);
							SET_FLAG(
								control->reset_button_when_released_bit_vector,
								button_index,
								FALSE);
						}
					}
				}
				for (button_index = 0;
					button_index < NUMBER_OF_ACTION_CONTROL_BUTTONS;
					button_index++)
				{
					if (!TEST_FLAG(
						control->inhibited_button_bit_vector,
						button_index))
					{
						effective_buttons[button_index] =
							input_state->buttons[button_index];
					}
				}

				/* port: a crouch tapped on (input.crouch "toggle") stands up at
				death and in a vehicle's seat */
				if (player->unit_index == NONE ||
					(unit_get(player->unit_index)->object.parent_object_index != NONE &&
					unit_get(player->unit_index)->unit.parent_seat_index != NONE))
				{
					input_abstraction_crouch_release(gamepad_index);
				}
				if (player->unit_index != NONE)
				{
					struct biped_datum *biped = biped_try_and_get(player->unit_index);

#ifdef HALO_VR
					/* port: the VR mode's physical crouch crouches at a full
					stick too: the player's head is down, and the player with it
					(port/linux/src/vr.c) */
					extern int halo_vr_crouch(void);
					boolean vr_physical_crouch = local_player_index == 0 &&
						(halo_vr_crouch() & 1 /* HALO_VR_CROUCH_PHYSICAL */);
#endif

					if (biped &&
						(controls_enable_crouch ||
#ifdef HALO_VR
						vr_physical_crouch ||
#endif
						TEST_FLAG(biped->biped.flags, _biped_airborne_bit) ||
						magnitude_squared2d(&input->throttle) < 0.98f * 0.98f))
					{
						SET_FLAG(
							input->unit_control_flags,
							_unit_control_crouch_modifier_bit,
							effective_buttons[_button_crouch]);
					}
				}

				/* port: the fire control's pull, not how long it is held
				(input_abstraction_port_primary_trigger) */
				input->primary_trigger = effective_buttons[_button_fire] ?
					input_abstraction_port_primary_trigger(gamepad_index) : 0.f;
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_weapon_primary_trigger_bit,
					effective_buttons[_button_fire]);
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_throw_grenade_bit,
					effective_buttons[_button_throw_grenade]);
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_weapon_secondary_trigger_bit,
					effective_buttons[_button_throw_grenade]);
				SET_FLAG(
					input->player_control_flags,
					_player_control_input_zoom_bit,
					effective_buttons[_button_scope_zoom] == TRUE);
				/* port: and MCC's Zoom In and Zoom Out, held back as the
				zoom is (their presses taken either way) */
				{
					short zoom_step = input_abstraction_port_zoom_step(gamepad_index);

					if (TEST_FLAG(control->inhibited_button_bit_vector, _button_scope_zoom))
						zoom_step = 0;
					SET_FLAG(input->player_control_flags, _player_control_input_zoom_in_bit, zoom_step > 0);
					SET_FLAG(input->player_control_flags, _player_control_input_zoom_out_bit, zoom_step < 0);
				}
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_action_bit,
					effective_buttons[_button_action_reload]);
				/* port: the keyboard's reload key (port/linux/include/
				halo_keyboard.h), which the controller's X shares with the
				action */
				if (!TEST_FLAG(control->inhibited_button_bit_vector, _button_action_reload) &&
					input_abstraction_port_reload(gamepad_index))
				{
					SET_FLAG(input->unit_control_flags, _unit_control_weapon_reload_bit, TRUE);
				}
#ifdef HALO_VR
				/* port: and the VR mode's reload by hand, a magazine pushed
				home (port/linux/game/vr_reload.c) */
				{
					extern boolean vr_reload_pressed(void);

					if (local_player_index == 0 &&
						!TEST_FLAG(control->inhibited_button_bit_vector, _button_action_reload) &&
						vr_reload_pressed())
					{
						SET_FLAG(input->unit_control_flags, _unit_control_weapon_reload_bit, TRUE);
					}
				}
#endif
				/* port: and its action key acts only, never reloading */
				if (TEST_FLAG(input->unit_control_flags, _unit_control_action_bit) &&
					input_abstraction_port_action_only(gamepad_index))
				{
					SET_FLAG(input->unit_control_flags, UNIT_CONTROL_PORT_ACTION_ONLY_BIT, TRUE);
				}
#ifdef HALO_VR
				/* port: and the VR mode's flip of an overturned vehicle,
				by a lift of both hands rather than X (vr.vehicle_flip,
				port/linux/game/vr_flip.c) */
				if (local_player_index == 0)
				{
					extern void vr_flip_input(long player_index, unsigned long *unit_control_flags);

					vr_flip_input(player_index, &input->unit_control_flags);
				}
#endif
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_swap_weapons_bit,
					effective_buttons[_button_action_reload] >=
						constants->minimum_weapon_swap_ticks);
#ifdef HALO_VR
				/* port: and the VR mode's grab, a weapon on the ground taken
				by the right hand, as X held (vr.grab_world,
				port/linux/game/vr_grab.c) */
				if (local_player_index == 0)
				{
					extern void vr_grab_input(long player_index, unsigned long *unit_control_flags);

					vr_grab_input(player_index, &input->unit_control_flags);
				}
#endif
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_integrated_light_bit,
					effective_buttons[_button_flashlight]);
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_jump_bit,
					effective_buttons[_button_jump]);
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_use_equipment_bit,
					effective_buttons[_button_melee_attack]);
				SET_FLAG(
					input->player_control_flags,
					_player_control_rotate_weapons_bit,
					effective_buttons[_button_switch_weapon] == TRUE);
				SET_FLAG(
					input->player_control_flags,
					_player_control_rotate_grenades_bit,
					effective_buttons[_button_switch_grenade] == TRUE);

				if (!TEST_FLAG(
					control->inhibited_button_bit_vector,
					_button_back))
				{
					input->back = gamepad->buttons[_gamepad_analog_button_b];
				}
				if (!TEST_FLAG(
					control->inhibited_button_bit_vector,
					_button_action_reload))
				{
					input->accept = gamepad->buttons[_gamepad_analog_button_a];
					/* port: and the keyboard's jump key */
					if (!input->accept)
						input->accept = input_abstraction_port_accept(gamepad_index);
				}
			}
		}
		else
		{
			struct mouse_state const *mouse = input_get_mouse_state();

			if (mouse && is_primary_player)
			{
				mouse = input_get_mouse_state();
				input->throttle.i =
					(real)(!!input_key_is_down(_key_w) - !!input_key_is_down(_key_s));
				input->throttle.j =
					(real)(!!input_key_is_down(_key_a) - !!input_key_is_down(_key_d));
				if (player_control_camera_control_is_active())
				{
					input->facing_delta.yaw = -(real)mouse->x * MOUSE_YAW_SCALE;
					input->facing_delta.pitch = -(real)mouse->y * MOUSE_PITCH_SCALE;
				}
				else
				{
					input->facing_delta.yaw = 0.f;
					input->facing_delta.pitch = 0.f;
				}

				SET_FLAG(
					input->unit_control_flags,
					_unit_control_look_dont_turn_bit,
					input_key_is_down(_key_shift));
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_force_alert_bit,
					input_key_is_down(_key_alt));
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_crouch_modifier_bit,
					input_key_is_down(_key_control));
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_jump_bit,
					input_key_is_down(_key_space));
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_action_bit,
					input_key_is_down(_key_q));
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_integrated_light_bit,
					input_key_is_down(_key_x));
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_weapon_reload_bit,
					input_key_is_down(_key_r));
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_weapon_primary_trigger_bit,
					mouse->buttons[_mouse_button_left]);
				SET_FLAG(
					input->unit_control_flags,
					_unit_control_throw_grenade_bit,
					mouse->buttons[_mouse_button_right]);
				SET_FLAG(
					input->player_control_flags,
					_player_control_input_zoom_bit,
					input_key_is_down(_key_z) == TRUE);
				SET_FLAG(
					input->player_control_flags,
					_player_control_rotate_weapons_bit,
					input_key_is_down(_key_e) == TRUE);
				input->primary_trigger = TEST_FLAG(
					input->unit_control_flags,
					_unit_control_weapon_primary_trigger_bit) ? 1.f : 0.f;
			}
		}

		SET_FLAG(
			input->player_control_flags,
			_player_control_debug_rotate_units_bit,
			input_key_is_down(_key_backslash) == TRUE);
		SET_FLAG(
			input->player_control_flags,
			_player_control_debug_rotate_all_units_bit,
			input_key_is_down(_key_right_bracket) == TRUE);
		SET_FLAG(
			input->player_control_flags,
			_player_control_debug_ninja_rope_bit,
			input_key_is_down(_key_left_bracket) == TRUE);
		SET_FLAG(
			input->unit_control_flags,
			_unit_control_user_animation1_bit,
			input_key_is_down(_key_1) == TRUE);
		SET_FLAG(
			input->unit_control_flags,
			_unit_control_user_animation2_bit,
			input_key_is_down(_key_2) == TRUE);

		if (magnitude_squared2d(&input->throttle) > 1.f)
		{
			real scale = 1.f / square_root(magnitude_squared2d(&input->throttle));

			input->throttle.i *= scale;
			input->throttle.j *= scale;
		}
	}

	player_control_action_test_check_reset_input_blob(input);
	match_assert_valid_real(
		"c:\\halo\\SOURCE\\game\\player_control.c",
		0x2B6,
		input->primary_trigger);

	return;
}

void player_control_action_test_reset(
	void)
{
	struct player_control_globals_data *globals = player_control_globals;

	globals->action_flags = 0;
	globals->action_test_flags = 0;
	return;
}

boolean player_control_action_test_accept(
	void)
{
	struct player_control_globals_data *globals = player_control_globals;

	globals->action_test_flags |= FLAG(_player_control_accept_bit);
	globals->suppressed_action_flags |= FLAG(_player_control_accept_bit);
	return TEST_FLAG(
		globals->action_flags,
		_player_control_accept_bit);
}

boolean player_control_action_test_back(
	void)
{
	struct player_control_globals_data *globals = player_control_globals;

	globals->action_test_flags |= FLAG(_player_control_back_bit);
	globals->suppressed_action_flags |= FLAG(_player_control_back_bit);
	return TEST_FLAG(
		globals->action_flags,
		_player_control_back_bit);
}

boolean player_control_action_test_action(
	void)
{
	struct player_control_globals_data *globals = player_control_globals;

	globals->action_test_flags |= FLAG(_player_control_action_bit);
	globals->suppressed_action_flags |= FLAG(_player_control_action_bit);
	return TEST_FLAG(
		globals->action_flags,
		_player_control_action_bit);
}

boolean player_control_action_test_jump(
	void)
{
	return TEST_FLAG(
		player_control_globals->action_flags,
		_player_control_jump_bit);
}

boolean player_control_action_test_primary_trigger(
	void)
{
	return TEST_FLAG(
		player_control_globals->action_flags,
		_player_control_primary_trigger_bit);
}

boolean player_control_action_test_grenade_trigger(
	void)
{
	return TEST_FLAG(
		player_control_globals->action_flags,
		_player_control_grenade_trigger_bit);
}

boolean player_control_action_test_zoom(
	void)
{
	return TEST_FLAG(
		player_control_globals->action_flags,
		_player_control_zoom_bit);
}

boolean player_control_action_test_look_relative_left(
	void)
{
	return TEST_FLAG(
		player_control_globals->action_flags,
		_player_control_look_relative_left_bit);
}

boolean player_control_action_test_look_relative_right(
	void)
{
	return TEST_FLAG(
		player_control_globals->action_flags,
		_player_control_look_relative_right_bit);
}

boolean player_control_action_test_look_relative_up(
	void)
{
	return TEST_FLAG(
		player_control_globals->action_flags,
		_player_control_look_relative_up_bit);
}

boolean player_control_action_test_look_relative_down(
	void)
{
	return TEST_FLAG(
		player_control_globals->action_flags,
		_player_control_look_relative_down_bit);
}

boolean player_control_action_test_move_relative_all_directions(
	void)
{
	return !(~player_control_globals->action_flags &
		_player_control_move_relative_all_directions_flags);
}

boolean player_control_action_test_look_relative_all_directions(
	void)
{
	return !(~player_control_globals->action_flags &
		_player_control_look_relative_all_directions_flags);
}

/* The actions the scripts test for (player_control_action_test_*) that a
player's unit control, turning, sticks and trigger show. A local player's
come from its input blob; in network co-op the host's scripts count a
client's too (port/linux/game/network_distributed.c), so Pillar of
Autumn's tutorial goes on for whichever player does what it asks. */
void player_control_action_test_note(
	unsigned long unit_control_flags,
	real_euler_angles2d const *facing_delta,
	real_vector2d const *throttle,
	real primary_trigger)
{
	struct player_control_globals_data *globals = player_control_globals;

	if (TEST_FLAG(unit_control_flags, _unit_control_action_bit))
	{
		globals->action_flags |= FLAG(_player_control_action_bit);
	}
	if (TEST_FLAG(unit_control_flags, _unit_control_jump_bit))
	{
		globals->action_flags |= FLAG(_player_control_jump_bit);
	}
	if (TEST_FLAG(unit_control_flags, _unit_control_throw_grenade_bit))
	{
		globals->action_flags |= FLAG(_player_control_grenade_trigger_bit);
	}
	if (primary_trigger > 0.f)
	{
		globals->action_flags |= FLAG(_player_control_primary_trigger_bit);
	}

	if (facing_delta->pitch > 0.f)
	{
		globals->action_flags |= FLAG(_player_control_look_relative_up_bit);
	}
	else if (facing_delta->pitch < 0.f)
	{
		globals->action_flags |= FLAG(_player_control_look_relative_down_bit);
	}
	if (facing_delta->yaw > 0.f)
	{
		globals->action_flags |= FLAG(_player_control_look_relative_left_bit);
	}
	else if (facing_delta->yaw < 0.f)
	{
		globals->action_flags |= FLAG(_player_control_look_relative_right_bit);
	}
	if (throttle->i > 0.f)
	{
		globals->action_flags |= FLAG(_player_control_move_relative_forward_bit);
	}
	else if (throttle->i < 0.f)
	{
		globals->action_flags |= FLAG(_player_control_move_relative_backward_bit);
	}
	if (throttle->j > 0.f)
	{
		globals->action_flags |= FLAG(_player_control_move_relative_right_bit);
	}
	else if (throttle->j < 0.f)
	{
		globals->action_flags |= FLAG(_player_control_move_relative_left_bit);
	}
}

/* the platform layer's (port/linux/src/port_config.c) */
int config_boolean(const char *name);

static void player_control_action_test_check_reset_input_blob(
	struct input_blob *input)
{
	struct player_control_globals_data *globals;

	/* port: debug.skip_cinematics skips each cinematic in a local game, as the
	player's button does where it can be skipped, else running it at
	sixteen times its speed (main_skip), so that tests reach play at once */
	if (cinematic_in_progress() && config_boolean("debug.skip_cinematics") &&
		game_connection() == _game_connection_local && !network_coop_active())
	{
		if (cinematic_can_be_skipped())
			main_skip_cinematic();
		else
			main_skip(15);
	}
	if (input->accept && (cinematic_can_be_skipped() || network_coop_skip_offered()))
	{
		/* port: in network co-op the players vote to skip (network_coop.c) */
		if (!network_coop_vote_skip())
			main_skip_cinematic();
	}

	player_control_action_test_note(input->unit_control_flags, &input->facing_delta, &input->throttle,
		input->primary_trigger);
	globals = player_control_globals;
	if (input->accept)
	{
		globals->action_flags |= FLAG(_player_control_accept_bit);
	}
	if (input->back)
	{
		globals->action_flags |= FLAG(_player_control_back_bit);
	}
	/* port: (Zoom In and Zoom Out a zoom too, for the scripts' tests of it) */
	if (input->player_control_flags & PLAYER_CONTROL_INPUT_ZOOM_FLAGS)
	{
		globals->action_flags |= FLAG(_player_control_zoom_bit);
	}

	if (!TEST_FLAG(globals->action_test_flags, _player_control_action_bit))
	{
		if (!TEST_FLAG(globals->suppressed_action_flags, _player_control_action_bit))
		{
			goto check_accept;
		}
		SET_FLAG(
			globals->suppressed_action_flags,
			_player_control_action_bit,
			TEST_FLAG(input->unit_control_flags, _unit_control_action_bit));
	}
	SET_FLAG(input->unit_control_flags, _unit_control_action_bit, FALSE);

check_accept:
	if (!controls_swapped)
	{
		if (!TEST_FLAG(globals->action_test_flags, _player_control_accept_bit))
		{
			if (!TEST_FLAG(globals->suppressed_action_flags, _player_control_accept_bit))
			{
				goto check_back_unswapped;
			}
			SET_FLAG(
				globals->suppressed_action_flags,
				_player_control_accept_bit,
				TEST_FLAG(input->unit_control_flags, _unit_control_action_bit));
		}
		SET_FLAG(input->unit_control_flags, _unit_control_action_bit, FALSE);

	check_back_unswapped:
		if (!TEST_FLAG(globals->action_test_flags, _player_control_back_bit))
		{
			if (!TEST_FLAG(globals->suppressed_action_flags, _player_control_back_bit))
			{
				return;
			}
			SET_FLAG(
				globals->suppressed_action_flags,
				_player_control_back_bit,
				TEST_FLAG(input->player_control_flags, _player_control_rotate_weapons_bit));
		}
		SET_FLAG(input->player_control_flags, _player_control_rotate_weapons_bit, FALSE);
	}
	else
	{
		if (!TEST_FLAG(globals->action_test_flags, _player_control_accept_bit))
		{
			if (!TEST_FLAG(globals->suppressed_action_flags, _player_control_accept_bit))
			{
				goto check_back_swapped;
			}
			SET_FLAG(
				globals->suppressed_action_flags,
				_player_control_accept_bit,
				TEST_FLAG(input->unit_control_flags, _unit_control_jump_bit));
		}
		SET_FLAG(input->unit_control_flags, _unit_control_jump_bit, FALSE);

	check_back_swapped:
		if (!TEST_FLAG(globals->action_test_flags, _player_control_back_bit))
		{
			if (!TEST_FLAG(globals->suppressed_action_flags, _player_control_accept_bit))
			{
				return;
			}
			SET_FLAG(
				globals->suppressed_action_flags,
				_player_control_accept_bit,
				TEST_FLAG(input->player_control_flags, _player_control_rotate_grenades_bit));
		}
		SET_FLAG(input->player_control_flags, _player_control_rotate_grenades_bit, FALSE);
	}

	return;
}

void player_control_initialize_for_new_map(
	void)
{
	short local_player_index;

	player_control_globals->action_test_flags = 0;
	player_control_globals->action_flags = 0;
	player_control_globals->suppressed_action_flags = 0;
	player_control_globals->flags = 0;

	for (local_player_index = 0;
		local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS;
		local_player_index++)
	{
		struct game_globals_player_control *constants = TAG_BLOCK_GET_ELEMENT(
			&scenario_get_game_globals()->player_control,
			0,
			struct game_globals_player_control);

		player_control_new_unit(local_player_index, NONE);
		if (player_look_pitch_rate[local_player_index] == 0.f)
		{
			player_look_pitch_rate[local_player_index] =
				constants->look_default_pitch_rate;
		}
		if (player_look_yaw_rate[local_player_index] == 0.f)
		{
			player_look_yaw_rate[local_player_index] =
				constants->look_default_yaw_rate;
		}
	}
	return;
}

void player_control_permanent_impulse(
	short local_player_index,
	real_euler_angles2d const *delta)
{
	match_assert("c:\\halo\\SOURCE\\game\\player_control.c", 0x467, delta);
	player_control_modify_desired_angles(
		local_player_index,
		delta->yaw,
		delta->pitch);
	return;
}

/* ---------- private code */

static void player_control_modify_desired_angles(
	short local_player_index,
	real delta_yaw,
	real delta_pitch)
{
	struct player_control *player = player_control_get(local_player_index);
	struct game_globals_player_control *constants = TAG_BLOCK_GET_ELEMENT(
		&scenario_get_game_globals()->player_control,
		0,
		struct game_globals_player_control);
	struct player_control_unit_camera_info camera_info;
	real pitch_minimum = -DEGREES_TO_RADIANS(85.5f);
	real pitch_maximum = DEGREES_TO_RADIANS(85.5f);

	match_assert(
		"c:\\halo\\SOURCE\\game\\player_control.c",
		0x494,
		valid_euler_angles2d(&player->desired_angles));
	player_control_get_unit_camera_info(local_player_index, &camera_info);

	player->desired_angles.yaw += delta_yaw;
	if (camera_info.seat_index != NONE)
	{
		struct unit_datum *unit = unit_get(camera_info.unit_index);
		struct unit_definition *definition = unit_definition_get(unit->definition_index);
		struct unit_seat *seat = TAG_BLOCK_GET_ELEMENT(
			&definition->unit.seats,
			camera_info.seat_index,
			struct unit_seat);

		if (seat->yaw_minimum != 0.f || seat->yaw_maximum != 0.f)
		{
			struct object_marker marker;
			real_euler_angles2d marker_angles;
			real yaw_minimum;
			real yaw_maximum;
			real arc;
			real to_maximum;
			real to_minimum;

			object_get_marker_by_name(
				camera_info.unit_index,
				seat->marker_name,
				&marker,
				1);
			euler_angles2d_from_vector3d(&marker_angles, &marker.matrix.forward);
			yaw_minimum = marker_angles.yaw + seat->yaw_minimum;
			yaw_maximum = marker_angles.yaw + seat->yaw_maximum;
			arc = signed_angular_difference(yaw_minimum, yaw_maximum);
			to_maximum = signed_angular_difference(player->desired_angles.yaw, yaw_maximum);
			to_minimum = signed_angular_difference(yaw_minimum, player->desired_angles.yaw);
			if (arc < 0.f)
			{
				arc += _pi * 2.f;
			}

			if (!(to_maximum >= 0.f && to_maximum < arc) &&
				!(to_minimum >= 0.f && to_minimum < arc))
			{
				if (fabs(to_minimum) < fabs(to_maximum))
				{
					player->desired_angles.yaw = yaw_minimum;
				}
				else
				{
					player->desired_angles.yaw = yaw_maximum;
				}
			}
		}
	}

	while (player->desired_angles.yaw < 0.f)
	{
		player->desired_angles.yaw += _pi * 2.f;
	}
	while (player->desired_angles.yaw > _pi * 2.f)
	{
		player->desired_angles.yaw -= _pi * 2.f;
	}

	if (camera_info.camera)
	{
		struct unit_datum *unit = unit_get(camera_info.unit_index);
		real pitch_autolevel = camera_info.camera->pitch_autolevel;

		if (camera_info.camera->pitch_maximum != 0.f ||
			camera_info.camera->pitch_minimum != 0.f)
		{
			pitch_minimum = camera_info.camera->pitch_minimum;
			pitch_maximum = camera_info.camera->pitch_maximum;

			if (camera_info.seat_index != NONE && unit->object.up.k > 0.2f)
			{
				real_euler_angles2d look_angles;
				real_vector3d look_vector;
				real tilt;

				look_angles.yaw = player->desired_angles.yaw;
				look_angles.pitch = 0.f;
				vector3d_from_euler_angles2d(&look_vector, &look_angles);
				tilt = _pi / 2.f - angle_between_vectors3d(&look_vector, &unit->object.up);
				pitch_minimum -= tilt;
				pitch_maximum -= tilt;
				pitch_autolevel -= tilt;
			}

			pitch_minimum = PIN(
				pitch_minimum,
				-DEGREES_TO_RADIANS(85.5f),
				DEGREES_TO_RADIANS(85.5f));
			pitch_maximum = PIN(
				pitch_maximum,
				-DEGREES_TO_RADIANS(85.5f),
				DEGREES_TO_RADIANS(85.5f));
		}

		if (pitch_autolevel != 0.f || player->use_autolevel)
		{
			real error = fabs(player->desired_angles.pitch - pitch_autolevel) * 0.63661975f;

			match_assert_valid_real(
				"c:\\halo\\SOURCE\\game\\player_control.c",
				0x4F2,
				player->desired_angles.pitch);
			error *= player_control_angle_step_ticks;
			if (pitch_autolevel != 0.f)
			{
				interpolate_scalar(
					&player->desired_angles.pitch,
					pitch_autolevel,
					error * 0.08f * magnitude3d(&unit->object.translational_velocity));
			}
			else
			{
				interpolate_scalar(
					&player->desired_angles.pitch,
					pitch_autolevel,
					error * constants->look_autolevel_scale *
						magnitude3d(&unit->object.translational_velocity));
			}
			match_assert_valid_real(
				"c:\\halo\\SOURCE\\game\\player_control.c",
				0x4FD,
				player->desired_angles.pitch);
		}
	}

	interpolate_scalar(&player->pitch_minimum, pitch_minimum, _pi / 256.f * player_control_angle_step_ticks);
	interpolate_scalar(&player->pitch_maximum, pitch_maximum, _pi / 256.f * player_control_angle_step_ticks);

	player->desired_angles.pitch += delta_pitch;
	player->desired_angles.pitch = PIN(
		player->desired_angles.pitch,
		player->pitch_minimum,
		player->pitch_maximum);
	/* port: the local camera and the passenger's weapon share the aiming bounds */
	passenger_camera_clamp_facing(local_player_index, &player->desired_angles);

	return;
}

/* ---------- the simulation's sub-steps (port) */

/* At 60 and 120 Hz each tick runs 2 or 4 sub-steps after the objects'
update (port/linux/game/sim_rate.h), in which what the players feel in their
hands moves in smaller steps. The first is the tick's own: the players'
units took this frame's input at the tick's start (players_update_before_
game), as at 30. Each later one reads the controller again at its own start
(input_abstraction_port_substep_state) and gives the player's unit what has
changed since the reading before it, before the sub-step's later slots
(the units, the bipeds, the weapons) run:

- the controls that are held (the crouch and the jump, the triggers and the
  grenade): the units' and bipeds' own updates make a jump, a shot or a
  throw of them, as they do of a tick's, so a press is seen as it goes down
  and once (player_control_substep_pressed_flags names the presses of the
  running sub-step);
- the movement (the throttle) and the fire control's pull;
- the facing: the stick's turn (the frame turned the player by its reading
  for the whole tick: a sub-step whose reading turns otherwise adds the
  difference for its share of the tick) and the scripted player's aim, taken
  at its time.

The clock runs each sub-step when its time has come (game_time.c), so a
tick's sub-steps are spread over the frames: at 120 on a display of 120 Hz,
one a frame. The devices are read once a frame (input_abstraction_update,
and player_control_update turns the facing by the frame's reading for the
frame's time). A sub-step that is the first of its frame
(sim_substep_first_of_frame) takes that frame's reading: the controls held
and the movement that differ from the last given (from the tick's own
input, the reading of the frame that began the tick, if no later sub-step
has run), and the facing the frames have turned since the unit was given it
last. One after it in the same frame (a frame slower than a sub-step) reads
again as above, the scripted player at its own time.

The one-shot controls (the action and reload, the flashlight, equipment,
the weapon and grenade switches and the zoom) stay the tick's: a frame's
press reaches one tick, latched until it is let go (player_queues_new.c).
Nothing is counted here (the autolevel's and the look acceleration's are the
frame's). A network game of other machines has one sub-step a tick, so
nothing here runs, as in a game at 30, but for an OpenH1 game at 60 or 120:
there each local player's sub-steps are read as here, and what each gave the
unit goes to the other machines, which give the player's unit the same in
the same sub-steps (network_substeps.c). */

/* the unit controls a sub-step's reading changes */
#define PLAYER_CONTROL_SUBSTEP_HELD_FLAGS ( \
	FLAG(_unit_control_crouch_modifier_bit) | \
	FLAG(_unit_control_jump_bit) | \
	FLAG(_unit_control_weapon_primary_trigger_bit) | \
	FLAG(_unit_control_weapon_secondary_trigger_bit) | \
	FLAG(_unit_control_throw_grenade_bit))

/* what a reading of the controller makes of the player's held controls,
movement and the stick's turn a tick */
struct player_control_substep_reading
{
	unsigned long held_flags;
	real_vector2d throttle;
	real primary_trigger;
	real_euler_angles2d look;
};

/* each local player's this tick (not of the game state: a tick's sub-steps
begin from the tick's input, and nothing of them is kept past it) */
static struct player_control_substep_player
{
	/* a sub-step past the first has run this tick, for this unit */
	boolean begun;
	long unit_index;
	/* the frame's reading, and the last sub-step's */
	struct player_control_substep_reading frame;
	struct player_control_substep_reading last;
	/* the controls that went down in the running sub-step */
	unsigned long pressed_flags;
	/* The clock spreads a tick's sub-steps over the frames (game_time.c): a
	sub-step after the tick's first may run on a later frame, which read the
	devices again and turned the facing by its own reading
	(player_control_update). The reading of the frame that began the tick
	(what the tick's own input was), for this unit, and the facing the unit
	was given last. */
	boolean tick_frame_valid;
	long tick_frame_unit_index;
	struct player_control_substep_reading tick_frame;
	boolean given_valid;
	real_euler_angles2d given_angles;
} player_control_substep_players[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];

/* as get_local_player_input_blob reads a controller's game input state:
its held controls, movement and pull (pull: how far the fire control is
pulled), and the stick's turn a tick, with the frame's zoom, stun, look
acceleration and magnetism (whose pull towards a target the frame's turn
has: a sub-step turns by a difference of two readings, where it cancels) */
static void player_control_substep_read(
	short local_player_index,
	struct player_datum const *player,
	struct game_input_state const *input_state,
	real pull,
	struct player_control_substep_reading *reading)
{
	struct player_control *control = player_control_get(local_player_index);
	struct game_globals_player_control *constants = TAG_BLOCK_GET_ELEMENT(
		&scenario_get_game_globals()->player_control,
		0,
		struct game_globals_player_control);
	struct biped_datum *biped = biped_try_and_get(player->unit_index);
	byte effective_buttons[NUMBER_OF_ACTION_CONTROL_BUTTONS];
	long button_index;
#ifdef HALO_VR
	extern int halo_vr_crouch(void);
	boolean vr_physical_crouch = local_player_index == 0 &&
		(halo_vr_crouch() & 1 /* HALO_VR_CROUCH_PHYSICAL */);
#endif

	for (button_index = 0; button_index < NUMBER_OF_ACTION_CONTROL_BUTTONS; button_index++)
	{
		effective_buttons[button_index] =
			TEST_FLAG(control->inhibited_button_bit_vector, button_index) ? 0 : input_state->buttons[button_index];
	}
	reading->held_flags = 0;
	reading->throttle.i = input_state->forward_movement;
	reading->throttle.j = input_state->strafe;
	if (biped &&
		(controls_enable_crouch ||
#ifdef HALO_VR
		vr_physical_crouch ||
#endif
		TEST_FLAG(biped->biped.flags, _biped_airborne_bit) ||
		magnitude_squared2d(&reading->throttle) < 0.98f * 0.98f))
	{
		SET_FLAG(reading->held_flags, _unit_control_crouch_modifier_bit, effective_buttons[_button_crouch]);
	}
	SET_FLAG(reading->held_flags, _unit_control_weapon_primary_trigger_bit, effective_buttons[_button_fire]);
	SET_FLAG(reading->held_flags, _unit_control_throw_grenade_bit, effective_buttons[_button_throw_grenade]);
	SET_FLAG(reading->held_flags, _unit_control_weapon_secondary_trigger_bit, effective_buttons[_button_throw_grenade]);
	SET_FLAG(reading->held_flags, _unit_control_jump_bit, effective_buttons[_button_jump]);
	reading->primary_trigger = effective_buttons[_button_fire] ? pull : 0.f;
	if (magnitude_squared2d(&reading->throttle) > 1.f)
	{
		real scale = 1.f / square_root(magnitude_squared2d(&reading->throttle));

		reading->throttle.i *= scale;
		reading->throttle.j *= scale;
	}

	reading->look.yaw = 0.f;
	reading->look.pitch = 0.f;
	if (player_control_camera_control_is_active())
	{
		real look_yaw_rate;
		real look_pitch_rate;
		real clamped_yaw;
		real clamped_pitch;
		boolean accelerating;

		player_control_look_rates(local_player_index, player->unit_index, &look_yaw_rate, &look_pitch_rate);
		accelerating = player_control_stick_look(constants, player->local_player_index, input_state,
			look_yaw_rate, look_pitch_rate, &reading->look, &clamped_yaw, &clamped_pitch);
		player_control_stick_zoom_look(player->local_player_index, player->unit_index, control->zoom_level,
			&reading->look);
		player_control_scale_look(player->unit_index, control->zoom_level, &reading->look);
		if (accelerating && constants->look_acceleration_time > 0.f)
		{
			reading->look.yaw *= player_control_look_acceleration(constants, control,
				player->local_player_index);
		}
		if (player_magnetism_flag && control->magnetism_level > 0.f)
		{
			real input_scale = 1.f - control->magnetism_level * PIN(constants->magnetism_friction, 0.f, 1.f);

			reading->look.yaw *= input_scale;
			reading->look.pitch *= input_scale;
		}
	}
	return;
}

/* a local player whose unit a sub-step's reading moves: the player, or NONE
(none or one without a controller, input taken away; split screen, a network
game of one machine, is this machine's alone: sim_rate_follows_setting; a
network game of other machines only an OpenH1 game of several sub-steps a
tick, whose sub-steps go to the other machines: network_substeps_active) */
static long player_control_substep_player_index(
	short local_player_index)
{
	long player_index = local_player_get_player_index(local_player_index);
	struct player_datum *player;
	short gamepad_index;

	/* port: (nor in a demo's playback, whose units' controls are the
	recording's: port/linux/game/demo.c) */
	if ((!sim_rate_follows_setting() && !network_substeps_active()) || player_index == NONE || demo_playing())
		return NONE;
	player = player_get(player_index);
	gamepad_index = player->local_player_index;
	if (player->unit_index == NONE || gamepad_index == NONE || !input_has_gamepad(gamepad_index) ||
		!unit_controllable(player->unit_index) || players_globals->input_disabled ||
		director_inhibited_input(local_player_index) ||
		player_control_port_menu_has_controller(local_player_index))
	{
		return NONE;
	}
	return player_index;
}

/* a local player's first sub-step of a tick of several: the reading of the
frame that began the tick, the tick's own input, and the facing that input
gave the unit (players_update_before_game), for the sub-steps that run on
later frames (game_time.c) */
static void player_control_substep_tick_begun(
	short local_player_index)
{
	struct player_control_substep_player *substep = &player_control_substep_players[local_player_index];
	long player_index = player_control_substep_player_index(local_player_index);
	struct player_datum *player;

	substep->tick_frame_valid = FALSE;
	substep->given_valid = FALSE;
	if (player_index == NONE)
		return;
	player = player_get(player_index);
	player_control_substep_read(local_player_index, player, input_abstraction_get_input_state(player->local_player_index),
		input_abstraction_port_primary_trigger(player->local_player_index), &substep->tick_frame);
	substep->tick_frame_unit_index = player->unit_index;
	substep->tick_frame_valid = TRUE;
	substep->given_angles = player_control_get(local_player_index)->desired_angles;
	substep->given_valid = TRUE;
	return;
}

/* a local player's sub-step past the tick's first */
static void player_control_substep_player(
	short local_player_index)
{
	struct player_control_substep_player *substep = &player_control_substep_players[local_player_index];
	struct player_control *control = player_control_get(local_player_index);
	long player_index = player_control_substep_player_index(local_player_index);
	struct player_control_substep_reading reading;
	struct game_input_state input_state;
	struct player_datum *player;
	struct unit_datum *unit;
	real_euler_angles2d facing;
	unsigned long changed;
	short gamepad_index;
	boolean first_of_frame;
	boolean turned;
	real pull;

	substep->pressed_flags = 0;
	if (player_index == NONE)
		return;
	player = player_get(player_index);
	gamepad_index = player->local_player_index;
	/* (the first sub-step of a frame that read the devices again since the
	sub-step before: the tick's sub-steps spread over the frames) */
	first_of_frame = sim_substep_first_of_frame();
	if (!substep->begun || substep->unit_index != player->unit_index)
	{
		player_control_substep_read(local_player_index, player, input_abstraction_get_input_state(gamepad_index),
			input_abstraction_port_primary_trigger(gamepad_index), &substep->frame);
		/* (on a later frame than the tick's first, what has changed since the
		tick's own input is this sub-step's) */
		substep->last = first_of_frame && substep->tick_frame_valid &&
			substep->tick_frame_unit_index == player->unit_index ? substep->tick_frame : substep->frame;
		substep->unit_index = player->unit_index;
		substep->begun = TRUE;
	}
	else if (first_of_frame)
	{
		/* (a later frame's reading, by which that frame turned the facing
		already: player_control_update) */
		player_control_substep_read(local_player_index, player, input_abstraction_get_input_state(gamepad_index),
			input_abstraction_port_primary_trigger(gamepad_index), &substep->frame);
	}

	/* (the scripted player's aim, at its time, turns the facing here; the
	frames since the facing was given last, the player's own turn) */
	facing = substep->given_valid ? substep->given_angles : control->desired_angles;
	if (input_abstraction_port_substep_state(gamepad_index, &input_state, &pull))
		player_control_substep_read(local_player_index, player, &input_state, pull, &reading);
	else
		reading = substep->frame;

	unit = unit_get(player->unit_index);
	changed = (reading.held_flags ^ substep->last.held_flags) & PLAYER_CONTROL_SUBSTEP_HELD_FLAGS;
	/* port: (a hijack's leap or throw holds the unit's controls as the tick
	gave them: port/linux/game/vehicle_hijack.c) */
	if (vehicle_hijack_unit_held(player->unit_index))
	{
		changed = 0;
		reading.throttle = substep->last.throttle;
		reading.primary_trigger = substep->last.primary_trigger;
	}
	substep->pressed_flags = reading.held_flags & changed;
	unit->unit.control_flags = (word)((unit->unit.control_flags & ~changed) | (reading.held_flags & changed));
	if (reading.throttle.i != substep->last.throttle.i || reading.throttle.j != substep->last.throttle.j)
	{
		unit->unit.throttle.i = reading.throttle.i;
		unit->unit.throttle.j = reading.throttle.j;
		unit->unit.throttle.k = 0.f;
	}
	if (reading.primary_trigger != substep->last.primary_trigger)
		unit->unit.primary_trigger = reading.primary_trigger;
	if (!director_inhibited_facing(local_player_index) &&
		(reading.look.yaw != substep->frame.look.yaw || reading.look.pitch != substep->frame.look.pitch))
	{
		/* (no autolevel nor pitch limits' easing: the frame's) */
		player_control_angle_step_ticks = 0.f;
		player_control_modify_desired_angles(
			local_player_index,
			sim_per_substep(reading.look.yaw - substep->frame.look.yaw),
			sim_per_substep(reading.look.pitch - substep->frame.look.pitch));
		player_control_angle_step_ticks = 1.f;
	}
	turned = control->desired_angles.yaw != facing.yaw || control->desired_angles.pitch != facing.pitch;
	if (turned)
	{
		real_vector3d aiming_vector;

		player_aiming_vector_from_facing(player_index, &aiming_vector, &control->desired_angles);
		unit->unit.desired_aiming_vector = aiming_vector;
		unit->unit.desired_facing_vector = aiming_vector;
		unit->unit.desired_looking_vector = aiming_vector;
	}
	/* (what the unit was given, for the other machines of an OpenH1 game:
	network_substeps.c) */
	network_substeps_local_given(player_index, player->unit_index, sim_substep_index(), sim_substep_count(),
		&control->desired_angles, turned);
	substep->given_angles = control->desired_angles;
	substep->given_valid = TRUE;
	substep->last = reading;
	return;
}

/* the fast phase's first slot (_sim_substep_player_control) */
static void player_control_substep(
	short substep_index,
	short substep_count,
	real seconds)
{
	short local_player_index;

	(void)seconds;
	/* port: the units' controls as the sub-step begins, for the demo
	(port/linux/game/demo.c) */
	demo_substep_begin(substep_index);
	for (local_player_index = 0; local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		if (substep_index == 0)
		{
			/* (the tick's own input) */
			player_control_substep_players[local_player_index].begun = FALSE;
			player_control_substep_players[local_player_index].pressed_flags = 0;
			if (substep_count > 1)
				player_control_substep_tick_begun(local_player_index);
		}
		else
		{
			player_control_substep_player(local_player_index);
		}
	}
	/* (an OpenH1 game's other players: their sub-steps as their machines
	gave them, network_substeps.c) */
	if (substep_index == 0)
		network_substeps_tick_begun(substep_count);
	else
		network_substeps_replay(substep_index, substep_count);
	/* port: and as it ends: recorded, or a demo's put on them */
	demo_substep_end(substep_index, substep_count);
	return;
}

/* port: the controls of a player's unit that went down in the running
sub-step past a tick's first (sim_rate.h): a press seen there, once; 0 for
the first (the tick's own: its presses are the tick's) and outside the fast
phase, and for a unit no local player controls */
unsigned long player_control_substep_pressed_flags(
	long unit_index)
{
	short local_player_index;

	if (unit_index == NONE || sim_substep_index() == NONE)
		return 0;
	/* port: (a demo's playback's, as recorded: port/linux/game/demo.c) */
	if (demo_playing())
		return demo_playback_pressed_flags(unit_index);
	for (local_player_index = 0; local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		struct player_control_substep_player const *substep = &player_control_substep_players[local_player_index];

		if (substep->begun && substep->unit_index == unit_index)
			return substep->pressed_flags;
	}
	/* (another machine's player's, replayed: network_substeps.c) */
	return network_substeps_pressed_flags(unit_index);
}
