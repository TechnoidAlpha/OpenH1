/*
PHOTO_MODE.H

Path Tracing Photo Mode (campaign solo & demo playback only; cleanly disabled
in online multiplayer, online co-op, split-screen, dedicated server, VR, main
menu, and Bink movies).
*/

#ifndef __HALO_LINUX_PHOTO_MODE_H
#define __HALO_LINUX_PHOTO_MODE_H

struct render_window;

/* Whether Photo Mode may be entered or remain active right now. */
int photo_mode_available(void);
/* Whether Photo Mode is currently active. */
int photo_mode_active(void);
/* Whether Photo Mode locks native 1.0x unjittered rendering without DLSS/FSR/RR
(active whenever ray-traced/path-traced lighting is enabled). */
int photo_mode_pt_native(void);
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
