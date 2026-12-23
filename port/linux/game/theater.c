/*
THEATER.C

Halo 3-style Theater playback controller, 3-mode camera system, player POV
switcher, timeline scrubber HUD, and Photo Mode handoff over GOAT H1's
deterministic demo playback (port/linux/game/demo.c).

Camera modes (cycle with C / Backspace / Gamepad Y):
  0. 1ST PERSON  - exact recorded player/bot eyes (local player uses authentic
                   Halo first-person view & weapon; other players/bots render
                   from their live unit eye position and look vector)
  1. 3RD PERSON  - smooth damped orbit camera around the selected player/bot
                   (mouse / right-stick orbit, wheel / Z/X zoom)
  2. FREE CAM    - smooth damped 6DOF flying camera seeded from the current
                   camera with zero jump (WASD / LS move, E/Q or R/F or RT/LT
                   vertical, Shift fast, Alt slow, wheel / Z/X FOV)

Player POV cycling (Tab / Shift+Tab / LB / RB) switches across every active
player and bot in the recorded match.
*/

#include "cseries.h"
#include "camera/observer.h"
#include "game/game.h"
#include "game/players.h"
#include "interface/interface.h"
#include "interface/ui_widget.h"
#include "main/console.h"
#include "objects/objects.h"
#include "physics/collisions.h"
#include "rasterizer/rasterizer.h"
#include "render/render.h"
#include "render/render_cameras.h"
#include "sound/sound_manager.h"
#include "text/draw_string.h"
#include "text/font_group.h"
#include "units/units.h"

#include "demo.h"
#include "network_chat.h"
#include "photo_mode.h"
#include "theater.h"
#include "../include/halo_keyboard.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

unsigned long long SDL_GetTicksNS(void);
void platform_log(char const *format, ...);
void draw_quad(rectangle2d *rectangle, pixel32 color);

#define THEATER_PI 3.14159265358979323846f
#define THEATER_DEG_TO_RAD (THEATER_PI / 180.0f)
#define THEATER_RAD_TO_DEG (180.0f / THEATER_PI)
#define THEATER_PITCH_LIMIT (88.0f * THEATER_DEG_TO_RAD)
#define THEATER_FOV_MIN 20.0f
#define THEATER_FOV_MAX 120.0f
#define THEATER_ORBIT_MIN 0.65f
#define THEATER_ORBIT_MAX 6.0f
#define THEATER_ORBIT_DEFAULT 1.65f
#define THEATER_FREE_BASE_SPEED 3.2f
#define THEATER_MOUSE_SENS 0.0022f
#define THEATER_STICK_SENS 2.1f
#define THEATER_DAMPING 16.0f
#define THEATER_TOAST_NS 2200000000ULL

enum
{
	_theater_camera_first_person = 0,
	_theater_camera_third_person = 1,
	_theater_camera_free = 2,
	NUMBER_OF_THEATER_CAMERA_MODES = 3
};

static real const theater_speeds[] = { 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f };
#define THEATER_DEFAULT_SPEED_INDEX 3

static struct
{
	boolean session_active;
	boolean hud_hidden;
	boolean user_paused;
	boolean gamepad_used;
	int camera_mode;
	int speed_index;

	/* Followed player datum index (NONE = first local/valid player) */
	long followed_player_index;
	char followed_name[32];

	/* 3rd-person orbit state */
	float orbit_yaw;
	float orbit_pitch;
	float orbit_dist;
	boolean orbit_seeded;
	real_point3d orbit_focus;
	boolean orbit_focus_valid;

	/* Free-cam 6DOF state */
	real_point3d free_pos;
	float free_yaw;
	float free_pitch;
	float free_target_yaw;
	float free_target_pitch;
	float free_fov_deg;
	boolean free_seeded;
	real_vector3d free_vel;

	/* Last rendered camera pose (used for zero-jump Free Cam seeding) */
	real_point3d last_cam_pos;
	real_vector3d last_cam_fwd;
	float last_cam_hfov_deg;
	boolean last_cam_valid;

	/* Input edge tracking */
	unsigned long long last_ns;
	boolean needs_edge_sync;
	boolean was_in_photo_mode;
	int prev_play_pause;
	int prev_seek_back;
	int prev_seek_forward;
	int prev_speed_down;
	int prev_speed_up;
	int prev_step_tick;
	int prev_bookmark_prev;
	int prev_bookmark_next;
	int prev_camera_cycle;
	int prev_player_prev;
	int prev_player_next;
	int prev_hide_hud;

	/* Short status toast */
	unsigned long long toast_until_ns;
	char toast_text[96];
} theater;

/* ---------- math helpers */

static float theater_clamp(float v, float lo, float hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

static void theater_basis(float yaw, float pitch, real_vector3d *forward, real_vector3d *right, real_vector3d *up)
{
	float cy = cosf(yaw);
	float sy = sinf(yaw);
	float cp = cosf(pitch);
	float sp = sinf(pitch);

	forward->i = cp * cy;
	forward->j = cp * sy;
	forward->k = sp;

	right->i = sy;
	right->j = -cy;
	right->k = 0.0f;

	up->i = -sp * cy;
	up->j = -sp * sy;
	up->k = cp;
}

static void theater_toast(char const *text)
{
	if (!text)
		return;
	snprintf(theater.toast_text, sizeof(theater.toast_text), "%s", text);
	theater.toast_until_ns = SDL_GetTicksNS() + THEATER_TOAST_NS;
}

/* ---------- player list & POV helpers */

static void theater_player_name_utf8(struct player_datum const *player, short slot, char *out, unsigned long size)
{
	unsigned long n = 0;
	long i;

	if (player)
	{
		for (i = 0; i < 12 && player->name[i] && n + 1 < size; i++)
		{
			unsigned int c = (unsigned int)player->name[i];

			out[n++] = (c >= 32 && c < 127) ? (char)c : '?';
		}
	}
	out[n] = '\0';
	if (!out[0])
		snprintf(out, size, "Player %d", (int)slot + 1);
}

static long theater_collect_players(long *indices, long capacity)
{
	struct data_iterator iter;
	struct player_datum *player;
	long count = 0;

	if (!player_data)
		return 0;
	data_iterator_new(&iter, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iter)) != NULL && count < capacity)
		indices[count++] = iter.datum_index;
	return count;
}

static void theater_ensure_followed_player(void)
{
	long list[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	long count = theater_collect_players(list, (long)NUMBEROF(list));
	long i;
	struct player_datum *player;

	if (count <= 0)
	{
		theater.followed_player_index = NONE;
		snprintf(theater.followed_name, sizeof(theater.followed_name), "Player");
		return;
	}
	for (i = 0; i < count; i++)
	{
		if (list[i] == theater.followed_player_index)
		{
			player = player_try_and_get(list[i]);
			theater_player_name_utf8(player, (short)i, theater.followed_name, sizeof(theater.followed_name));
			return;
		}
	}
	/* Default to local player 0 if present, otherwise first player datum. */
	theater.followed_player_index = list[0];
	for (i = 0; i < count; i++)
	{
		player = player_try_and_get(list[i]);
		if (player && player->local_player_index == 0)
		{
			theater.followed_player_index = list[i];
			theater_player_name_utf8(player, (short)i, theater.followed_name, sizeof(theater.followed_name));
			return;
		}
	}
	player = player_try_and_get(theater.followed_player_index);
	theater_player_name_utf8(player, 0, theater.followed_name, sizeof(theater.followed_name));
}

static void theater_cycle_player(int delta)
{
	long list[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	long count = theater_collect_players(list, (long)NUMBEROF(list));
	long cur = 0;
	long i;
	long next;
	struct player_datum *player;
	char msg[96];

	if (count <= 1)
		return;
	for (i = 0; i < count; i++)
	{
		if (list[i] == theater.followed_player_index)
		{
			cur = i;
			break;
		}
	}
	next = (cur + delta + count) % count;
	theater.followed_player_index = list[next];
	theater.orbit_seeded = FALSE;
	player = player_try_and_get(theater.followed_player_index);
	theater_player_name_utf8(player, (short)next, theater.followed_name, sizeof(theater.followed_name));
	snprintf(msg, sizeof(msg), "POV: %s", theater.followed_name);
	theater_toast(msg);
}

static boolean theater_following_local_player(void)
{
	struct player_datum *player;

	if (theater.followed_player_index == NONE)
		return TRUE;
	player = player_try_and_get(theater.followed_player_index);
	return (player && player->local_player_index == 0) ? TRUE : FALSE;
}

static boolean theater_followed_unit_pose(real_point3d *eye, real_vector3d *look)
{
	struct player_datum *player;
	long unit_index;
	struct unit_datum *unit;
	float len;

	if (theater.followed_player_index == NONE)
		return FALSE;
	player = player_try_and_get(theater.followed_player_index);
	if (!player)
		return FALSE;
	unit_index = player->unit_index != NONE ? player->unit_index : player->dead_unit_index;
	if (unit_index == NONE || !unit_try_and_get(unit_index))
		return FALSE;
	unit = unit_get(unit_index);
	if (player->unit_index != NONE)
		unit_get_camera_position(unit_index, eye);
	else
	{
		object_get_origin(unit_index, eye);
		eye->z += 0.35f;
	}
	*look = unit->unit.looking_vector;
	len = sqrtf(look->i * look->i + look->j * look->j + look->k * look->k);
	if (len > 1.0e-4f)
	{
		look->i /= len;
		look->j /= len;
		look->k /= len;
	}
	else
	{
		look->i = 1.0f;
		look->j = 0.0f;
		look->k = 0.0f;
	}
	return TRUE;
}

/* ---------- session lifecycle & public queries */

static void theater_reset_session(void)
{
	memset(&theater, 0, sizeof(theater));
	theater.camera_mode = _theater_camera_first_person;
	theater.speed_index = THEATER_DEFAULT_SPEED_INDEX;
	theater.followed_player_index = NONE;
	theater.orbit_dist = THEATER_ORBIT_DEFAULT;
	theater.orbit_pitch = -0.22f;
	theater.free_fov_deg = 78.0f;
	theater.last_cam_hfov_deg = 78.0f;
	theater.last_ns = SDL_GetTicksNS();
}

int theater_active(void)
{
	return demo_playing() ? 1 : 0;
}

int theater_hud_hidden(void)
{
	return theater.hud_hidden ? 1 : 0;
}

int theater_wants_paused(void)
{
	return (demo_playing() && theater.user_paused) ? 1 : 0;
}

int theater_wants_neutral_perspective(void)
{
	if (!demo_playing())
		return 0;
	if (theater.camera_mode == _theater_camera_third_person ||
		theater.camera_mode == _theater_camera_free)
		return 1;
	if (theater.camera_mode == _theater_camera_first_person && !theater_following_local_player())
		return 1;
	return 0;
}

int theater_camera_override_active(void)
{
	return theater_wants_neutral_perspective();
}

int theater_suppress_game_hud(void)
{
	if (!demo_playing())
		return 0;
	if (theater.hud_hidden)
		return 1;
	return theater_wants_neutral_perspective();
}

void theater_toggle_hud(void)
{
	theater.hud_hidden = !theater.hud_hidden;
}

void theater_exit_to_browser(void)
{
	theater_menu_request_reopen();
	theater.session_active = FALSE;
	demo_playback_cancel();
}

void theater_exit_to_main_menu(void)
{
	theater.session_active = FALSE;
	demo_playback_cancel();
}

/* ---------- bookmark navigation */

static void theater_jump_bookmark(struct demo_playback_status const *st, int direction)
{
	long i;
	long best = NONE;
	char msg[64];

	if (!st || st->bookmark_count <= 0)
	{
		theater_toast("NO BOOKMARKS IN FILM");
		return;
	}
	if (direction > 0)
	{
		for (i = 0; i < st->bookmark_count; i++)
		{
			if (st->bookmarks[i] > st->ticks + TICKS_PER_SECOND)
			{
				best = st->bookmarks[i];
				break;
			}
		}
		if (best == NONE)
			best = st->bookmarks[0];
	}
	else
	{
		for (i = st->bookmark_count - 1; i >= 0; i--)
		{
			if (st->bookmarks[i] < st->ticks - TICKS_PER_SECOND)
			{
				best = st->bookmarks[i];
				break;
			}
		}
		if (best == NONE)
			best = st->bookmarks[st->bookmark_count - 1];
	}
	demo_playback_seek_to_tick(best > 2 * TICKS_PER_SECOND ? best - 2 * TICKS_PER_SECOND : 0);
	snprintf(msg, sizeof(msg), "BOOKMARK %ld:%02ld",
		(best / TICKS_PER_SECOND) / 60, (best / TICKS_PER_SECOND) % 60);
	theater_toast(msg);
}

/* ---------- per-frame update */

static void theater_seed_free_cam(void)
{
	real_vector3d fwd;

	if (theater.last_cam_valid)
	{
		theater.free_pos = theater.last_cam_pos;
		fwd = theater.last_cam_fwd;
		theater.free_fov_deg = theater_clamp(theater.last_cam_hfov_deg, THEATER_FOV_MIN, THEATER_FOV_MAX);
	}
	else
	{
		struct observer_result const *obs = observer_get_camera(0);

		if (obs)
		{
			theater.free_pos = obs->position;
			fwd = obs->forward;
		}
		else
		{
			theater.free_pos = *global_origin3d;
			fwd = *global_forward3d;
		}
		theater.free_fov_deg = 78.0f;
	}
	theater.free_yaw = atan2f(fwd.j, fwd.i);
	theater.free_pitch = asinf(theater_clamp(fwd.k, -0.999f, 0.999f));
	theater.free_target_yaw = theater.free_yaw;
	theater.free_target_pitch = theater.free_pitch;
	theater.free_vel.i = theater.free_vel.j = theater.free_vel.k = 0.0f;
	theater.free_seeded = TRUE;
}

void theater_update(boolean main_menu_loaded)
{
	struct halo_theater_input in;
	struct demo_playback_status st;
	unsigned long long now_ns;
	float dt, alpha;

	theater_menu_on_main_menu(main_menu_loaded);

	if (!demo_playing())
	{
		if (theater.session_active)
			theater_reset_session();
		return;
	}
	if (!theater.session_active)
	{
		theater_reset_session();
		theater.session_active = TRUE;
	}
	if (!demo_playback_get_status(&st) || !st.started)
		return;

	theater_ensure_followed_player();

	now_ns = SDL_GetTicksNS();
	dt = theater.last_ns ? (float)((double)(now_ns - theater.last_ns) * 1.0e-9) : (1.0f / 60.0f);
	theater.last_ns = now_ns;
	dt = theater_clamp(dt, 0.0001f, 0.05f);

	if (photo_mode_active() || ui_widgets_active() || console_is_active() || network_chat_typing())
	{
		theater.needs_edge_sync = TRUE;
		if (photo_mode_active())
			theater.was_in_photo_mode = TRUE;
		return;
	}

	halo_theater_input(&in);
	theater.gamepad_used = in.gamepad_used ? TRUE : FALSE;

	/* Re-sync sound pause after exiting Photo Mode (which unconditionally unpauses sound)
	 * and drain held edges after returning from menus / Photo Mode / console. */
	if (theater.was_in_photo_mode)
	{
		theater.was_in_photo_mode = FALSE;
		if (theater.user_paused || st.at_end)
			sound_pause(TRUE);
	}
	if (theater.needs_edge_sync)
	{
		theater.needs_edge_sync = FALSE;
		theater.prev_play_pause = in.play_pause;
		theater.prev_seek_back = in.seek_back;
		theater.prev_seek_forward = in.seek_forward;
		theater.prev_speed_down = in.speed_down;
		theater.prev_speed_up = in.speed_up;
		theater.prev_step_tick = in.step_tick;
		theater.prev_bookmark_prev = in.bookmark_prev;
		theater.prev_bookmark_next = in.bookmark_next;
		theater.prev_camera_cycle = in.camera_cycle;
		theater.prev_player_prev = in.player_prev;
		theater.prev_player_next = in.player_next;
		theater.prev_hide_hud = in.hide_hud;
		return;
	}

	/* Play / Pause */
	if (in.play_pause && !theater.prev_play_pause)
	{
		boolean next_paused = !st.paused;

		theater.user_paused = next_paused;
		demo_playback_set_paused(next_paused);
		theater_toast(next_paused ? "PAUSED" : "PLAYING");
	}

	/* Seek ±10s (Shift for ±30s) */
	if (in.seek_back && !theater.prev_seek_back)
	{
		long delta = in.fast ? -30 : -10;

		demo_playback_seek_delta(delta);
		theater_toast(in.fast ? "REWIND 30s" : "REWIND 10s");
	}
	if (in.seek_forward && !theater.prev_seek_forward)
	{
		long delta = in.fast ? 30 : 10;

		demo_playback_seek_delta(delta);
		theater_toast(in.fast ? "FORWARD 30s" : "FORWARD 10s");
	}

	/* Playback speed */
	if (in.speed_down && !theater.prev_speed_down && theater.speed_index > 0)
	{
		char msg[48];

		theater.speed_index--;
		demo_playback_set_speed(theater_speeds[theater.speed_index]);
		snprintf(msg, sizeof(msg), "SPEED %gX", (double)theater_speeds[theater.speed_index]);
		theater_toast(msg);
	}
	if (in.speed_up && !theater.prev_speed_up && theater.speed_index + 1 < (int)NUMBEROF(theater_speeds))
	{
		char msg[48];

		theater.speed_index++;
		demo_playback_set_speed(theater_speeds[theater.speed_index]);
		snprintf(msg, sizeof(msg), "SPEED %gX", (double)theater_speeds[theater.speed_index]);
		theater_toast(msg);
	}

	/* Single-tick step while paused (or jump next bookmark when playing on gamepad X) */
	if (in.step_tick && !theater.prev_step_tick)
	{
		if (st.paused)
		{
			theater.user_paused = TRUE;
			demo_playback_step_tick();
		}
		else if (in.gamepad_used)
		{
			theater_jump_bookmark(&st, 1);
		}
		else
		{
			theater.user_paused = TRUE;
			demo_playback_set_paused(TRUE);
			demo_playback_step_tick();
		}
	}

	/* Bookmark jumps */
	if (in.bookmark_prev && !theater.prev_bookmark_prev)
		theater_jump_bookmark(&st, -1);
	if (in.bookmark_next && !theater.prev_bookmark_next)
		theater_jump_bookmark(&st, 1);

	/* Hide / Show Theater HUD */
	if (in.hide_hud && !theater.prev_hide_hud)
		theater.hud_hidden = !theater.hud_hidden;

	/* Cycle camera mode: 1st Person -> 3rd Person Orbit -> Free Cam */
	if (in.camera_cycle && !theater.prev_camera_cycle)
	{
		static char const *const mode_names[] = { "CAMERA: 1ST PERSON", "CAMERA: 3RD PERSON ORBIT", "CAMERA: FREE CAM" };

		theater.camera_mode = (theater.camera_mode + 1) % NUMBER_OF_THEATER_CAMERA_MODES;
		if (theater.camera_mode == _theater_camera_free)
			theater_seed_free_cam();
		else if (theater.camera_mode == _theater_camera_third_person)
			theater.orbit_seeded = FALSE;
		theater_toast(mode_names[theater.camera_mode]);
	}

	/* Cycle followed player / bot */
	if (in.player_next && !theater.prev_player_next)
		theater_cycle_player(1);
	if (in.player_prev && !theater.prev_player_prev)
		theater_cycle_player(-1);

	/* Update camera controls for 3rd-Person Orbit or Free Cam */
	alpha = 1.0f - expf(-THEATER_DAMPING * dt);
	if (theater.camera_mode == _theater_camera_third_person)
	{
		real_point3d eye;
		real_vector3d look;

		if (!theater.orbit_seeded && theater_followed_unit_pose(&eye, &look))
		{
			theater.orbit_yaw = atan2f(look.j, look.i);
			theater.orbit_pitch = -0.22f;
			theater.orbit_focus = eye;
			theater.orbit_focus_valid = TRUE;
			theater.orbit_seeded = TRUE;
		}
		theater.orbit_yaw -= in.mouse_dx * THEATER_MOUSE_SENS + in.stick_rx * THEATER_STICK_SENS * dt;
		theater.orbit_pitch = theater_clamp(
			theater.orbit_pitch - in.mouse_dy * THEATER_MOUSE_SENS + in.stick_ry * THEATER_STICK_SENS * dt,
			-1.35f, 1.35f);
		if (in.wheel != 0.0f)
			theater.orbit_dist = theater_clamp(theater.orbit_dist - in.wheel * 0.22f, THEATER_ORBIT_MIN, THEATER_ORBIT_MAX);
		if (in.zoom_in)
			theater.orbit_dist = theater_clamp(theater.orbit_dist - 2.0f * dt, THEATER_ORBIT_MIN, THEATER_ORBIT_MAX);
		if (in.zoom_out)
			theater.orbit_dist = theater_clamp(theater.orbit_dist + 2.0f * dt, THEATER_ORBIT_MIN, THEATER_ORBIT_MAX);
	}
	else if (theater.camera_mode == _theater_camera_free)
	{
		float speed_mult = in.fast ? 3.0f : in.slow ? 0.2f : 1.0f;
		float move_speed = THEATER_FREE_BASE_SPEED * speed_mult;
		real_vector3d forward, right, up, target_vel;

		if (!theater.free_seeded)
			theater_seed_free_cam();

		/* Frame-rate-independent look: integrate mouse deltas directly into target angles
		 * and exponentially damp toward them (never divide mouse_dx by dt). */
		theater.free_target_yaw -= in.mouse_dx * THEATER_MOUSE_SENS + in.stick_rx * THEATER_STICK_SENS * dt;
		theater.free_target_pitch = theater_clamp(
			theater.free_target_pitch - in.mouse_dy * THEATER_MOUSE_SENS + in.stick_ry * THEATER_STICK_SENS * dt,
			-THEATER_PITCH_LIMIT, THEATER_PITCH_LIMIT);
		theater.free_yaw += (theater.free_target_yaw - theater.free_yaw) * alpha;
		theater.free_pitch += (theater.free_target_pitch - theater.free_pitch) * alpha;

		theater_basis(theater.free_yaw, theater.free_pitch, &forward, &right, &up);
		target_vel.i = (forward.i * in.move_forward + right.i * in.move_right) * move_speed;
		target_vel.j = (forward.j * in.move_forward + right.j * in.move_right) * move_speed;
		target_vel.k = (forward.k * in.move_forward + right.k * in.move_right + in.move_up) * move_speed;
		theater.free_vel.i += (target_vel.i - theater.free_vel.i) * alpha;
		theater.free_vel.j += (target_vel.j - theater.free_vel.j) * alpha;
		theater.free_vel.k += (target_vel.k - theater.free_vel.k) * alpha;
		theater.free_pos.x += theater.free_vel.i * dt;
		theater.free_pos.y += theater.free_vel.j * dt;
		theater.free_pos.z += theater.free_vel.k * dt;

		if (in.wheel != 0.0f)
			theater.free_fov_deg = theater_clamp(theater.free_fov_deg - in.wheel * 3.5f, THEATER_FOV_MIN, THEATER_FOV_MAX);
		if (in.zoom_in)
			theater.free_fov_deg = theater_clamp(theater.free_fov_deg - 40.0f * dt, THEATER_FOV_MIN, THEATER_FOV_MAX);
		if (in.zoom_out)
			theater.free_fov_deg = theater_clamp(theater.free_fov_deg + 40.0f * dt, THEATER_FOV_MIN, THEATER_FOV_MAX);
	}

	theater.prev_play_pause = in.play_pause;
	theater.prev_seek_back = in.seek_back;
	theater.prev_seek_forward = in.seek_forward;
	theater.prev_speed_down = in.speed_down;
	theater.prev_speed_up = in.speed_up;
	theater.prev_step_tick = in.step_tick;
	theater.prev_bookmark_prev = in.bookmark_prev;
	theater.prev_bookmark_next = in.bookmark_next;
	theater.prev_camera_cycle = in.camera_cycle;
	theater.prev_player_prev = in.player_prev;
	theater.prev_player_next = in.player_next;
	theater.prev_hide_hud = in.hide_hud;
}

/* ---------- camera application (called from main.c before render) */

void theater_apply_camera(struct render_window *window)
{
	rectangle2d const *vb;
	float width, height, aspect;
	real_vector3d forward, right, up;

	if (!window || !demo_playing() || photo_mode_active())
		return;

	vb = &window->rasterizer_camera.viewport_bounds;
	width = (float)(vb->x1 - vb->x0);
	height = (float)(vb->y1 - vb->y0);
	aspect = (width > 0.0f && height > 0.0f) ? theater_clamp(width / height, 0.5f, 4.0f) : (16.0f / 9.0f);

	if (theater.camera_mode == _theater_camera_first_person)
	{
		if (!theater_following_local_player())
		{
			real_point3d eye;
			real_vector3d look;

			if (theater_followed_unit_pose(&eye, &look))
			{
				float yaw = atan2f(look.j, look.i);
				float pitch = asinf(theater_clamp(look.k, -0.999f, 0.999f));

				theater_basis(yaw, pitch, &forward, &right, &up);
				window->rasterizer_camera.position = eye;
				window->rasterizer_camera.forward = forward;
				window->rasterizer_camera.up = up;
			}
		}
	}
	else if (theater.camera_mode == _theater_camera_third_person)
	{
		real_point3d eye;
		real_vector3d look;

		if (theater_followed_unit_pose(&eye, &look))
		{
			theater.orbit_focus = eye;
			theater.orbit_focus_valid = TRUE;
		}
		if (theater.orbit_focus_valid)
		{
			real_point3d cam_pos;
			real_vector3d ray;
			struct collision_result hit;
			unsigned long flags =
				FLAG(_collision_test_front_facing_surfaces_bit) |
				FLAG(_collision_test_ignore_invisible_surfaces_bit) |
				FLAG(_collision_test_structure_bit);

			theater_basis(theater.orbit_yaw, theater.orbit_pitch, &forward, &right, &up);
			ray.i = -forward.i * theater.orbit_dist;
			ray.j = -forward.j * theater.orbit_dist;
			ray.k = -forward.k * theater.orbit_dist + 0.18f;
			if (collision_test_vector(flags, &theater.orbit_focus, &ray, NONE, &hit) &&
				hit.t > 0.0f && hit.t < 1.0f)
			{
				float pulled = (float)hit.t - (0.12f / (theater.orbit_dist > 0.2f ? theater.orbit_dist : 0.2f));

				if (pulled < 0.08f)
					pulled = 0.08f;
				cam_pos.x = theater.orbit_focus.x + ray.i * pulled;
				cam_pos.y = theater.orbit_focus.y + ray.j * pulled;
				cam_pos.z = theater.orbit_focus.z + ray.k * pulled;
			}
			else
			{
				cam_pos.x = theater.orbit_focus.x + ray.i;
				cam_pos.y = theater.orbit_focus.y + ray.j;
				cam_pos.z = theater.orbit_focus.z + ray.k;
			}
			window->rasterizer_camera.position = cam_pos;
			window->rasterizer_camera.forward = forward;
			window->rasterizer_camera.up = up;
		}
	}
	else if (theater.camera_mode == _theater_camera_free)
	{
		float vfov;

		if (!theater.free_seeded)
			theater_seed_free_cam();
		theater_basis(theater.free_yaw, theater.free_pitch, &forward, &right, &up);
		vfov = 2.0f * atanf(tanf(theater.free_fov_deg * 0.5f * THEATER_DEG_TO_RAD) / aspect);
		window->rasterizer_camera.position = theater.free_pos;
		window->rasterizer_camera.forward = forward;
		window->rasterizer_camera.up = up;
		window->rasterizer_camera.vertical_field_of_view = vfov;
	}

	/* Snapshot current camera pose so switching into Free Cam never jumps. */
	theater.last_cam_pos = window->rasterizer_camera.position;
	theater.last_cam_fwd = window->rasterizer_camera.forward;
	if (window->rasterizer_camera.vertical_field_of_view > 0.05f &&
		window->rasterizer_camera.vertical_field_of_view < 3.0f)
	{
		theater.last_cam_hfov_deg = 2.0f * atanf(
			tanf(window->rasterizer_camera.vertical_field_of_view * 0.5f) * aspect) * THEATER_RAD_TO_DEG;
	}
	theater.last_cam_valid = TRUE;
}

/* ---------- Theater HUD overlay (timeline scrubber, bookmarks, camera/POV pill) */

static void theater_draw_text(long font_index, short x0, short x1, short y, short line_height,
	float scale, short justification, real_argb_color const *color, char const *text)
{
	rectangle2d bounds;
	real anchor_x;

	bounds.x0 = x0;
	bounds.x1 = x1;
	bounds.y0 = y;
	bounds.y1 = (short)(y + line_height * 2);
	anchor_x = justification == 2 ? (real)((x0 + x1) / 2) : justification == 1 ? (real)x1 : (real)x0;
	rasterizer_text_set_scale(scale, anchor_x, (real)y);
	draw_string_set_draw_mode(font_index, NONE, justification, 0, color);
	rasterizer_draw_string(&bounds, NULL, NULL, 0, text);
}

void theater_draw_overlay(void)
{
	static real_argb_color const color_white = { 1.0f, 0.96f, 0.97f, 1.0f };
	static real_argb_color const color_accent = { 1.0f, 0.45f, 0.85f, 1.0f };
	static real_argb_color const color_paused = { 1.0f, 1.0f, 0.80f, 0.35f };
	static real_argb_color const color_hint = { 0.88f, 0.72f, 0.78f, 0.86f };
	struct demo_playback_status st;
	rectangle2d const *screen;
	long font_index;
	struct font_header *font;
	short line_height;
	short width;
	unsigned long long now_ns;
	boolean show_toast;
	short panel_y0 = 0;

	if (!demo_playing() || photo_mode_active() || ui_widgets_active())
		return;
	if (!demo_playback_get_status(&st) || !st.started)
		return;

	screen = &render.camera.viewport_bounds;
	width = (short)(screen->x1 - screen->x0);
	if (width <= 0)
		return;
	font_index = interface_get_tag_index(_interface_font_terminal);
	if (font_index == NONE)
		return;
	font = font_definition_get(font_index);
	if (!font)
		return;
	line_height = (short)(font->ascending_height + font->descending_height + font->leading_height);
	if (line_height < 10)
		line_height = 14;

	now_ns = SDL_GetTicksNS();
	show_toast = theater.toast_text[0] != '\0' && now_ns < theater.toast_until_ns;
	if (theater.hud_hidden && !show_toast)
		return;

	rasterizer_text_set_shadow_color(0xFF000000);

	if (!theater.hud_hidden)
	{
		char left_line[128];
		char right_line[96];
		char const *hints_line;
		char const *cam_label;
		char const *state_label;
		real_argb_color const *state_color;
		long now_sec = st.ticks / TICKS_PER_SECOND;
		long total_sec = (long)(st.length_ticks / TICKS_PER_SECOND);
		float scale_top = 0.74f;
		float scale_hint = 0.62f;
		short top_h = (short)(line_height * scale_top + 4.0f);
		short hint_h = (short)(line_height * scale_hint + 3.0f);
		short bar_h = 8;
		short pad_x = 14;
		short pad_y = 7;
		short margin_x = (short)MAX(14, width / 22);
		short panel_h = (short)(pad_y * 2 + top_h + 6 + bar_h + 7 + hint_h);
		rectangle2d panel, bar_bg, bar_fill, knob, mark;
		short bar_x0, bar_x1, bar_y0, bar_w, fill_w;
		float frac;
		long i;

		panel_y0 = (short)(screen->y1 - panel_h - 10);
		panel.x0 = (short)(screen->x0 + margin_x);
		panel.x1 = (short)(screen->x1 - margin_x);
		panel.y0 = panel_y0;
		panel.y1 = (short)(panel_y0 + panel_h);
		draw_quad(&panel, 0xB4080E16);

		cam_label = theater.camera_mode == _theater_camera_free ? "FREE CAM" :
			theater.camera_mode == _theater_camera_third_person ? "3RD PERSON" : "1ST PERSON";

		if (st.at_end)
		{
			state_label = "END OF FILM";
			state_color = &color_paused;
		}
		else if (st.paused)
		{
			state_label = "PAUSED";
			state_color = &color_paused;
		}
		else
		{
			state_label = "THEATER BETA";
			state_color = &color_accent;
		}

		if (theater.camera_mode == _theater_camera_free)
			snprintf(left_line, sizeof(left_line), "%s  |  %s  (FOV %.0f)", state_label, cam_label, theater.free_fov_deg);
		else
			snprintf(left_line, sizeof(left_line), "%s  |  %s: %s", state_label, cam_label, theater.followed_name);

		snprintf(right_line, sizeof(right_line), "%ld:%02ld / %ld:%02ld   |   %gX",
			now_sec / 60, now_sec % 60, total_sec / 60, total_sec % 60, (double)st.speed);

		theater_draw_text(font_index, (short)(panel.x0 + pad_x), (short)(panel.x1 - pad_x),
			(short)(panel_y0 + pad_y), line_height, scale_top, 0, state_color, left_line);
		theater_draw_text(font_index, (short)(panel.x0 + pad_x), (short)(panel.x1 - pad_x),
			(short)(panel_y0 + pad_y), line_height, scale_top, 1, &color_white, right_line);

		/* Timeline scrubber bar */
		bar_x0 = (short)(panel.x0 + pad_x);
		bar_x1 = (short)(panel.x1 - pad_x);
		bar_y0 = (short)(panel_y0 + pad_y + top_h + 5);
		bar_w = (short)(bar_x1 - bar_x0);
		bar_bg.x0 = bar_x0;
		bar_bg.x1 = bar_x1;
		bar_bg.y0 = bar_y0;
		bar_bg.y1 = (short)(bar_y0 + bar_h);
		draw_quad(&bar_bg, 0xCC243242);

		frac = st.length_ticks > 0 ? theater_clamp((float)st.ticks / (float)st.length_ticks, 0.0f, 1.0f) : 0.0f;
		fill_w = (short)(bar_w * frac);
		if (fill_w > 0)
		{
			bar_fill.x0 = bar_x0;
			bar_fill.x1 = (short)(bar_x0 + fill_w);
			bar_fill.y0 = bar_y0;
			bar_fill.y1 = (short)(bar_y0 + bar_h);
			draw_quad(&bar_fill, st.paused ? 0xE8E8B848 : 0xE83BA8FF);
		}

		/* Clip bookmark tick marks */
		if (st.length_ticks > 0)
		{
			for (i = 0; i < st.bookmark_count; i++)
			{
				float bf = theater_clamp((float)st.bookmarks[i] / (float)st.length_ticks, 0.0f, 1.0f);
				short bx = (short)(bar_x0 + bar_w * bf);

				mark.x0 = (short)(bx - 1);
				mark.x1 = (short)(bx + 2);
				mark.y0 = (short)(bar_y0 - 2);
				mark.y1 = (short)(bar_y0 + bar_h + 2);
				draw_quad(&mark, 0xFFFFD24A);
			}
		}

		/* Playhead knob */
		knob.x0 = (short)(bar_x0 + fill_w - 2);
		knob.x1 = (short)(bar_x0 + fill_w + 3);
		knob.y0 = (short)(bar_y0 - 3);
		knob.y1 = (short)(bar_y0 + bar_h + 3);
		draw_quad(&knob, 0xFFFFFFFF);

		hints_line = theater.gamepad_used
			? "[A] Play/Pause  [D-Left/Right] Seek 10s  [D-Up/Dn] Speed  [X] Step/Mark  [Y] Camera  [LB/RB] Player  [Back] HUD  [Start] Menu"
			: "[Space] Play/Pause  [Left/Right] Seek 10s  [[/]] Speed  [.] Step  [,//] Bookmark  [C] Camera  [Tab] Player  [H] HUD  [Esc] Menu";

		theater_draw_text(font_index, (short)(panel.x0 + pad_x), (short)(panel.x1 - pad_x),
			(short)(bar_y0 + bar_h + 6), line_height, scale_hint, 2, &color_hint, hints_line);
	}

	if (show_toast)
	{
		float toast_scale = 0.76f;
		short toast_h = (short)(line_height * toast_scale + 10.0f);
		short toast_y0 = theater.hud_hidden ? (short)(screen->y1 - toast_h - 16) : (short)(panel_y0 - toast_h - 8);
		short cx = (short)((screen->x0 + screen->x1) / 2);
		short pill_w = 240;
		rectangle2d pill;

		pill.x0 = (short)(cx - pill_w / 2);
		pill.x1 = (short)(cx + pill_w / 2);
		pill.y0 = toast_y0;
		pill.y1 = (short)(toast_y0 + toast_h);
		draw_quad(&pill, 0xCC0C1824);
		theater_draw_text(font_index, pill.x0, pill.x1, (short)(toast_y0 + 4),
			line_height, toast_scale, 2, &color_accent, theater.toast_text);
	}
}
