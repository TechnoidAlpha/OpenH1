/*
PT_CAMERA.C

Canonical per-frame camera continuity classifier (standalone, zero Vulkan deps).
Strict C89-compatible declarations for portability across all host toolchains.
*/

#include "pt_camera.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

void pt_camera_continuity_init(struct pt_camera_continuity *state)
{
	if (!state)
		return;
	memset(state, 0, sizeof(*state));
}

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
	int has_previous)
{
	int prev_initialized;
	int prev_vel_valid;
	float prev_vel[3];
	float prev_last_eye[3];
	uint64_t prev_bsp;
	uint32_t reason = PT_CAM_CUT_NONE;
	int smooth_high_speed = 0;
	float dx = 0.0f, dy = 0.0f, dz = 0.0f, d2 = 0.0f;
	float speed = 0.0f, prev_speed = 0.0f;
	float rot_sin = 0.0f, fov_delta = 0.0f, depth_range_delta = 0.0f;
	float pf;

	if (!state)
		return;

	prev_initialized = state->initialized;
	prev_vel_valid = state->has_prev_velocity;
	memcpy(prev_vel, state->prev_velocity, sizeof(prev_vel));
	memcpy(prev_last_eye, state->last_eye, sizeof(prev_last_eye));
	prev_bsp = state->last_bsp_generation;

	if (prev_vel_valid)
	{
		float pd2 = prev_vel[0] * prev_vel[0] + prev_vel[1] * prev_vel[1] + prev_vel[2] * prev_vel[2];

		if (pd2 > 0.0f)
			prev_speed = sqrtf(pd2);
	}

	if (!camera)
	{
		memset(state, 0, sizeof(*state));
		state->is_cut = 1;
		state->cut_reason = PT_CAM_CUT_FIRST;
		state->pan_factor = 1.0f;
		return;
	}

	state->eye[0] = camera[0][0];
	state->eye[1] = camera[0][1];
	state->eye[2] = camera[0][2];

	if (!prev_initialized || !has_previous || !previous)
		reason |= PT_CAM_CUT_FIRST;

	if (scene_reset || (prev_initialized && bsp_generation != 0u && prev_bsp != 0u && bsp_generation != prev_bsp))
		reason |= PT_CAM_CUT_BSP;

	if (photo_mode_changed)
		reason |= PT_CAM_CUT_MODE;

	if (resolution_changed)
		reason |= PT_CAM_CUT_PROJECTION;

	if (has_previous && previous)
	{
		state->prev_eye[0] = previous[0][0];
		state->prev_eye[1] = previous[0][1];
		state->prev_eye[2] = previous[0][2];
	}
	else
	{
		state->prev_eye[0] = state->eye[0];
		state->prev_eye[1] = state->eye[1];
		state->prev_eye[2] = state->eye[2];
	}

	if ((reason & PT_CAM_CUT_FIRST) == 0u)
	{
		float c_r2, c_d2, p_r2, p_d2;

		if (corners && previous_corners && memcmp(corners, previous_corners, 4u * sizeof(int32_t)) != 0)
			reason |= PT_CAM_CUT_PROJECTION;

		/* 1. Translation & high-speed velocity continuity check. */
		dx = camera[0][0] - previous[0][0];
		dy = camera[0][1] - previous[0][1];
		dz = camera[0][2] - previous[0][2];
		d2 = dx * dx + dy * dy + dz * dz;
		if (!(d2 >= 0.0f))
		{
			reason |= PT_CAM_CUT_JUMP;
		}
		else
		{
			speed = sqrtf(d2);
			if (d2 > PT_CAMERA_NORMAL_SPEED_MAX * PT_CAMERA_NORMAL_SPEED_MAX)
			{
				if (d2 > PT_CAMERA_HIGH_SPEED_MAX * PT_CAMERA_HIGH_SPEED_MAX)
				{
					reason |= PT_CAM_CUT_JUMP;
				}
				else
				{
					float ex = previous[0][0] - prev_last_eye[0];
					float ey = previous[0][1] - prev_last_eye[1];
					float ez = previous[0][2] - prev_last_eye[2];
					int chain_ok = prev_vel_valid && (ex * ex + ey * ey + ez * ez <= 1.0e-6f);

					if (!chain_ok || !(prev_speed >= PT_CAMERA_HIGH_SPEED_MIN_PREV))
					{
						reason |= PT_CAM_CUT_JUMP;
					}
					else
					{
						float speed_tol = PT_CAMERA_HIGH_SPEED_REL_TOL * prev_speed;
						float dot_v = dx * prev_vel[0] + dy * prev_vel[1] + dz * prev_vel[2];

						if (speed_tol < PT_CAMERA_HIGH_SPEED_ABS_TOL)
							speed_tol = PT_CAMERA_HIGH_SPEED_ABS_TOL;
						if (fabsf(speed - prev_speed) > speed_tol ||
							dot_v < PT_CAMERA_HIGH_SPEED_COS_MIN * speed * prev_speed)
						{
							reason |= PT_CAM_CUT_JUMP;
						}
						else
						{
							smooth_high_speed = 1;
						}
					}
				}
			}
		}

		/* 2. Projection (near/far clip planes, FOV tangents) & view-axis rotation snap check. */
		c_r2 = camera[2][0] * camera[2][0] + camera[2][1] * camera[2][1] + camera[2][2] * camera[2][2];
		c_d2 = camera[3][0] * camera[3][0] + camera[3][1] * camera[3][1] + camera[3][2] * camera[3][2];
		p_r2 = previous[2][0] * previous[2][0] + previous[2][1] * previous[2][1] + previous[2][2] * previous[2][2];
		p_d2 = previous[3][0] * previous[3][0] + previous[3][1] * previous[3][1] + previous[3][2] * previous[3][2];

		if (!(c_r2 > 1.0e-12f && c_d2 > 1.0e-12f && p_r2 > 1.0e-12f && p_d2 > 1.0e-12f) ||
			!(camera[0][3] > 0.0f && camera[1][3] > camera[0][3] &&
			  previous[0][3] > 0.0f && previous[1][3] > previous[0][3]))
		{
			reason |= PT_CAM_CUT_PROJECTION;
		}
		else
		{
			float cur_near, cur_far, prev_near, prev_far, dn, df;
			float cur_rx, prev_rx, cur_ry, prev_ry, fov_dx, fov_dy;
			float c_mr, c_md, p_mr, p_md, ca[3], pa[3], cl, pl;
			int i;

			cur_near = camera[0][3] > 1.0e-4f ? camera[0][3] : 1.0e-4f;
			cur_far = camera[1][3] > 2.0f * cur_near ? camera[1][3] : 2.0f * cur_near;
			prev_near = previous[0][3] > 1.0e-4f ? previous[0][3] : 1.0e-4f;
			prev_far = previous[1][3] > 2.0f * prev_near ? previous[1][3] : 2.0f * prev_near;
			dn = fabsf(cur_near - prev_near) / prev_near;
			df = fabsf(cur_far - prev_far) / prev_far;
			depth_range_delta = dn > df ? dn : df;
			if (depth_range_delta > PT_CAMERA_DEPTH_RANGE_MAX)
				reason |= PT_CAM_CUT_PROJECTION;

			cur_rx = sqrtf(c_r2);
			prev_rx = sqrtf(p_r2);
			cur_ry = sqrtf(c_d2);
			prev_ry = sqrtf(p_d2);
			fov_dx = fabsf(cur_rx - prev_rx) / (prev_rx > 1.0e-5f ? prev_rx : 1.0e-5f);
			fov_dy = fabsf(cur_ry - prev_ry) / (prev_ry > 1.0e-5f ? prev_ry : 1.0e-5f);
			fov_delta = fov_dx > fov_dy ? fov_dx : fov_dy;
			if (fov_delta > PT_CAMERA_FOV_DELTA_MAX)
				reason |= PT_CAM_CUT_PROJECTION;

			c_mr = (camera[1][0] * camera[2][0] + camera[1][1] * camera[2][1] + camera[1][2] * camera[2][2]) / c_r2;
			c_md = (camera[1][0] * camera[3][0] + camera[1][1] * camera[3][1] + camera[1][2] * camera[3][2]) / c_d2;
			p_mr = (previous[1][0] * previous[2][0] + previous[1][1] * previous[2][1] + previous[1][2] * previous[2][2]) / p_r2;
			p_md = (previous[1][0] * previous[3][0] + previous[1][1] * previous[3][1] + previous[1][2] * previous[3][2]) / p_d2;
			for (i = 0; i < 3; i++)
			{
				ca[i] = camera[1][i] - camera[2][i] * c_mr - camera[3][i] * c_md;
				pa[i] = previous[1][i] - previous[2][i] * p_mr - previous[3][i] * p_md;
			}
			cl = sqrtf(ca[0] * ca[0] + ca[1] * ca[1] + ca[2] * ca[2]);
			pl = sqrtf(pa[0] * pa[0] + pa[1] * pa[1] + pa[2] * pa[2]);
			if (!(cl > 1.0e-8f && pl > 1.0e-8f))
			{
				reason |= PT_CAM_CUT_PROJECTION;
			}
			else
			{
				float tan_h_cur = cur_rx / cl;
				float tan_h_prev = prev_rx / pl;
				float tan_v_cur = cur_ry / cl;
				float tan_v_prev = prev_ry / pl;
				float dot, cx, cy, cz;
				float cr[3], pr[3], dot_r, rcx, rcy, rcz, roll_sin;

				if (fabsf(tan_h_cur - tan_h_prev) > PT_CAMERA_FOV_DELTA_MAX * tan_h_prev ||
					fabsf(tan_v_cur - tan_v_prev) > PT_CAMERA_FOV_DELTA_MAX * tan_v_prev)
					reason |= PT_CAM_CUT_PROJECTION;

				for (i = 0; i < 3; i++)
				{
					ca[i] /= cl;
					pa[i] /= pl;
					cr[i] = camera[2][i] / cur_rx;
					pr[i] = previous[2][i] / prev_rx;
				}
				dot = ca[0] * pa[0] + ca[1] * pa[1] + ca[2] * pa[2];
				cx = ca[1] * pa[2] - ca[2] * pa[1];
				cy = ca[2] * pa[0] - ca[0] * pa[2];
				cz = ca[0] * pa[1] - ca[1] * pa[0];
				rot_sin = sqrtf(cx * cx + cy * cy + cz * cz);

				dot_r = cr[0] * pr[0] + cr[1] * pr[1] + cr[2] * pr[2];
				rcx = cr[1] * pr[2] - cr[2] * pr[1];
				rcy = cr[2] * pr[0] - cr[0] * pr[2];
				rcz = cr[0] * pr[1] - cr[1] * pr[0];
				roll_sin = sqrtf(rcx * rcx + rcy * rcy + rcz * rcz);

				if (!(dot > 0.0f && rot_sin <= PT_CAMERA_ROT_SIN_MAX) ||
					!(dot_r > 0.0f && roll_sin <= PT_CAMERA_ROLL_SIN_MAX))
					reason |= PT_CAM_CUT_ROTATION;
			}
		}
	}

	state->cut_reason = reason;
	state->is_cut = reason != PT_CAM_CUT_NONE ? 1 : 0;
	state->is_smooth_high_speed = (!state->is_cut && smooth_high_speed) ? 1 : 0;
	state->speed = speed;
	state->prev_speed = prev_speed;
	state->velocity[0] = dx;
	state->velocity[1] = dy;
	state->velocity[2] = dz;
	state->rot_sin = rot_sin;
	state->fov_delta = fov_delta;
	state->depth_range_delta = depth_range_delta;

	if (!state->is_cut && previous &&
		pt_camera_unjittered_equal(camera, previous) &&
		(!corners || !previous_corners || memcmp(corners, previous_corners, 4u * sizeof(int32_t)) == 0))
	{
		state->is_still = 1;
	}
	else
	{
		state->is_still = 0;
	}

	if (state->is_cut)
	{
		state->pan_factor = 1.0f;
	}
	else
	{
		pf = rot_sin * 25.0f + speed * 1.5f + fov_delta * 20.0f + depth_range_delta * 10.0f;
		state->pan_factor = pf < 0.0f ? 0.0f : (pf > 1.0f ? 1.0f : pf);
	}

	/* Update persistent tracking state for next frame.
	 * Record velocity even on a 1-frame high-speed bootstrap jump (<= HIGH_SPEED_MAX)
	 * so continuous high-speed motion starting after a cut locks in on the next frame. */
	state->initialized = 1;
	state->last_eye[0] = state->eye[0];
	state->last_eye[1] = state->eye[1];
	state->last_eye[2] = state->eye[2];
	if (bsp_generation != 0u)
		state->last_bsp_generation = bsp_generation;

	if ((reason & (PT_CAM_CUT_FIRST | PT_CAM_CUT_BSP | PT_CAM_CUT_PROJECTION |
			PT_CAM_CUT_MODE | PT_CAM_CUT_ROTATION)) == 0u &&
		(d2 >= 0.0f) && speed <= PT_CAMERA_HIGH_SPEED_MAX)
	{
		state->prev_velocity[0] = dx;
		state->prev_velocity[1] = dy;
		state->prev_velocity[2] = dz;
		state->has_prev_velocity = 1;
	}
	else
	{
		state->prev_velocity[0] = 0.0f;
		state->prev_velocity[1] = 0.0f;
		state->prev_velocity[2] = 0.0f;
		state->has_prev_velocity = 0;
	}
}

void pt_camera_continuity_note_bsp_switch(struct pt_camera_continuity *state, uint64_t bsp_generation)
{
	if (!state)
		return;
	state->cut_reason |= PT_CAM_CUT_BSP;
	state->is_cut = 1;
	state->is_still = 0;
	state->is_smooth_high_speed = 0;
	state->pan_factor = 1.0f;
	state->has_prev_velocity = 0;
	state->prev_velocity[0] = 0.0f;
	state->prev_velocity[1] = 0.0f;
	state->prev_velocity[2] = 0.0f;
	if (bsp_generation != 0u)
		state->last_bsp_generation = bsp_generation;
}

int pt_camera_unjittered_equal(const float a[4][4], const float b[4][4])
{
	float a_r2, a_d2, b_r2, b_d2, a_mr, a_md, b_mr, b_md;
	int i;

	if (!a || !b)
		return 0;
	for (i = 0; i < 4; i++)
	{
		if (a[0][i] != b[0][i] || a[2][i] != b[2][i] || a[3][i] != b[3][i])
			return 0;
	}
	if (a[1][3] != b[1][3])
		return 0;
	a_r2 = a[2][0] * a[2][0] + a[2][1] * a[2][1] + a[2][2] * a[2][2];
	a_d2 = a[3][0] * a[3][0] + a[3][1] * a[3][1] + a[3][2] * a[3][2];
	b_r2 = b[2][0] * b[2][0] + b[2][1] * b[2][1] + b[2][2] * b[2][2];
	b_d2 = b[3][0] * b[3][0] + b[3][1] * b[3][1] + b[3][2] * b[3][2];
	if (!(a_r2 > 1.0e-12f && a_d2 > 1.0e-12f && b_r2 > 1.0e-12f && b_d2 > 1.0e-12f))
		return memcmp(a, b, 16u * sizeof(float)) == 0;
	a_mr = (a[1][0] * a[2][0] + a[1][1] * a[2][1] + a[1][2] * a[2][2]) / a_r2;
	a_md = (a[1][0] * a[3][0] + a[1][1] * a[3][1] + a[1][2] * a[3][2]) / a_d2;
	b_mr = (b[1][0] * b[2][0] + b[1][1] * b[2][1] + b[1][2] * b[2][2]) / b_r2;
	b_md = (b[1][0] * b[3][0] + b[1][1] * b[3][1] + b[1][2] * b[3][2]) / b_d2;
	for (i = 0; i < 3; i++)
	{
		float fa = a[1][i] - a[2][i] * a_mr - a[3][i] * a_md;
		float fb = b[1][i] - b[2][i] * b_mr - b[3][i] * b_md;

		if (fabsf(fa - fb) > 1.0e-5f)
			return 0;
	}
	return 1;
}
