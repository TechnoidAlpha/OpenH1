/*
OBJECT_BOUNDS_CACHE.C

The objects' bounding spheres packed by absolute index, so collision's object
loops (collisions.c) pass over the objects of a crowded cluster that are far
from a sphere, or that a vector misses, without reading each one. Written by
their only writer (object_compute_node_matrices); an entry counts only for its
datum index and until the game state is next replaced (game_state.c). The
same tests on the same values: what the loops find does not change. (Kept out
of the game state, whose layout the saved games share.)
*/

#include "cseries.h"
#include "math/real_math.h"
#include "objects/objects.h"

#if defined(__SSE2__)
#include <emmintrin.h>
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#endif

struct object_bounds
{
	real_point3d center;
	real radius;
	real radius_sq;
	long object_index;
	long epoch;
	long pad;
} __attribute__((aligned(32)));

typedef char object_bounds_size_assert[
	sizeof(struct object_bounds) == 32 ? 1 : -1];
typedef char object_bounds_center_offset_assert[
	offsetof(struct object_bounds, center) == 0 ? 1 : -1];
typedef char object_bounds_radius_offset_assert[
	offsetof(struct object_bounds, radius) == 12 ? 1 : -1];

static struct object_bounds object_bounds[MAXIMUM_OBJECTS_PER_MAP];
static long object_bounds_epoch = 1;
static unsigned long object_bounds_mutation_epoch = 1;

void object_bounds_cache_update(
	long object_index,
	real_point3d const *center,
	real radius)
{
	struct object_bounds *bounds = &object_bounds[DATUM_INDEX_TO_ABSOLUTE_INDEX(object_index)];

	bounds->center = *center;
	bounds->radius = radius;
	bounds->radius_sq = radius * radius;
	bounds->object_index = object_index;
	bounds->epoch = object_bounds_epoch;
	object_bounds_mutation_epoch++;
}

void object_bounds_cache_invalidate(
	void)
{
	object_bounds_epoch++;
	object_bounds_mutation_epoch++;
}

unsigned long object_bounds_cache_epoch(
	void)
{
	return object_bounds_mutation_epoch;
}

/* whether the object's bounding sphere is known to be out of the reach of
the point (collision's own test on the copy); FALSE when it is not known */
boolean object_bounds_cache_out_of_reach(
	long object_index,
	real_point3d const *point,
	real radius)
{
	struct object_bounds const *bounds = &object_bounds[DATUM_INDEX_TO_ABSOLUTE_INDEX(object_index)];

	return bounds->object_index == object_index && bounds->epoch == object_bounds_epoch &&
		!point_in_sphere(point, &bounds->center, bounds->radius + radius);
}

/* whether the vector from the point is known to miss the object's bounding
sphere (collision's own test on the copy); FALSE when it is not known */
boolean object_bounds_cache_missed_by_vector(
	long object_index,
	real_point3d const *point,
	real_vector3d const *vector)
{
	struct object_bounds const *bounds = &object_bounds[DATUM_INDEX_TO_ABSOLUTE_INDEX(object_index)];
	real r_abs;
	real r_pad;

	if (bounds->object_index != object_index || bounds->epoch != object_bounds_epoch)
	{
		return FALSE;
	}

	r_abs = bounds->radius < 0.0f ? -bounds->radius : bounds->radius;
	r_pad = r_abs * 1.001f + 1.0e-3f;

#if defined(__SSE2__)
	{
		__m128 v_ctr = _mm_load_ps(&bounds->center.x);
		__m128 v_p0 = _mm_set_ps(0.0f, point->z, point->y, point->x);
		__m128 v_vec = _mm_set_ps(0.0f, vector->k, vector->j, vector->i);
		__m128 v_p1 = _mm_add_ps(v_p0, v_vec);
		__m128 v_smin = _mm_min_ps(v_p0, v_p1);
		__m128 v_smax = _mm_max_ps(v_p0, v_p1);
		__m128 v_r = _mm_set1_ps(r_pad);
		__m128 v_lo = _mm_cmplt_ps(_mm_add_ps(v_ctr, v_r), v_smin);
		__m128 v_hi = _mm_cmpgt_ps(_mm_sub_ps(v_ctr, v_r), v_smax);
		int outside = _mm_movemask_ps(_mm_or_ps(v_lo, v_hi)) & 0x7;

		if (outside != 0)
		{
			return TRUE;
		}
	}
#elif defined(__ARM_NEON)
	{
		float p0_buf[4];
		float vec_buf[4];
		float32x4_t v_ctr;
		float32x4_t v_p0;
		float32x4_t v_vec;
		float32x4_t v_p1;
		float32x4_t v_smin;
		float32x4_t v_smax;
		float32x4_t v_r;
		uint32x4_t v_lo;
		uint32x4_t v_hi;
		uint32x4_t v_out;

		p0_buf[0] = point->x;
		p0_buf[1] = point->y;
		p0_buf[2] = point->z;
		p0_buf[3] = 0.0f;
		vec_buf[0] = vector->i;
		vec_buf[1] = vector->j;
		vec_buf[2] = vector->k;
		vec_buf[3] = 0.0f;

		v_ctr = vld1q_f32(&bounds->center.x);
		v_p0 = vld1q_f32(p0_buf);
		v_vec = vld1q_f32(vec_buf);
		v_p1 = vaddq_f32(v_p0, v_vec);
		v_smin = vminq_f32(v_p0, v_p1);
		v_smax = vmaxq_f32(v_p0, v_p1);
		v_r = vdupq_n_f32(r_pad);
		v_lo = vcltq_f32(vaddq_f32(v_ctr, v_r), v_smin);
		v_hi = vcgtq_f32(vsubq_f32(v_ctr, v_r), v_smax);
		v_out = vorrq_u32(v_lo, v_hi);

		if ((vgetq_lane_u32(v_out, 0) | vgetq_lane_u32(v_out, 1) | vgetq_lane_u32(v_out, 2)) != 0u)
		{
			return TRUE;
		}
	}
#endif

	return !fast_vector_intersects_sphere(point, vector, &bounds->center, bounds->radius);
}
