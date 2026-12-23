/*
THEATER_CINEMA.C

Theater SOTA cinematography & offline unbiased path-traced clip exporter:
- Feature 3: Live Path-Traced Cinematography (5 curated thin-lens DoF presets
  with smooth follow-focus + exact compensating viewport shear, and non-persistent
  Classic 2001 <-> Path Traced A/B toggle via config_set_for_run())
- Feature 5: Offline Unbiased Path-Traced Clip Export (deterministic 30 fps
  1-tick-per-frame PNG sequence with multi-SPP unbiased PT accumulation and
  ready-to-run ffmpeg encoding scripts)
*/

#include "cseries.h"
#include "game/game.h"
#include "physics/collisions.h"
#include "render/render.h"
#include "render/render_cameras.h"
#include "sound/sound_manager.h"

#include "demo.h"
#include "lt_lights.h"
#include "photo_mode.h"
#include "theater_cinema.h"
#include "../src/port_config.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/* Host paths under platform_data_root() must bypass Xbox path translation
in port/linux/include/stdio.h (same pattern as rt_export.c / world_sdf.c). */
#undef fopen
#undef rename

/* POSIX mkdir (port/linux/include/sys/stat.h is MSVC's struct _stat shim). */
int mkdir(const char *path, unsigned int mode);

/* ---------- external platform / renderer hooks (matching photo_mode.c) */

unsigned long long SDL_GetTicksNS(void);
const char *platform_data_root(void);
void platform_log(const char *format, ...);
void halo_screenshot_png(const char *directory);
int halo_screenshot_png_taken(char *name, unsigned long size);
int halo_world_ao_ray_queries(void);
void xgpu_backend_photo_mode(unsigned int active, unsigned int sample_index, unsigned int bounces, unsigned int flags);

/* ---------- constants */

#define THEATER_CINEMA_PI 3.14159265358979323846f
#define THEATER_CINEMA_METRES_PER_WU 3.048f
#define THEATER_CINEMA_FOCUS_DAMPING_FREE 7.5f
#define THEATER_CINEMA_FOCUS_DAMPING_TARGET 12.0f
#define THEATER_CINEMA_EXPORT_FPS 30
#define THEATER_CINEMA_EXPORT_DEFAULT_SECONDS 5L
#define THEATER_CINEMA_EXPORT_BOUNCES 3u
#define THEATER_CINEMA_SEEK_WAIT_MAX 180
#define THEATER_CINEMA_STEP_WAIT_MAX 12
#define THEATER_CINEMA_RENAME_WAIT_MAX 600

/* Exact same 9 A/B settings switched via config_set_for_run() as photo_mode.c
(never written to config.toml; always restored on theater_cinema_reset()). */
#define THEATER_AB_SETTING_COUNT 9
static char const *const theater_ab_setting_names[THEATER_AB_SETTING_COUNT] =
{
	"display.ray_traced_lighting",
	"display.dynamic_lights",
	"display.shadows",
	"display.ambient_occlusion",
	"display.rt_reflections",
	"display.rt_bounce",
	"display.per_pixel_lighting",
	"display.smooth_lightmaps",
	"display.soft_particles"
};

static char const *const theater_ab_classic_values[THEATER_AB_SETTING_COUNT] =
{
	"false",
	"classic",
	"classic",
	"off",
	"false",
	"false",
	"false",
	"false",
	"false"
};

/* Curated physical thin-lens DoF presets (identical specs to photo_mode.c). */
struct theater_dof_spec
{
	char const *name;
	char const *short_label;
	float f_stop;
	float focal_length_mm;
	float min_focus_m;
	float max_focus_m;
	float fallback_focus_m;
	float anamorphic_squeeze;
};

static struct theater_dof_spec const theater_dof_specs[NUMBER_OF_PHOTO_MODE_DOF_PRESETS] =
{
	{ "OFF",        "OFF",              0.0f,   0.0f, 0.00f,  0.0f, 0.0f, 1.0f },
	{ "PORTRAIT",   "PORTRAIT f/1.8",   1.8f,  85.0f, 0.80f, 18.0f, 3.5f, 1.0f },
	{ "CINEMATIC",  "CINEMATIC f/2.8",  2.8f,  50.0f, 1.00f, 35.0f, 6.0f, 1.0f },
	{ "ANAMORPHIC", "ANAMORPHIC f/2.0", 2.0f,  40.0f, 1.20f, 30.0f, 5.0f, 2.0f },
	{ "MACRO",      "MACRO f/1.4",      1.4f, 100.0f, 0.25f,  4.0f, 0.9f, 1.0f }
};

static unsigned int const theater_export_spp_choices[] = { 1u, 4u, 8u, 16u };
#define THEATER_EXPORT_SPP_DEFAULT_INDEX 1

enum theater_export_phase
{
	_theater_export_idle = 0,
	_theater_export_seeking,
	_theater_export_accumulating,
	_theater_export_stepping
};

/* ---------- module state */

static struct
{
	/* Classic <-> Path Traced A/B comparison state */
	boolean ab_snapshotted;
	boolean entered_pt;
	boolean ab_classic;
	boolean ab_overridden;
	boolean ab_saved_valid[THEATER_AB_SETTING_COUNT];
	char ab_saved_values[THEATER_AB_SETTING_COUNT][64];

	/* Curated Path-Traced DoF + smooth follow-focus state */
	int dof_preset;
	boolean focus_initialized;
	float focus_distance_m;
	float focus_distance_wu;
	unsigned long long focus_last_ns;
	char dof_label_buf[64];

	/* Per-frame thin-lens optical DoF viewport shear */
	boolean dof_jitter_active;
	float dof_jitter_x;
	float dof_jitter_y;

	/* Clip In/Out markers & SPP setting */
	boolean clip_in_set;
	boolean clip_out_set;
	long clip_in_tick;
	long clip_out_tick;
	int spp_index;

	/* Offline unbiased clip export state machine */
	boolean export_active;
	int export_phase;
	boolean export_was_paused;
	boolean export_capture_pending;
	boolean export_focus_stepped;
	long export_in_tick;
	long export_out_tick;
	long export_frame_index;
	long export_total_frames;
	long export_step_from_tick;
	long export_sim_rate;
	int export_seek_wait;
	int export_step_wait;
	int export_rename_wait;
	unsigned int export_sample_index;
	unsigned int export_target_spp;
	unsigned int export_bounces;
	int export_fps;
	char export_pending_png[128];
	char export_map_name[128];
	char export_timestamp[32];
	char export_folder[512];
} cinema = {
	FALSE, FALSE, FALSE, FALSE, { FALSE }, { { 0 } },
	_photo_mode_dof_off, FALSE, 0.0f, 0.0f, 0ULL, { 0 },
	FALSE, 0.0f, 0.0f,
	FALSE, FALSE, 0L, 0L, THEATER_EXPORT_SPP_DEFAULT_INDEX,
	FALSE, _theater_export_idle, FALSE, FALSE, FALSE,
	0L, 0L, 0L, 0L, 0L, 30L,
	0, 0, 0,
	0u, 4u, THEATER_CINEMA_EXPORT_BOUNCES, THEATER_CINEMA_EXPORT_FPS,
	{ 0 }, { 0 }, { 0 }, { 0 }
};

/* ---------- helpers */

static float cinema_clamp(float value, float low, float high)
{
	return value < low ? low : value > high ? high : value;
}

static void cinema_set_text(char *dst, unsigned long dst_size, char const *src)
{
	if (!dst || dst_size == 0UL)
		return;
	if (!src)
	{
		dst[0] = '\0';
		return;
	}
	snprintf(dst, (size_t)dst_size, "%s", src);
}

static boolean cinema_pt_is_on(void)
{
	return lt_lights_pass_on() ? TRUE : FALSE;
}

static unsigned int cinema_dof_flags(void)
{
	struct theater_dof_spec const *spec;
	float aperture_radius_mm;
	int aperture_q, focus_cm;
	unsigned int flags;

	if (!cinema_pt_is_on() || cinema.ab_classic ||
		cinema.dof_preset <= _photo_mode_dof_off ||
		cinema.dof_preset >= NUMBER_OF_PHOTO_MODE_DOF_PRESETS)
	{
		return 0u;
	}
	spec = &theater_dof_specs[cinema.dof_preset];
	aperture_radius_mm = spec->f_stop > 0.0f ? (spec->focal_length_mm / (2.0f * spec->f_stop)) : 0.0f;
	aperture_q = (int)(aperture_radius_mm * 4.0f + 0.5f);
	if (aperture_q < 1)
		aperture_q = 1;
	if (aperture_q > 255)
		aperture_q = 255;
	focus_cm = (int)(cinema.focus_distance_m * 100.0f + 0.5f);
	if (focus_cm < 25)
		focus_cm = 25;
	if (focus_cm > 65535)
		focus_cm = 65535;
	flags = ((unsigned int)cinema.dof_preset & PHOTO_MODE_FLAG_DOF_PRESET_MASK);
	if (spec->anamorphic_squeeze > 1.01f)
		flags |= PHOTO_MODE_FLAG_DOF_ANAMORPHIC;
	flags |= ((unsigned int)aperture_q & 0xFFu) << PHOTO_MODE_FLAG_APERTURE_SHIFT;
	flags |= ((unsigned int)focus_cm & 0xFFFFu) << PHOTO_MODE_FLAG_FOCUS_CM_SHIFT;
	return flags;
}

static void cinema_ab_snapshot_if_needed(void)
{
	int index;

	if (cinema.ab_snapshotted)
		return;
	cinema.entered_pt = cinema_pt_is_on();
	cinema.ab_classic = !cinema.entered_pt;
	cinema.ab_overridden = FALSE;
	for (index = 0; index < THEATER_AB_SETTING_COUNT; index++)
	{
		cinema.ab_saved_values[index][0] = '\0';
		cinema.ab_saved_valid[index] = config_text(theater_ab_setting_names[index],
			cinema.ab_saved_values[index], sizeof(cinema.ab_saved_values[index])) ? TRUE : FALSE;
	}
	cinema.ab_snapshotted = TRUE;
}

static void cinema_ab_restore(void)
{
	int index;

	if (cinema.ab_overridden)
	{
		for (index = 0; index < THEATER_AB_SETTING_COUNT; index++)
		{
			if (cinema.ab_saved_valid[index])
				config_set_for_run(theater_ab_setting_names[index], cinema.ab_saved_values[index]);
		}
		cinema.ab_overridden = FALSE;
	}
	cinema.ab_snapshotted = FALSE;
	cinema.entered_pt = FALSE;
	cinema.ab_classic = FALSE;
}

static void cinema_sanitize_map_leaf(char const *map_name, char *out, unsigned long out_size)
{
	char const *leaf;
	char const *p;
	unsigned long len;
	unsigned long n = 0UL;

	if (!out || out_size == 0UL)
		return;
	if (!map_name || !map_name[0])
	{
		snprintf(out, (size_t)out_size, "clip");
		return;
	}
	leaf = map_name;
	for (p = map_name; *p; p++)
	{
		if (*p == '/' || *p == '\\')
			leaf = p + 1;
	}
	len = (unsigned long)strlen(leaf);
	if (len > 4UL &&
		(leaf[len - 4UL] == '.') &&
		(leaf[len - 3UL] == 'm' || leaf[len - 3UL] == 'M') &&
		(leaf[len - 2UL] == 'a' || leaf[len - 2UL] == 'A') &&
		(leaf[len - 1UL] == 'p' || leaf[len - 1UL] == 'P'))
	{
		len -= 4UL;
	}
	for (p = leaf; (unsigned long)(p - leaf) < len && n + 1UL < out_size && n < 48UL; p++)
	{
		unsigned char ch = (unsigned char)*p;

		if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
			(ch >= '0' && ch <= '9') || ch == '-' || ch == '_')
		{
			out[n++] = (char)ch;
		}
		else
		{
			out[n++] = '_';
		}
	}
	out[n] = '\0';
	if (n == 0UL)
		snprintf(out, (size_t)out_size, "clip");
}

static boolean cinema_mkdir_exists_ok(char const *path)
{
	if (!path || !path[0])
		return FALSE;
	if (mkdir(path, 0755u) == 0)
		return TRUE;
	return errno == EEXIST ? TRUE : FALSE;
}

static void cinema_write_export_scripts(long exported_frames, boolean cancelled)
{
	char path[600];
	FILE *fp;
	boolean pt_used = cinema_pt_is_on();
	unsigned int effective_spp = pt_used ? cinema.export_target_spp : 1u;

	if (!cinema.export_folder[0])
		return;

	/* 1. clip_info.txt */
	if (snprintf(path, sizeof(path), "%s/clip_info.txt", cinema.export_folder) < (int)sizeof(path))
	{
		fp = fopen(path, "w");
		if (fp)
		{
			fprintf(fp, "GOAT H1 Theater Offline Clip Export\n");
			fprintf(fp, "status = %s\n", cancelled ? "cancelled" : "completed");
			fprintf(fp, "timestamp = %s\n", cinema.export_timestamp);
			fprintf(fp, "map = %s\n", cinema.export_map_name[0] ? cinema.export_map_name : "unknown");
			fprintf(fp, "in_tick = %ld\n", cinema.export_in_tick);
			fprintf(fp, "out_tick = %ld\n", cinema.export_out_tick);
			fprintf(fp, "frames = %ld\n", exported_frames);
			fprintf(fp, "fps = %d\n", cinema.export_fps);
			fprintf(fp, "demo_sim_rate = %ld\n", cinema.export_sim_rate);
			fprintf(fp, "renderer = %s\n", pt_used ? "path_traced_unbiased" : "classic");
			fprintf(fp, "spp = %u\n", effective_spp);
			fprintf(fp, "bounces = %u\n", pt_used ? cinema.export_bounces : 0u);
			fprintf(fp, "dof = %s\n", theater_cinema_dof_label());
			fclose(fp);
		}
	}

	/* 2. encode_mp4.sh */
	if (snprintf(path, sizeof(path), "%s/encode_mp4.sh", cinema.export_folder) < (int)sizeof(path))
	{
		fp = fopen(path, "w");
		if (fp)
		{
			fprintf(fp, "#!/bin/sh\n");
			fprintf(fp, "# GOAT H1 Theater Offline Clip Encoder\n");
			if (cinema.export_sim_rate >= 60L)
			{
				fprintf(fp, "# Recorded at %ld Hz sim_rate; exported at exact 30 fps deterministic tick rate\n",
					cinema.export_sim_rate);
			}
			else
			{
				fprintf(fp, "# Exported at exact 30 fps deterministic tick rate (1 frame per Halo 30 Hz tick)\n");
			}
			fprintf(fp, "set -e\n");
			fprintf(fp, "cd \"$(dirname \"$0\")\"\n");
			fprintf(fp, "ffmpeg -y -framerate %d -i frame_%%06d.png -c:v libx264 -crf 15 -pix_fmt yuv420p clip.mp4\n",
				cinema.export_fps);
			fprintf(fp, "echo \"Encoded: $(pwd)/clip.mp4\"\n");
			fclose(fp);
		}
	}

	/* 3. encode_mp4.bat */
	if (snprintf(path, sizeof(path), "%s/encode_mp4.bat", cinema.export_folder) < (int)sizeof(path))
	{
		fp = fopen(path, "w");
		if (fp)
		{
			fprintf(fp, "@echo off\r\n");
			fprintf(fp, "rem GOAT H1 Theater Offline Clip Encoder (exact %d fps deterministic tick rate)\r\n",
				cinema.export_fps);
			fprintf(fp, "cd /d \"%%~dp0\"\r\n");
			fprintf(fp, "ffmpeg -y -framerate %d -i frame_%%%%06d.png -c:v libx264 -crf 15 -pix_fmt yuv420p clip.mp4\r\n",
				cinema.export_fps);
			fprintf(fp, "echo Encoded: %%CD%%\\clip.mp4\r\n");
			fprintf(fp, "pause\r\n");
			fclose(fp);
		}
	}
}

static void cinema_export_finish_internal(boolean cancelled, char *toast_out, unsigned long toast_size)
{
	long exported_frames = cinema.export_frame_index;
	boolean was_paused = cinema.export_was_paused;

	if (!cinema.export_active)
		return;
	if (!cancelled || exported_frames > 0L)
		cinema_write_export_scripts(exported_frames, cancelled);

	cinema.export_active = FALSE;
	cinema.export_phase = _theater_export_idle;
	cinema.export_capture_pending = FALSE;
	cinema.export_focus_stepped = FALSE;
	cinema.export_sample_index = 0u;
	cinema.export_seek_wait = 0;
	cinema.export_step_wait = 0;
	cinema.export_rename_wait = 0;
	cinema.export_pending_png[0] = '\0';
	cinema.dof_jitter_active = FALSE;
	cinema.dof_jitter_x = 0.0f;
	cinema.dof_jitter_y = 0.0f;

	if (demo_playing())
		demo_playback_set_paused(was_paused);
	xgpu_backend_photo_mode(0u, 0u, 0u, 0u);

	if (cancelled)
	{
		if (toast_out && toast_size > 0UL)
			snprintf(toast_out, (size_t)toast_size, "CLIP EXPORT CANCELLED (%ld FRAMES)", exported_frames);
		platform_log("theater_cinema: clip export cancelled after %ld frames (%s)",
			exported_frames, cinema.export_folder);
	}
	else
	{
		if (toast_out && toast_size > 0UL)
			snprintf(toast_out, (size_t)toast_size, "CLIP EXPORTED: %ld FRAMES", exported_frames);
		platform_log("theater_cinema: clip exported %ld frames to %s",
			exported_frames, cinema.export_folder);
	}
}

/* ---------- Feature 3: Live Path-Traced Cinematography */

void theater_cinema_set_dof(int preset)
{
	struct theater_dof_spec const *spec;

	if (preset < _photo_mode_dof_off || preset >= NUMBER_OF_PHOTO_MODE_DOF_PRESETS)
		preset = _photo_mode_dof_off;
	if (preset != _photo_mode_dof_off && (!cinema_pt_is_on() || cinema.ab_classic))
		return;

	cinema.dof_preset = preset;
	cinema.focus_initialized = FALSE;
	cinema.focus_last_ns = 0ULL;
	if (preset == _photo_mode_dof_off)
	{
		cinema.focus_distance_m = 0.0f;
		cinema.focus_distance_wu = 0.0f;
		cinema.dof_jitter_active = FALSE;
		cinema.dof_jitter_x = 0.0f;
		cinema.dof_jitter_y = 0.0f;
	}
	else
	{
		spec = &theater_dof_specs[preset];
		cinema.focus_distance_m = spec->fallback_focus_m;
		cinema.focus_distance_wu = spec->fallback_focus_m / THEATER_CINEMA_METRES_PER_WU;
	}
	platform_log("theater_cinema: DoF preset -> %s (f/%.1f)",
		theater_dof_specs[cinema.dof_preset].name,
		(double)theater_dof_specs[cinema.dof_preset].f_stop);
}

void theater_cinema_cycle_dof(void)
{
	int next;

	if (!cinema_pt_is_on() || cinema.ab_classic)
		return;
	next = (cinema.dof_preset + 1) % NUMBER_OF_PHOTO_MODE_DOF_PRESETS;
	theater_cinema_set_dof(next);
}

int theater_cinema_dof_preset(void)
{
	if (!cinema_pt_is_on() || cinema.ab_classic)
		return _photo_mode_dof_off;
	if (cinema.dof_preset < _photo_mode_dof_off || cinema.dof_preset >= NUMBER_OF_PHOTO_MODE_DOF_PRESETS)
		return _photo_mode_dof_off;
	return cinema.dof_preset;
}

char const *theater_cinema_dof_label(void)
{
	int preset = theater_cinema_dof_preset();

	if (preset <= _photo_mode_dof_off || preset >= NUMBER_OF_PHOTO_MODE_DOF_PRESETS)
		return "OFF";
	snprintf(cinema.dof_label_buf, sizeof(cinema.dof_label_buf), "%s %.1fM",
		theater_dof_specs[preset].short_label, (double)cinema.focus_distance_m);
	return cinema.dof_label_buf;
}

void theater_cinema_update_focus(real_point3d const *cam_pos, real_vector3d const *cam_fwd,
	boolean has_target, real_point3d const *target_pos)
{
	struct theater_dof_spec const *spec;
	float target_m;
	float dt, alpha, damping;
	unsigned long long now_ns;

	if (!cinema_pt_is_on() || cinema.ab_classic ||
		cinema.dof_preset <= _photo_mode_dof_off ||
		cinema.dof_preset >= NUMBER_OF_PHOTO_MODE_DOF_PRESETS)
	{
		cinema.focus_distance_m = 0.0f;
		cinema.focus_distance_wu = 0.0f;
		cinema.focus_initialized = FALSE;
		cinema.focus_last_ns = 0ULL;
		return;
	}
	if (!cam_pos || !cam_fwd)
		return;

	/* During offline multi-SPP accumulation on a frozen frame, lock the focal plane
	after the first focus update for this tick so samples 1..N never smear. */
	if (cinema.export_active && cinema.export_phase == _theater_export_accumulating &&
		cinema.export_focus_stepped && cinema.focus_initialized)
	{
		return;
	}

	spec = &theater_dof_specs[cinema.dof_preset];

	if (has_target && target_pos)
	{
		float dx = target_pos->x - cam_pos->x;
		float dy = target_pos->y - cam_pos->y;
		float dz = target_pos->z - cam_pos->z;
		float dist_wu = sqrtf(dx * dx + dy * dy + dz * dz);

		target_m = cinema_clamp(dist_wu * THEATER_CINEMA_METRES_PER_WU,
			spec->min_focus_m, spec->max_focus_m);
		damping = THEATER_CINEMA_FOCUS_DAMPING_TARGET;
	}
	else
	{
		real_vector3d fwd = *cam_fwd;
		real_vector3d ray;
		struct collision_result hit;
		float len = sqrtf(fwd.i * fwd.i + fwd.j * fwd.j + fwd.k * fwd.k);
		float max_wu = spec->max_focus_m / THEATER_CINEMA_METRES_PER_WU;
		unsigned long flags;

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
		ray.i = fwd.i * max_wu;
		ray.j = fwd.j * max_wu;
		ray.k = fwd.k * max_wu;
		flags = FLAG(_collision_test_front_facing_surfaces_bit) |
			FLAG(_collision_test_ignore_invisible_surfaces_bit) |
			FLAG(_collision_test_structure_bit) |
			FLAG(_collision_test_objects_bit) |
			_collision_test_objects_all_types_flags;
		if (collision_test_vector(flags, cam_pos, &ray, NONE, &hit) && hit.t > 0.0f && hit.t <= 1.0f)
		{
			float hit_m = (float)hit.t * spec->max_focus_m;

			target_m = cinema_clamp(hit_m, spec->min_focus_m, spec->max_focus_m);
		}
		else
		{
			target_m = spec->fallback_focus_m;
		}
		damping = THEATER_CINEMA_FOCUS_DAMPING_FREE;
	}

	now_ns = SDL_GetTicksNS();
	if (cinema.export_active)
	{
		/* Deterministic 1/30s cinema follow-focus pull per exported frame. */
		dt = 1.0f / (float)THEATER_CINEMA_EXPORT_FPS;
		cinema.focus_last_ns = now_ns;
	}
	else
	{
		dt = cinema.focus_last_ns ? (float)((double)(now_ns - cinema.focus_last_ns) * 1.0e-9) : (1.0f / 60.0f);
		cinema.focus_last_ns = now_ns;
		dt = cinema_clamp(dt, 0.0001f, 0.1f);
	}

	if (!cinema.focus_initialized)
	{
		cinema.focus_distance_m = target_m;
		cinema.focus_initialized = TRUE;
	}
	else
	{
		alpha = 1.0f - expf(-damping * dt);
		cinema.focus_distance_m += (target_m - cinema.focus_distance_m) * alpha;
		cinema.focus_distance_m = cinema_clamp(cinema.focus_distance_m, spec->min_focus_m, spec->max_focus_m);
	}
	cinema.focus_distance_wu = cinema.focus_distance_m / THEATER_CINEMA_METRES_PER_WU;
	if (cinema.export_active && cinema.export_phase == _theater_export_accumulating)
		cinema.export_focus_stepped = TRUE;
}

int theater_cinema_dof_get(struct photo_mode_dof_params *out)
{
	struct theater_dof_spec const *spec;
	float aperture_radius_m;

	if (!out)
		return 0;
	memset(out, 0, sizeof(*out));
	out->anamorphic_squeeze = 1.0f;
	if (!cinema_pt_is_on() || cinema.ab_classic ||
		cinema.dof_preset <= _photo_mode_dof_off ||
		cinema.dof_preset >= NUMBER_OF_PHOTO_MODE_DOF_PRESETS)
	{
		return 0;
	}
	spec = &theater_dof_specs[cinema.dof_preset];
	aperture_radius_m = spec->f_stop > 0.0f ? ((spec->focal_length_mm * 0.001f) / (2.0f * spec->f_stop)) : 0.0f;
	out->preset = cinema.dof_preset;
	out->f_stop = spec->f_stop;
	out->focal_length_mm = spec->focal_length_mm;
	out->aperture_radius_wu = aperture_radius_m / THEATER_CINEMA_METRES_PER_WU;
	out->focus_distance_wu = cinema.focus_distance_wu;
	out->anamorphic_squeeze = spec->anamorphic_squeeze;
	return 1;
}

void theater_cinema_apply_dof_jitter(struct render_window *window, unsigned int sample_index)
{
	struct photo_mode_dof_params dof;
	rectangle2d const *vb;
	real_vector3d forward, up, right;
	float fwd_len, right_len, up_len;
	float width, height, aspect, vfov;
	double u0_d, v0_d;
	float u0, v0, a, b, r, theta, du, dv;
	float aperture_wu, focus_wu, lens_x, lens_y;
	float tan_half_v, tan_half_h;

	cinema.dof_jitter_active = FALSE;
	cinema.dof_jitter_x = 0.0f;
	cinema.dof_jitter_y = 0.0f;

	if (!window || sample_index == 0u || cinema.ab_classic || !cinema_pt_is_on())
		return;
	if (!theater_cinema_dof_get(&dof) || dof.aperture_radius_wu <= 1.0e-5f || dof.focus_distance_wu <= 0.1f)
		return;

	vb = &window->rasterizer_camera.viewport_bounds;
	width = (float)(vb->x1 - vb->x0);
	height = (float)(vb->y1 - vb->y0);
	aspect = (width > 0.0f && height > 0.0f) ? cinema_clamp(width / height, 0.5f, 4.0f) : (16.0f / 9.0f);
	vfov = window->rasterizer_camera.vertical_field_of_view;
	if (vfov <= 0.05f || vfov >= 3.0f)
		return;

	forward = window->rasterizer_camera.forward;
	up = window->rasterizer_camera.up;
	fwd_len = sqrtf(forward.i * forward.i + forward.j * forward.j + forward.k * forward.k);
	if (fwd_len <= 1.0e-5f)
		return;
	forward.i /= fwd_len;
	forward.j /= fwd_len;
	forward.k /= fwd_len;

	/* Halo world basis: forward x up = right, right x forward = orthonormal up */
	right.i = forward.j * up.k - forward.k * up.j;
	right.j = forward.k * up.i - forward.i * up.k;
	right.k = forward.i * up.j - forward.j * up.i;
	right_len = sqrtf(right.i * right.i + right.j * right.j + right.k * right.k);
	if (right_len <= 1.0e-5f)
		return;
	right.i /= right_len;
	right.j /= right_len;
	right.k /= right_len;

	up.i = right.j * forward.k - right.k * forward.j;
	up.j = right.k * forward.i - right.i * forward.k;
	up.k = right.i * forward.j - right.j * forward.i;
	up_len = sqrtf(up.i * up.i + up.j * up.j + up.k * up.k);
	if (up_len <= 1.0e-5f)
		return;
	up.i /= up_len;
	up.j /= up_len;
	up.k /= up_len;

	/* R2 low-discrepancy 2D sequence mapped via Shirley-Chiu concentric disk
	(exact thin-lens optical aperture sampling matching photo_mode.c). */
	u0_d = (double)sample_index * 0.7548776662431735;
	v0_d = (double)sample_index * 0.5698402909980532;
	u0 = (float)(u0_d - (double)(unsigned long long)u0_d);
	v0 = (float)(v0_d - (double)(unsigned long long)v0_d);
	a = 2.0f * u0 - 1.0f;
	b = 2.0f * v0 - 1.0f;
	if (fabsf(a) < 1.0e-6f && fabsf(b) < 1.0e-6f)
	{
		du = 0.0f;
		dv = 0.0f;
	}
	else if (fabsf(a) > fabsf(b))
	{
		r = a;
		theta = (THEATER_CINEMA_PI * 0.25f) * (b / a);
		du = r * cosf(theta);
		dv = r * sinf(theta);
	}
	else
	{
		r = b;
		theta = (THEATER_CINEMA_PI * 0.5f) - (THEATER_CINEMA_PI * 0.25f) * (a / b);
		du = r * cosf(theta);
		dv = r * sinf(theta);
	}

	/* 2:1 anamorphic horizontal aperture squeeze -> authentic vertical oval bokeh */
	if (dof.anamorphic_squeeze > 1.01f)
		du /= dof.anamorphic_squeeze;

	aperture_wu = cinema_clamp(dof.aperture_radius_wu * 2.2f, 0.0f, 0.045f);
	focus_wu = dof.focus_distance_wu > 0.20f ? dof.focus_distance_wu : 0.20f;
	lens_x = du * aperture_wu;
	lens_y = dv * aperture_wu;

	window->rasterizer_camera.position.x += right.i * lens_x + up.i * lens_y;
	window->rasterizer_camera.position.y += right.j * lens_x + up.j * lens_y;
	window->rasterizer_camera.position.z += right.k * lens_x + up.k * lens_y;

	tan_half_v = tanf(vfov * 0.5f);
	tan_half_h = tan_half_v * aspect;
	if (tan_half_v > 1.0e-4f && tan_half_h > 1.0e-4f && width > 1.0f && height > 1.0f)
	{
		float scale[2] = { 1.0f, 1.0f };

		halo_screen_scale_axes(scale);
		/* Per xgpu_vulkan_lt_drawn_camera:
		   middle = forward - right * tan_half_h * (2*jx/W) + up * tan_half_v * (2*jy/H)
		   and halo_motion_window divides jitter by screen scale.
		   Locking eye + focus_wu * middle == eye0 + focus_wu * forward for
		   eye = eye0 + right * lens_x + up * lens_y requires +x, -y in display pixels. */
		cinema.dof_jitter_x = +(lens_x / (focus_wu * tan_half_h)) * (width * scale[0] * 0.5f);
		cinema.dof_jitter_y = -(lens_y / (focus_wu * tan_half_v)) * (height * scale[1] * 0.5f);
		cinema.dof_jitter_active = TRUE;
	}
}

int theater_cinema_dof_jitter(float *out_x, float *out_y)
{
	if (!cinema.dof_jitter_active || !cinema.export_active || !demo_playing() || photo_mode_active())
		return 0;
	if (out_x)
		*out_x = cinema.dof_jitter_x;
	if (out_y)
		*out_y = cinema.dof_jitter_y;
	return 1;
}

void theater_cinema_toggle_classic(void)
{
	int index;
	boolean want_classic;

	if (!halo_world_ao_ray_queries())
		return;
	cinema_ab_snapshot_if_needed();
	want_classic = !cinema.ab_classic;

	if (want_classic)
	{
		if (cinema.entered_pt)
		{
			for (index = 0; index < THEATER_AB_SETTING_COUNT; index++)
				config_set_for_run(theater_ab_setting_names[index], theater_ab_classic_values[index]);
			cinema.ab_overridden = TRUE;
		}
		else if (cinema.ab_overridden)
		{
			for (index = 0; index < THEATER_AB_SETTING_COUNT; index++)
			{
				if (cinema.ab_saved_valid[index])
					config_set_for_run(theater_ab_setting_names[index], cinema.ab_saved_values[index]);
			}
			cinema.ab_overridden = FALSE;
		}
		cinema.ab_classic = TRUE;
		cinema.dof_jitter_active = FALSE;
		platform_log("theater_cinema: A/B renderer switched to CLASSIC (2001)");
	}
	else
	{
		if (cinema.entered_pt)
		{
			if (cinema.ab_overridden)
			{
				for (index = 0; index < THEATER_AB_SETTING_COUNT; index++)
				{
					if (cinema.ab_saved_valid[index])
						config_set_for_run(theater_ab_setting_names[index], cinema.ab_saved_values[index]);
				}
				cinema.ab_overridden = FALSE;
			}
		}
		else
		{
			config_set_for_run("display.dynamic_lights", "enhanced");
			config_set_for_run("display.ray_traced_lighting", "true");
			cinema.ab_overridden = TRUE;
		}
		cinema.ab_classic = FALSE;
		platform_log("theater_cinema: A/B renderer switched to PATH TRACED");
	}

	if (cinema.export_active && cinema.export_phase == _theater_export_accumulating && !cinema.export_capture_pending)
		cinema.export_sample_index = 0u;
}

int theater_cinema_classic_active(void)
{
	if (cinema.ab_snapshotted)
		return cinema.ab_classic ? 1 : 0;
	return cinema_pt_is_on() ? 0 : 1;
}

/* ---------- Renderer stream bridge & reset */

int theater_cinema_pt_native(void)
{
	return (cinema.export_active && cinema_pt_is_on() && !cinema.ab_classic) ? 1 : 0;
}

void theater_cinema_emit_stream(void)
{
	if (cinema.export_active && cinema_pt_is_on() && !cinema.ab_classic)
	{
		/* Emit sample 0 while seeking, stepping, or waiting for the async PNG
		writer to finish renaming, so PT does not wastefully re-accumulate. */
		unsigned int sample = (cinema.export_phase == _theater_export_accumulating &&
			!cinema.export_pending_png[0]) ? cinema.export_sample_index : 0u;

		xgpu_backend_photo_mode(1u, sample, cinema.export_bounces, cinema_dof_flags());
	}
	else
	{
		xgpu_backend_photo_mode(0u, 0u, 0u, 0u);
	}
}

void theater_cinema_reset(void)
{
	if (cinema.export_active)
		cinema_export_finish_internal(TRUE, NULL, 0UL);
	cinema_ab_restore();
	cinema.dof_preset = _photo_mode_dof_off;
	cinema.focus_initialized = FALSE;
	cinema.focus_distance_m = 0.0f;
	cinema.focus_distance_wu = 0.0f;
	cinema.focus_last_ns = 0ULL;
	cinema.dof_label_buf[0] = '\0';
	cinema.dof_jitter_active = FALSE;
	cinema.dof_jitter_x = 0.0f;
	cinema.dof_jitter_y = 0.0f;
	cinema.clip_in_set = FALSE;
	cinema.clip_out_set = FALSE;
	cinema.clip_in_tick = 0L;
	cinema.clip_out_tick = 0L;
	cinema.export_folder[0] = '\0';
	cinema.export_map_name[0] = '\0';
	cinema.export_timestamp[0] = '\0';
}

/* ---------- Feature 5: Offline Unbiased Path-Traced Clip Export */

void theater_cinema_mark_in(long tick)
{
	if (tick < 0L)
		tick = 0L;
	cinema.clip_in_tick = tick;
	cinema.clip_in_set = TRUE;
	if (cinema.clip_out_set && cinema.clip_out_tick <= cinema.clip_in_tick)
		cinema.clip_out_set = FALSE;
}

void theater_cinema_mark_out(long tick)
{
	if (tick < 0L)
		tick = 0L;
	cinema.clip_out_tick = tick;
	cinema.clip_out_set = TRUE;
	if (cinema.clip_in_set && cinema.clip_in_tick >= cinema.clip_out_tick)
		cinema.clip_in_set = FALSE;
}

void theater_cinema_cycle_export_spp(void)
{
	if (cinema.export_active)
		return;
	cinema.spp_index = (cinema.spp_index + 1) % (int)NUMBEROF(theater_export_spp_choices);
}

int theater_cinema_export_spp(void)
{
	int idx = cinema.spp_index;

	if (idx < 0 || idx >= (int)NUMBEROF(theater_export_spp_choices))
		idx = THEATER_EXPORT_SPP_DEFAULT_INDEX;
	return (int)theater_export_spp_choices[idx];
}

boolean theater_cinema_get_clip_range(long *out_in_tick, long *out_out_tick)
{
	if (cinema.export_active)
	{
		if (out_in_tick)
			*out_in_tick = cinema.export_in_tick;
		if (out_out_tick)
			*out_out_tick = cinema.export_out_tick;
		return TRUE;
	}
	if (out_in_tick)
		*out_in_tick = cinema.clip_in_set ? cinema.clip_in_tick : -1L;
	if (out_out_tick)
		*out_out_tick = cinema.clip_out_set ? cinema.clip_out_tick : -1L;
	return (cinema.clip_in_set && cinema.clip_out_set && cinema.clip_out_tick > cinema.clip_in_tick) ? TRUE : FALSE;
}

boolean theater_cinema_export_start(char const *map_name, long current_tick,
	unsigned long length_ticks, char *err_msg, unsigned long err_size)
{
	char const *data_root;
	char clips_root[512];
	char map_leaf[64];
	char candidate[512];
	time_t now;
	struct tm *tm_now;
	long in_tick, out_tick, total_frames;
	int attempt;
	boolean dir_created = FALSE;

	cinema_set_text(err_msg, err_size, NULL);

	if (cinema.export_active)
	{
		cinema_set_text(err_msg, err_size, "Clip export already in progress");
		return FALSE;
	}
	if (!demo_playing())
	{
		cinema_set_text(err_msg, err_size, "Theater playback is not active");
		return FALSE;
	}
	data_root = platform_data_root();
	if (!data_root || !data_root[0])
	{
		cinema_set_text(err_msg, err_size, "Data root unavailable");
		return FALSE;
	}

	if (current_tick < 0L)
		current_tick = 0L;

	/* Resolve In/Out range; default to a 5-second clip from current_tick. */
	if (cinema.clip_in_set && cinema.clip_out_set && cinema.clip_out_tick > cinema.clip_in_tick)
	{
		in_tick = cinema.clip_in_tick;
		out_tick = cinema.clip_out_tick;
	}
	else if (cinema.clip_in_set && !cinema.clip_out_set)
	{
		in_tick = cinema.clip_in_tick;
		out_tick = in_tick + THEATER_CINEMA_EXPORT_DEFAULT_SECONDS * TICKS_PER_SECOND;
	}
	else if (!cinema.clip_in_set && cinema.clip_out_set)
	{
		out_tick = cinema.clip_out_tick;
		in_tick = out_tick > THEATER_CINEMA_EXPORT_DEFAULT_SECONDS * TICKS_PER_SECOND ?
			(out_tick - THEATER_CINEMA_EXPORT_DEFAULT_SECONDS * TICKS_PER_SECOND) : 0L;
	}
	else
	{
		in_tick = current_tick;
		out_tick = current_tick + THEATER_CINEMA_EXPORT_DEFAULT_SECONDS * TICKS_PER_SECOND;
	}

	if (in_tick < 0L)
		in_tick = 0L;
	if (length_ticks > 0UL)
	{
		if ((unsigned long)in_tick >= length_ticks)
			in_tick = (long)(length_ticks > 1UL ? length_ticks - 1UL : 0UL);
		if ((unsigned long)out_tick > length_ticks)
			out_tick = (long)length_ticks;
	}
	if (out_tick < in_tick)
		out_tick = in_tick;
	total_frames = (out_tick - in_tick) + 1L;

	/* Build <data_root>/clips/<timestamp>-<map_leaf>/ */
	if (snprintf(clips_root, sizeof(clips_root), "%s/clips", data_root) >= (int)sizeof(clips_root))
	{
		cinema_set_text(err_msg, err_size, "Clip directory path too long");
		return FALSE;
	}
	if (!cinema_mkdir_exists_ok(clips_root))
	{
		cinema_set_text(err_msg, err_size, "Could not create clips folder");
		return FALSE;
	}

	cinema_sanitize_map_leaf(map_name, map_leaf, (unsigned long)sizeof(map_leaf));
	now = time(NULL);
	tm_now = localtime(&now);
	if (tm_now)
	{
		snprintf(cinema.export_timestamp, sizeof(cinema.export_timestamp),
			"%04d%02d%02d-%02d%02d%02d",
			tm_now->tm_year + 1900, tm_now->tm_mon + 1, tm_now->tm_mday,
			tm_now->tm_hour, tm_now->tm_min, tm_now->tm_sec);
	}
	else
	{
		snprintf(cinema.export_timestamp, sizeof(cinema.export_timestamp), "00000000-000000");
	}

	for (attempt = 0; attempt < 100; attempt++)
	{
		int n;

		if (attempt == 0)
			n = snprintf(candidate, sizeof(candidate), "%s/%s-%s", clips_root, cinema.export_timestamp, map_leaf);
		else
			n = snprintf(candidate, sizeof(candidate), "%s/%s-%s-%d", clips_root, cinema.export_timestamp, map_leaf, attempt + 1);
		if (n < 0 || n >= (int)sizeof(candidate))
		{
			cinema_set_text(err_msg, err_size, "Clip output path too long");
			return FALSE;
		}
		if (mkdir(candidate, 0755u) == 0)
		{
			dir_created = TRUE;
			break;
		}
		if (errno != EEXIST)
		{
			cinema_set_text(err_msg, err_size, "Could not create clip output folder");
			return FALSE;
		}
	}
	if (!dir_created)
	{
		cinema_set_text(err_msg, err_size, "Could not allocate unique clip folder");
		return FALSE;
	}

	cinema.export_was_paused = game_time_initialized() ? game_time_get_paused() : FALSE;
	cinema.export_active = TRUE;
	cinema.export_capture_pending = FALSE;
	cinema.export_focus_stepped = FALSE;
	cinema.export_in_tick = in_tick;
	cinema.export_out_tick = out_tick;
	cinema.export_frame_index = 0L;
	cinema.export_total_frames = total_frames;
	cinema.export_step_from_tick = current_tick;
	cinema.export_sim_rate = demo_playback_sim_rate();
	if (cinema.export_sim_rate <= 0L)
		cinema.export_sim_rate = TICKS_PER_SECOND;
	cinema.export_seek_wait = 0;
	cinema.export_step_wait = 0;
	cinema.export_rename_wait = 0;
	cinema.export_pending_png[0] = '\0';
	cinema.export_sample_index = 0u;
	cinema.export_target_spp = (unsigned int)theater_cinema_export_spp();
	cinema.export_bounces = THEATER_CINEMA_EXPORT_BOUNCES;
	cinema.export_fps = THEATER_CINEMA_EXPORT_FPS;
	snprintf(cinema.export_map_name, sizeof(cinema.export_map_name), "%s", map_name ? map_name : "");
	snprintf(cinema.export_folder, sizeof(cinema.export_folder), "%s", candidate);

	/* Pause first so demo_playback_seek_exact() executes cleanly in paused mode
	(calling set_paused(TRUE) AFTER seek would cancel demo.c's seek step_ticks),
	and mute audio immediately even when in_tick == current_tick. */
	demo_playback_set_paused(TRUE);
	sound_pause(TRUE);
	if (in_tick != current_tick)
	{
		demo_playback_seek_exact(in_tick);
		cinema.export_phase = _theater_export_seeking;
	}
	else
	{
		cinema.export_phase = _theater_export_accumulating;
	}

	platform_log("theater_cinema: clip export started (%ld..%ld, %ld frames, %u spp, fps=%d, folder=%s)",
		cinema.export_in_tick, cinema.export_out_tick, cinema.export_total_frames,
		cinema.export_target_spp, cinema.export_fps, cinema.export_folder);
	return TRUE;
}

void theater_cinema_export_cancel(char *toast_out, unsigned long toast_size)
{
	cinema_set_text(toast_out, toast_size, NULL);
	if (!cinema.export_active)
		return;
	cinema_export_finish_internal(TRUE, toast_out, toast_size);
}

boolean theater_cinema_export_active(void)
{
	return cinema.export_active;
}

boolean theater_cinema_export_get_status(struct theater_export_status *out)
{
	unsigned int effective_spp;

	if (!out)
		return cinema.export_active;
	memset(out, 0, sizeof(*out));
	if (!cinema.export_active)
		return FALSE;

	effective_spp = (cinema_pt_is_on() && !cinema.ab_classic) ? cinema.export_target_spp : 1u;
	out->active = TRUE;
	out->frame_index = cinema.export_frame_index;
	out->total_frames = cinema.export_total_frames;
	out->sample_index = cinema.export_sample_index;
	out->target_spp = effective_spp;
	out->fps = cinema.export_fps;
	snprintf(out->folder, sizeof(out->folder), "%s", cinema.export_folder);
	return TRUE;
}

boolean theater_cinema_export_update(long current_tick, boolean demo_seeking,
	boolean demo_at_end, char *toast_out, unsigned long toast_size)
{
	unsigned int effective_spp;

	cinema_set_text(toast_out, toast_size, NULL);

	if (!cinema.export_active)
		return FALSE;
	if (!demo_playing())
	{
		cinema_export_finish_internal(TRUE, toast_out, toast_size);
		return TRUE;
	}

	/* 1. Wait for initial seek to in_tick to complete. */
	if (cinema.export_phase == _theater_export_seeking)
	{
		if (demo_seeking)
			return FALSE;
		if (game_time_initialized() && !game_time_get_paused() &&
			cinema.export_seek_wait < THEATER_CINEMA_SEEK_WAIT_MAX)
		{
			cinema.export_seek_wait++;
			return FALSE;
		}
		demo_playback_set_paused(TRUE);
		sound_pause(TRUE);
		cinema.export_sample_index = 0u;
		cinema.export_capture_pending = FALSE;
		cinema.export_focus_stepped = FALSE;
		cinema.export_phase = _theater_export_accumulating;
	}

	/* 2. Wait for single-tick step to advance simulation to the next frame. */
	if (cinema.export_phase == _theater_export_stepping)
	{
		if (demo_seeking)
			return FALSE;
		if (!demo_at_end && current_tick == cinema.export_step_from_tick &&
			cinema.export_step_wait < THEATER_CINEMA_STEP_WAIT_MAX)
		{
			cinema.export_step_wait++;
			return FALSE;
		}
		if (game_time_initialized() && !game_time_get_paused())
			demo_playback_set_paused(TRUE);
		sound_pause(TRUE);
		cinema.export_sample_index = 0u;
		cinema.export_capture_pending = FALSE;
		cinema.export_focus_stepped = FALSE;
		cinema.export_phase = _theater_export_accumulating;
	}

	/* 3. If a PNG capture was queued on the previous frame, wait for the async
	host screenshot thread to finish writing <name>.part -> <name> and rename
	it atomically to frame_%06ld.png (matching rt_export.c's retry pattern). */
	if (cinema.export_capture_pending)
	{
		if (!cinema.export_pending_png[0])
		{
			if (!halo_screenshot_png_taken(cinema.export_pending_png,
				(unsigned long)sizeof(cinema.export_pending_png)))
			{
				return FALSE;
			}
			cinema.export_rename_wait = 0;
			if (!cinema.export_pending_png[0])
			{
				platform_log("theater_cinema: screenshot capture failed for frame %ld", cinema.export_frame_index);
				cinema.export_capture_pending = FALSE;
			}
		}

		if (cinema.export_pending_png[0])
		{
			char src_path[640];
			char dst_path[640];

			if (snprintf(src_path, sizeof(src_path), "%s/%s", cinema.export_folder, cinema.export_pending_png) < (int)sizeof(src_path) &&
				snprintf(dst_path, sizeof(dst_path), "%s/frame_%06ld.png", cinema.export_folder, cinema.export_frame_index) < (int)sizeof(dst_path))
			{
				if (rename(src_path, dst_path) != 0)
				{
					cinema.export_rename_wait++;
					if (cinema.export_rename_wait < THEATER_CINEMA_RENAME_WAIT_MAX)
						return FALSE;
					platform_log("theater_cinema: rename timed out (%s -> %s, errno=%d)",
						src_path, dst_path, errno);
				}
			}
			cinema.export_pending_png[0] = '\0';
			cinema.export_rename_wait = 0;
			cinema.export_capture_pending = FALSE;
		}

		cinema.export_frame_index++;
		if (current_tick >= cinema.export_out_tick || demo_at_end ||
			cinema.export_frame_index >= cinema.export_total_frames)
		{
			cinema_export_finish_internal(FALSE, toast_out, toast_size);
			return TRUE;
		}

		/* Advance exactly 1 deterministic tick and reset sample accumulator. */
		cinema.export_step_from_tick = current_tick;
		cinema.export_step_wait = 0;
		cinema.export_sample_index = 0u;
		cinema.export_focus_stepped = FALSE;
		cinema.export_phase = _theater_export_stepping;
		demo_playback_step_tick();
		return FALSE;
	}

	/* 4. Accumulate unbiased PT samples on the frozen frame (1..effective_spp),
	and arm halo_screenshot_png() on the final sample so Present() writes the
	converged image at the end of this frame. */
	effective_spp = (cinema_pt_is_on() && !cinema.ab_classic) ? cinema.export_target_spp : 1u;
	if (effective_spp < 1u)
		effective_spp = 1u;

	cinema.export_sample_index++;
	if (cinema.export_sample_index >= effective_spp)
	{
		halo_screenshot_png(cinema.export_folder);
		cinema.export_capture_pending = TRUE;
	}
	return FALSE;
}
