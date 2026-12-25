/*
PHOTO_MODE.H

Path Tracing Photo Mode (campaign solo & demo playback only; cleanly disabled
in online multiplayer, online co-op, split-screen, dedicated server, VR, main
menu, and Bink movies).

Also hosts opt-in automated capture / benchmark hooks (no-op unless set):
- HALO_PHOTO_ORBIT="dist,yaw_deg,pitch_deg,z_offset[,yaw_rate_deg_per_sec]"
- HALO_BENCH_ACTORS="N[,spacing]"
*/

#ifndef __HALO_LINUX_PHOTO_MODE_H
#define __HALO_LINUX_PHOTO_MODE_H

struct render_window;

/* Curated cinematic Depth-of-Field presets for Path-Traced Photo Mode
(active in Path-Traced mode, cleanly disabled in Classic mode and on exit). */
enum photo_mode_dof_preset
{
	_photo_mode_dof_off = 0,
	_photo_mode_dof_portrait,
	_photo_mode_dof_cinematic,
	_photo_mode_dof_anamorphic,
	_photo_mode_dof_macro,
	NUMBER_OF_PHOTO_MODE_DOF_PRESETS
};

struct photo_mode_dof_params
{
	int preset;               /* enum photo_mode_dof_preset (0 when off or Classic) */
	float f_stop;             /* physical lens f-number (0.0 when off) */
	float focal_length_mm;    /* 35mm-equivalent focal length in mm (0.0 when off) */
	float aperture_radius_wu; /* thin-lens radius in Halo world units (1 wu = 3.048 m) */
	float focus_distance_wu;  /* auto-focused subject distance in Halo world units */
	float anamorphic_squeeze; /* 2.0 for Anamorphic bokeh, 1.0 otherwise */
};

/* Packed DoF bitfields carried in XGPU_STREAM_PHOTO_MODE::flags (zero ABI size change):
   [2:0]   preset id (enum photo_mode_dof_preset)
   [3]     anamorphic bokeh flag (2:1 oval squeeze)
   [15:8]  quantized physical aperture radius in 0.25 mm steps (0..255 -> 0..63.75 mm)
   [31:16] quantized auto-focus distance in centimeters (0..65535 cm) */
#define PHOTO_MODE_FLAG_DOF_PRESET_MASK 0x00000007u
#define PHOTO_MODE_FLAG_DOF_ANAMORPHIC  0x00000008u
#define PHOTO_MODE_FLAG_APERTURE_SHIFT  8u
#define PHOTO_MODE_FLAG_FOCUS_CM_SHIFT  16u

/* Whether Photo Mode may be entered or remain active right now. */
int photo_mode_available(void);
/* Whether Photo Mode is currently active. */
int photo_mode_active(void);
/* Whether Photo Mode locks native 1.0x unjittered rendering without DLSS/FSR/RR
(active whenever ray-traced/path-traced lighting is enabled). */
int photo_mode_pt_native(void);
/* Whether Photo Mode is currently showing the Classic A/B comparison view. */
int photo_mode_classic_override(void);
/* Returns 1 and fills *out when a Path-Traced DoF preset is active, else 0. */
int photo_mode_dof_get(struct photo_mode_dof_params *out);
/* Returns 1 and fills (*out_x, *out_y) with the compensating viewport jitter
(in pixels) for the current frame's thin-lens optical DoF sample, else 0. */
int photo_mode_dof_jitter(float *out_x, float *out_y);
/* Time of Day sun override (active in Path-Traced Photo Mode when the user
adjusts sun azimuth/elevation via Arrow keys or [ ]). Returns 1 when active
and updates (*io_yaw, *io_pitch) in radians; otherwise leaves them unchanged. */
int photo_mode_sun_override_angles(float *io_yaw, float *io_pitch);
/* Computes atmospheric golden-hour warmth tint (tool-space RGB multiplier) and
twilight power scale for an overridden sun pitch in radians. */
void photo_mode_sun_override_tint(float pitch_rad, float out_rgb_scale[3], float *out_power_scale);
/* Monotonic counter incremented whenever Photo Mode's Time of Day sun changes
or resets, allowing world_rt to push updated physical sky atmosphere live. */
unsigned int photo_mode_sun_override_gen(void);
/* Enter / exit Photo Mode (safe to call repeatedly). */
void photo_mode_enter(void);
void photo_mode_exit(void);
/* Per-frame update (called from main_loop before demo controls and rendering). */
void photo_mode_update(void);
/* Overrides the player window's camera pose and FOV while active. */
void photo_mode_apply_camera(struct render_window *window);
/* Emits XGPU_STREAM_PHOTO_MODE once per frame before window rendering. */
void photo_mode_emit_stream(void);
/* Draws the minimal Photo Mode HUD strip and capture toast (skipped when hidden
or during the 1-frame PNG capture). */
void photo_mode_draw_overlay(void);

#endif
