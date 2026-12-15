/*
PHOTO_MODE.C

Path Tracing Photo Mode for GOAT H1 (campaign solo and demo playback only;
cleanly disabled in online multiplayer).

Features:
- World freeze (game_time_set_paused + sound_pause) with clean restore on exit
- Smooth damped 6DOF free camera seeded from observer_get_camera(0) with zero
  position/angle/FOV jump, rendering Master Chief in 3rd person via
  _director_perspective_neutral
- Progressive unbiased multi-bounce path-traced accumulation (lt2_pt.comp +
  lt2_pt_mean.comp via XGPU_STREAM_PHOTO_MODE) when camera pose, FOV, and bounce
  depth are still and ray-traced lighting is active; instantaneous fallback to
  fast interactive preview while flying
- Native 1.0x unjittered rendering without DLSS/FSR/RR during the session
- Minimal scaled bottom HUD strip and 1-frame HUD-hidden full-res PNG capture
  into <data_root>/screenshots/ with a 3-second confirmation toast
*/

#include "cseries.h"
#include "bink/bink_playback.h"
#include "camera/observer.h"
#include "cutscene/cinematics.h"
#include "game/game.h"
#include "game/players.h"
#include "interface/interface.h"
#include "interface/ui_widget.h"
#include "main/console.h"
#include "rasterizer/rasterizer.h"
#include "render/render.h"
#include "render/render_cameras.h"
#include "sound/sound_manager.h"
#include "text/draw_string.h"
#include "text/font_group.h"
#include "demo.h"
#include "lt_lights.h"
#include "networking/network_game_globals.h"
#include "networking/network_server_manager.h"
#include "network_chat.h"
#include "network_coop.h"
#include "photo_mode.h"
#include "../include/halo_keyboard.h"
#include "../src/port_config.h"
#ifdef HALO_VR
#include "../src/vr.h"
#endif

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---------- external platform / renderer hooks */

unsigned long long SDL_GetTicksNS(void);
const char *platform_data_root(void);
void platform_log(const char *format, ...);
void halo_screenshot_png(const char *directory);
int halo_screenshot_png_taken(char *name, unsigned long size);
void xgpu_backend_photo_mode(unsigned int active, unsigned int sample_index, unsigned int bounces, unsigned int flags);

/* ---------- constants */

#define PHOTO_PI 3.14159265358979323846f
#define PHOTO_DEG_TO_RAD (PHOTO_PI / 180.0f)
#define PHOTO_RAD_TO_DEG (180.0f / PHOTO_PI)

#define PHOTO_FOV_MIN 15.0f
#define PHOTO_FOV_MAX 120.0f
#define PHOTO_FOV_DEFAULT 78.0f
#define PHOTO_PITCH_LIMIT (89.0f * PHOTO_DEG_TO_RAD)

#define PHOTO_BASE_SPEED 3.0f
#define PHOTO_FAST_MULT 3.0f
#define PHOTO_SLOW_MULT 0.2f
#define PHOTO_MOUSE_SENS 0.0022f
#define PHOTO_STICK_LOOK_SPEED 2.0f
#define PHOTO_ROLL_SPEED (55.0f * PHOTO_DEG_TO_RAD)
#define PHOTO_FOV_KEY_SPEED 40.0f
#define PHOTO_FOV_WHEEL_STEP 3.5f
#define PHOTO_DAMPING 16.0f
#define PHOTO_STOP_EPS 1.0e-4f

#define PHOTO_BOUNCES_DEFAULT 3u
#define PHOTO_BOUNCES_MIN 1u
#define PHOTO_BOUNCES_MAX 4u

#define PHOTO_TOAST_NS 3000000000ULL

enum
{
	_photo_text_left = 0,
	_photo_text_right = 1,
	_photo_text_centered = 2
};

/* ---------- state */

static struct
{
	boolean active;
	boolean was_paused;
	boolean hud_hidden;
	boolean capturing;
	boolean fov_seeded;
	boolean gamepad_used;
	boolean unbiased;

	real_point3d position;
	float yaw;
	float pitch;
	float roll;
	float fov_deg;
	float default_fov_deg;
	float speed_mult;

	/* smoothed velocities */
	real_vector3d vel_pos;
	float vel_yaw;
	float vel_pitch;
	float vel_roll;
	float vel_fov;

	/* previous frame pose for exact stillness detection */
	real_point3d prev_position;
	float prev_yaw;
	float prev_pitch;
	float prev_roll;
	float prev_fov_deg;
	unsigned int prev_bounces;

	/* path tracing accumulation state */
	unsigned int bounces;
	unsigned int sample_index;

	/* edge detection for keys/buttons */
	int prev_toggle;
	int prev_exit;
	int prev_capture;
	int prev_hide_hud;
	int prev_reset_view;
	int prev_cycle_bounces;
	int prev_toggle_mode;

	/* wall-clock timing & capture toast */
	unsigned long long last_ns;
	unsigned long long toast_until_ns;
	char toast_text[160];
} photo = {
	FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE,
	{ 0.0f, 0.0f, 0.0f }, 0.0f, 0.0f, 0.0f, PHOTO_FOV_DEFAULT, PHOTO_FOV_DEFAULT, 1.0f,
	{ 0.0f, 0.0f, 0.0f }, 0.0f, 0.0f, 0.0f, 0.0f,
	{ 0.0f, 0.0f, 0.0f }, 0.0f, 0.0f, 0.0f, PHOTO_FOV_DEFAULT, PHOTO_BOUNCES_DEFAULT,
	PHOTO_BOUNCES_DEFAULT, 0u,
	0, 0, 0, 0, 0, 0, 0,
	0ULL, 0ULL, { 0 }
};

/* ---------- helpers */

static float photo_clamp(float value, float low, float high)
{
	return value < low ? low : value > high ? high : value;
}

static float photo_wrap_angle(float angle)
{
	while (angle > PHOTO_PI)
		angle -= 2.0f * PHOTO_PI;
	while (angle < -PHOTO_PI)
		angle += 2.0f * PHOTO_PI;
	return angle;
}

static void photo_basis(float yaw, float pitch, float roll,
	real_vector3d *forward, real_vector3d *right, real_vector3d *up)
{
	float cy = cosf(yaw);
	float sy = sinf(yaw);
	float cp = cosf(pitch);
	float sp = sinf(pitch);
	float cr = cosf(roll);
	float sr = sinf(roll);
	real_vector3d level_up, level_right;

	forward->i = cy * cp;
	forward->j = sy * cp;
	forward->k = sp;

	level_up.i = -cy * sp;
	level_up.j = -sy * sp;
	level_up.k = cp;

	/* Halo world basis: forward x level_up = right */
	level_right.i = forward->j * level_up.k - forward->k * level_up.j;
	level_right.j = forward->k * level_up.i - forward->i * level_up.k;
	level_right.k = forward->i * level_up.j - forward->j * level_up.i;

	up->i = cr * level_up.i + sr * level_right.i;
	up->j = cr * level_up.j + sr * level_right.j;
	up->k = cr * level_up.k + sr * level_right.k;

	right->i = forward->j * up->k - forward->k * up->j;
	right->j = forward->k * up->i - forward->i * up->k;
	right->k = forward->i * up->j - forward->j * up->i;
}

static void photo_seed_from_observer(void)
{
	struct observer_result const *observer = observer_get_camera(0);

	if (observer)
	{
		real_vector3d fwd = observer->forward;
		real_vector3d obs_up = observer->up;
		float len = sqrtf(fwd.i * fwd.i + fwd.j * fwd.j + fwd.k * fwd.k);
		float cy, sy, cp, sp;
		real_vector3d level_up, level_right;
		float dot_up, dot_right;

		photo.position = observer->position;
		if (len > 1.0e-5f)
		{
			fwd.i /= len;
			fwd.j /= len;
			fwd.k /= len;
		}
		else
		{
			fwd.i = 1.0f;
			fwd.j = 0.0f;
			fwd.k = 0.0f;
		}
		photo.yaw = atan2f(fwd.j, fwd.i);
		photo.pitch = photo_clamp(asinf(photo_clamp(fwd.k, -0.9999f, 0.9999f)),
			-PHOTO_PITCH_LIMIT, PHOTO_PITCH_LIMIT);

		cy = cosf(photo.yaw);
		sy = sinf(photo.yaw);
		cp = cosf(photo.pitch);
		sp = sinf(photo.pitch);
		level_up.i = -cy * sp;
		level_up.j = -sy * sp;
		level_up.k = cp;
		level_right.i = fwd.j * level_up.k - fwd.k * level_up.j;
		level_right.j = fwd.k * level_up.i - fwd.i * level_up.k;
		level_right.k = fwd.i * level_up.j - fwd.j * level_up.i;
		dot_up = obs_up.i * level_up.i + obs_up.j * level_up.j + obs_up.k * level_up.k;
		dot_right = obs_up.i * level_right.i + obs_up.j * level_right.j + obs_up.k * level_right.k;
		photo.roll = atan2f(dot_right, dot_up);
		if (fabsf(photo.roll) < 0.002f)
			photo.roll = 0.0f;
	}
	else
	{
		photo.position.x = 0.0f;
		photo.position.y = 0.0f;
		photo.position.z = 0.0f;
		photo.yaw = 0.0f;
		photo.pitch = 0.0f;
		photo.roll = 0.0f;
	}
	photo.fov_deg = PHOTO_FOV_DEFAULT;
	photo.default_fov_deg = PHOTO_FOV_DEFAULT;
	photo.fov_seeded = FALSE;
}

static void photo_remember_pose(void)
{
	photo.prev_position = photo.position;
	photo.prev_yaw = photo.yaw;
	photo.prev_pitch = photo.pitch;
	photo.prev_roll = photo.roll;
	photo.prev_fov_deg = photo.fov_deg;
	photo.prev_bounces = photo.bounces;
}

/* ---------- public API */

int photo_mode_available(void)
{
	if (halo_server_mode() || !game_time_initialized() || !game_in_progress() ||
		main_menu_is_active() || bink_playback_in_progress())
		return 0;
#ifdef HALO_VR
	if (halo_vr_running())
		return 0;
#endif
	if (demo_playing())
		return 1;
	if (game_connection() == _game_connection_local)
		return !network_coop_active() && local_player_count() == 1;
	if (game_connection() == _game_connection_network_server && !network_coop_active() &&
		local_player_count() == 1)
	{
		struct network_game_server *server = global_network_game_server_get();

		return server != NULL && network_game_server_port_remote_machine_count(server, FALSE) == 0;
	}
	return 0;
}

int photo_mode_active(void)
{
	return photo.active ? 1 : 0;
}

int photo_mode_pt_native(void)
{
	return photo.active && photo.unbiased && lt_lights_pass_on() ? 1 : 0;
}

void photo_mode_enter(void)
{
	struct halo_photo_mode_input in;

	if (photo.active || !photo_mode_available())
		return;
	photo_seed_from_observer();
	photo.was_paused = game_time_get_paused();
	game_time_set_paused(TRUE);
	sound_pause(TRUE);

	photo.active = TRUE;
	photo.hud_hidden = FALSE;
	photo.capturing = FALSE;
	photo.unbiased = FALSE;
	photo.speed_mult = 1.0f;
	photo.vel_pos.i = photo.vel_pos.j = photo.vel_pos.k = 0.0f;
	photo.vel_yaw = 0.0f;
	photo.vel_pitch = 0.0f;
	photo.vel_roll = 0.0f;
	photo.vel_fov = 0.0f;
	if (photo.bounces < PHOTO_BOUNCES_MIN || photo.bounces > PHOTO_BOUNCES_MAX)
		photo.bounces = PHOTO_BOUNCES_DEFAULT;
	photo.sample_index = 0u;
	photo.last_ns = SDL_GetTicksNS();
	photo.toast_until_ns = 0ULL;
	photo.toast_text[0] = '\0';
	photo_remember_pose();

	/* Drain any pending input edges so the button that opened Photo Mode
	does not immediately trigger an action on the first frame. */
	halo_photo_mode_input(&in);
	photo.prev_toggle = 1;
	photo.prev_exit = in.exit_key;
	photo.prev_capture = in.capture;
	photo.prev_hide_hud = in.hide_hud;
	photo.prev_reset_view = in.reset_view;
	photo.prev_cycle_bounces = in.cycle_bounces;
	photo.prev_toggle_mode = in.toggle_mode;
	photo.gamepad_used = in.gamepad_used ? TRUE : FALSE;

	platform_log("photo_mode: entered (mode=fast, bounces=%u)", photo.bounces);
}

void photo_mode_exit(void)
{
	if (!photo.active)
		return;
	photo.active = FALSE;
	photo.capturing = FALSE;
	photo.hud_hidden = FALSE;
	photo.unbiased = FALSE;
	photo.sample_index = 0u;
	photo.toast_until_ns = 0ULL;
	photo.toast_text[0] = '\0';
	sound_pause(FALSE);
	if (game_time_initialized())
		game_time_set_paused(photo.was_paused);
	xgpu_backend_photo_mode(0u, 0u, 0u, 0u);
	platform_log("photo_mode: exited");
}

void photo_mode_update(void)
{
	struct halo_photo_mode_input in;
	unsigned long long now_ns;
	float dt, alpha, speed, target_yaw, target_pitch, target_roll, target_fov;
	real_vector3d forward, right, up, target_vel;
	boolean camera_moved, bounces_changed;
	char saved_name[128];

	halo_photo_mode_input(&in);

	if (!photo.active)
	{
		if (in.toggle && !photo.prev_toggle &&
			photo_mode_available() &&
			!ui_widgets_active() &&
			!console_is_active() &&
			!network_chat_typing())
		{
			photo_mode_enter();
		}
		photo.prev_toggle = in.toggle;
		return;
	}

	/* Auto-exit cleanly if eligibility drops (map change, menu, etc.). */
	if (!photo_mode_available())
	{
		photo_mode_exit();
		photo.prev_toggle = in.toggle;
		return;
	}

	now_ns = SDL_GetTicksNS();
	dt = photo.last_ns ? (float)((double)(now_ns - photo.last_ns) * 1.0e-9) : (1.0f / 60.0f);
	photo.last_ns = now_ns;
	dt = photo_clamp(dt, 0.0001f, 0.05f);
	photo.gamepad_used = in.gamepad_used ? TRUE : FALSE;

	/* Check completion of a pending 4K PNG capture. */
	if (photo.capturing && halo_screenshot_png_taken(saved_name, (unsigned long)sizeof(saved_name)))
	{
		photo.capturing = FALSE;
		if (saved_name[0])
		{
			snprintf(photo.toast_text, sizeof(photo.toast_text), "PHOTO SAVED: %s", saved_name);
			platform_log("photo_mode: saved %s/screenshots/%s (spp=%u, bounces=%u)",
				platform_data_root(), saved_name, photo.sample_index, photo.bounces);
		}
		else
		{
			snprintf(photo.toast_text, sizeof(photo.toast_text), "PHOTO CAPTURE FAILED");
			platform_log("photo_mode: screenshot capture failed");
		}
		photo.toast_until_ns = now_ns + PHOTO_TOAST_NS;
	}

	/* Exit on Esc / F4 / Gamepad B. */
	if ((in.toggle && !photo.prev_toggle) || (in.exit_key && !photo.prev_exit))
	{
		photo.prev_toggle = in.toggle;
		photo.prev_exit = in.exit_key;
		photo_mode_exit();
		return;
	}

	/* Toggle Photo Mode HUD (does not reset PT accumulation). */
	if (in.hide_hud && !photo.prev_hide_hud)
		photo.hud_hidden = !photo.hud_hidden;

	/* Reset roll & FOV. */
	if (in.reset_view && !photo.prev_reset_view)
	{
		photo.roll = 0.0f;
		photo.fov_deg = photo.default_fov_deg;
		photo.vel_roll = 0.0f;
		photo.vel_fov = 0.0f;
	}

	/* Toggle Fast (denoised) vs Unbiased progressive PT accumulation. */
	if (lt_lights_pass_on() && in.toggle_mode && !photo.prev_toggle_mode)
	{
		photo.unbiased = !photo.unbiased;
		photo.sample_index = 0u;
		platform_log("photo_mode: switched to %s", photo.unbiased ? "unbiased" : "fast");
	}

	/* Cycle PT bounce depth 1 -> 2 -> 3 -> 4 -> 1 (in Unbiased mode). */
	if (photo.unbiased && in.cycle_bounces && !photo.prev_cycle_bounces)
		photo.bounces = (photo.bounces % PHOTO_BOUNCES_MAX) + PHOTO_BOUNCES_MIN;

	/* Clean 1-frame HUD-hidden PNG capture (without resetting accumulation). */
	if (in.capture && !photo.prev_capture && !photo.capturing)
	{
		char directory[512];

		if (snprintf(directory, sizeof(directory), "%s/screenshots", platform_data_root()) < (int)sizeof(directory))
		{
			halo_screenshot_png(directory);
			photo.capturing = TRUE;
		}
	}

	photo.prev_toggle = in.toggle;
	photo.prev_exit = in.exit_key;
	photo.prev_capture = in.capture;
	photo.prev_hide_hud = in.hide_hud;
	photo.prev_reset_view = in.reset_view;
	photo.prev_cycle_bounces = in.cycle_bounces;
	photo.prev_toggle_mode = in.toggle_mode;

	/* Speed modifier: Shift fast 3x, Alt precision 0.2x. */
	photo.speed_mult = in.fast ? PHOTO_FAST_MULT : in.slow ? PHOTO_SLOW_MULT : 1.0f;
	speed = PHOTO_BASE_SPEED * photo.speed_mult;

	/* Smooth 6DOF flight and rotation. */
	alpha = 1.0f - expf(-PHOTO_DAMPING * dt);

	/* Mouse look applies directly (scaled by precision/fast feel subtly only for slow);
	stick look uses smooth angular velocity. */
	{
		float mouse_scale = PHOTO_MOUSE_SENS * (in.slow ? 0.35f : 1.0f);
		float invert_y = config_boolean("input.invert_mouse") ? -1.0f : 1.0f;

		if (in.mouse_dx != 0.0f || in.mouse_dy != 0.0f)
		{
			photo.yaw = photo_wrap_angle(photo.yaw - in.mouse_dx * mouse_scale);
			photo.pitch = photo_clamp(photo.pitch - in.mouse_dy * mouse_scale * invert_y,
				-PHOTO_PITCH_LIMIT, PHOTO_PITCH_LIMIT);
		}
	}

	target_yaw = -in.stick_rx * PHOTO_STICK_LOOK_SPEED * (in.slow ? 0.35f : 1.0f);
	target_pitch = in.stick_ry * PHOTO_STICK_LOOK_SPEED * (in.slow ? 0.35f : 1.0f);
	photo.vel_yaw += (target_yaw - photo.vel_yaw) * alpha;
	photo.vel_pitch += (target_pitch - photo.vel_pitch) * alpha;
	if (target_yaw == 0.0f && fabsf(photo.vel_yaw) < PHOTO_STOP_EPS)
		photo.vel_yaw = 0.0f;
	if (target_pitch == 0.0f && fabsf(photo.vel_pitch) < PHOTO_STOP_EPS)
		photo.vel_pitch = 0.0f;
	if (photo.vel_yaw != 0.0f)
		photo.yaw = photo_wrap_angle(photo.yaw + photo.vel_yaw * dt);
	if (photo.vel_pitch != 0.0f)
		photo.pitch = photo_clamp(photo.pitch + photo.vel_pitch * dt, -PHOTO_PITCH_LIMIT, PHOTO_PITCH_LIMIT);

	target_roll = in.roll * PHOTO_ROLL_SPEED * (in.slow ? 0.35f : 1.0f);
	photo.vel_roll += (target_roll - photo.vel_roll) * alpha;
	if (target_roll == 0.0f && fabsf(photo.vel_roll) < PHOTO_STOP_EPS)
		photo.vel_roll = 0.0f;
	if (photo.vel_roll != 0.0f)
		photo.roll = photo_wrap_angle(photo.roll + photo.vel_roll * dt);

	if (in.wheel != 0.0f)
		photo.fov_deg = photo_clamp(photo.fov_deg - in.wheel * PHOTO_FOV_WHEEL_STEP, PHOTO_FOV_MIN, PHOTO_FOV_MAX);
	target_fov = ((in.fov_out ? 1.0f : 0.0f) - (in.fov_in ? 1.0f : 0.0f)) * PHOTO_FOV_KEY_SPEED *
		(in.slow ? 0.35f : 1.0f);
	photo.vel_fov += (target_fov - photo.vel_fov) * alpha;
	if (target_fov == 0.0f && fabsf(photo.vel_fov) < PHOTO_STOP_EPS)
		photo.vel_fov = 0.0f;
	if (photo.vel_fov != 0.0f)
		photo.fov_deg = photo_clamp(photo.fov_deg + photo.vel_fov * dt, PHOTO_FOV_MIN, PHOTO_FOV_MAX);

	photo_basis(photo.yaw, photo.pitch, photo.roll, &forward, &right, &up);
	(void)up;
	target_vel.i = (forward.i * in.move_forward + right.i * in.move_right) * speed;
	target_vel.j = (forward.j * in.move_forward + right.j * in.move_right) * speed;
	target_vel.k = (forward.k * in.move_forward + right.k * in.move_right + in.move_up) * speed;

	photo.vel_pos.i += (target_vel.i - photo.vel_pos.i) * alpha;
	photo.vel_pos.j += (target_vel.j - photo.vel_pos.j) * alpha;
	photo.vel_pos.k += (target_vel.k - photo.vel_pos.k) * alpha;
	if (target_vel.i == 0.0f && target_vel.j == 0.0f && target_vel.k == 0.0f &&
		fabsf(photo.vel_pos.i) < PHOTO_STOP_EPS &&
		fabsf(photo.vel_pos.j) < PHOTO_STOP_EPS &&
		fabsf(photo.vel_pos.k) < PHOTO_STOP_EPS)
	{
		photo.vel_pos.i = photo.vel_pos.j = photo.vel_pos.k = 0.0f;
	}
	photo.position.x += photo.vel_pos.i * dt;
	photo.position.y += photo.vel_pos.j * dt;
	photo.position.z += photo.vel_pos.k * dt;

	/* Check camera stillness + bounce setting to drive progressive PT accumulation. */
	camera_moved =
		photo.position.x != photo.prev_position.x ||
		photo.position.y != photo.prev_position.y ||
		photo.position.z != photo.prev_position.z ||
		photo.yaw != photo.prev_yaw ||
		photo.pitch != photo.prev_pitch ||
		photo.roll != photo.prev_roll ||
		photo.fov_deg != photo.prev_fov_deg;
	bounces_changed = photo.bounces != photo.prev_bounces;

	if (!photo.unbiased || !lt_lights_pass_on())
		photo.sample_index = 0u;
	else if (camera_moved)
		photo.sample_index = 0u;
	else if (bounces_changed)
		photo.sample_index = 1u;
	else
		photo.sample_index++;

	photo_remember_pose();
}

void photo_mode_apply_camera(struct render_window *window)
{
	real_vector3d forward, right, up;
	rectangle2d const *vb;
	float width, height, aspect, vfov;

	if (!photo.active || !window)
		return;
	vb = &window->rasterizer_camera.viewport_bounds;
	width = (float)(vb->x1 - vb->x0);
	height = (float)(vb->y1 - vb->y0);
	aspect = (width > 0.0f && height > 0.0f) ? photo_clamp(width / height, 0.5f, 4.0f) : (16.0f / 9.0f);

	/* Seed horizontal FOV from the player's current vertical FOV on first frame for zero jump. */
	if (!photo.fov_seeded)
	{
		float current_vfov = window->rasterizer_camera.vertical_field_of_view;

		if (current_vfov > 0.05f && current_vfov < 3.0f)
		{
			float hfov_deg = 2.0f * atanf(tanf(current_vfov * 0.5f) * aspect) * PHOTO_RAD_TO_DEG;

			photo.fov_deg = photo_clamp(hfov_deg, PHOTO_FOV_MIN, PHOTO_FOV_MAX);
			photo.default_fov_deg = photo.fov_deg;
			photo.prev_fov_deg = photo.fov_deg;
		}
		photo.fov_seeded = TRUE;
	}

	photo_basis(photo.yaw, photo.pitch, photo.roll, &forward, &right, &up);
	(void)right;
	vfov = 2.0f * atanf(tanf(photo.fov_deg * 0.5f * PHOTO_DEG_TO_RAD) / aspect);
	window->rasterizer_camera.position = photo.position;
	window->rasterizer_camera.forward = forward;
	window->rasterizer_camera.up = up;
	window->rasterizer_camera.vertical_field_of_view = vfov;
}

void photo_mode_emit_stream(void)
{
	if (photo.active && photo.unbiased)
		xgpu_backend_photo_mode(1u, photo.sample_index, photo.bounces, 0u);
	else
		xgpu_backend_photo_mode(0u, 0u, 0u, 0u);
}

static void photo_draw_centered_line(long font_index, short cx, short y, short line_height,
	float scale, real_argb_color const *color, char const *text)
{
	rectangle2d bounds;

	bounds.x0 = (short)(cx - 1200);
	bounds.x1 = (short)(cx + 1200);
	bounds.y0 = y;
	bounds.y1 = (short)(y + line_height * 2);
	rasterizer_text_set_scale(scale, (real)cx, (real)y);
	draw_string_set_draw_mode(font_index, NONE, _photo_text_centered, 0, color);
	rasterizer_draw_string(&bounds, NULL, NULL, 0, text);
}

void photo_mode_draw_overlay(void)
{
	static real_argb_color const color_accum = { 1.0f, 0.35f, 0.88f, 1.0f };
	static real_argb_color const color_preview = { 1.0f, 1.0f, 0.78f, 0.32f };
	static real_argb_color const color_white = { 1.0f, 0.94f, 0.95f, 0.97f };
	static real_argb_color const color_hint = { 1.0f, 0.72f, 0.78f, 0.84f };
	static real_argb_color const color_toast = { 1.0f, 0.42f, 0.96f, 0.62f };
	rectangle2d const *screen = &render.camera.viewport_bounds;
	long font_index;
	struct font_header *font;
	short width, height, cx, line_height;
	unsigned long long now_ns;
	boolean show_toast;

	/* Hide all Photo Mode UI during the 1-frame PNG capture. */
	if (!photo.active || photo.capturing)
		return;
	width = (short)(screen->x1 - screen->x0);
	height = (short)(screen->y1 - screen->y0);
	font_index = interface_get_tag_index(_interface_font_terminal);
	if (font_index == NONE || width <= 0 || height <= 0)
		return;
	font = font_definition_get(font_index);
	if (!font)
		return;
	line_height = (short)(font->ascending_height + font->descending_height + font->leading_height);
	if (line_height < 10)
		line_height = 14;
	cx = (short)((screen->x0 + screen->x1) / 2);
	now_ns = SDL_GetTicksNS();
	show_toast = photo.toast_text[0] != '\0' && now_ns < photo.toast_until_ns;

	if (photo.hud_hidden && !show_toast)
		return;

	rasterizer_text_set_shadow_color(0xFF000000);

	if (!photo.hud_hidden)
	{
		char status_line[160];
		char telemetry_line[160];
		char const *hints_line;
		char const *speed_text;
		real_argb_color const *status_color;
		float roll_deg = photo.roll * PHOTO_RAD_TO_DEG;
		float status_scale = 0.76f;
		float hint_scale = 0.64f;
		short row_step = (short)(line_height * status_scale + 3.0f);
		short hint_step = (short)(line_height * hint_scale + 2.0f);
		short pad_y = 6;
		short strip_height = (short)(pad_y * 2 + row_step * 2 + hint_step);
		short strip_margin_x = (short)MAX(12, width / 24);
		short strip_y0 = (short)(screen->y1 - strip_height - 8);
		rectangle2d panel;

		if (fabsf(roll_deg) < 0.05f)
			roll_deg = 0.0f;
		speed_text = photo.speed_mult > 1.5f ? "3.0X" : photo.speed_mult < 0.5f ? "0.2X" : "1.0X";

		if (lt_lights_pass_on())
		{
			if (!photo.unbiased)
			{
				snprintf(status_line, sizeof(status_line), "PHOTO MODE  -  FAST (DENOISED)");
				status_color = &color_toast;
			}
			else if (photo.sample_index > 0u)
			{
				snprintf(status_line, sizeof(status_line), "UNBIASED PT  -  %u SPP  -  %u %s",
					photo.sample_index, photo.bounces, photo.bounces == 1u ? "BOUNCE" : "BOUNCES");
				status_color = &color_accum;
			}
			else
			{
				snprintf(status_line, sizeof(status_line), "UNBIASED PT PREVIEW  -  %u %s",
					photo.bounces, photo.bounces == 1u ? "BOUNCE" : "BOUNCES");
				status_color = &color_preview;
			}
		}
		else
		{
			snprintf(status_line, sizeof(status_line), "PHOTO MODE");
			status_color = &color_white;
		}

		snprintf(telemetry_line, sizeof(telemetry_line), "FOV %.0f DEG  |  ROLL %.0f DEG  |  SPEED %s",
			photo.fov_deg, roll_deg, speed_text);

		hints_line = photo.gamepad_used ?
			(lt_lights_pass_on() ?
				(photo.unbiased ?
					"[LS] Move  [RT/LT] Up/Dn  [RS] Look  [LB/RB] Roll  [D-Up/Dn] FOV  [D-Right] Fast  [X] Reset  [Y] HUD  [A] Snap  [B] Exit" :
					"[LS] Move  [RT/LT] Up/Dn  [RS] Look  [LB/RB] Roll  [D-Up/Dn] FOV  [D-Right] Unbiased  [X] Reset  [Y] HUD  [A] Snap  [B] Exit") :
				"[LS] Move  [RT/LT] Up/Dn  [RS] Look  [LB/RB] Roll  [D-Up/Dn] FOV  [X] Reset  [Y] HUD  [A] Snap  [B] Exit") :
			lt_lights_pass_on() ?
				(photo.unbiased ?
					"[WASD] Move  [Space/Ctrl] Up/Dn  [Q/E] Roll  [Wheel/Z/X] FOV  [R] Reset  [M] Fast Mode  [B] Bounces  [H] HUD  [Enter/F10] Snap  [Esc] Exit" :
					"[WASD] Move  [Space/Ctrl] Up/Dn  [Q/E] Roll  [Wheel/Z/X] FOV  [R] Reset  [M] Unbiased PT  [H] HUD  [Enter/F10] Snap  [Esc] Exit") :
				"[WASD] Move  [Space/Ctrl] Up/Dn  [Q/E] Roll  [Wheel/Z/X] FOV  [R] Reset  [H] HUD  [Enter/F10] Snap  [Esc] Exit";

		panel.x0 = (short)(screen->x0 + strip_margin_x);
		panel.x1 = (short)(screen->x1 - strip_margin_x);
		panel.y0 = strip_y0;
		panel.y1 = (short)(strip_y0 + strip_height);
		draw_quad(&panel, 0xA80A1018);

		photo_draw_centered_line(font_index, cx, (short)(strip_y0 + pad_y), line_height,
			status_scale, status_color, status_line);
		photo_draw_centered_line(font_index, cx, (short)(strip_y0 + pad_y + row_step), line_height,
			status_scale, &color_white, telemetry_line);
		photo_draw_centered_line(font_index, cx, (short)(strip_y0 + pad_y + row_step * 2), line_height,
			hint_scale, &color_hint, hints_line);
	}

	if (show_toast)
	{
		float toast_scale = 0.80f;
		short toast_h = (short)(line_height * toast_scale + 10.0f);
		short toast_y0 = photo.hud_hidden ? (short)(screen->y1 - toast_h - 14) :
			(short)(screen->y1 - toast_h - 68);
		rectangle2d measure_bounds, text_bounds, cursor_bounds, pill;
		short text_w;

		measure_bounds.x0 = 0;
		measure_bounds.x1 = 0x3FFF;
		measure_bounds.y0 = 0;
		measure_bounds.y1 = 0x3FFF;
		draw_string_set_draw_mode(font_index, NONE, _photo_text_left, 0, &color_toast);
		draw_string_compute_bounds(&measure_bounds, photo.toast_text, &text_bounds, &cursor_bounds);
		text_w = (short)((float)(text_bounds.x1 - text_bounds.x0) * toast_scale);

		pill.x0 = (short)(cx - text_w / 2 - 14);
		pill.x1 = (short)(cx + text_w / 2 + 14);
		pill.y0 = toast_y0;
		pill.y1 = (short)(toast_y0 + toast_h);
		draw_quad(&pill, 0xC8081410);

		photo_draw_centered_line(font_index, cx, (short)(toast_y0 + 5), line_height,
			toast_scale, &color_toast, photo.toast_text);
	}

	rasterizer_text_set_scale(1.0f, 0.0f, 0.0f);
	rasterizer_text_set_shadow_color(0);
}
