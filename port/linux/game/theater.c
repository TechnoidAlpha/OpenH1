/*
THEATER.C

SOTA Halo 3-style Theater playback controller, interactive timeline scrubber,
auto-detected highlight markers, keyframe camera splines, live Path-Traced
cinematography (DoF + Classic/PT A/B), and offline unbiased PT clip export over
GOAT H1's deterministic demo playback (port/linux/game/demo.c).

Camera modes (cycle with C / Backspace / Gamepad Y):
  0. 1ST PERSON  - exact recorded player/bot eyes
  1. 3RD PERSON  - smooth collision-safe orbit camera around selected player/bot
  2. FREE CAM    - smooth frame-rate-independent 6DOF flying camera

SOTA Theater features:
  1. Exact-tick sub-snapshot seeking + interactive cursor scrubber (M / F2 / MMB)
  2. Auto-detected highlight pips (Kills, Multikills, Deaths, Objectives, Reverts,
     Bookmarks) on the timeline bar (G / Shift+G jump)
  3. Live PT Cinematography: curated DoF / Anamorphic 2:1 bokeh with follow-focus
     (O) + live Classic (2001) <-> Path Traced A/B toggle (T)
  4. Keyframe Camera Splines: drop keyframes (K), clear (Shift+K), play smooth
     Centripetal Catmull-Rom dolly/orbit path (V)
  5. Offline Unbiased PT Clip Export: Mark In (1), Mark Out (2), SPP (4),
     Export deterministic multi-SPP lossless PNG frames + FFmpeg scripts (3 / F6)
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
#include "lt_lights.h"
#include "network_chat.h"
#include "photo_mode.h"
#include "theater.h"
#include "theater_cinema.h"
#include "theater_spline.h"
#include "../include/halo_keyboard.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

unsigned long long SDL_GetTicksNS(void);
void platform_log(char const *format, ...);
void draw_quad(rectangle2d *rectangle, pixel32 color);
int halo_world_ao_ray_queries(void);

#define THEATER_PI 3.14159265358979323846f
#define THEATER_DEG_TO_RAD (THEATER_PI / 180.0f)
#define THEATER_RAD_TO_DEG (180.0f / THEATER_PI)
#define THEATER_PITCH_LIMIT (88.0f * THEATER_DEG_TO_RAD)
#define THEATER_FOV_MIN 15.0f
#define THEATER_FOV_MAX 120.0f
#define THEATER_ORBIT_MIN 0.65f
#define THEATER_ORBIT_MAX 6.0f
#define THEATER_ORBIT_DEFAULT 1.65f
#define THEATER_FREE_BASE_SPEED 3.2f
#define THEATER_MOUSE_SENS 0.0022f
#define THEATER_STICK_SENS 2.1f
#define THEATER_DAMPING 16.0f
#define THEATER_TOAST_NS 2400000000ULL
#define THEATER_SCRUB_INTERVAL_NS 75000000ULL

enum
{
	_theater_camera_first_person = 0,
	_theater_camera_third_person = 1,
	_theater_camera_free = 2,
	NUMBER_OF_THEATER_CAMERA_MODES = 3
};

enum
{
	_theater_btn_play = 0,
	_theater_btn_rew,
	_theater_btn_fwd,
	_theater_btn_cam,
	_theater_btn_spline,
	_theater_btn_dof,
	_theater_btn_classic,
	_theater_btn_export,
	NUMBER_OF_THEATER_BUTTONS
};

struct theater_ui_rect
{
	short x0, y0, x1, y1;
	boolean valid;
};

static real const theater_speeds[] = { 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f };
#define THEATER_DEFAULT_SPEED_INDEX 3

static struct
{
	boolean session_active;
	boolean hud_hidden;
	boolean user_paused;
	boolean gamepad_used;
	boolean cursor_mode;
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
	float free_roll;
	float free_target_yaw;
	float free_target_pitch;
	float free_fov_deg;
	boolean free_seeded;
	real_vector3d free_vel;

	/* Last rendered camera pose (used for zero-jump Free Cam & Keyframe capture) */
	real_point3d last_cam_pos;
	real_vector3d last_cam_fwd;
	float last_cam_yaw;
	float last_cam_pitch;
	float last_cam_roll;
	float last_cam_hfov_deg;
	boolean last_cam_valid;

	/* Interactive scrubber & clickable button rects (in viewport pixels) */
	struct theater_ui_rect bar_rect;
	struct theater_ui_rect btn_rects[NUMBER_OF_THEATER_BUTTONS];
	short vp_x0, vp_y0, vp_w, vp_h;
	boolean dragging_bar;
	unsigned long long last_scrub_ns;
	float cursor_norm_x;
	float cursor_norm_y;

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
	int prev_cursor_toggle;
	int prev_mouse_left;
	int prev_highlight_prev;
	int prev_highlight_next;
	int prev_keyframe_add;
	int prev_keyframe_clear;
	int prev_spline_toggle;
	int prev_dof_cycle;
	int prev_classic_toggle;
	int prev_clip_in;
	int prev_clip_out;
	int prev_clip_export;
	int prev_export_spp;

	/* Short status toast */
	unsigned long long toast_until_ns;
	char toast_text[128];
} theater;

/* ---------- math helpers */

static float theater_clamp(float v, float lo, float hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

static void theater_basis_roll(float yaw, float pitch, float roll,
	real_vector3d *forward, real_vector3d *right, real_vector3d *up)
{
	float cy = cosf(yaw);
	float sy = sinf(yaw);
	float cp = cosf(pitch);
	float sp = sinf(pitch);
	float cr = cosf(roll);
	float sr = sinf(roll);
	real_vector3d r0, u0;

	forward->i = cp * cy;
	forward->j = cp * sy;
	forward->k = sp;

	r0.i = sy;
	r0.j = -cy;
	r0.k = 0.0f;

	u0.i = -sp * cy;
	u0.j = -sp * sy;
	u0.k = cp;

	right->i = r0.i * cr + u0.i * sr;
	right->j = r0.j * cr + u0.j * sr;
	right->k = r0.k * cr + u0.k * sr;

	up->i = u0.i * cr - r0.i * sr;
	up->j = u0.j * cr - r0.j * sr;
	up->k = u0.k * cr - r0.k * sr;
}

static void theater_toast(char const *text)
{
	if (!text || !text[0])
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

/* Interpolated object & unit poses (render_interpolation.c) for silky 120+ FPS 3rd-person follow */
void render_interpolation_object_origin(long object_index, real_point3d *origin);
void render_interpolation_unit_camera_position(long unit_index, real_point3d *position);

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
		render_interpolation_unit_camera_position(unit_index, eye);
	else
	{
		render_interpolation_object_origin(unit_index, eye);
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
	theater_cinema_reset();
	theater_spline_reset();
	memset(&theater, 0, sizeof(theater));
	theater.camera_mode = _theater_camera_first_person;
	theater.speed_index = THEATER_DEFAULT_SPEED_INDEX;
	theater.followed_player_index = NONE;
	theater.orbit_dist = THEATER_ORBIT_DEFAULT;
	theater.orbit_pitch = -0.22f;
	theater.free_fov_deg = 78.0f;
	theater.last_cam_hfov_deg = 78.0f;
	theater.cursor_norm_x = 0.5f;
	theater.cursor_norm_y = 0.5f;
	theater.last_ns = SDL_GetTicksNS();
}

int theater_active(void)
{
	return demo_playing() ? 1 : 0;
}

int theater_hud_hidden(void)
{
	return (theater.hud_hidden || theater_cinema_export_active()) ? 1 : 0;
}

int theater_wants_paused(void)
{
	return (demo_playing() && (theater.user_paused || theater_cinema_export_active())) ? 1 : 0;
}

int theater_cursor_active(void)
{
	return (demo_playing() && theater.cursor_mode && !theater_cinema_export_active() &&
		!photo_mode_active() && !ui_widgets_active()) ? 1 : 0;
}

int theater_exporting(void)
{
	return (demo_playing() && theater_cinema_export_active()) ? 1 : 0;
}

int theater_wants_neutral_perspective(void)
{
	if (!demo_playing())
		return 0;
	if (theater_spline_enabled())
		return 1;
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
	if (theater.hud_hidden || theater_cinema_export_active())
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
	theater_cinema_reset();
	theater_spline_reset();
	theater.session_active = FALSE;
	demo_playback_cancel();
}

void theater_exit_to_main_menu(void)
{
	theater_cinema_reset();
	theater_spline_reset();
	theater.session_active = FALSE;
	demo_playback_cancel();
}

/* ---------- bookmark & highlight navigation */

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
	demo_playback_seek_exact(best > 2 * TICKS_PER_SECOND ? best - 2 * TICKS_PER_SECOND : 0);
	snprintf(msg, sizeof(msg), "BOOKMARK %ld:%02ld",
		(best / TICKS_PER_SECOND) / 60, (best / TICKS_PER_SECOND) % 60);
	theater_toast(msg);
}

static void theater_jump_highlight(struct demo_playback_status const *st, int direction)
{
	static struct demo_highlight list[DEMO_MAXIMUM_HIGHLIGHTS];
	long count = demo_playback_get_highlights(list, DEMO_MAXIMUM_HIGHLIGHTS);
	long best_idx = NONE;
	long i;
	char msg[96];

	if (!st || count <= 0)
	{
		theater_toast("NO HIGHLIGHTS DETECTED YET");
		return;
	}
	if (direction > 0)
	{
		for (i = 0; i < count; i++)
		{
			if (list[i].tick > st->ticks + 2 * TICKS_PER_SECOND)
			{
				best_idx = i;
				break;
			}
		}
		if (best_idx == NONE)
			best_idx = 0;
	}
	else
	{
		for (i = count - 1; i >= 0; i--)
		{
			if (list[i].tick < st->ticks - 2 * TICKS_PER_SECOND)
			{
				best_idx = i;
				break;
			}
		}
		if (best_idx == NONE)
			best_idx = count - 1;
	}
	demo_playback_seek_exact(list[best_idx].tick > 2 * TICKS_PER_SECOND ?
		list[best_idx].tick - 2 * TICKS_PER_SECOND : 0);
	snprintf(msg, sizeof(msg), "%s  %ld:%02ld",
		list[best_idx].label[0] ? list[best_idx].label : "HIGHLIGHT",
		(list[best_idx].tick / TICKS_PER_SECOND) / 60,
		(list[best_idx].tick / TICKS_PER_SECOND) % 60);
	theater_toast(msg);
}

/* ---------- shared actions (keyboard / gamepad / clickable HUD buttons) */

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
	theater.free_roll = theater.last_cam_valid ? theater.last_cam_roll : 0.0f;
	theater.free_target_yaw = theater.free_yaw;
	theater.free_target_pitch = theater.free_pitch;
	theater.free_vel.i = theater.free_vel.j = theater.free_vel.k = 0.0f;
	theater.free_seeded = TRUE;
}

static void theater_do_play_pause(struct demo_playback_status const *st)
{
	boolean next_paused = !st->paused;

	theater.user_paused = next_paused;
	demo_playback_set_paused(next_paused);
	theater_toast(next_paused ? "PAUSED" : "PLAYING");
}

static void theater_do_cycle_camera(void)
{
	static char const *const mode_names[] = {
		"CAMERA: 1ST PERSON",
		"3RD PERSON — MOVE MOUSE TO ORBIT, SCROLL TO ZOOM, [M] FOR BAR",
		"FREE CAM — WASD + MOUSE TO FLY, [M] FOR BAR"
	};

	if (theater_spline_enabled())
		theater_spline_set_enabled(FALSE);
	theater.camera_mode = (theater.camera_mode + 1) % NUMBER_OF_THEATER_CAMERA_MODES;
	if (theater.camera_mode == _theater_camera_free)
	{
		theater_seed_free_cam();
		theater.cursor_mode = FALSE;
		theater.dragging_bar = FALSE;
	}
	else if (theater.camera_mode == _theater_camera_third_person)
	{
		theater.orbit_seeded = FALSE;
		theater.cursor_mode = FALSE;
		theater.dragging_bar = FALSE;
	}
	theater_toast(mode_names[theater.camera_mode]);
}

static void theater_do_toggle_spline(void)
{
	if (theater_spline_enabled())
	{
		theater_spline_set_enabled(FALSE);
		if (theater.camera_mode == _theater_camera_free)
			theater_seed_free_cam();
		theater_toast("SPLINE PATH: OFF");
	}
	else if (theater_spline_count() < 2)
	{
		theater_toast("DROP 2+ KEYFRAMES FIRST [K]");
	}
	else
	{
		theater_spline_set_enabled(TRUE);
		theater_toast("SPLINE PATH: ACTIVE");
	}
}

static void theater_do_cycle_dof(void)
{
	char msg[96];

	if (!lt_lights_pass_on())
	{
		theater_toast("DOF REQUIRES PATH TRACING [T]");
		return;
	}
	theater_cinema_cycle_dof();
	snprintf(msg, sizeof(msg), "DOF: %s", theater_cinema_dof_label());
	theater_toast(msg);
}

static void theater_do_toggle_classic(void)
{
	if (!halo_world_ao_ray_queries())
	{
		theater_toast("PATH TRACING UNAVAILABLE ON THIS GPU");
		return;
	}
	theater_cinema_toggle_classic();
	theater_toast(theater_cinema_classic_active() ? "RENDERER: CLASSIC (2001)" : "RENDERER: PATH TRACED");
}

static void theater_do_toggle_export(struct demo_playback_status const *st)
{
	char msg[128];

	if (theater_cinema_export_active())
	{
		theater_cinema_export_cancel(msg, sizeof(msg));
		theater_toast(msg[0] ? msg : "CLIP EXPORT CANCELLED");
		return;
	}
	theater.cursor_mode = FALSE;
	theater.dragging_bar = FALSE;
	if (!theater_cinema_export_start(st->map_name, st->ticks, st->length_ticks, msg, sizeof(msg)))
	{
		theater_toast(msg[0] ? msg : "EXPORT FAILED");
		return;
	}
	theater.user_paused = TRUE;
	theater_toast("EXPORTING CLIP (PRESS F6/3 TO CANCEL)");
}

static boolean theater_point_in_rect(short px, short py, struct theater_ui_rect const *r, short pad)
{
	return (r && r->valid && px >= r->x0 - pad && px <= r->x1 + pad && py >= r->y0 - pad && py <= r->y1 + pad)
		? TRUE : FALSE;
}

static void theater_handle_cursor_input(struct halo_theater_input const *in, struct demo_playback_status const *st,
	unsigned long long now_ns)
{
	short mx, my;
	boolean clicked = (in->mouse_left && !theater.prev_mouse_left) ? TRUE : FALSE;

	theater.cursor_norm_x = theater_clamp(in->mouse_norm_x, 0.0f, 1.0f);
	theater.cursor_norm_y = theater_clamp(in->mouse_norm_y, 0.0f, 1.0f);
	if (theater.vp_w <= 0 || theater.vp_h <= 0)
		return;

	mx = (short)(theater.vp_x0 + (short)(theater.cursor_norm_x * (float)theater.vp_w));
	my = (short)(theater.vp_y0 + (short)(theater.cursor_norm_y * (float)theater.vp_h));

	if (!in->mouse_left)
	{
		theater.dragging_bar = FALSE;
		return;
	}

	if (clicked && theater_point_in_rect(mx, my, &theater.bar_rect, 10))
		theater.dragging_bar = TRUE;

	if (theater.dragging_bar && theater.bar_rect.valid && theater.bar_rect.x1 > theater.bar_rect.x0 && st->length_ticks > 0)
	{
		if (clicked || now_ns - theater.last_scrub_ns >= THEATER_SCRUB_INTERVAL_NS)
		{
			float frac = theater_clamp((float)(mx - theater.bar_rect.x0) / (float)(theater.bar_rect.x1 - theater.bar_rect.x0),
				0.0f, 1.0f);
			long target_tick = (long)(frac * (float)st->length_ticks);

			theater.last_scrub_ns = now_ns;
			demo_playback_seek_exact(target_tick);
		}
		return;
	}

	/* Allow dragging in the viewport above the HUD bar to orbit 3rd-person cam even while cursor is on. */
	if (theater.camera_mode == _theater_camera_third_person && !theater_spline_enabled())
	{
		if (in->wheel != 0.0f)
			theater.orbit_dist = theater_clamp(theater.orbit_dist - in->wheel * 0.22f, THEATER_ORBIT_MIN, THEATER_ORBIT_MAX);
		if (in->mouse_left && !theater.dragging_bar && my < theater.vp_y0 + theater.vp_h - 130)
		{
			theater.orbit_yaw -= in->mouse_dx * THEATER_MOUSE_SENS;
			theater.orbit_pitch = theater_clamp(theater.orbit_pitch - in->mouse_dy * THEATER_MOUSE_SENS, -1.35f, 1.35f);
			return;
		}
	}

	if (!clicked)
		return;

	if (theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_play], 2))
		theater_do_play_pause(st);
	else if (theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_rew], 2))
	{
		demo_playback_seek_delta(-10);
		theater_toast("REWIND 10s");
	}
	else if (theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_fwd], 2))
	{
		demo_playback_seek_delta(10);
		theater_toast("FORWARD 10s");
	}
	else if (theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_cam], 2))
		theater_do_cycle_camera();
	else if (theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_spline], 2))
		theater_do_toggle_spline();
	else if (theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_dof], 2))
		theater_do_cycle_dof();
	else if (theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_classic], 2))
		theater_do_toggle_classic();
	else if (theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_export], 2))
		theater_do_toggle_export(st);
}

/* ---------- per-frame update */

static void theater_latch_edges(struct halo_theater_input const *in)
{
	theater.prev_play_pause = in->play_pause;
	theater.prev_seek_back = in->seek_back;
	theater.prev_seek_forward = in->seek_forward;
	theater.prev_speed_down = in->speed_down;
	theater.prev_speed_up = in->speed_up;
	theater.prev_step_tick = in->step_tick;
	theater.prev_bookmark_prev = in->bookmark_prev;
	theater.prev_bookmark_next = in->bookmark_next;
	theater.prev_camera_cycle = in->camera_cycle;
	theater.prev_player_prev = in->player_prev;
	theater.prev_player_next = in->player_next;
	theater.prev_hide_hud = in->hide_hud;
	theater.prev_cursor_toggle = in->cursor_toggle;
	theater.prev_mouse_left = in->mouse_left;
	theater.prev_highlight_prev = in->highlight_prev;
	theater.prev_highlight_next = in->highlight_next;
	theater.prev_keyframe_add = in->keyframe_add;
	theater.prev_keyframe_clear = in->keyframe_clear;
	theater.prev_spline_toggle = in->spline_toggle;
	theater.prev_dof_cycle = in->dof_cycle;
	theater.prev_classic_toggle = in->classic_toggle;
	theater.prev_clip_in = in->clip_mark_in;
	theater.prev_clip_out = in->clip_mark_out;
	theater.prev_clip_export = in->clip_export;
	theater.prev_export_spp = in->export_spp_cycle;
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
		if (theater_cinema_export_active())
		{
			char toast[128];

			toast[0] = '\0';
			theater_cinema_export_cancel(toast, sizeof(toast));
			if (toast[0])
				theater_toast(toast);
			theater.user_paused = game_time_initialized() ? game_time_get_paused() : FALSE;
		}
		theater.needs_edge_sync = TRUE;
		theater.dragging_bar = FALSE;
		if (photo_mode_active())
			theater.was_in_photo_mode = TRUE;
		return;
	}

	halo_theater_input(&in);
	theater.gamepad_used = in.gamepad_used ? TRUE : FALSE;

	if (theater.was_in_photo_mode)
	{
		theater.was_in_photo_mode = FALSE;
		if (theater.user_paused || st.at_end)
			sound_pause(TRUE);
	}
	if (theater.needs_edge_sync)
	{
		theater.needs_edge_sync = FALSE;
		theater_latch_edges(&in);
		return;
	}

	/* Offline Unbiased PT Clip Export state machine */
	if (theater_cinema_export_active())
	{
		char toast[128];

		toast[0] = '\0';
		if (in.clip_export && !theater.prev_clip_export)
		{
			theater_cinema_export_cancel(toast, sizeof(toast));
			theater.user_paused = game_time_initialized() ? game_time_get_paused() : FALSE;
			theater_toast(toast[0] ? toast : "CLIP EXPORT CANCELLED");
		}
		else if (theater_cinema_export_update(st.ticks, demo_playback_seeking(), st.at_end, toast, sizeof(toast)))
		{
			theater.user_paused = game_time_initialized() ? game_time_get_paused() : FALSE;
			if (toast[0])
				theater_toast(toast);
		}
		theater_latch_edges(&in);
		return;
	}

	/* Interactive cursor mode toggle (M / F2 / Middle Mouse) */
	if (in.cursor_toggle && !theater.prev_cursor_toggle)
	{
		theater.cursor_mode = !theater.cursor_mode;
		theater.dragging_bar = FALSE;
		if (theater.cursor_mode && theater.hud_hidden)
			theater.hud_hidden = FALSE;
		theater_toast(theater.cursor_mode ? "SCRUB CURSOR: ON [M]" : "CAMERA LOOK: ON");
	}
	if (theater.cursor_mode)
		theater_handle_cursor_input(&in, &st, now_ns);

	/* Play / Pause */
	if (in.play_pause && !theater.prev_play_pause)
		theater_do_play_pause(&st);

	/* Exact-tick seek ±10s (Shift for ±30s) */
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

	/* Single-tick step while paused */
	if (in.step_tick && !theater.prev_step_tick)
	{
		if (st.paused)
		{
			theater.user_paused = TRUE;
			demo_playback_step_tick();
		}
		else if (in.gamepad_used)
		{
			theater_jump_highlight(&st, 1);
		}
		else
		{
			theater.user_paused = TRUE;
			demo_playback_set_paused(TRUE);
			demo_playback_step_tick();
		}
	}

	/* Bookmarks & auto-detected highlight jumps */
	if (in.bookmark_prev && !theater.prev_bookmark_prev)
		theater_jump_bookmark(&st, -1);
	if (in.bookmark_next && !theater.prev_bookmark_next)
		theater_jump_bookmark(&st, 1);
	if (in.highlight_prev && !theater.prev_highlight_prev)
		theater_jump_highlight(&st, -1);
	if (in.highlight_next && !theater.prev_highlight_next)
		theater_jump_highlight(&st, 1);

	/* Hide / Show Theater HUD */
	if (in.hide_hud && !theater.prev_hide_hud)
	{
		theater.hud_hidden = !theater.hud_hidden;
		if (theater.hud_hidden)
			theater.cursor_mode = FALSE;
	}

	/* Camera mode & player POV */
	if (in.camera_cycle && !theater.prev_camera_cycle)
		theater_do_cycle_camera();
	if (in.player_next && !theater.prev_player_next)
		theater_cycle_player(1);
	if (in.player_prev && !theater.prev_player_prev)
		theater_cycle_player(-1);

	/* Keyframe Camera Splines (K add, Shift+K clear, V toggle playback) */
	if (in.keyframe_add && !theater.prev_keyframe_add)
	{
		char msg[80];
		real_point3d pos = theater.last_cam_valid ? theater.last_cam_pos : theater.free_pos;
		float yaw = theater.last_cam_valid ? theater.last_cam_yaw : theater.free_yaw;
		float pitch = theater.last_cam_valid ? theater.last_cam_pitch : theater.free_pitch;
		float roll = theater.last_cam_valid ? theater.last_cam_roll : theater.free_roll;
		float fov = theater.last_cam_valid ? theater.last_cam_hfov_deg : theater.free_fov_deg;

		if (theater_spline_add(st.ticks, &pos, yaw, pitch, roll, fov, theater_cinema_dof_preset()))
		{
			snprintf(msg, sizeof(msg), "KEYFRAME #%d @ %ld:%02ld",
				theater_spline_count(),
				(st.ticks / TICKS_PER_SECOND) / 60, (st.ticks / TICKS_PER_SECOND) % 60);
			theater_toast(msg);
		}
		else
		{
			theater_toast("KEYFRAME LIST FULL (64 MAX)");
		}
	}
	if (in.keyframe_clear && !theater.prev_keyframe_clear)
	{
		theater_spline_clear();
		theater_toast("CAMERA KEYFRAMES CLEARED");
	}
	if (in.spline_toggle && !theater.prev_spline_toggle)
		theater_do_toggle_spline();

	/* Live PT Cinematography (O DoF, T Classic/PT A/B) */
	if (in.dof_cycle && !theater.prev_dof_cycle)
		theater_do_cycle_dof();
	if (in.classic_toggle && !theater.prev_classic_toggle)
		theater_do_toggle_classic();

	/* Clip Export In / Out / SPP / Start (1, 2, 4, 3/F6) */
	if (in.clip_mark_in && !theater.prev_clip_in)
	{
		char msg[64];

		theater_cinema_mark_in(st.ticks);
		snprintf(msg, sizeof(msg), "CLIP IN: %ld:%02ld",
			(st.ticks / TICKS_PER_SECOND) / 60, (st.ticks / TICKS_PER_SECOND) % 60);
		theater_toast(msg);
	}
	if (in.clip_mark_out && !theater.prev_clip_out)
	{
		char msg[64];

		theater_cinema_mark_out(st.ticks);
		snprintf(msg, sizeof(msg), "CLIP OUT: %ld:%02ld",
			(st.ticks / TICKS_PER_SECOND) / 60, (st.ticks / TICKS_PER_SECOND) % 60);
		theater_toast(msg);
	}
	if (in.export_spp_cycle && !theater.prev_export_spp)
	{
		char msg[64];

		theater_cinema_cycle_export_spp();
		snprintf(msg, sizeof(msg), "EXPORT QUALITY: %d SPP", theater_cinema_export_spp());
		theater_toast(msg);
	}
	if (in.clip_export && !theater.prev_clip_export)
		theater_do_toggle_export(&st);

	/* Update manual camera controls when not in cursor mode and not playing spline */
	alpha = 1.0f - expf(-THEATER_DAMPING * dt);
	if (!theater.cursor_mode && !theater_spline_enabled())
	{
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

			theater.free_target_yaw -= in.mouse_dx * THEATER_MOUSE_SENS + in.stick_rx * THEATER_STICK_SENS * dt;
			theater.free_target_pitch = theater_clamp(
				theater.free_target_pitch - in.mouse_dy * THEATER_MOUSE_SENS + in.stick_ry * THEATER_STICK_SENS * dt,
				-THEATER_PITCH_LIMIT, THEATER_PITCH_LIMIT);
			theater.free_yaw += (theater.free_target_yaw - theater.free_yaw) * alpha;
			theater.free_pitch += (theater.free_target_pitch - theater.free_pitch) * alpha;

			theater_basis_roll(theater.free_yaw, theater.free_pitch, theater.free_roll, &forward, &right, &up);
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
	}

	theater_latch_edges(&in);
}

/* ---------- camera application (called from main.c before render) */

void theater_apply_camera(struct render_window *window)
{
	rectangle2d const *vb;
	float width, height, aspect;
	real_vector3d forward, right, up;
	struct demo_playback_status st;
	struct theater_export_status export_st;
	boolean has_target = FALSE;
	real_point3d target_pos;
	unsigned int dof_sample = 0u;

	if (!window || !demo_playing() || photo_mode_active())
		return;

	vb = &window->rasterizer_camera.viewport_bounds;
	width = (float)(vb->x1 - vb->x0);
	height = (float)(vb->y1 - vb->y0);
	aspect = (width > 0.0f && height > 0.0f) ? theater_clamp(width / height, 0.5f, 4.0f) : (16.0f / 9.0f);

	/* Keyframe Camera Spline overrides manual camera when active. */
	if (theater_spline_enabled() && demo_playback_get_status(&st))
	{
		real_point3d sp_pos;
		float sp_yaw, sp_pitch, sp_roll, sp_fov;
		int sp_dof = _photo_mode_dof_off;
		float frac = (st.paused || theater_cinema_export_active() || demo_playback_seeking()) ?
			0.0f : (float)game_time_get_tick_fraction();
		float exact_tick = (float)st.ticks + theater_clamp(frac, 0.0f, 1.0f);

		if (theater_spline_evaluate(exact_tick, &sp_pos, &sp_yaw, &sp_pitch, &sp_roll, &sp_fov, &sp_dof))
		{
			float vfov = 2.0f * atanf(tanf(sp_fov * 0.5f * THEATER_DEG_TO_RAD) / aspect);

			theater_basis_roll(sp_yaw, sp_pitch, sp_roll, &forward, &right, &up);
			window->rasterizer_camera.position = sp_pos;
			window->rasterizer_camera.forward = forward;
			window->rasterizer_camera.up = up;
			window->rasterizer_camera.vertical_field_of_view = vfov;
			theater.last_cam_yaw = sp_yaw;
			theater.last_cam_pitch = sp_pitch;
			theater.last_cam_roll = sp_roll;
			if (sp_dof != theater_cinema_dof_preset() && lt_lights_pass_on())
				theater_cinema_set_dof(sp_dof);
		}
	}
	else if (theater.camera_mode == _theater_camera_first_person)
	{
		if (!theater_following_local_player())
		{
			real_point3d eye;
			real_vector3d look;

			if (theater_followed_unit_pose(&eye, &look))
			{
				float yaw = atan2f(look.j, look.i);
				float pitch = asinf(theater_clamp(look.k, -0.999f, 0.999f));

				theater_basis_roll(yaw, pitch, 0.0f, &forward, &right, &up);
				window->rasterizer_camera.position = eye;
				window->rasterizer_camera.forward = forward;
				window->rasterizer_camera.up = up;
			}
		}
		theater.last_cam_roll = 0.0f;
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

			theater_basis_roll(theater.orbit_yaw, theater.orbit_pitch, 0.0f, &forward, &right, &up);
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
			has_target = TRUE;
			target_pos = theater.orbit_focus;
			theater.last_cam_roll = 0.0f;
		}
	}
	else if (theater.camera_mode == _theater_camera_free)
	{
		float vfov;

		if (!theater.free_seeded)
			theater_seed_free_cam();
		theater_basis_roll(theater.free_yaw, theater.free_pitch, theater.free_roll, &forward, &right, &up);
		vfov = 2.0f * atanf(tanf(theater.free_fov_deg * 0.5f * THEATER_DEG_TO_RAD) / aspect);
		window->rasterizer_camera.position = theater.free_pos;
		window->rasterizer_camera.forward = forward;
		window->rasterizer_camera.up = up;
		window->rasterizer_camera.vertical_field_of_view = vfov;
		theater.last_cam_roll = theater.free_roll;
	}

	/* Snapshot pose before thin-lens aperture jitter so Free Cam & Keyframes stay exact. */
	theater.last_cam_pos = window->rasterizer_camera.position;
	theater.last_cam_fwd = window->rasterizer_camera.forward;
	theater.last_cam_yaw = atan2f(theater.last_cam_fwd.j, theater.last_cam_fwd.i);
	theater.last_cam_pitch = asinf(theater_clamp(theater.last_cam_fwd.k, -0.999f, 0.999f));
	if (window->rasterizer_camera.vertical_field_of_view > 0.05f &&
		window->rasterizer_camera.vertical_field_of_view < 3.0f)
	{
		theater.last_cam_hfov_deg = 2.0f * atanf(
			tanf(window->rasterizer_camera.vertical_field_of_view * 0.5f) * aspect) * THEATER_RAD_TO_DEG;
	}
	theater.last_cam_valid = TRUE;

	/* Live PT Cinematography follow-focus & thin-lens DoF aperture jitter.
	Thin-lens aperture jitter only runs in unbiased PT mode (clip export) so
	live DLSS-RR / FSR / TAA sub-pixel jitter is never corrupted. */
	theater_cinema_update_focus(&window->rasterizer_camera.position, &window->rasterizer_camera.forward,
		has_target, has_target ? &target_pos : NULL);
	if (theater_cinema_pt_native() && theater_cinema_export_get_status(&export_st) && export_st.active)
		dof_sample = export_st.sample_index;
	theater_cinema_apply_dof_jitter(window, dof_sample);
}

/* ---------- Theater HUD overlay (timeline, highlights, keyframes, buttons, export status) */

static void theater_draw_text(long font_index, short x0, short x1, short y, short line_height,
	float scale, short justification, real_argb_color const *color, char const *text)
{
	rectangle2d bounds;
	real anchor_x;
	float inv_scale = (scale > 0.1f && scale < 1.0f) ? (1.0f / scale) : 1.0f;
	short unscaled_w = (short)((float)(x1 - x0) * inv_scale);

	anchor_x = justification == 2 ? (real)((x0 + x1) / 2) : justification == 1 ? (real)x1 : (real)x0;
	if (justification == 2)
	{
		short half = (short)(unscaled_w / 2);
		bounds.x0 = (short)((short)anchor_x - half);
		bounds.x1 = (short)((short)anchor_x + half);
	}
	else if (justification == 1)
	{
		bounds.x0 = (short)(x1 - unscaled_w);
		bounds.x1 = x1;
	}
	else
	{
		bounds.x0 = x0;
		bounds.x1 = (short)(x0 + unscaled_w);
	}
	bounds.y0 = y;
	bounds.y1 = (short)(y + line_height * 2);
	rasterizer_text_set_scale(scale, anchor_x, (real)y);
	draw_string_set_draw_mode(font_index, NONE, justification, 0, color);
	rasterizer_draw_string(&bounds, NULL, NULL, 0, text);
}

static pixel32 theater_highlight_color(short kind)
{
	switch (kind)
	{
	case _demo_highlight_multikill: return 0xFFFF9820;
	case _demo_highlight_kill:      return 0xFF42F07A;
	case _demo_highlight_death:     return 0xFFFF4A5A;
	case _demo_highlight_objective: return 0xFF45E0FF;
	case _demo_highlight_revert:    return 0xFFC888FF;
	default:                        return 0xFFFFD24A;
	}
}

static void theater_draw_button(long font_index, short line_height, int btn_id,
	short x0, short y0, short w, short h, boolean active, boolean hovered, char const *label)
{
	static real_argb_color const color_white = { 1.0f, 0.96f, 0.98f, 1.0f };
	static real_argb_color const color_on = { 1.0f, 0.45f, 0.90f, 1.0f };
	rectangle2d r;
	pixel32 bg = active ? 0xDD1C4266 : hovered ? 0xDD263A4E : 0xCC121C28;

	r.x0 = x0;
	r.y0 = y0;
	r.x1 = (short)(x0 + w);
	r.y1 = (short)(y0 + h);
	theater.btn_rects[btn_id].x0 = r.x0;
	theater.btn_rects[btn_id].y0 = r.y0;
	theater.btn_rects[btn_id].x1 = r.x1;
	theater.btn_rects[btn_id].y1 = r.y1;
	theater.btn_rects[btn_id].valid = TRUE;
	draw_quad(&r, bg);
	theater_draw_text(font_index, r.x0, r.x1, (short)(y0 + 3), line_height, 0.62f, 2,
		active ? &color_on : &color_white, label);
}

void theater_draw_overlay(void)
{
	static real_argb_color const color_white = { 1.0f, 0.96f, 0.97f, 1.0f };
	static real_argb_color const color_accent = { 1.0f, 0.45f, 0.85f, 1.0f };
	static real_argb_color const color_paused = { 1.0f, 1.0f, 0.80f, 0.35f };
	static real_argb_color const color_hint = { 0.88f, 0.72f, 0.78f, 0.86f };
	static struct demo_highlight highlights[DEMO_MAXIMUM_HIGHLIGHTS];
	struct demo_playback_status st;
	rectangle2d const *screen;
	long font_index;
	struct font_header *font;
	short line_height;
	short width, height;
	unsigned long long now_ns;
	boolean show_toast;
	short panel_y0 = 0;

	/* Never bake HUD pixels into offline exported clip frames. */
	if (!demo_playing() || photo_mode_active() || ui_widgets_active() || theater_cinema_export_active())
		return;
	if (!demo_playback_get_status(&st) || !st.started)
		return;

	screen = &render.camera.viewport_bounds;
	width = (short)(screen->x1 - screen->x0);
	height = (short)(screen->y1 - screen->y0);
	if (width <= 0 || height <= 0)
		return;
	theater.vp_x0 = screen->x0;
	theater.vp_y0 = screen->y0;
	theater.vp_w = width;
	theater.vp_h = height;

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
		char left_line[160];
		char right_line[144];
		char const *hints_line;
		char const *cam_label;
		char const *state_label;
		real_argb_color const *state_color;
		long now_sec = st.ticks / TICKS_PER_SECOND;
		long total_sec = (long)(st.length_ticks / TICKS_PER_SECOND);
		float scale_top = 0.72f;
		float scale_hint = 0.54f;
		short top_h = (short)(line_height * scale_top + 4.0f);
		short hint_h = (short)(line_height * scale_hint + 3.0f);
		short btn_h = (short)(line_height * 0.62f + 8.0f);
		short bar_h = 10;
		short pad_x = 14;
		short pad_y = 7;
		short margin_x = (short)MAX(14, width / 26);
		short panel_h = (short)(pad_y * 2 + top_h + 6 + bar_h + 8 + btn_h + 6 + hint_h);
		rectangle2d panel, bar_bg, bar_fill, knob, mark;
		short bar_x0, bar_x1, bar_y0, bar_w, fill_w;
		short btn_y0, bx;
		short mx = (short)(screen->x0 + (short)(theater.cursor_norm_x * (float)width));
		short my = (short)(screen->y0 + (short)(theater.cursor_norm_y * (float)height));
		float frac;
		long i, hl_count, kf_count;
		long clip_in = -1, clip_out = -1;
		boolean has_clip;

		panel_y0 = (short)(screen->y1 - panel_h - 10);
		panel.x0 = (short)(screen->x0 + margin_x);
		panel.x1 = (short)(screen->x1 - margin_x);
		panel.y0 = panel_y0;
		panel.y1 = (short)(panel_y0 + panel_h);
		draw_quad(&panel, 0xBC080E16);

		cam_label = theater_spline_enabled() ? "SPLINE CAM" :
			theater.camera_mode == _theater_camera_free ? "FREE CAM" :
			theater.camera_mode == _theater_camera_third_person ? "3RD PERSON" : "1ST PERSON";

		if (demo_playback_seeking())
		{
			state_label = "SEEKING...";
			state_color = &color_paused;
		}
		else if (st.at_end)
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

		if (theater_spline_enabled())
			snprintf(left_line, sizeof(left_line), "%s  |  %s (%d KF)", state_label, cam_label, theater_spline_count());
		else if (theater.camera_mode == _theater_camera_free)
			snprintf(left_line, sizeof(left_line), "%s  |  %s (FOV %.0f)", state_label, cam_label, theater.free_fov_deg);
		else
			snprintf(left_line, sizeof(left_line), "%s  |  %s: %s", state_label, cam_label, theater.followed_name);

		snprintf(right_line, sizeof(right_line), "%s  |  DOF %s  |  %ld:%02ld / %ld:%02ld  |  %gX",
			theater_cinema_classic_active() ? "CLASSIC" : (lt_lights_pass_on() ? "PT" : "CLASSIC"),
			theater_cinema_dof_label(),
			now_sec / 60, now_sec % 60, total_sec / 60, total_sec % 60, (double)st.speed);

		theater_draw_text(font_index, (short)(panel.x0 + pad_x), (short)(panel.x1 - pad_x),
			(short)(panel_y0 + pad_y), line_height, scale_top, 0, state_color, left_line);
		theater_draw_text(font_index, (short)(panel.x0 + pad_x), (short)(panel.x1 - pad_x),
			(short)(panel_y0 + pad_y), line_height, scale_top, 1, &color_white, right_line);

		/* Interactive timeline scrubber bar */
		bar_x0 = (short)(panel.x0 + pad_x);
		bar_x1 = (short)(panel.x1 - pad_x);
		bar_y0 = (short)(panel_y0 + pad_y + top_h + 5);
		bar_w = (short)(bar_x1 - bar_x0);
		theater.bar_rect.x0 = bar_x0;
		theater.bar_rect.y0 = bar_y0;
		theater.bar_rect.x1 = bar_x1;
		theater.bar_rect.y1 = (short)(bar_y0 + bar_h);
		theater.bar_rect.valid = TRUE;

		bar_bg.x0 = bar_x0;
		bar_bg.x1 = bar_x1;
		bar_bg.y0 = bar_y0;
		bar_bg.y1 = (short)(bar_y0 + bar_h);
		draw_quad(&bar_bg, 0xCC243242);

		/* Clip In..Out shaded range */
		has_clip = theater_cinema_get_clip_range(&clip_in, &clip_out);
		if (st.length_ticks > 0 && has_clip && clip_out > clip_in)
		{
			float f0 = theater_clamp((float)clip_in / (float)st.length_ticks, 0.0f, 1.0f);
			float f1 = theater_clamp((float)clip_out / (float)st.length_ticks, 0.0f, 1.0f);
			rectangle2d cr;

			cr.x0 = (short)(bar_x0 + bar_w * f0);
			cr.x1 = (short)(bar_x0 + bar_w * f1);
			cr.y0 = (short)(bar_y0 - 2);
			cr.y1 = (short)(bar_y0 + bar_h + 2);
			draw_quad(&cr, 0x6640E088);
		}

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

		/* Auto-detected highlight pips (kills, multikills, deaths, objectives, reverts, bookmarks) */
		hl_count = demo_playback_get_highlights(highlights, DEMO_MAXIMUM_HIGHLIGHTS);
		if (st.length_ticks > 0 && hl_count > 0)
		{
			for (i = 0; i < hl_count; i++)
			{
				float hf = theater_clamp((float)highlights[i].tick / (float)st.length_ticks, 0.0f, 1.0f);
				short hx = (short)(bar_x0 + bar_w * hf);
				short tall = highlights[i].kind == _demo_highlight_multikill ? 4 : 2;

				mark.x0 = (short)(hx - 1);
				mark.x1 = (short)(hx + 2);
				mark.y0 = (short)(bar_y0 - tall);
				mark.y1 = (short)(bar_y0 + bar_h + tall);
				draw_quad(&mark, theater_highlight_color(highlights[i].kind));
			}
		}

		/* Camera spline keyframe ticks (bright white/cyan diamond bars above timeline) */
		kf_count = theater_spline_count();
		if (st.length_ticks > 0 && kf_count > 0)
		{
			for (i = 0; i < kf_count; i++)
			{
				struct theater_keyframe kf;

				if (theater_spline_get((int)i, &kf))
				{
					float kf_f = theater_clamp((float)kf.tick / (float)st.length_ticks, 0.0f, 1.0f);
					short kx = (short)(bar_x0 + bar_w * kf_f);

					mark.x0 = (short)(kx - 2);
					mark.x1 = (short)(kx + 3);
					mark.y0 = (short)(bar_y0 - 5);
					mark.y1 = (short)(bar_y0);
					draw_quad(&mark, 0xFF66F8FF);
				}
			}
		}

		/* Playhead knob */
		knob.x0 = (short)(bar_x0 + fill_w - 2);
		knob.x1 = (short)(bar_x0 + fill_w + 3);
		knob.y0 = (short)(bar_y0 - 3);
		knob.y1 = (short)(bar_y0 + bar_h + 3);
		draw_quad(&knob, 0xFFFFFFFF);

		/* Clickable transport & SOTA toolbar buttons (proportionally fitted to bar_w) */
		btn_y0 = (short)(bar_y0 + bar_h + 7);
		bx = bar_x0;
		{
			char exp_label[32];
			short btn_gap = 4;
			short avail = (short)(bar_w - 7 * btn_gap);
			short w_rew = (short)((avail * 5) / 56);
			short w_play = (short)((avail * 6) / 56);
			short w_fwd = (short)((avail * 5) / 56);
			short w_cam = (short)((avail * 8) / 56);
			short w_spl = (short)((avail * 8) / 56);
			short w_dof = (short)((avail * 7) / 56);
			short w_cls = (short)((avail * 8) / 56);
			short w_exp;

			snprintf(exp_label, sizeof(exp_label), "EXPORT %dSPP", theater_cinema_export_spp());
			theater_draw_button(font_index, line_height, _theater_btn_rew, bx, btn_y0, w_rew, btn_h,
				FALSE, theater.cursor_mode && theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_rew], 0), "-10s");
			bx = (short)(bx + w_rew + btn_gap);
			theater_draw_button(font_index, line_height, _theater_btn_play, bx, btn_y0, w_play, btn_h,
				st.paused, theater.cursor_mode && theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_play], 0),
				st.paused ? "PLAY" : "PAUSE");
			bx = (short)(bx + w_play + btn_gap);
			theater_draw_button(font_index, line_height, _theater_btn_fwd, bx, btn_y0, w_fwd, btn_h,
				FALSE, theater.cursor_mode && theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_fwd], 0), "+10s");
			bx = (short)(bx + w_fwd + btn_gap);
			theater_draw_button(font_index, line_height, _theater_btn_cam, bx, btn_y0, w_cam, btn_h,
				theater.camera_mode != _theater_camera_first_person,
				theater.cursor_mode && theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_cam], 0),
				theater.camera_mode == _theater_camera_free ? "FREE CAM" :
				theater.camera_mode == _theater_camera_third_person ? "3RD CAM" : "1ST CAM");
			bx = (short)(bx + w_cam + btn_gap);
			theater_draw_button(font_index, line_height, _theater_btn_spline, bx, btn_y0, w_spl, btn_h,
				theater_spline_enabled(),
				theater.cursor_mode && theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_spline], 0),
				"SPLINE [V]");
			bx = (short)(bx + w_spl + btn_gap);
			theater_draw_button(font_index, line_height, _theater_btn_dof, bx, btn_y0, w_dof, btn_h,
				theater_cinema_dof_preset() != _photo_mode_dof_off,
				theater.cursor_mode && theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_dof], 0),
				"DOF [O]");
			bx = (short)(bx + w_dof + btn_gap);
			theater_draw_button(font_index, line_height, _theater_btn_classic, bx, btn_y0, w_cls, btn_h,
				theater_cinema_classic_active() != 0,
				theater.cursor_mode && theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_classic], 0),
				theater_cinema_classic_active() ? "CLASSIC [T]" : "PT ON [T]");
			bx = (short)(bx + w_cls + btn_gap);
			w_exp = (short)(bar_x1 - bx);
			if (w_exp < 40)
				w_exp = 40;
			theater_draw_button(font_index, line_height, _theater_btn_export, bx, btn_y0, w_exp, btn_h,
				FALSE, theater.cursor_mode && theater_point_in_rect(mx, my, &theater.btn_rects[_theater_btn_export], 0),
				exp_label);
		}

		hints_line = theater.gamepad_used
			? "[A] Play  [D-Pad] Seek/Speed  [X] Step  [Y] Cam  [LB/RB] POV  [Back] HUD  [Start] Menu"
			: "[M] Cursor  [Space] Play  [L/R] Seek  [G] Highlights  [K/V] Spline  [O] DoF  [T] PT  [1-4] Export  [H] HUD";

		theater_draw_text(font_index, (short)(panel.x0 + pad_x), (short)(panel.x1 - pad_x),
			(short)(btn_y0 + btn_h + 5), line_height, scale_hint, 2, &color_hint, hints_line);
	}

	if (show_toast)
	{
		float toast_scale = 0.76f;
		short toast_h = (short)(line_height * toast_scale + 10.0f);
		short toast_y0 = theater.hud_hidden ? (short)(screen->y1 - toast_h - 16) : (short)(panel_y0 - toast_h - 8);
		short cx = (short)((screen->x0 + screen->x1) / 2);
		short pill_w = 320;
		rectangle2d pill;

		pill.x0 = (short)(cx - pill_w / 2);
		pill.x1 = (short)(cx + pill_w / 2);
		pill.y0 = toast_y0;
		pill.y1 = (short)(toast_y0 + toast_h);
		draw_quad(&pill, 0xD40C1824);
		theater_draw_text(font_index, pill.x0, pill.x1, (short)(toast_y0 + 4),
			line_height, toast_scale, 2, &color_accent, theater.toast_text);
	}
}
