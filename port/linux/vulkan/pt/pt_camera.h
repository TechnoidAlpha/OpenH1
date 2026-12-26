/*
PT_CAMERA.H

Canonical per-frame camera continuity classifier for Wavefront PT, ReBLUR,
volumetric air froxels, temporal glass reflections, and DLSS-RR.

Computed once per LT2 frame via pt_camera_continuity_update() in xgpu_vulkan_lt2.c
and consumed read-only by all temporal passes (single source of truth).
*/

#ifndef XGPU_VULKAN_PT_CAMERA_H
#define XGPU_VULKAN_PT_CAMERA_H

#include <stdint.h>

/* Bitmask reasons for a camera continuity break (struct pt_camera_continuity.cut_reason). */
enum pt_cam_cut_reason
{
	PT_CAM_CUT_NONE       = 0u,
	PT_CAM_CUT_FIRST      = 1u << 0, /* First frame or missing prior camera history */
	PT_CAM_CUT_BSP        = 1u << 1, /* BSP / lamp generation switch or explicit scene reset */
	PT_CAM_CUT_JUMP       = 1u << 2, /* Teleport or non-continuous velocity jump */
	PT_CAM_CUT_ROTATION   = 1u << 3, /* 1P<->3P or sharp view-angle snap */
	PT_CAM_CUT_PROJECTION = 1u << 4, /* FOV, near/far clip, viewport corners, or resolution change */
	PT_CAM_CUT_MODE       = 1u << 5  /* Photo Mode toggle */
};

/* Camera continuity motion & snap thresholds (world units per frame, sine of angle). */
#define PT_CAMERA_NORMAL_SPEED_MAX     0.50f /* <= 0.50 wu/frame always continuous (walk/run/strafe) */
#define PT_CAMERA_HIGH_SPEED_MAX       5.00f /* <= 5.00 wu/frame allowed with smooth velocity continuity */
#define PT_CAMERA_HIGH_SPEED_MIN_PREV  0.25f /* Minimum prior-frame speed to validate high-speed continuity */
#define PT_CAMERA_HIGH_SPEED_COS_MIN   0.85f /* Minimum cos(angle) between current and prior velocity */
#define PT_CAMERA_HIGH_SPEED_REL_TOL   0.45f /* Max relative frame-to-frame speed delta during smooth flight */
#define PT_CAMERA_HIGH_SPEED_ABS_TOL   0.50f /* Minimum absolute speed-change tolerance (wu/frame) */
#define PT_CAMERA_ROT_SIN_MAX          0.50f /* Max sin(angle) of forward-axis snap (~30 deg/frame) */
#define PT_CAMERA_ROLL_SIN_MAX         0.55f /* Max sin(angle) of right-axis roll snap */
#define PT_CAMERA_FOV_DELTA_MAX        0.03f /* Max relative FOV / tangent change (rejects scope zoom snaps) */
#define PT_CAMERA_DEPTH_RANGE_MAX      0.05f /* Max relative near/far clip-plane change */

struct pt_camera_continuity
{
	/* Outputs computed once per frame by pt_camera_continuity_update(). */
	int is_cut;
	int is_still;
	int is_smooth_high_speed;
	uint32_t cut_reason;
	float speed;
	float prev_speed;
	float eye[3];
	float prev_eye[3];
	float velocity[3];
	float pan_factor;
	float rot_sin;
	float fov_delta;
	float depth_range_delta;

	/* Persistent cross-frame tracking state (owned by pt_camera_continuity_update). */
	int initialized;
	int has_prev_velocity;
	float prev_velocity[3];
	float last_eye[3];
	uint64_t last_bsp_generation;
};

/* Reset continuity state to initial (next update will report PT_CAM_CUT_FIRST). */
void pt_camera_continuity_init(struct pt_camera_continuity *state);

/* Evaluate camera continuity once per frame from the current and previous LT2 pass
 * camera basis (camera[0]=eye+near, [1]=middle+far, [2]=right, [3]=down) and viewport
 * corners, plus scene/BSP/mode/resolution invalidation signals. */
void pt_camera_continuity_update(
	struct pt_camera_continuity *state,
	const float camera[4][4],
	const float previous[4][4],
	const int32_t corners[4],
	const int32_t previous_corners[4],
	uint64_t bsp_generation,
	int scene_reset,
	int photo_mode_changed,
	int resolution_changed,
	int has_previous);

/* Record a mid-frame BSP switch detected after the top-of-frame update (e.g. inside
 * xgpu_vulkan_lt2_bake_begin) so all subsequent consumers on the same frame observe
 * PT_CAM_CUT_BSP immediately without a 1-frame lag. */
void pt_camera_continuity_note_bsp_switch(struct pt_camera_continuity *state, uint64_t bsp_generation);

/* Returns 1 if two LT2 camera bases represent the exact same unjittered camera pose
 * and projection (invariant to sub-pixel TAA/DLSS/FSR jitter baked into camera[1]). */
int pt_camera_unjittered_equal(const float a[4][4], const float b[4][4]);

#endif /* XGPU_VULKAN_PT_CAMERA_H */
