/*
THEATER_CINEMA.H

Theater SOTA cinematography & offline unbiased path-traced clip export:
- Feature 3: Live Path-Traced Cinematography
  - Curated physical thin-lens Depth-of-Field presets (OFF, PORTRAIT f/1.8,
    CINEMATIC f/2.8, ANAMORPHIC f/2.0 2:1 oval bokeh, MACRO f/1.4) with
    smooth cinema follow-focus (subject lock in Orbit, damped raycast in Free Cam)
    and exact compensating off-axis viewport shear
  - Live Classic (2001) <-> Path Traced A/B toggle via config_set_for_run()
    (never modifies config.toml; always restores cleanly on reset)
- Feature 5: Offline Unbiased Path-Traced Clip Export
  - Clip In/Out tick markers (defaults to a 5-second clip from current tick)
  - Configurable SPP (1 -> 4 -> 8 -> 16, default 4; falls back to 1 SPP in Classic)
  - Deterministic 1-tick-per-frame (30 fps) PNG sequence export into
    <data_root>/clips/<timestamp>-<map_leaf>/frame_%06ld.png alongside
    clip_info.txt, encode_mp4.sh, and encode_mp4.bat
*/

#ifndef __HALO_PORT_THEATER_CINEMA_H
#define __HALO_PORT_THEATER_CINEMA_H

#ifdef __cplusplus
extern "C" {
#endif

struct render_window;
struct photo_mode_dof_params;

/* Offline unbiased clip export status snapshot (for Theater HUD progress). */
struct theater_export_status
{
	boolean active;
	long frame_index;
	long total_frames;
	unsigned int sample_index;
	unsigned int target_spp;
	int fps;
	char folder[512];
};

/* ---------- Feature 3: Live Path-Traced Cinematography (DoF + Classic/PT A/B) */

/* Cycle through the 5 curated DoF presets (active in Path-Traced mode only). */
void theater_cinema_cycle_dof(void);
/* Set a specific DoF preset (enum photo_mode_dof_preset). */
void theater_cinema_set_dof(int preset);
/* Current active DoF preset (0 / _photo_mode_dof_off when off or in Classic). */
int theater_cinema_dof_preset(void);
/* Human-readable DoF label (e.g. "OFF", "ANAMORPHIC f/2.0 4.2M"). */
char const *theater_cinema_dof_label(void);

/* Update smooth cinema follow-focus distance for the current camera pose.
When has_target is TRUE (e.g. 3rd-Person Orbit), smoothly locks onto target_pos;
otherwise casts a center-screen collision ray with exponential follow-focus damping. */
void theater_cinema_update_focus(real_point3d const *cam_pos, real_vector3d const *cam_fwd,
	boolean has_target, real_point3d const *target_pos);

/* Returns 1 and fills *out when a Path-Traced DoF preset is active, else 0. */
int theater_cinema_dof_get(struct photo_mode_dof_params *out);

/* Applies exact thin-lens concentric-disk eye shift to *window and records the
compensating off-axis viewport shear (in pixels) for sample_index (>= 1). */
void theater_cinema_apply_dof_jitter(struct render_window *window, unsigned int sample_index);

/* Returns 1 and fills (*out_x, *out_y) with the compensating viewport jitter
(in pixels) for the current frame's thin-lens optical DoF sample, else 0. */
int theater_cinema_dof_jitter(float *out_x, float *out_y);

/* Toggle Classic (2001) <-> Path Traced A/B comparison for this Theater session
via config_set_for_run() (never touches config.toml; restored on reset). */
void theater_cinema_toggle_classic(void);
/* Returns 1 when Classic rendering is currently active in Theater, else 0. */
int theater_cinema_classic_active(void);

/* ---------- Renderer stream bridge & session lifecycle */

/* Returns 1 during offline unbiased Path-Traced clip export (locks native 1.0x
unjittered rendering without DLSS/FSR/RR, identical to photo_mode_pt_native). */
int theater_cinema_pt_native(void);
/* Emits XGPU_STREAM_PHOTO_MODE once per frame during offline unbiased PT export,
or disables it (0) otherwise. */
void theater_cinema_emit_stream(void);
/* Restores A/B settings, resets DoF and clip markers, and cancels any active export. */
void theater_cinema_reset(void);

/* ---------- Feature 5: Offline Unbiased Path-Traced Clip Export */

/* Set clip In / Out tick markers. */
void theater_cinema_mark_in(long tick);
void theater_cinema_mark_out(long tick);
/* Cycle offline export SPP: 1 -> 4 -> 8 -> 16 -> 1 (default 4). */
void theater_cinema_cycle_export_spp(void);
/* Current configured export SPP (1, 4, 8, or 16). */
int theater_cinema_export_spp(void);
/* Returns TRUE and fills (*out_in_tick, *out_out_tick) when a complete clip range
is marked (or an export is active). If only one marker is set, writes that marker
and -1 for the unset marker and returns FALSE. */
boolean theater_cinema_get_clip_range(long *out_in_tick, long *out_out_tick);

/* Start an offline clip export. Defaults to a 5-second clip starting at
current_tick (clamped to length_ticks) if In/Out markers are not both set. */
boolean theater_cinema_export_start(char const *map_name, long current_tick,
	unsigned long length_ticks, char *err_msg, unsigned long err_size);
/* Cancel an active clip export cleanly and restore playback state. */
void theater_cinema_export_cancel(char *toast_out, unsigned long toast_size);
/* Returns TRUE while an offline clip export is running. */
boolean theater_cinema_export_active(void);
/* Fills *out with current export progress; returns TRUE if an export is active. */
boolean theater_cinema_export_get_status(struct theater_export_status *out);
/* Per-frame export state machine. Returns TRUE on the frame export finishes
(or aborts cleanly), optionally populating toast_out. */
boolean theater_cinema_export_update(long current_tick, boolean demo_seeking,
	boolean demo_at_end, char *toast_out, unsigned long toast_size);

#ifdef __cplusplus
}
#endif

#endif
