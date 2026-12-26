/*
THEATER_SPLINE.H

Keyframe camera spline engine for GOAT H1 Theater playback.
Stores up to THEATER_SPLINE_MAXIMUM_KEYFRAMES sorted camera keyframes in fixed
static storage (zero heap allocations) and evaluates smooth camera trajectories
using a centripetal Catmull-Rom spline (alpha = 0.5) for 3D position,
shortest-arc unwrapped Catmull-Rom interpolation for orientation, clamped
pitch/FOV bounds, and per-segment Depth-of-Field preset selection.
*/

#ifndef __HALO_PORT_THEATER_SPLINE_H
#define __HALO_PORT_THEATER_SPLINE_H

#include "cseries.h"
#include "math/real_math.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { THEATER_SPLINE_MAXIMUM_KEYFRAMES = 64 };

struct theater_keyframe
{
	long tick;
	real_point3d position;
	float yaw;
	float pitch;
	float roll;
	float fov_deg;
	int dof_preset;
};

void theater_spline_reset(void);
boolean theater_spline_add(long tick, real_point3d const *position,
	float yaw, float pitch, float roll, float fov_deg, int dof_preset);
boolean theater_spline_remove_nearest(long tick, long max_distance_ticks);
void theater_spline_clear(void);
int theater_spline_count(void);
boolean theater_spline_get(int index, struct theater_keyframe *out);
boolean theater_spline_enabled(void);
void theater_spline_set_enabled(boolean enabled);
boolean theater_spline_evaluate(float exact_tick, real_point3d *out_position,
	float *out_yaw, float *out_pitch, float *out_roll, float *out_fov_deg,
	int *out_dof_preset);

#ifdef __cplusplus
}
#endif

#endif
