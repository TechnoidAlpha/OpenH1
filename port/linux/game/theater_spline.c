/*
THEATER_SPLINE.C

Keyframe camera spline engine for GOAT H1 Theater playback.
- Fixed static array of THEATER_SPLINE_MAXIMUM_KEYFRAMES (64) keyframes,
  sorted ascending by tick, zero heap allocations.
- Position: Centripetal Catmull-Rom (alpha = 0.5) via Barry-Goldman evaluation
  shifted relative to p1 for translation-invariant precision, with linear
  fallback when segment endpoints are coincident (distance < 1e-5).
- Yaw / Roll: Shortest-arc continuous unwrapping in [-PI, PI] before
  Catmull-Rom interpolation so crossing +/-180 deg never spins the wrong way.
- Pitch / FOV: Smooth Catmull-Rom clamped to [-88 deg, +88 deg] (radians) and
  [15 deg, 120 deg].
*/

#include "cseries.h"
#include "math/real_math.h"
#include "theater_spline.h"

#include <math.h>
#include <string.h>

#define THEATER_SPLINE_PI 3.14159265358979323846f
#define THEATER_SPLINE_DEG_TO_RAD (THEATER_SPLINE_PI / 180.0f)
#define THEATER_SPLINE_PITCH_LIMIT (88.0f * THEATER_SPLINE_DEG_TO_RAD)
#define THEATER_SPLINE_FOV_MIN 15.0f
#define THEATER_SPLINE_FOV_MAX 120.0f
#define THEATER_SPLINE_OVERWRITE_WINDOW_TICKS 5UL
#define THEATER_SPLINE_COINCIDENT_EPSILON 1e-5f

static struct
{
	struct theater_keyframe keyframes[THEATER_SPLINE_MAXIMUM_KEYFRAMES];
	int count;
	boolean enabled;
} theater_spline;

/* ---------- internal math helpers */

static float theater_spline_clamp(float value, float lo, float hi)
{
	if (value < lo)
		return lo;
	if (value > hi)
		return hi;
	return value;
}

static unsigned long theater_spline_tick_distance(long a, long b)
{
	if (a >= b)
		return (unsigned long)a - (unsigned long)b;
	return (unsigned long)b - (unsigned long)a;
}

/* Wrap an angle in radians into [-PI, PI] safely for arbitrary magnitudes. */
static float theater_spline_wrap_angle(float angle)
{
	double two_pi;
	double reduced;

	if (!(angle >= -1e9f && angle <= 1e9f))
		return 0.0f;
	if (angle >= -THEATER_SPLINE_PI && angle <= THEATER_SPLINE_PI)
		return angle;

	two_pi = 2.0 * (double)THEATER_SPLINE_PI;
	reduced = fmod((double)angle + (double)THEATER_SPLINE_PI, two_pi);
	if (reduced < 0.0)
		reduced += two_pi;
	return (float)(reduced - (double)THEATER_SPLINE_PI);
}

static float theater_spline_distance3d(real_point3d const *a, real_point3d const *b)
{
	float dx;
	float dy;
	float dz;

	dx = b->x - a->x;
	dy = b->y - a->y;
	dz = b->z - a->z;
	return sqrtf(dx * dx + dy * dy + dz * dz);
}

static void theater_spline_lerp3d(real_point3d const *a, real_point3d const *b,
	float w_a, float w_b, real_point3d *out)
{
	out->x = a->x * w_a + b->x * w_b;
	out->y = a->y * w_a + b->y * w_b;
	out->z = a->z * w_a + b->z * w_b;
}

/* Centripetal Catmull-Rom (alpha = 0.5) via Barry-Goldman pyramid over
   normalized segment time u in [0, 1]. Evaluated in local coordinates
   relative to p1 so precision stays uniform far from the world origin. */
static void theater_spline_centripetal_position(
	real_point3d const *p0,
	real_point3d const *p1,
	real_point3d const *p2,
	real_point3d const *p3,
	float u,
	real_point3d *out)
{
	float d01;
	float d12;
	float d23;
	float dt0;
	float dt1;
	float dt2;
	float t0;
	float t1;
	float t2;
	float t3;
	float t;
	float inv_t10;
	float inv_t21;
	float inv_t32;
	float inv_t20;
	float inv_t31;
	real_point3d q0;
	real_point3d q1;
	real_point3d q2;
	real_point3d q3;
	real_point3d a1;
	real_point3d a2;
	real_point3d a3;
	real_point3d b1;
	real_point3d b2;
	real_point3d c;

	d12 = theater_spline_distance3d(p1, p2);
	if (d12 < THEATER_SPLINE_COINCIDENT_EPSILON)
	{
		out->x = p1->x + u * (p2->x - p1->x);
		out->y = p1->y + u * (p2->y - p1->y);
		out->z = p1->z + u * (p2->z - p1->z);
		return;
	}

	d01 = theater_spline_distance3d(p0, p1);
	d23 = theater_spline_distance3d(p2, p3);

	/* alpha = 0.5 -> knot interval dt = dist^0.5 = sqrtf(dist).
	   Coincident neighbor points (e.g. clamped boundary keyframes or hold
	   poses) inherit dt1 so knot denominators stay strictly positive. */
	dt1 = sqrtf(d12);
	dt0 = (d01 < THEATER_SPLINE_COINCIDENT_EPSILON) ? dt1 : sqrtf(d01);
	dt2 = (d23 < THEATER_SPLINE_COINCIDENT_EPSILON) ? dt1 : sqrtf(d23);

	t0 = 0.0f;
	t1 = dt0;
	t2 = t1 + dt1;
	t3 = t2 + dt2;
	t = t1 + u * dt1;

	inv_t10 = 1.0f / (t1 - t0);
	inv_t21 = 1.0f / (t2 - t1);
	inv_t32 = 1.0f / (t3 - t2);
	inv_t20 = 1.0f / (t2 - t0);
	inv_t31 = 1.0f / (t3 - t1);

	q0.x = p0->x - p1->x;
	q0.y = p0->y - p1->y;
	q0.z = p0->z - p1->z;

	q1.x = 0.0f;
	q1.y = 0.0f;
	q1.z = 0.0f;

	q2.x = p2->x - p1->x;
	q2.y = p2->y - p1->y;
	q2.z = p2->z - p1->z;

	q3.x = p3->x - p1->x;
	q3.y = p3->y - p1->y;
	q3.z = p3->z - p1->z;

	theater_spline_lerp3d(&q0, &q1, (t1 - t) * inv_t10, (t - t0) * inv_t10, &a1);
	theater_spline_lerp3d(&q1, &q2, (t2 - t) * inv_t21, (t - t1) * inv_t21, &a2);
	theater_spline_lerp3d(&q2, &q3, (t3 - t) * inv_t32, (t - t2) * inv_t32, &a3);

	theater_spline_lerp3d(&a1, &a2, (t2 - t) * inv_t20, (t - t0) * inv_t20, &b1);
	theater_spline_lerp3d(&a2, &a3, (t3 - t) * inv_t31, (t - t1) * inv_t31, &b2);

	theater_spline_lerp3d(&b1, &b2, (t2 - t) * inv_t21, (t - t1) * inv_t21, &c);

	out->x = p1->x + c.x;
	out->y = p1->y + c.y;
	out->z = p1->z + c.z;
}

static float theater_spline_catmull_rom_scalar(float v0, float v1, float v2, float v3, float u)
{
	float u2;
	float u3;
	float c0;
	float c1;
	float c2;
	float c3;

	u2 = u * u;
	u3 = u2 * u;

	c0 = 2.0f * v1;
	c1 = -v0 + v2;
	c2 = 2.0f * v0 - 5.0f * v1 + 4.0f * v2 - v3;
	c3 = -v0 + 3.0f * v1 - 3.0f * v2 + v3;

	return 0.5f * (c0 + c1 * u + c2 * u2 + c3 * u3);
}

static float theater_spline_catmull_rom_angle(float a0, float a1, float a2, float a3, float u)
{
	float y0;
	float y1;
	float y2;
	float y3;

	/* Unwrap continuously relative to y1 (and chain y3 from y2) so crossing
	   +/-PI or orbiting 360 degrees stays C1-continuous along the shortest arc. */
	y1 = theater_spline_wrap_angle(a1);
	y0 = y1 + theater_spline_wrap_angle(a0 - y1);
	y2 = y1 + theater_spline_wrap_angle(a2 - y1);
	y3 = y2 + theater_spline_wrap_angle(a3 - y2);

	return theater_spline_wrap_angle(
		theater_spline_catmull_rom_scalar(y0, y1, y2, y3, u));
}

/* ---------- public API */

void theater_spline_reset(void)
{
	memset(&theater_spline, 0, sizeof(theater_spline));
	theater_spline.count = 0;
	theater_spline.enabled = FALSE;
}

void theater_spline_clear(void)
{
	memset(theater_spline.keyframes, 0, sizeof(theater_spline.keyframes));
	theater_spline.count = 0;
	theater_spline.enabled = FALSE;
}

boolean theater_spline_add(long tick, real_point3d const *position,
	float yaw, float pitch, float roll, float fov_deg, int dof_preset)
{
	int i;
	int best_idx;
	unsigned long best_dist;
	int insert_idx;
	struct theater_keyframe kf;
	struct theater_keyframe tmp;

	if (!position)
		return FALSE;

	kf.tick = tick;
	kf.position = *position;
	kf.yaw = yaw;
	kf.pitch = pitch;
	kf.roll = roll;
	kf.fov_deg = fov_deg;
	kf.dof_preset = dof_preset;

	/* Overwrite the nearest existing keyframe within <= 5 ticks in place. */
	best_idx = -1;
	best_dist = THEATER_SPLINE_OVERWRITE_WINDOW_TICKS + 1UL;
	for (i = 0; i < theater_spline.count; i++)
	{
		unsigned long dist;

		dist = theater_spline_tick_distance(theater_spline.keyframes[i].tick, tick);
		if (dist <= THEATER_SPLINE_OVERWRITE_WINDOW_TICKS && dist < best_dist)
		{
			best_dist = dist;
			best_idx = i;
		}
	}

	if (best_idx >= 0)
	{
		theater_spline.keyframes[best_idx] = kf;

		/* Preserve strict ascending tick order if the updated tick shifted. */
		while (best_idx > 0 &&
			theater_spline.keyframes[best_idx - 1].tick > theater_spline.keyframes[best_idx].tick)
		{
			tmp = theater_spline.keyframes[best_idx - 1];
			theater_spline.keyframes[best_idx - 1] = theater_spline.keyframes[best_idx];
			theater_spline.keyframes[best_idx] = tmp;
			best_idx--;
		}
		while (best_idx + 1 < theater_spline.count &&
			theater_spline.keyframes[best_idx].tick > theater_spline.keyframes[best_idx + 1].tick)
		{
			tmp = theater_spline.keyframes[best_idx + 1];
			theater_spline.keyframes[best_idx + 1] = theater_spline.keyframes[best_idx];
			theater_spline.keyframes[best_idx] = tmp;
			best_idx++;
		}
		return TRUE;
	}

	if (theater_spline.count >= THEATER_SPLINE_MAXIMUM_KEYFRAMES)
		return FALSE;

	insert_idx = 0;
	while (insert_idx < theater_spline.count && theater_spline.keyframes[insert_idx].tick <= tick)
		insert_idx++;

	for (i = theater_spline.count; i > insert_idx; i--)
		theater_spline.keyframes[i] = theater_spline.keyframes[i - 1];

	theater_spline.keyframes[insert_idx] = kf;
	theater_spline.count++;
	return TRUE;
}

boolean theater_spline_remove_nearest(long tick, long max_distance_ticks)
{
	int i;
	int best_idx;
	unsigned long best_dist;
	unsigned long max_dist;

	if (theater_spline.count <= 0 || max_distance_ticks < 0)
		return FALSE;

	max_dist = (unsigned long)max_distance_ticks;
	best_idx = -1;
	best_dist = max_dist;

	for (i = 0; i < theater_spline.count; i++)
	{
		unsigned long dist;

		dist = theater_spline_tick_distance(theater_spline.keyframes[i].tick, tick);
		if (dist <= max_dist && (best_idx < 0 || dist < best_dist))
		{
			best_dist = dist;
			best_idx = i;
		}
	}

	if (best_idx < 0)
		return FALSE;

	for (i = best_idx; i + 1 < theater_spline.count; i++)
		theater_spline.keyframes[i] = theater_spline.keyframes[i + 1];

	theater_spline.count--;
	memset(&theater_spline.keyframes[theater_spline.count], 0, sizeof(theater_spline.keyframes[0]));

	if (theater_spline.count < 2)
		theater_spline.enabled = FALSE;

	return TRUE;
}

int theater_spline_count(void)
{
	return theater_spline.count;
}

boolean theater_spline_get(int index, struct theater_keyframe *out)
{
	if (!out || index < 0 || index >= theater_spline.count)
		return FALSE;
	*out = theater_spline.keyframes[index];
	return TRUE;
}

boolean theater_spline_enabled(void)
{
	return (theater_spline.enabled && theater_spline.count >= 2) ? TRUE : FALSE;
}

void theater_spline_set_enabled(boolean enabled)
{
	if (enabled)
	{
		if (theater_spline.count >= 2)
			theater_spline.enabled = TRUE;
		else
			theater_spline.enabled = FALSE;
	}
	else
	{
		theater_spline.enabled = FALSE;
	}
}

boolean theater_spline_evaluate(float exact_tick, real_point3d *out_position,
	float *out_yaw, float *out_pitch, float *out_roll, float *out_fov_deg,
	int *out_dof_preset)
{
	int count;
	int lo;
	int hi;
	int mid;
	int i0;
	int i1;
	int i2;
	int i3;
	float first_tick;
	float last_tick;
	float span;
	float u;
	struct theater_keyframe const *k0;
	struct theater_keyframe const *k1;
	struct theater_keyframe const *k2;
	struct theater_keyframe const *k3;

	count = theater_spline.count;
	if (count < 2)
		return FALSE;

	first_tick = (float)theater_spline.keyframes[0].tick;
	last_tick = (float)theater_spline.keyframes[count - 1].tick;

	/* Clamp before first keyframe (also safely handles NaN exact_tick). */
	if (!(exact_tick > first_tick))
	{
		k1 = &theater_spline.keyframes[0];
		if (out_position)
			*out_position = k1->position;
		if (out_yaw)
			*out_yaw = theater_spline_wrap_angle(k1->yaw);
		if (out_pitch)
			*out_pitch = theater_spline_clamp(k1->pitch, -THEATER_SPLINE_PITCH_LIMIT, THEATER_SPLINE_PITCH_LIMIT);
		if (out_roll)
			*out_roll = theater_spline_wrap_angle(k1->roll);
		if (out_fov_deg)
			*out_fov_deg = theater_spline_clamp(k1->fov_deg, THEATER_SPLINE_FOV_MIN, THEATER_SPLINE_FOV_MAX);
		if (out_dof_preset)
			*out_dof_preset = k1->dof_preset;
		return TRUE;
	}

	/* Clamp at/after last keyframe. */
	if (exact_tick >= last_tick)
	{
		k1 = &theater_spline.keyframes[count - 1];
		if (out_position)
			*out_position = k1->position;
		if (out_yaw)
			*out_yaw = theater_spline_wrap_angle(k1->yaw);
		if (out_pitch)
			*out_pitch = theater_spline_clamp(k1->pitch, -THEATER_SPLINE_PITCH_LIMIT, THEATER_SPLINE_PITCH_LIMIT);
		if (out_roll)
			*out_roll = theater_spline_wrap_angle(k1->roll);
		if (out_fov_deg)
			*out_fov_deg = theater_spline_clamp(k1->fov_deg, THEATER_SPLINE_FOV_MIN, THEATER_SPLINE_FOV_MAX);
		if (out_dof_preset)
			*out_dof_preset = k1->dof_preset;
		return TRUE;
	}

	/* Binary search for segment [i1, i1 + 1] containing exact_tick. */
	lo = 0;
	hi = count - 2;
	while (lo < hi)
	{
		mid = lo + (hi - lo + 1) / 2;
		if ((float)theater_spline.keyframes[mid].tick <= exact_tick)
			lo = mid;
		else
			hi = mid - 1;
	}

	i1 = lo;
	i2 = i1 + 1;
	i0 = (i1 > 0) ? (i1 - 1) : i1;
	i3 = (i2 + 1 < count) ? (i2 + 1) : i2;

	k0 = &theater_spline.keyframes[i0];
	k1 = &theater_spline.keyframes[i1];
	k2 = &theater_spline.keyframes[i2];
	k3 = &theater_spline.keyframes[i3];

	span = (float)(k2->tick - k1->tick);
	if (span <= 1e-6f)
		u = 0.0f;
	else
		u = theater_spline_clamp((exact_tick - (float)k1->tick) / span, 0.0f, 1.0f);

	if (out_position)
	{
		theater_spline_centripetal_position(
			&k0->position, &k1->position, &k2->position, &k3->position,
			u, out_position);
	}

	if (out_yaw)
	{
		*out_yaw = theater_spline_catmull_rom_angle(
			k0->yaw, k1->yaw, k2->yaw, k3->yaw, u);
	}

	if (out_pitch)
	{
		*out_pitch = theater_spline_clamp(
			theater_spline_catmull_rom_scalar(k0->pitch, k1->pitch, k2->pitch, k3->pitch, u),
			-THEATER_SPLINE_PITCH_LIMIT, THEATER_SPLINE_PITCH_LIMIT);
	}

	if (out_roll)
	{
		*out_roll = theater_spline_catmull_rom_angle(
			k0->roll, k1->roll, k2->roll, k3->roll, u);
	}

	if (out_fov_deg)
	{
		*out_fov_deg = theater_spline_clamp(
			theater_spline_catmull_rom_scalar(k0->fov_deg, k1->fov_deg, k2->fov_deg, k3->fov_deg, u),
			THEATER_SPLINE_FOV_MIN, THEATER_SPLINE_FOV_MAX);
	}

	if (out_dof_preset)
		*out_dof_preset = k1->dof_preset;

	return TRUE;
}
