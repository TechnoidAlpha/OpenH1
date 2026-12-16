/*
ACOUSTIC.C

audio.propagation "enhanced" (prototype): acoustic.h says what it is.
*/

#include <math.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#if defined(__x86_64__)
#include <immintrin.h>
#define ACOUSTIC_HAVE_AVX2_DISPATCH 1
#endif
#elif defined(__aarch64__)
#include <arm_neon.h>
#define ACOUSTIC_HAVE_NEON 1
#endif
#include <stdlib.h>
#include <string.h>

#include "acoustic.h"

/* the share of the amplitude through each material, low, mid and high:
Steam Audio's material presets where it has one (concrete for stone, its
metal for thin metal, its glass and wood), thick metal between its metal and
concrete; to be tuned by ear against the game's materials */
const struct acoustic_material acoustic_materials[ACOUSTIC_MATERIALS] = {
	{ "stone", { 0.015f, 0.002f, 0.001f } },
	{ "thick metal", { 0.030f, 0.004f, 0.002f } },
	{ "thin metal", { 0.200f, 0.025f, 0.010f } },
	{ "glass", { 0.060f, 0.044f, 0.011f } },
	{ "wood", { 0.070f, 0.014f, 0.005f } },
};

/* each bend's loss through a portal, dB a degree of the turn, by band: the
low frequencies bend round an edge, the high ones are shadowed by it */
static const float bend_loss[ACOUSTIC_BANDS] = { 0.04f, 0.10f, 0.20f };
/* within one cluster something in the way muffles a sound no more than the
Xbox's obstruction did (its -5 dB above the HF reference), fading in as it
covers the sound: what bends round a pillar or a crate */
static const float cluster_floor[ACOUSTIC_BANDS] = { 0.90f, 0.70f, 0.55f };
#define SMOOTHING_SECONDS 0.1f
#define SEGMENT_EPSILON 1.0e-4f

/* ---------- vectors */

static float dot(const float *a, const float *b)
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void subtract(const float *a, const float *b, float *out)
{
	out[0] = a[0] - b[0];
	out[1] = a[1] - b[1];
	out[2] = a[2] - b[2];
}

static void cross(const float *a, const float *b, float *out)
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static float length(const float *a)
{
	return sqrtf(dot(a, a));
}

static float normalize(float *a)
{
	float size = length(a);

	if (size > 1.0e-9f)
	{
		a[0] /= size;
		a[1] /= size;
		a[2] /= size;
	}
	return size;
}

static float distance_between(const float *a, const float *b)
{
	float offset[3];

	subtract(a, b, offset);
	return length(offset);
}

/* ---------- the scene */

static void add_triangle(struct acoustic_scene *scene, const float *a, const float *b, const float *c,
	const float *normal, int material)
{
	struct acoustic_triangle *triangle;

	if (scene->triangle_count == scene->triangle_capacity)
	{
		scene->triangle_capacity = scene->triangle_capacity ? scene->triangle_capacity * 2 : 64;
		scene->triangles = realloc(scene->triangles, scene->triangle_capacity * sizeof(*scene->triangles));
		scene->ground = realloc(scene->ground, scene->triangle_capacity * sizeof(*scene->ground));
	}
	scene->ground[scene->triangle_count] = (unsigned char)scene->current_ground;
	triangle = &scene->triangles[scene->triangle_count++];
	memcpy(triangle->a, a, sizeof(triangle->a));
	memcpy(triangle->b, b, sizeof(triangle->b));
	memcpy(triangle->c, c, sizeof(triangle->c));
	memcpy(triangle->normal, normal, sizeof(triangle->normal));
	triangle->material = material;
}

/* a solid box: its six faces facing out */
void acoustic_scene_add_box(struct acoustic_scene *scene, const float minimum[3], const float maximum[3], int material)
{
	int axis, side;

	for (axis = 0; axis < 3; axis++)
	{
		for (side = 0; side < 2; side++)
		{
			int u = (axis + 1) % 3, v = (axis + 2) % 3;
			float normal[3] = { 0.0f, 0.0f, 0.0f }, corners[4][3];
			int corner;

			normal[axis] = side ? 1.0f : -1.0f;
			for (corner = 0; corner < 4; corner++)
			{
				corners[corner][axis] = side ? maximum[axis] : minimum[axis];
				corners[corner][u] = (corner == 1 || corner == 2) ? maximum[u] : minimum[u];
				corners[corner][v] = corner >= 2 ? maximum[v] : minimum[v];
			}
			add_triangle(scene, corners[0], corners[1], corners[2], normal, material);
			add_triangle(scene, corners[0], corners[2], corners[3], normal, material);
		}
	}
}

void acoustic_scene_add_triangle(struct acoustic_scene *scene, const float a[3], const float b[3], const float c[3],
	int material)
{
	float ab[3], ac[3], normal[3];

	subtract(b, a, ab);
	subtract(c, a, ac);
	cross(ab, ac, normal);
	if (normalize(normal) < 1e-12f)
		return;
	add_triangle(scene, a, b, c, normal, material);
}

int acoustic_scene_add_cluster(struct acoustic_scene *scene, const float minimum[3], const float maximum[3])
{
	struct acoustic_cluster *cluster;

	if (scene->cluster_count == scene->cluster_capacity)
	{
		scene->cluster_capacity = scene->cluster_capacity ? scene->cluster_capacity * 2 : 16;
		scene->clusters = realloc(scene->clusters, scene->cluster_capacity * sizeof(*scene->clusters));
	}
	cluster = &scene->clusters[scene->cluster_count];

	memcpy(cluster->minimum, minimum, sizeof(cluster->minimum));
	memcpy(cluster->maximum, maximum, sizeof(cluster->maximum));
	return scene->cluster_count++;
}

int acoustic_scene_add_portal(struct acoustic_scene *scene, int first, int second, const float centre[3],
	const float u[3], const float v[3])
{
	struct acoustic_portal *portal;

	if (scene->portal_count == scene->portal_capacity)
	{
		scene->portal_capacity = scene->portal_capacity ? scene->portal_capacity * 2 : 16;
		scene->portals = realloc(scene->portals, scene->portal_capacity * sizeof(*scene->portals));
	}
	portal = &scene->portals[scene->portal_count];
	portal->clusters[0] = first;
	portal->clusters[1] = second;
	memcpy(portal->centre, centre, sizeof(portal->centre));
	memcpy(portal->u, u, sizeof(portal->u));
	memcpy(portal->v, v, sizeof(portal->v));
	portal->open = 1;
	return scene->portal_count++;
}

static float triangle_centre(const struct acoustic_triangle *triangle, int axis)
{
	return (triangle->a[axis] + triangle->b[axis] + triangle->c[axis]) / 3.0f;
}

static const struct acoustic_scene *sorting_scene;
static int sorting_axis;

static int compare_centres(const void *a, const void *b)
{
	float first = triangle_centre(&sorting_scene->triangles[*(const int *)a], sorting_axis);
	float second = triangle_centre(&sorting_scene->triangles[*(const int *)b], sorting_axis);

	return first < second ? -1 : first > second;
}

#define ACOUSTIC_LEAF_MAX 8
#define ACOUSTIC_PACK_PAD 8

/* a node over order[first, first + count), split at the median of the
longest axis of its triangles' centres down to ACOUSTIC_LEAF_MAX */
static int build_node(struct acoustic_scene *scene, int first, int count)
{
	int index = scene->node_count++, n, axis;
	struct acoustic_node *node = &scene->nodes[index];
	float centre_minimum[3] = { 1e30f, 1e30f, 1e30f }, centre_maximum[3] = { -1e30f, -1e30f, -1e30f };

	for (axis = 0; axis < 3; axis++)
	{
		node->minimum[axis] = 1e30f;
		node->maximum[axis] = -1e30f;
	}
	for (n = first; n < first + count; n++)
	{
		const struct acoustic_triangle *triangle = &scene->triangles[scene->order[n]];

		for (axis = 0; axis < 3; axis++)
		{
			float centre = triangle_centre(triangle, axis);
			float low = fminf(triangle->a[axis], fminf(triangle->b[axis], triangle->c[axis]));
			float high = fmaxf(triangle->a[axis], fmaxf(triangle->b[axis], triangle->c[axis]));

			node->minimum[axis] = fminf(node->minimum[axis], low);
			node->maximum[axis] = fmaxf(node->maximum[axis], high);
			centre_minimum[axis] = fminf(centre_minimum[axis], centre);
			centre_maximum[axis] = fmaxf(centre_maximum[axis], centre);
		}
	}
	if (count <= ACOUSTIC_LEAF_MAX)
	{
		node->first = first;
		node->count = count;
		return index;
	}
	axis = 0;
	if (centre_maximum[1] - centre_minimum[1] > centre_maximum[axis] - centre_minimum[axis])
		axis = 1;
	if (centre_maximum[2] - centre_minimum[2] > centre_maximum[axis] - centre_minimum[axis])
		axis = 2;
	sorting_scene = scene;
	sorting_axis = axis;
	qsort(scene->order + first, count, sizeof(int), compare_centres);
	node->count = 0;
	{
		int left = build_node(scene, first, count / 2);
		int right = build_node(scene, first + count / 2, count - count / 2);

		scene->nodes[index].children[0] = left;
		scene->nodes[index].children[1] = right;
	}
	return index;
}

static void portal_wedges(struct acoustic_scene *scene);
static void scene_thickness(struct acoustic_scene *scene);

static void scene_routes(struct acoustic_scene *scene);
/* (inhouse, survey #22: a, b - a, c - a, the normal, each axis its own) */
#define ACOUSTIC_PACKED_FIELDS 12
static void scene_pack(struct acoustic_scene *scene);

void acoustic_scene_build(struct acoustic_scene *scene)
{
	int n;

	free(scene->order);
	free(scene->nodes);
	scene->order = malloc((scene->triangle_count + 1) * sizeof(int));
	for (n = 0; n < scene->triangle_count; n++)
		scene->order[n] = n;
	scene->nodes = malloc((2 * scene->triangle_count + 1) * sizeof(*scene->nodes));
	scene->node_count = 0;
	if (scene->triangle_count)
		build_node(scene, 0, scene->triangle_count);
	scene_pack(scene);
	/* each cluster's portals */
	{
		int clusters = scene->cluster_count, side;

		for (n = 0; n < scene->portal_count; n++)
		{
			for (side = 0; side < 2; side++)
			{
				if (scene->portals[n].clusters[side] >= clusters)
					clusters = scene->portals[n].clusters[side] + 1;
			}
		}
		free(scene->cluster_first);
		free(scene->cluster_portals);
		scene->cluster_first = calloc(clusters + 1, sizeof(int));
		scene->cluster_portals = malloc((2 * scene->portal_count + 1) * sizeof(int));
		for (n = 0; n < scene->portal_count; n++)
		{
			for (side = 0; side < 2; side++)
			{
				int cluster = scene->portals[n].clusters[side];

				if (cluster >= 0 && (!side || cluster != scene->portals[n].clusters[0]))
					scene->cluster_first[cluster + 1]++;
			}
		}
		for (n = 0; n < clusters; n++)
			scene->cluster_first[n + 1] += scene->cluster_first[n];
		{
			int *filled = calloc(clusters + 1, sizeof(int));

			for (n = 0; n < scene->portal_count; n++)
			{
				for (side = 0; side < 2; side++)
				{
					int cluster = scene->portals[n].clusters[side];

					if (cluster >= 0 && (!side || cluster != scene->portals[n].clusters[0]))
						scene->cluster_portals[scene->cluster_first[cluster] + filled[cluster]++] = n;
				}
			}
			free(filled);
		}
		scene->adjacency_clusters = clusters;
		scene->adjacency_portals = scene->portal_count;
	}
	portal_wedges(scene);
	scene_thickness(scene);
	scene_routes(scene);
	free(scene->portal_covered);
	scene->portal_covered = calloc(scene->portal_count + 1, sizeof(float));
}

void acoustic_scene_dispose(struct acoustic_scene *scene)
{
	free(scene->triangles);
	free(scene->order);
	free(scene->nodes);
	free(scene->clusters);
	free(scene->portals);
	free(scene->cluster_first);
	free(scene->cluster_portals);
	free(scene->wedges);
	free(scene->thickness);
	free(scene->ground);
	free(scene->route_distance[0]);
	free(scene->route_distance[1]);
	free(scene->route_next[0]);
	free(scene->route_next[1]);
	free(scene->portal_covered);
	free(scene->packed);
	memset(scene, 0, sizeof(*scene));
}

int acoustic_cluster_of(const struct acoustic_scene *scene, const float point[3])
{
	int n, axis;

	for (n = 0; n < scene->cluster_count; n++)
	{
		const struct acoustic_cluster *cluster = &scene->clusters[n];

		for (axis = 0; axis < 3; axis++)
		{
			if (point[axis] < cluster->minimum[axis] - 1e-4f || point[axis] > cluster->maximum[axis] + 1e-4f)
				break;
		}
		if (axis == 3)
			return n;
	}
	return -1;
}

/* ---------- segments */

/* where along from + t direction (t in (0, 1)) the segment enters the
triangle's front, or -1 */
static float segment_triangle(const struct acoustic_triangle *triangle, const float *from, const float *direction)
{
	float edge1[3], edge2[3], p[3], q[3], s[3], determinant, u, v, t;

	if (dot(direction, triangle->normal) >= 0.0f)
		return -1.0f;
	subtract(triangle->b, triangle->a, edge1);
	subtract(triangle->c, triangle->a, edge2);
	cross(direction, edge2, p);
	determinant = dot(edge1, p);
	if (fabsf(determinant) < 1e-12f)
		return -1.0f;
	subtract(from, triangle->a, s);
	u = dot(s, p) / determinant;
	if (u < 0.0f || u > 1.0f)
		return -1.0f;
	cross(s, edge1, q);
	v = dot(direction, q) / determinant;
	if (v < 0.0f || u + v > 1.0f)
		return -1.0f;
	t = dot(edge2, q) / determinant;
	return t > SEGMENT_EPSILON && t < 1.0f - SEGMENT_EPSILON ? t : -1.0f;
}

static int segment_box(const struct acoustic_node *node, const float *from, const float *direction)
{
	float t_near = 0.0f, t_far = 1.0f;
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		if (fabsf(direction[axis]) < 1e-12f)
		{
			if (from[axis] < node->minimum[axis] || from[axis] > node->maximum[axis])
				return 0;
		}
		else
		{
			float t0 = (node->minimum[axis] - from[axis]) / direction[axis];
			float t1 = (node->maximum[axis] - from[axis]) / direction[axis];

			if (t0 > t1)
			{
				float swap = t0;

				t0 = t1;
				t1 = swap;
			}
			t_near = fmaxf(t_near, t0);
			t_far = fminf(t_far, t1);
			if (t_near > t_far)
				return 0;
		}
	}
	return 1;
}

int acoustic_nearest_simd = 1;

/* where along from + t direction (t in (SEGMENT_EPSILON, 1 - SEGMENT_EPSILON))
the segment enters an oriented bounding box's front face, or -1;
when skip_end_inside is set (occlusion rays), an endpoint inside the OBB
skips it so a player or sound inside a vehicle does not self-occlude */
static float segment_obb(const struct acoustic_obb *obb, const float from[3], const float direction[3],
	int skip_end_inside, float normal_out[3])
{
	float rel[3], o[3], d[3], t_near = 0.0f, t_far = 1.0f;
	int axis, hit_axis = -1, hit_sign = 0, from_inside = 1, to_inside = 1;

	subtract(from, obb->centre, rel);
	if (obb->radius_sq > 0.0f)
	{
		float dir_sq = dot(direction, direction);
		float closest[3], t_cl;
		int k;

		if (dir_sq <= 1e-12f)
			return -1.0f;
		t_cl = -dot(rel, direction) / dir_sq;
		t_cl = t_cl < 0.0f ? 0.0f : t_cl > 1.0f ? 1.0f : t_cl;
		for (k = 0; k < 3; k++)
			closest[k] = rel[k] + t_cl * direction[k];
		if (dot(closest, closest) > obb->radius_sq * 1.001f + 1e-5f)
			return -1.0f;
	}
	for (axis = 0; axis < 3; axis++)
	{
		if (obb->half[axis] <= 0.0f)
			return -1.0f;
		o[axis] = dot(rel, obb->axes[axis]);
		d[axis] = dot(direction, obb->axes[axis]);
		if (fabsf(o[axis]) > obb->half[axis])
			from_inside = 0;
		if (fabsf(o[axis] + d[axis]) > obb->half[axis])
			to_inside = 0;
	}
	if (from_inside || (skip_end_inside && to_inside))
		return -1.0f;
	for (axis = 0; axis < 3; axis++)
	{
		if (fabsf(d[axis]) < 1e-12f)
		{
			if (o[axis] < -obb->half[axis] || o[axis] > obb->half[axis])
				return -1.0f;
		}
		else
		{
			float t0 = (-obb->half[axis] - o[axis]) / d[axis];
			float t1 = (obb->half[axis] - o[axis]) / d[axis];
			int sign = -1;

			if (t0 > t1)
			{
				float swap = t0;

				t0 = t1;
				t1 = swap;
				sign = 1;
			}
			if (t0 > t_near)
			{
				t_near = t0;
				hit_axis = axis;
				hit_sign = sign;
			}
			if (t1 < t_far)
				t_far = t1;
			if (t_near > t_far)
				return -1.0f;
		}
	}
	if (hit_axis < 0 || t_near <= SEGMENT_EPSILON || t_near >= 1.0f - SEGMENT_EPSILON)
		return -1.0f;
	if (normal_out)
	{
		float s = (float)hit_sign;

		normal_out[0] = s * obb->axes[hit_axis][0];
		normal_out[1] = s * obb->axes[hit_axis][1];
		normal_out[2] = s * obb->axes[hit_axis][2];
	}
	return t_near;
}

static int segment_dynamic_obbs(const struct acoustic_scene *scene, const float from[3], const float direction[3],
	int first_only, float *transmission, int hits)
{
	int n, band;

	if (!scene->dynamic_obbs || scene->dynamic_obb_count <= 0)
		return hits;
	for (n = 0; n < scene->dynamic_obb_count; n++)
	{
		const struct acoustic_obb *obb = &scene->dynamic_obbs[n];

		if (segment_obb(obb, from, direction, 1, NULL) < 0.0f)
			continue;
		hits++;
		if (transmission)
		{
			int material = obb->material >= 0 && obb->material < ACOUSTIC_MATERIALS ?
				obb->material : ACOUSTIC_METAL_THICK;

			for (band = 0; band < ACOUSTIC_BANDS; band++)
				transmission[band] *= acoustic_materials[material].transmission[band];
		}
		if (first_only)
			return hits;
	}
	return hits;
}

#if defined(__SSE2__)
/* (segment_box for a ray set up once: lanes x, y, z, the fourth neutral;
an axis the ray hardly moves along (zero) tested by the point alone; the
same answer as segment_box's, its divisions the same IEEE ones) */
struct nearest_ray
{
	__m128 from, direction, zero, moving;
};

static void nearest_ray_init(struct nearest_ray *ray, const float *from, const float *direction)
{
	unsigned int zero[4] = { 0, 0, 0, 0 }, moving[4] = { 0, 0, 0, 0 };
	float safe_dir[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		if (fabsf(direction[axis]) < 1e-12f)
			zero[axis] = 0xFFFFFFFFu;
		else
		{
			moving[axis] = 0xFFFFFFFFu;
			safe_dir[axis] = direction[axis];
		}
	}
	ray->from = _mm_setr_ps(from[0], from[1], from[2], 0.0f);
	ray->direction = _mm_loadu_ps(safe_dir);
	ray->zero = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)zero));
	ray->moving = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)moving));
}

static int nearest_box(const struct acoustic_node *node, const struct nearest_ray *ray, float limit)
{
	__m128 minimum = _mm_setr_ps(node->minimum[0], node->minimum[1], node->minimum[2], 0.0f);
	__m128 maximum = _mm_setr_ps(node->maximum[0], node->maximum[1], node->maximum[2], 0.0f);
	__m128 outside = _mm_and_ps(_mm_or_ps(_mm_cmplt_ps(ray->from, minimum), _mm_cmpgt_ps(ray->from, maximum)), ray->zero);
	__m128 t0, t1, low, high, cap;
	float near_far[8];

	if (_mm_movemask_ps(outside))
		return 0;
	t0 = _mm_div_ps(_mm_sub_ps(minimum, ray->from), ray->direction);
	t1 = _mm_div_ps(_mm_sub_ps(maximum, ray->from), ray->direction);
	low = _mm_min_ps(t0, t1);
	high = _mm_max_ps(t0, t1);
	cap = _mm_set1_ps(limit);
	/* (an axis not moved along, and the fourth lane: 0 to limit, no limit) */
	low = _mm_max_ps(_mm_and_ps(low, ray->moving), _mm_setzero_ps());
	high = _mm_min_ps(_mm_or_ps(_mm_and_ps(high, ray->moving), _mm_andnot_ps(ray->moving, cap)), cap);
	_mm_storeu_ps(near_far, low);
	_mm_storeu_ps(near_far + 4, high);
	return fmaxf(fmaxf(near_far[0], near_far[1]), near_far[2]) <= fminf(fminf(near_far[4], near_far[5]), near_far[6]);
}

/* (segment_triangle for up to 4 triangles at once, each lane in its order
of operations (-ffp-contract=off) and its tests as its own, NaN passing
where it passes: returns hit bitmask, and writes t[0..count-1] when t is
non-NULL and at least one lane hit) */
static int nearest_leaf(const struct acoustic_scene *scene, int first, int count, const float *from,
	const float *direction, float *t)
{
	const float *packed = scene->packed + first;
	int stride = scene->packed_stride;
#define NEAREST_FIELD(k) _mm_loadu_ps(packed + (k) * stride)
	__m128 d0 = _mm_set1_ps(direction[0]), d1 = _mm_set1_ps(direction[1]), d2 = _mm_set1_ps(direction[2]);
	__m128 a0 = NEAREST_FIELD(0), a1 = NEAREST_FIELD(1), a2 = NEAREST_FIELD(2);
	__m128 e10 = NEAREST_FIELD(3), e11 = NEAREST_FIELD(4), e12 = NEAREST_FIELD(5);
	__m128 e20 = NEAREST_FIELD(6), e21 = NEAREST_FIELD(7), e22 = NEAREST_FIELD(8);
	__m128 n0 = NEAREST_FIELD(9), n1 = NEAREST_FIELD(10), n2 = NEAREST_FIELD(11);
#undef NEAREST_FIELD
	__m128 facing = _mm_add_ps(_mm_add_ps(_mm_mul_ps(d0, n0), _mm_mul_ps(d1, n1)), _mm_mul_ps(d2, n2));
	__m128 p0 = _mm_sub_ps(_mm_mul_ps(d1, e22), _mm_mul_ps(d2, e21));
	__m128 p1 = _mm_sub_ps(_mm_mul_ps(d2, e20), _mm_mul_ps(d0, e22));
	__m128 p2 = _mm_sub_ps(_mm_mul_ps(d0, e21), _mm_mul_ps(d1, e20));
	__m128 determinant = _mm_add_ps(_mm_add_ps(_mm_mul_ps(e10, p0), _mm_mul_ps(e11, p1)), _mm_mul_ps(e12, p2));
	__m128 s0 = _mm_sub_ps(_mm_set1_ps(from[0]), a0);
	__m128 s1 = _mm_sub_ps(_mm_set1_ps(from[1]), a1);
	__m128 s2 = _mm_sub_ps(_mm_set1_ps(from[2]), a2);
	__m128 u = _mm_div_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(s0, p0), _mm_mul_ps(s1, p1)), _mm_mul_ps(s2, p2)),
		determinant);
	__m128 q0 = _mm_sub_ps(_mm_mul_ps(s1, e12), _mm_mul_ps(s2, e11));
	__m128 q1 = _mm_sub_ps(_mm_mul_ps(s2, e10), _mm_mul_ps(s0, e12));
	__m128 q2 = _mm_sub_ps(_mm_mul_ps(s0, e11), _mm_mul_ps(s1, e10));
	__m128 v = _mm_div_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(d0, q0), _mm_mul_ps(d1, q1)), _mm_mul_ps(d2, q2)),
		determinant);
	__m128 hit = _mm_div_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(e20, q0), _mm_mul_ps(e21, q1)), _mm_mul_ps(e22, q2)),
		determinant);
	__m128 magnitude = _mm_andnot_ps(_mm_set1_ps(-0.0f), determinant);
	__m128 missed = _mm_or_ps(_mm_cmpge_ps(facing, _mm_setzero_ps()), _mm_cmplt_ps(magnitude, _mm_set1_ps(1e-12f)));
	__m128 kept;
	int mask, k;

	missed = _mm_or_ps(missed, _mm_or_ps(_mm_cmplt_ps(u, _mm_setzero_ps()), _mm_cmpgt_ps(u, _mm_set1_ps(1.0f))));
	missed = _mm_or_ps(missed, _mm_or_ps(_mm_cmplt_ps(v, _mm_setzero_ps()),
		_mm_cmpgt_ps(_mm_add_ps(u, v), _mm_set1_ps(1.0f))));
	kept = _mm_and_ps(_mm_cmpgt_ps(hit, _mm_set1_ps(SEGMENT_EPSILON)), _mm_cmplt_ps(hit, _mm_set1_ps(1.0f - SEGMENT_EPSILON)));
	kept = _mm_andnot_ps(missed, kept);
	mask = _mm_movemask_ps(kept) & ((1 << count) - 1);
	if (!mask)
		return 0;
	if (t)
	{
		float lanes[4];

		hit = _mm_or_ps(_mm_and_ps(kept, hit), _mm_andnot_ps(kept, _mm_set1_ps(-1.0f)));
		_mm_storeu_ps(lanes, hit);
		for (k = 0; k < count; k++)
			t[k] = lanes[k];
	}
	return mask;
}

#if defined(ACOUSTIC_HAVE_AVX2_DISPATCH)
/* inline cpuid + xgetbv check (no libgcc __builtin_cpu_supports on X32) */
static int acoustic_cpu_avx2(void)
{
	static int cached = -1;
	int state = __atomic_load_n(&cached, __ATOMIC_RELAXED);
	unsigned int eax, ebx, ecx, edx;
	int result = 0;

	if (state >= 0)
		return state;
	__asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0u), "c"(0u));
	if (eax >= 7u)
	{
		__asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1u), "c"(0u));
		if ((ecx & ((1u << 27) | (1u << 28))) == ((1u << 27) | (1u << 28)))
		{
			__asm__ volatile("xgetbv" : "=a"(eax), "=d"(edx) : "c"(0u));
			if ((eax & 6u) == 6u)
			{
				__asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(7u), "c"(0u));
				result = (ebx & (1u << 5)) != 0u;
			}
		}
	}
	__atomic_store_n(&cached, result, __ATOMIC_RELAXED);
	return result;
}

__attribute__((target("avx2")))
static void nearest_ray_init_avx2(struct nearest_ray *ray, const float *from, const float *direction)
{
	unsigned int zero[4] = { 0, 0, 0, 0 }, moving[4] = { 0, 0, 0, 0 };
	float safe_dir[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		if (fabsf(direction[axis]) < 1e-12f)
			zero[axis] = 0xFFFFFFFFu;
		else
		{
			moving[axis] = 0xFFFFFFFFu;
			safe_dir[axis] = direction[axis];
		}
	}
	ray->from = _mm_setr_ps(from[0], from[1], from[2], 0.0f);
	ray->direction = _mm_loadu_ps(safe_dir);
	ray->zero = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)zero));
	ray->moving = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)moving));
}

__attribute__((target("avx2")))
static int nearest_box_avx2(const struct acoustic_node *node, const struct nearest_ray *ray, float limit)
{
	__m128 minimum = _mm_setr_ps(node->minimum[0], node->minimum[1], node->minimum[2], 0.0f);
	__m128 maximum = _mm_setr_ps(node->maximum[0], node->maximum[1], node->maximum[2], 0.0f);
	__m128 outside = _mm_and_ps(_mm_or_ps(_mm_cmplt_ps(ray->from, minimum), _mm_cmpgt_ps(ray->from, maximum)), ray->zero);
	__m128 t0, t1, low, high, cap;
	float near_far[8];

	if (_mm_movemask_ps(outside))
		return 0;
	t0 = _mm_div_ps(_mm_sub_ps(minimum, ray->from), ray->direction);
	t1 = _mm_div_ps(_mm_sub_ps(maximum, ray->from), ray->direction);
	low = _mm_min_ps(t0, t1);
	high = _mm_max_ps(t0, t1);
	cap = _mm_set1_ps(limit);
	low = _mm_max_ps(_mm_and_ps(low, ray->moving), _mm_setzero_ps());
	high = _mm_min_ps(_mm_or_ps(_mm_and_ps(high, ray->moving), _mm_andnot_ps(ray->moving, cap)), cap);
	_mm_storeu_ps(near_far, low);
	_mm_storeu_ps(near_far + 4, high);
	return fmaxf(fmaxf(near_far[0], near_far[1]), near_far[2]) <= fminf(fminf(near_far[4], near_far[5]), near_far[6]);
}

__attribute__((target("avx2")))
static int nearest_leaf_avx2(const struct acoustic_scene *scene, int first, int count, const float *from,
	const float *direction, float *t)
{
	const float *packed = scene->packed + first;
	int stride = scene->packed_stride;
#define NEAREST_FIELD8(k) _mm256_loadu_ps(packed + (k) * stride)
	__m256 d0 = _mm256_set1_ps(direction[0]), d1 = _mm256_set1_ps(direction[1]), d2 = _mm256_set1_ps(direction[2]);
	__m256 a0 = NEAREST_FIELD8(0), a1 = NEAREST_FIELD8(1), a2 = NEAREST_FIELD8(2);
	__m256 e10 = NEAREST_FIELD8(3), e11 = NEAREST_FIELD8(4), e12 = NEAREST_FIELD8(5);
	__m256 e20 = NEAREST_FIELD8(6), e21 = NEAREST_FIELD8(7), e22 = NEAREST_FIELD8(8);
	__m256 n0 = NEAREST_FIELD8(9), n1 = NEAREST_FIELD8(10), n2 = NEAREST_FIELD8(11);
#undef NEAREST_FIELD8
	__m256 facing = _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(d0, n0), _mm256_mul_ps(d1, n1)), _mm256_mul_ps(d2, n2));
	__m256 p0 = _mm256_sub_ps(_mm256_mul_ps(d1, e22), _mm256_mul_ps(d2, e21));
	__m256 p1 = _mm256_sub_ps(_mm256_mul_ps(d2, e20), _mm256_mul_ps(d0, e22));
	__m256 p2 = _mm256_sub_ps(_mm256_mul_ps(d0, e21), _mm256_mul_ps(d1, e20));
	__m256 determinant = _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(e10, p0), _mm256_mul_ps(e11, p1)),
		_mm256_mul_ps(e12, p2));
	__m256 s0 = _mm256_sub_ps(_mm256_set1_ps(from[0]), a0);
	__m256 s1 = _mm256_sub_ps(_mm256_set1_ps(from[1]), a1);
	__m256 s2 = _mm256_sub_ps(_mm256_set1_ps(from[2]), a2);
	__m256 u = _mm256_div_ps(_mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(s0, p0), _mm256_mul_ps(s1, p1)),
		_mm256_mul_ps(s2, p2)), determinant);
	__m256 q0 = _mm256_sub_ps(_mm256_mul_ps(s1, e12), _mm256_mul_ps(s2, e11));
	__m256 q1 = _mm256_sub_ps(_mm256_mul_ps(s2, e10), _mm256_mul_ps(s0, e12));
	__m256 q2 = _mm256_sub_ps(_mm256_mul_ps(s0, e11), _mm256_mul_ps(s1, e10));
	__m256 v = _mm256_div_ps(_mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(d0, q0), _mm256_mul_ps(d1, q1)),
		_mm256_mul_ps(d2, q2)), determinant);
	__m256 hit = _mm256_div_ps(_mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(e20, q0), _mm256_mul_ps(e21, q1)),
		_mm256_mul_ps(e22, q2)), determinant);
	__m256 magnitude = _mm256_andnot_ps(_mm256_set1_ps(-0.0f), determinant);
	__m256 missed = _mm256_or_ps(_mm256_cmp_ps(facing, _mm256_setzero_ps(), _CMP_GE_OQ),
		_mm256_cmp_ps(magnitude, _mm256_set1_ps(1e-12f), _CMP_LT_OQ));
	__m256 kept;
	int mask, k;

	missed = _mm256_or_ps(missed, _mm256_or_ps(_mm256_cmp_ps(u, _mm256_setzero_ps(), _CMP_LT_OQ),
		_mm256_cmp_ps(u, _mm256_set1_ps(1.0f), _CMP_GT_OQ)));
	missed = _mm256_or_ps(missed, _mm256_or_ps(_mm256_cmp_ps(v, _mm256_setzero_ps(), _CMP_LT_OQ),
		_mm256_cmp_ps(_mm256_add_ps(u, v), _mm256_set1_ps(1.0f), _CMP_GT_OQ)));
	kept = _mm256_and_ps(_mm256_cmp_ps(hit, _mm256_set1_ps(SEGMENT_EPSILON), _CMP_GT_OQ),
		_mm256_cmp_ps(hit, _mm256_set1_ps(1.0f - SEGMENT_EPSILON), _CMP_LT_OQ));
	kept = _mm256_andnot_ps(missed, kept);
	mask = _mm256_movemask_ps(kept) & ((1 << count) - 1);
	if (!mask)
		return 0;
	if (t)
	{
		float lanes[8];

		hit = _mm256_or_ps(_mm256_and_ps(kept, hit), _mm256_andnot_ps(kept, _mm256_set1_ps(-1.0f)));
		_mm256_storeu_ps(lanes, hit);
		for (k = 0; k < count; k++)
			t[k] = lanes[k];
	}
	return mask;
}

__attribute__((target("avx2")))
static int acoustic_segment_avx2(const struct acoustic_scene *scene, const float from[3], const float direction[3],
	int first_only, float *transmission)
{
	int stack[64], depth = 0, hits = 0, band, n;
	struct nearest_ray ray;

	nearest_ray_init_avx2(&ray, from, direction);
	stack[depth++] = 0;
	while (depth)
	{
		const struct acoustic_node *node = &scene->nodes[stack[--depth]];

		if (!nearest_box_avx2(node, &ray, 1.0f))
			continue;
		if (!node->count)
		{
			stack[depth++] = node->children[0];
			stack[depth++] = node->children[1];
			continue;
		}
		for (n = node->first; n < node->first + node->count; n += 8)
		{
			int lanes = node->first + node->count - n < 8 ? node->first + node->count - n : 8;
			int mask = nearest_leaf_avx2(scene, n, lanes, from, direction, NULL);
			int k;

			if (!mask)
				continue;
			for (k = 0; k < lanes; k++)
			{
				const struct acoustic_triangle *triangle;

				if (!(mask & (1 << k)))
					continue;
				triangle = &scene->triangles[scene->order[n + k]];
				if (triangle->material == ACOUSTIC_OPEN && acoustic_inhouse)
					continue;
				hits++;
				if (transmission)
				{
					int material = triangle->material == ACOUSTIC_OPEN ? ACOUSTIC_STONE : triangle->material;
					float thickness = acoustic_inhouse && acoustic_thickness_on && scene->thickness ?
						scene->thickness[scene->order[n + k]] : 0.0f;

					for (band = 0; band < ACOUSTIC_BANDS; band++)
					{
						transmission[band] *= acoustic_materials[material].transmission[band];
						if (thickness > 0.0f)
							transmission[band] *= acoustic_thickness_factor(material, thickness,
								scene->thickness_median[material], band);
					}
				}
				if (first_only)
					return hits;
			}
		}
	}
	return hits;
}

__attribute__((target("avx2")))
static int acoustic_nearest_avx2(const struct acoustic_scene *scene, const float from[3], const float direction[3],
	float *fraction)
{
	int stack[64], depth = 0, nearest = -1, n;
	float best = 2.0f, limit = 1.0f, t[8];
	struct nearest_ray ray;

	nearest_ray_init_avx2(&ray, from, direction);
	stack[depth++] = 0;
	while (depth)
	{
		const struct acoustic_node *node = &scene->nodes[stack[--depth]];

		if (!nearest_box_avx2(node, &ray, limit))
			continue;
		if (!node->count)
		{
			stack[depth++] = node->children[0];
			stack[depth++] = node->children[1];
			continue;
		}
		for (n = node->first; n < node->first + node->count; n += 8)
		{
			int lanes = node->first + node->count - n < 8 ? node->first + node->count - n : 8;
			int mask = nearest_leaf_avx2(scene, n, lanes, from, direction, t);
			int k;

			if (!mask)
				continue;
			for (k = 0; k < lanes; k++)
			{
				if ((mask & (1 << k)) && t[k] < best)
				{
					best = t[k];
					nearest = scene->order[n + k];
					limit = best + 1e-4f < 1.0f ? best + 1e-4f : 1.0f;
				}
			}
		}
	}
	if (fraction)
		*fraction = nearest >= 0 ? best : 1.0f;
	return nearest;
}
#endif
#elif defined(ACOUSTIC_HAVE_NEON)
/* (ARM64 NEON 4-wide box and leaf tests: exact non-fused arithmetic
matching scalar -ffp-contract=off bit for bit) */
struct nearest_ray
{
	float32x4_t from, direction;
	uint32x4_t zero, moving;
};

static void nearest_ray_init(struct nearest_ray *ray, const float *from, const float *direction)
{
	float f[4], d[4];
	uint32_t zero[4] = { 0, 0, 0, 0 }, moving[4] = { 0, 0, 0, 0 };
	int axis;

	f[0] = from[0];
	f[1] = from[1];
	f[2] = from[2];
	f[3] = 0.0f;
	d[0] = 1.0f;
	d[1] = 1.0f;
	d[2] = 1.0f;
	d[3] = 1.0f;
	for (axis = 0; axis < 3; axis++)
	{
		if (fabsf(direction[axis]) < 1e-12f)
			zero[axis] = 0xFFFFFFFFu;
		else
		{
			moving[axis] = 0xFFFFFFFFu;
			d[axis] = direction[axis];
		}
	}
	ray->from = vld1q_f32(f);
	ray->direction = vld1q_f32(d);
	ray->zero = vld1q_u32(zero);
	ray->moving = vld1q_u32(moving);
}

static int nearest_box(const struct acoustic_node *node, const struct nearest_ray *ray, float limit)
{
	float mn[4], mx[4];
	float32x4_t minimum, maximum, t0, t1, low, high, zero_f, cap;
	uint32x4_t outside;

	mn[0] = node->minimum[0];
	mn[1] = node->minimum[1];
	mn[2] = node->minimum[2];
	mn[3] = 0.0f;
	mx[0] = node->maximum[0];
	mx[1] = node->maximum[1];
	mx[2] = node->maximum[2];
	mx[3] = 0.0f;
	minimum = vld1q_f32(mn);
	maximum = vld1q_f32(mx);
	outside = vandq_u32(vorrq_u32(vcltq_f32(ray->from, minimum), vcgtq_f32(ray->from, maximum)), ray->zero);
	if (vmaxvq_u32(outside))
		return 0;
	t0 = vdivq_f32(vsubq_f32(minimum, ray->from), ray->direction);
	t1 = vdivq_f32(vsubq_f32(maximum, ray->from), ray->direction);
	low = vminq_f32(t0, t1);
	high = vmaxq_f32(t0, t1);
	zero_f = vdupq_n_f32(0.0f);
	cap = vdupq_n_f32(limit);
	/* (an axis not moved along, and the fourth lane: 0 to limit, no limit) */
	low = vmaxq_f32(vbslq_f32(ray->moving, low, zero_f), zero_f);
	high = vminq_f32(vbslq_f32(ray->moving, high, cap), cap);
	return vmaxvq_f32(low) <= vminvq_f32(high);
}

static int nearest_leaf(const struct acoustic_scene *scene, int first, int count, const float *from,
	const float *direction, float *t)
{
	const float *packed = scene->packed + first;
	int stride = scene->packed_stride;
	float32x4_t d0 = vdupq_n_f32(direction[0]), d1 = vdupq_n_f32(direction[1]), d2 = vdupq_n_f32(direction[2]);
	float32x4_t a0 = vld1q_f32(packed + 0 * stride), a1 = vld1q_f32(packed + 1 * stride), a2 = vld1q_f32(packed + 2 * stride);
	float32x4_t e10 = vld1q_f32(packed + 3 * stride), e11 = vld1q_f32(packed + 4 * stride), e12 = vld1q_f32(packed + 5 * stride);
	float32x4_t e20 = vld1q_f32(packed + 6 * stride), e21 = vld1q_f32(packed + 7 * stride), e22 = vld1q_f32(packed + 8 * stride);
	float32x4_t n0 = vld1q_f32(packed + 9 * stride), n1 = vld1q_f32(packed + 10 * stride), n2 = vld1q_f32(packed + 11 * stride);
	float32x4_t facing, p0, p1, p2, determinant, s0, s1, s2, u, q0, q1, q2, v, hit, magnitude;
	uint32x4_t missed, kept;
	static const uint32_t lane_bits[4] = { 1u, 2u, 4u, 8u };
	int mask, k;

	facing = vaddq_f32(vaddq_f32(vmulq_f32(d0, n0), vmulq_f32(d1, n1)), vmulq_f32(d2, n2));
	p0 = vsubq_f32(vmulq_f32(d1, e22), vmulq_f32(d2, e21));
	p1 = vsubq_f32(vmulq_f32(d2, e20), vmulq_f32(d0, e22));
	p2 = vsubq_f32(vmulq_f32(d0, e21), vmulq_f32(d1, e20));
	determinant = vaddq_f32(vaddq_f32(vmulq_f32(e10, p0), vmulq_f32(e11, p1)), vmulq_f32(e12, p2));
	s0 = vsubq_f32(vdupq_n_f32(from[0]), a0);
	s1 = vsubq_f32(vdupq_n_f32(from[1]), a1);
	s2 = vsubq_f32(vdupq_n_f32(from[2]), a2);
	u = vdivq_f32(vaddq_f32(vaddq_f32(vmulq_f32(s0, p0), vmulq_f32(s1, p1)), vmulq_f32(s2, p2)), determinant);
	q0 = vsubq_f32(vmulq_f32(s1, e12), vmulq_f32(s2, e11));
	q1 = vsubq_f32(vmulq_f32(s2, e10), vmulq_f32(s0, e12));
	q2 = vsubq_f32(vmulq_f32(s0, e11), vmulq_f32(s1, e10));
	v = vdivq_f32(vaddq_f32(vaddq_f32(vmulq_f32(d0, q0), vmulq_f32(d1, q1)), vmulq_f32(d2, q2)), determinant);
	hit = vdivq_f32(vaddq_f32(vaddq_f32(vmulq_f32(e20, q0), vmulq_f32(e21, q1)), vmulq_f32(e22, q2)), determinant);
	magnitude = vabsq_f32(determinant);
	missed = vorrq_u32(vcgeq_f32(facing, vdupq_n_f32(0.0f)), vcltq_f32(magnitude, vdupq_n_f32(1e-12f)));
	missed = vorrq_u32(missed, vorrq_u32(vcltq_f32(u, vdupq_n_f32(0.0f)), vcgtq_f32(u, vdupq_n_f32(1.0f))));
	missed = vorrq_u32(missed, vorrq_u32(vcltq_f32(v, vdupq_n_f32(0.0f)), vcgtq_f32(vaddq_f32(u, v), vdupq_n_f32(1.0f))));
	kept = vandq_u32(vcgtq_f32(hit, vdupq_n_f32(SEGMENT_EPSILON)), vcltq_f32(hit, vdupq_n_f32(1.0f - SEGMENT_EPSILON)));
	kept = vbicq_u32(kept, missed);
	mask = (int)vaddvq_u32(vandq_u32(kept, vld1q_u32(lane_bits))) & ((1 << count) - 1);
	if (!mask)
		return 0;
	if (t)
	{
		float lanes[4];

		hit = vbslq_f32(kept, hit, vdupq_n_f32(-1.0f));
		vst1q_f32(lanes, hit);
		for (k = 0; k < count; k++)
			t[k] = lanes[k];
	}
	return mask;
}
#endif

int acoustic_segment(const struct acoustic_scene *scene, const float from[3], const float to[3], int first_only,
	float *transmission)
{
	int stack[64], depth = 0, hits = 0, band, n;
	float direction[3];

	if (transmission)
	{
		for (band = 0; band < ACOUSTIC_BANDS; band++)
			transmission[band] = 1.0f;
	}
	if (!scene->node_count && (!scene->dynamic_obbs || scene->dynamic_obb_count <= 0))
		return 0;
	subtract(to, from, direction);
	if (scene->node_count)
	{
#if defined(__SSE2__) || defined(ACOUSTIC_HAVE_NEON)
		if (acoustic_nearest_simd && scene->packed && scene->packed_stride == scene->triangle_count + ACOUSTIC_PACK_PAD)
		{
#if defined(ACOUSTIC_HAVE_AVX2_DISPATCH)
			if (acoustic_cpu_avx2())
			{
				hits = acoustic_segment_avx2(scene, from, direction, first_only, transmission);
				if (first_only && hits)
					return hits;
				return segment_dynamic_obbs(scene, from, direction, first_only, transmission, hits);
			}
#endif
			{
				struct nearest_ray ray;

				nearest_ray_init(&ray, from, direction);
				stack[depth++] = 0;
				while (depth)
				{
					const struct acoustic_node *node = &scene->nodes[stack[--depth]];

					if (!nearest_box(node, &ray, 1.0f))
						continue;
					if (!node->count)
					{
						stack[depth++] = node->children[0];
						stack[depth++] = node->children[1];
						continue;
					}
					for (n = node->first; n < node->first + node->count; n += 4)
					{
						int lanes = node->first + node->count - n < 4 ? node->first + node->count - n : 4;
						int mask = nearest_leaf(scene, n, lanes, from, direction, NULL);
						int k;

						if (!mask)
							continue;
						for (k = 0; k < lanes; k++)
						{
							const struct acoustic_triangle *triangle;

							if (!(mask & (1 << k)))
								continue;
							triangle = &scene->triangles[scene->order[n + k]];
							if (triangle->material == ACOUSTIC_OPEN && acoustic_inhouse)
								continue;
							hits++;
							if (transmission)
							{
								int material = triangle->material == ACOUSTIC_OPEN ? ACOUSTIC_STONE : triangle->material;
								float thickness = acoustic_inhouse && acoustic_thickness_on && scene->thickness ?
									scene->thickness[scene->order[n + k]] : 0.0f;

								for (band = 0; band < ACOUSTIC_BANDS; band++)
								{
									transmission[band] *= acoustic_materials[material].transmission[band];
									if (thickness > 0.0f)
										transmission[band] *= acoustic_thickness_factor(material, thickness,
											scene->thickness_median[material], band);
								}
							}
							if (first_only)
								return hits;
						}
					}
				}
				return segment_dynamic_obbs(scene, from, direction, first_only, transmission, hits);
			}
		}
#endif
		stack[depth++] = 0;
		while (depth)
		{
			const struct acoustic_node *node = &scene->nodes[stack[--depth]];

			if (!segment_box(node, from, direction))
				continue;
			if (!node->count)
			{
				stack[depth++] = node->children[0];
				stack[depth++] = node->children[1];
				continue;
			}
			for (n = node->first; n < node->first + node->count; n++)
			{
				const struct acoustic_triangle *triangle = &scene->triangles[scene->order[n]];

				if (segment_triangle(triangle, from, direction) < 0.0f)
					continue;
				/* (an opening blocks nothing in "inhouse") */
				if (triangle->material == ACOUSTIC_OPEN && acoustic_inhouse)
					continue;
				hits++;
				if (transmission)
				{
					int material = triangle->material == ACOUSTIC_OPEN ? ACOUSTIC_STONE : triangle->material;
					float thickness = acoustic_inhouse && acoustic_thickness_on && scene->thickness ?
						scene->thickness[scene->order[n]] : 0.0f;

					for (band = 0; band < ACOUSTIC_BANDS; band++)
					{
						transmission[band] *= acoustic_materials[material].transmission[band];
						if (thickness > 0.0f)
							transmission[band] *= acoustic_thickness_factor(material, thickness,
								scene->thickness_median[material], band);
					}
				}
				if (first_only)
					return hits;
			}
		}
	}
	return segment_dynamic_obbs(scene, from, direction, first_only, transmission, hits);
}

/* ---------- walls' thickness (inhouse, survey #13) */

/* (stone: 20 cm of concrete; thick metal: a hull's 2 cm of steel; thin
metal: 3 mm sheet; glass: 6 mm; wood: 2 cm boards) */
const float acoustic_thickness_reference[ACOUSTIC_MATERIALS] = { 0.20f, 0.02f, 0.003f, 0.006f, 0.02f };
/* (the coincidence frequency times thickness, Hz m: concrete, steel,
steel, glass, wood) */
static const float coincidence[ACOUSTIC_MATERIALS] = { 18.0f, 12.4f, 12.4f, 12.0f, 20.0f };
int acoustic_thickness_on = 1;

static int coincidence_band(int material, float thickness)
{
	float frequency = coincidence[material] / thickness;

	return frequency < 800.0f ? 0 : frequency < 4000.0f ? 1 : 2;
}

float acoustic_thickness_factor(int material, float thickness, float typical, int band)
{
	float reference, factor;

	if (material < 0 || material >= ACOUSTIC_MATERIALS || thickness <= 0.0f)
		return 1.0f;
	/* (glass: a pane measured only when the BSP holds it as one; through
	a thicker one the ray met its frame) */
	if (material == ACOUSTIC_GLASS && thickness >= 0.05f)
		return 1.0f;
	if (typical <= 0.0f)
		return 1.0f;
	reference = acoustic_thickness_reference[material];
	factor = typical / thickness;
	factor = factor < 0.5f ? 0.5f : factor > 2.0f ? 2.0f : factor;
	if (thickness < 0.05f && coincidence_band(material, thickness) != coincidence_band(material, reference))
	{
		if (band == coincidence_band(material, thickness))
			factor *= 1.41f;
		else if (band == coincidence_band(material, reference))
			factor /= 1.41f;
	}
	return factor;
}

/* where along from + t direction the segment meets the triangle from
either side (back: 1 if from behind), or -1 */
static float segment_triangle_any(const struct acoustic_triangle *triangle, const float *from, const float *direction,
	int *back)
{
	float edge1[3], edge2[3], p[3], q[3], s[3], determinant, u, v, t;

	subtract(triangle->b, triangle->a, edge1);
	subtract(triangle->c, triangle->a, edge2);
	cross(direction, edge2, p);
	determinant = dot(edge1, p);
	if (fabsf(determinant) < 1e-12f)
		return -1.0f;
	subtract(from, triangle->a, s);
	u = dot(s, p) / determinant;
	if (u < 0.0f || u > 1.0f)
		return -1.0f;
	cross(s, edge1, q);
	v = dot(direction, q) / determinant;
	if (v < 0.0f || u + v > 1.0f)
		return -1.0f;
	t = dot(edge2, q) / determinant;
	*back = dot(direction, triangle->normal) > 0.0f;
	return t > SEGMENT_EPSILON && t < 1.0f - SEGMENT_EPSILON ? t : -1.0f;
}

/* each triangle's thickness: from just behind its middle straight in, the
nearest surface met; met from behind (the solid's far face), the distance */
static void scene_thickness(struct acoustic_scene *scene)
{
	float metres = 343.0f / acoustic_speed_of_sound, most = ACOUSTIC_THICKNESS_MOST / metres;
	int index;

	free(scene->thickness);
	scene->thickness = calloc(scene->triangle_count + 1, sizeof(float));
	if (!scene->thickness || !scene->node_count)
		return;
	for (index = 0; index < scene->triangle_count; index++)
	{
		const struct acoustic_triangle *triangle = &scene->triangles[index];
		int stack[64], depth = 0, axis, nearest_back = 0, n;
		float from[3], direction[3], best = 2.0f;

		if (triangle->material == ACOUSTIC_OPEN)
			continue;
		for (axis = 0; axis < 3; axis++)
		{
			from[axis] = (triangle->a[axis] + triangle->b[axis] + triangle->c[axis]) / 3.0f -
				triangle->normal[axis] * 1e-3f;
			direction[axis] = -triangle->normal[axis] * most;
		}
		stack[depth++] = 0;
		while (depth)
		{
			const struct acoustic_node *node = &scene->nodes[stack[--depth]];

			if (!segment_box(node, from, direction))
				continue;
			if (!node->count)
			{
				stack[depth++] = node->children[0];
				stack[depth++] = node->children[1];
				continue;
			}
			for (n = node->first; n < node->first + node->count; n++)
			{
				int back = 0;
				float t;

				if (scene->order[n] == index)
					continue;
				t = segment_triangle_any(&scene->triangles[scene->order[n]], from, direction, &back);
				if (t >= 0.0f && t < best)
				{
					best = t;
					nearest_back = back;
				}
			}
		}
		if (best <= 1.0f && nearest_back)
			scene->thickness[index] = (best * most + 1e-3f) * metres;
	}
	{
		int counts[ACOUSTIC_MATERIALS];

		acoustic_thickness_medians(scene, scene->thickness_median, counts);
	}
}

static int float_order(const void *a, const void *b)
{
	float x = *(const float *)a, y = *(const float *)b;

	return x < y ? -1 : x > y;
}

void acoustic_thickness_medians(const struct acoustic_scene *scene, float median[ACOUSTIC_MATERIALS],
	int count[ACOUSTIC_MATERIALS])
{
	float *values = scene->thickness ? malloc((scene->triangle_count + 1) * sizeof(float)) : NULL;
	int material, n;

	for (material = 0; material < ACOUSTIC_MATERIALS; material++)
	{
		int found = 0;

		for (n = 0; values && n < scene->triangle_count; n++)
		{
			if (scene->triangles[n].material == material && scene->thickness[n] > 0.0f && scene->thickness[n] <= 2.0f)
				values[found++] = scene->thickness[n];
		}
		if (found)
			qsort(values, found, sizeof(float), float_order);
		median[material] = found >= 32 ? values[found / 2] : 0.0f;
		count[material] = found;
	}
	free(values);
}

/* (inhouse, survey #22: the triangles in the tree's order, packed for
nearest_leaf; none, acoustic_nearest and acoustic_segment go one by one) */
static void scene_pack(struct acoustic_scene *scene)
{
	int n, stride = scene->triangle_count + ACOUSTIC_PACK_PAD, axis;

	free(scene->packed);
	scene->packed = calloc((size_t)stride * ACOUSTIC_PACKED_FIELDS, sizeof(float));
	scene->packed_stride = stride;
	for (n = 0; scene->packed && n < scene->triangle_count; n++)
	{
		const struct acoustic_triangle *triangle = &scene->triangles[scene->order[n]];

		for (axis = 0; axis < 3; axis++)
		{
			scene->packed[(0 + axis) * stride + n] = triangle->a[axis];
			scene->packed[(3 + axis) * stride + n] = triangle->b[axis] - triangle->a[axis];
			scene->packed[(6 + axis) * stride + n] = triangle->c[axis] - triangle->a[axis];
			scene->packed[(9 + axis) * stride + n] = triangle->normal[axis];
		}
	}
}

int acoustic_nearest(const struct acoustic_scene *scene, const float from[3], const float to[3], float *fraction)
{
	int stack[64], depth = 0, nearest = -1, n;
	float direction[3], best = 2.0f;

	if (!scene->node_count)
		return -1;
	subtract(to, from, direction);
#if defined(__SSE2__) || defined(ACOUSTIC_HAVE_NEON)
	if (acoustic_nearest_simd && scene->packed && scene->packed_stride == scene->triangle_count + ACOUSTIC_PACK_PAD)
	{
#if defined(ACOUSTIC_HAVE_AVX2_DISPATCH)
		if (acoustic_cpu_avx2())
			return acoustic_nearest_avx2(scene, from, direction, fraction);
#endif
		{
			struct nearest_ray ray;
			float t[4], limit = 1.0f;

			nearest_ray_init(&ray, from, direction);
			stack[depth++] = 0;
			while (depth)
			{
				const struct acoustic_node *node = &scene->nodes[stack[--depth]];

				if (!nearest_box(node, &ray, limit))
					continue;
				if (!node->count)
				{
					stack[depth++] = node->children[0];
					stack[depth++] = node->children[1];
					continue;
				}
				for (n = node->first; n < node->first + node->count; n += 4)
				{
					int lanes = node->first + node->count - n < 4 ? node->first + node->count - n : 4;
					int mask = nearest_leaf(scene, n, lanes, from, direction, t);
					int k;

					if (!mask)
						continue;
					for (k = 0; k < lanes; k++)
					{
						if ((mask & (1 << k)) && t[k] < best)
						{
							best = t[k];
							nearest = scene->order[n + k];
							limit = best + 1e-4f < 1.0f ? best + 1e-4f : 1.0f;
						}
					}
				}
			}
			if (fraction)
				*fraction = nearest >= 0 ? best : 1.0f;
			return nearest;
		}
	}
#endif
	stack[depth++] = 0;
	while (depth)
	{
		const struct acoustic_node *node = &scene->nodes[stack[--depth]];

		if (!segment_box(node, from, direction))
			continue;
		if (!node->count)
		{
			stack[depth++] = node->children[0];
			stack[depth++] = node->children[1];
			continue;
		}
		for (n = node->first; n < node->first + node->count; n++)
		{
			float t = segment_triangle(&scene->triangles[scene->order[n]], from, direction);

			if (t >= 0.0f && t < best)
			{
				best = t;
				nearest = scene->order[n];
			}
		}
	}
	if (fraction)
		*fraction = nearest >= 0 ? best : 1.0f;
	return nearest;
}

int acoustic_nearest_surface(const struct acoustic_scene *scene, const float from[3], const float to[3],
	float *fraction, float normal_out[3], float point_out[3], int *material_out)
{
	float best = 2.0f, tri_fraction = 1.0f, direction[3], best_normal[3];
	int tri, hit = 0, best_material = ACOUSTIC_STONE, n, axis;

	if (!scene)
		return 0;
	subtract(to, from, direction);
	tri = acoustic_nearest(scene, from, to, &tri_fraction);
	if (tri >= 0)
	{
		hit = 1;
		best = tri_fraction;
		memcpy(best_normal, scene->triangles[tri].normal, sizeof(best_normal));
		best_material = scene->triangles[tri].material;
	}
	if (scene->dynamic_obbs && scene->dynamic_obb_count > 0)
	{
		for (n = 0; n < scene->dynamic_obb_count; n++)
		{
			const struct acoustic_obb *obb = &scene->dynamic_obbs[n];
			float obb_normal[3];
			float t = segment_obb(obb, from, direction, 0, obb_normal);

			if (t >= 0.0f && t < best)
			{
				hit = 1;
				best = t;
				memcpy(best_normal, obb_normal, sizeof(best_normal));
				best_material = obb->material >= 0 && obb->material < ACOUSTIC_MATERIALS ?
					obb->material : ACOUSTIC_METAL_THICK;
			}
		}
	}
	if (!hit)
	{
		if (fraction)
			*fraction = 1.0f;
		return 0;
	}
	if (fraction)
		*fraction = best;
	if (normal_out)
		memcpy(normal_out, best_normal, sizeof(best_normal));
	if (point_out)
	{
		for (axis = 0; axis < 3; axis++)
			point_out[axis] = from[axis] + direction[axis] * best;
	}
	if (material_out)
		*material_out = best_material;
	return 1;
}

/* ---------- the ground (inhouse, survey #12) */

void acoustic_scene_set_ground(struct acoustic_scene *scene, int ground)
{
	scene->current_ground = ground >= 0 && ground < ACOUSTIC_GROUNDS ? ground : ACOUSTIC_GROUND_HARD;
}

struct ground_complex
{
	double re, im;
};

static struct ground_complex ground_c(double re, double im)
{
	struct ground_complex z;

	z.re = re;
	z.im = im;
	return z;
}

static struct ground_complex ground_add(struct ground_complex a, struct ground_complex b)
{
	return ground_c(a.re + b.re, a.im + b.im);
}

static struct ground_complex ground_sub(struct ground_complex a, struct ground_complex b)
{
	return ground_c(a.re - b.re, a.im - b.im);
}

static struct ground_complex ground_mul(struct ground_complex a, struct ground_complex b)
{
	return ground_c(a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re);
}

static struct ground_complex ground_div(struct ground_complex a, struct ground_complex b)
{
	double d = b.re * b.re + b.im * b.im;

	return ground_c((a.re * b.re + a.im * b.im) / d, (a.im * b.re - a.re * b.im) / d);
}

static struct ground_complex ground_exp(struct ground_complex a)
{
	double e = exp(a.re);

	return ground_c(e * cos(a.im), e * sin(a.im));
}

static struct ground_complex ground_sqrt(struct ground_complex a)
{
	double r = sqrt(sqrt(a.re * a.re + a.im * a.im)), angle = 0.5 * atan2(a.im, a.re);

	return ground_c(r * cos(angle), r * sin(angle));
}

/* the Faddeeva function w(z) = exp(-z^2) erfc(-iz) (Humlicek's W4, 1982:
within 1e-4 of it everywhere; below the real axis w(z) = 2 exp(-z^2) -
w(-z)) */
static struct ground_complex ground_faddeeva(struct ground_complex z)
{
	struct ground_complex t, u, top, bottom;
	double s;

	if (z.im < 0.0)
	{
		struct ground_complex twice = ground_exp(ground_mul(ground_c(-z.re, -z.im), z));

		return ground_sub(ground_c(2.0 * twice.re, 2.0 * twice.im), ground_faddeeva(ground_c(-z.re, -z.im)));
	}
	t = ground_c(z.im, -z.re);
	s = fabs(z.re) + z.im;
	if (s >= 15.0)
		return ground_div(ground_mul(t, ground_c(0.5641896, 0.0)), ground_add(ground_c(0.5, 0.0), ground_mul(t, t)));
	if (s >= 5.5)
	{
		u = ground_mul(t, t);
		return ground_div(ground_mul(t, ground_add(ground_c(1.410474, 0.0), ground_mul(u, ground_c(0.5641896, 0.0)))),
			ground_add(ground_c(0.75, 0.0), ground_mul(u, ground_add(ground_c(3.0, 0.0), u))));
	}
	if (z.im >= 0.195 * fabs(z.re) - 0.176)
	{
		static const double a[5] = { 16.4955, 20.20933, 11.96482, 3.778987, 0.5642236 };
		static const double b[5] = { 16.4955, 38.82363, 39.27121, 21.69274, 6.699398 };
		int n;

		top = ground_c(a[4], 0.0);
		bottom = ground_add(ground_c(b[4], 0.0), t);
		for (n = 3; n >= 0; n--)
		{
			top = ground_add(ground_c(a[n], 0.0), ground_mul(t, top));
			bottom = ground_add(ground_c(b[n], 0.0), ground_mul(t, bottom));
		}
		return ground_div(top, bottom);
	}
	{
		static const double a[7] = { 36183.31, 3321.9905, 1540.787, 219.0313, 35.76683, 1.320522, 0.56419 };
		static const double b[7] = { 32066.6, 24322.84, 9022.228, 2186.181, 364.2191, 61.57037, 1.841439 };
		int n;

		u = ground_mul(t, t);
		top = ground_c(a[6], 0.0);
		bottom = ground_sub(ground_c(b[6], 0.0), u);
		for (n = 5; n >= 0; n--)
		{
			top = ground_sub(ground_c(a[n], 0.0), ground_mul(u, top));
			bottom = ground_sub(ground_c(b[n], 0.0), ground_mul(u, bottom));
		}
		return ground_sub(ground_exp(u), ground_div(ground_mul(t, top), bottom));
	}
}

/* (flow resistivity, Pa s / m^2: 0 hard) */
static const double ground_resistivity[ACOUSTIC_GROUNDS] = { 0.0, 25.0e3, 50.0e3, 250.0e3, 300.0e3 };

/* the two ways' sum over the level at random, as a power share: the
reflection's spherical wave reflection coefficient Q = Rp + (1 - Rp) F(w)
off a locally reacting ground of Delany and Bazley's impedance, its phase
blurred by the air's turbulence (a tenth of the path difference's
wavelengths, as gamma = exp(-(0.3 k delta)^2 / 2)) */
static double ground_share(int ground, double source_height, double listener_height, double distance,
	double frequency)
{
	double heights = source_height + listener_height;
	double r1 = sqrt(distance * distance + (source_height - listener_height) * (source_height - listener_height));
	double r2 = sqrt(distance * distance + heights * heights), k = 2.0 * 3.14159265358979 * frequency / 343.0;
	double cosine = heights / r2, ratio = r1 / r2, delta = r2 - r1, gamma, random;
	struct ground_complex q, phase, sum;

	if (ground <= ACOUSTIC_GROUND_HARD || ground >= ACOUSTIC_GROUNDS)
		q = ground_c(1.0, 0.0);
	else
	{
		double x = 1.2 * frequency / ground_resistivity[ground];
		struct ground_complex z = ground_c(1.0 + 0.0571 * pow(x, -0.754), 0.087 * pow(x, -0.732));
		struct ground_complex zc = ground_mul(z, ground_c(cosine, 0.0)), rp, w, f;

		rp = ground_div(ground_sub(zc, ground_c(1.0, 0.0)), ground_add(zc, ground_c(1.0, 0.0)));
		w = ground_mul(ground_sqrt(ground_c(0.0, 0.5 * k * r2)),
			ground_add(ground_c(cosine, 0.0), ground_div(ground_c(1.0, 0.0), z)));
		f = ground_add(ground_c(1.0, 0.0), ground_mul(ground_c(0.0, sqrt(3.14159265358979)),
			ground_mul(w, ground_faddeeva(w))));
		q = ground_add(rp, ground_mul(ground_sub(ground_c(1.0, 0.0), rp), f));
	}
	q = ground_mul(q, ground_c(ratio, 0.0));
	gamma = exp(-0.5 * (0.3 * k * delta) * (0.3 * k * delta));
	phase = ground_mul(q, ground_c(cos(k * delta), sin(k * delta)));
	sum = phase;
	random = 1.0 + q.re * q.re + q.im * q.im;
	return (random + 2.0 * gamma * sum.re) / (1.0 + ratio * ratio);
}

float acoustic_ground_level(int ground, float source_height, float listener_height, float distance, float frequency)
{
	double share = ground_share(ground, source_height, listener_height, distance, frequency);

	return (float)(10.0 * log10(share > 1e-6 ? share : 1e-6));
}

/* how high a point is over the ground straight under it (metres; -1: none
within ACOUSTIC_GROUND_PROBE, or the face under it not ground but a slope
steeper than 45 degrees), and the face it found */
static float ground_height(const struct acoustic_scene *scene, const float point[3], float metre, int *face)
{
	float under[3], fraction;
	int found;

	memcpy(under, point, sizeof(under));
	under[acoustic_up_axis] -= ACOUSTIC_GROUND_PROBE * metre;
	found = acoustic_nearest(scene, point, under, &fraction);
	if (found < 0 || scene->triangles[found].normal[acoustic_up_axis] < 0.7071f)
		return -1.0f;
	*face = found;
	return fraction * ACOUSTIC_GROUND_PROBE;
}

int acoustic_ground(const struct acoustic_scene *scene, const float source[3], const float listener[3],
	struct acoustic_ground_effect *effect)
{
	/* (the scene's metre, its units as sound's speed gives them) */
	float metre = acoustic_speed_of_sound / 343.0f, source_height, listener_height, distance, bounce[3], best;
	float low, high = 0.0f;
	int face = -1, ground, axis, step;

	memset(effect, 0, sizeof(*effect));
	if (!scene->ground || !scene->node_count || metre <= 0.0f)
		return 0;
	source_height = ground_height(scene, source, metre, &face);
	listener_height = ground_height(scene, listener, metre, &face);
	if (source_height < 0.0f || listener_height < 0.0f)
		return 0;
	/* (the floor's own height: a little above it, the ground's effect as
	at a sound on it) */
	source_height = source_height > 0.05f ? source_height : 0.05f;
	listener_height = listener_height > 0.05f ? listener_height : 0.05f;
	distance = 0.0f;
	for (axis = 0; axis < 3; axis++)
	{
		if (axis != acoustic_up_axis)
			distance += (source[axis] - listener[axis]) * (source[axis] - listener[axis]);
	}
	distance = sqrtf(distance) / metre;
	if (distance < 1.0f)
		return 0;
	/* the bounce's ground: under where the reflection meets it, at hs / (hs
	+ hr) of the way */
	for (axis = 0; axis < 3; axis++)
		bounce[axis] = source[axis] + (listener[axis] - source[axis]) * (source_height / (source_height + listener_height));
	if ((best = ground_height(scene, bounce, metre, &face)) < 0.0f || scene->ground[face] == ACOUSTIC_GROUND_HARD)
		return 0;
	ground = scene->ground[face];
	effect->ground = ground;
	memcpy(effect->point, bounce, sizeof(effect->point));
	effect->point[acoustic_up_axis] -= best * metre;
	low = acoustic_ground_level(ground, source_height, listener_height, distance, 125.0f);
	for (step = 0; step < 4; step++)
		high += acoustic_ground_level(ground, source_height, listener_height, distance,
			4000.0f * powf(2.0f, (float)step / 3.0f)) * 0.25f;
	effect->low = low < -ACOUSTIC_GROUND_DEEPEST ? -ACOUSTIC_GROUND_DEEPEST : low > 0.0f ? 0.0f : low;
	effect->high = high < -ACOUSTIC_GROUND_DEEPEST ? -ACOUSTIC_GROUND_DEEPEST : high > 0.0f ? 0.0f : high;
	/* the dip: the least between 100 Hz and 2.5 kHz, in twelfths of an
	octave */
	best = 1e30f;
	for (step = 0; step <= 56; step++)
	{
		float frequency = 100.0f * powf(2.0f, (float)step / 12.0f);
		float level = acoustic_ground_level(ground, source_height, listener_height, distance, frequency);

		if (frequency > 2500.0f)
			break;
		if (level < best)
		{
			best = level;
			effect->dip_frequency = frequency;
		}
	}
	effect->dip_depth = effect->low - best;
	effect->dip_depth = effect->dip_depth < 0.0f ? 0.0f :
		effect->dip_depth > ACOUSTIC_GROUND_DEEPEST ? ACOUSTIC_GROUND_DEEPEST : effect->dip_depth;
	return 1;
}

int acoustic_ground_floor(const struct acoustic_ground_effect *effect, const float listener[3],
	struct acoustic_reflection *reflections, int count)
{
	float toward[3], best = 0.98f;
	int n, floor = -1;

	subtract(effect->point, listener, toward);
	if (normalize(toward) < 1e-6f)
		return count;
	for (n = 0; n < count; n++)
	{
		float along = dot(reflections[n].arrival, toward);

		if (reflections[n].arrival[acoustic_up_axis] < 0.0f && along > best)
		{
			best = along;
			floor = n;
		}
	}
	if (floor >= 0)
		reflections[floor] = reflections[--count];
	return count;
}

/* ---------- early reflections (S4) */

/* the share of the amplitude each material sends back, low, mid and high
(1 - Steam Audio's absorption presets, as the transmission's table) */
static const float reflectance[ACOUSTIC_MATERIALS][ACOUSTIC_BANDS] = {
	{ 0.95f, 0.92f, 0.89f }, /* stone (concrete: absorption 0.05, 0.07, 0.08 of the energy) */
	{ 0.97f, 0.95f, 0.94f }, /* thick metal */
	{ 0.97f, 0.96f, 0.95f }, /* thin metal */
	{ 0.97f, 0.98f, 0.98f }, /* glass */
	{ 0.95f, 0.96f, 0.97f }, /* wood */
};

/* (inhouse, round 7 step 6) Steam Audio's own absorption presets, the share
of the energy a bounce takes, low, mid and high (concrete; metal for both
metals; glass; wood), as Steam Audio ships them: the table above
was taken from them as amplitudes and is more reflective than they are, the
metals' lows most (3% taken, not 20%), which left the metal levels' rooms
ringing nine seconds in the lows. Inhouse a reflection's amplitude is the
square root of what is kept, a room's energy what is kept */
static const float preset_absorption[ACOUSTIC_MATERIALS][ACOUSTIC_BANDS] = {
	{ 0.05f, 0.07f, 0.08f },
	{ 0.20f, 0.07f, 0.06f },
	{ 0.20f, 0.07f, 0.06f },
	{ 0.06f, 0.03f, 0.02f },
	{ 0.11f, 0.07f, 0.06f },
};

/* the share of a material's amplitude, and of its energy, a bounce keeps
(presets: Steam Audio's presets, whatever the mode) */
/* (an opening: none comes back from it in "inhouse", stone's elsewhere) */
static int material_open(int material)
{
	return material == ACOUSTIC_OPEN && acoustic_inhouse;
}

static float material_amplitude(int material, int band)
{
	if (material == ACOUSTIC_OPEN)
	{
		if (acoustic_inhouse)
			return 0.0f;
		material = ACOUSTIC_STONE;
	}
	return acoustic_inhouse ? sqrtf(1.0f - preset_absorption[material][band]) : reflectance[material][band];
}

static float material_energy(int material, int band, int presets)
{
	if (material == ACOUSTIC_OPEN)
	{
		if (acoustic_inhouse)
			return 0.0f;
		material = ACOUSTIC_STONE;
	}
	return presets || acoustic_inhouse ? 1.0f - preset_absorption[material][band] : reflectance[material][band];
}

#define REFLECTION_PROBES ACOUSTIC_WALL_PROBES

float acoustic_speed_of_sound = 343.0f;
float acoustic_reflection_range = 30.0f;
float acoustic_echo_range = 0.0f;
int acoustic_up_axis = 2;

/* the planes of the walls round the listener, from probes evenly over the
sphere (a Fibonacci spiral) to acoustic_reflection_range, one per plane */
static int reflection_planes(const struct acoustic_scene *scene, const float listener[3], struct acoustic_wall *planes)
{
	const float range = acoustic_reflection_range;
	int count = 0, n, m;

	for (n = 0; n < REFLECTION_PROBES; n++)
	{
		float z = 1.0f - (2.0f * n + 1.0f) / REFLECTION_PROBES, r = sqrtf(fmaxf(0.0f, 1.0f - z * z));
		float angle = 2.39996323f * n, to[3], fraction, normal[3], point[3];
		int material, same = 0;

		to[0] = listener[0] + range * r * cosf(angle);
		to[1] = listener[1] + range * r * sinf(angle);
		to[2] = listener[2] + range * z;
		if (!acoustic_nearest_surface(scene, listener, to, &fraction, normal, point, &material) ||
			material_open(material))
			continue;
		for (m = 0; m < count && !same; m++)
		{
			same = dot(planes[m].normal, normal) > 0.999f &&
				fabsf(dot(planes[m].normal, point) - planes[m].offset) < 0.05f;
		}
		if (same)
			continue;
		memcpy(planes[count].normal, normal, sizeof(planes[count].normal));
		planes[count].offset = dot(normal, point);
		planes[count].triangle = -1;
		planes[count].material = material;
		count++;
	}
	return count;
}

void acoustic_listener_walls(const struct acoustic_scene *scene, const float listener[3], struct acoustic_walls *walls)
{
	memcpy(walls->listener, listener, sizeof(walls->listener));
	walls->count = reflection_planes(scene, listener, walls->walls);
	walls->far_count = 0;
	/* inhouse: the distant walls, from rings of probes at 0, 10 and 20
	degrees up (each 10 degrees deep, the ground's own far hits below them
	left out), each probe its ring's share of the band's solid angle */
	if (acoustic_inhouse && acoustic_echo_range > acoustic_reflection_range)
	{
		int ring, k;

		for (ring = 0; ring < ACOUSTIC_FAR_RINGS; ring++)
		{
			float up = 0.17453293f * ring, low = up - 0.08726646f, high = up + 0.08726646f;
			float solid = 6.28318531f * (sinf(high) - sinf(low)) / ACOUSTIC_FAR_AZIMUTHS;

			for (k = 0; k < ACOUSTIC_FAR_AZIMUTHS; k++)
			{
				/* (each ring turned half a step from the last) */
				float angle = 6.28318531f * (k + 0.5f * ring) / ACOUSTIC_FAR_AZIMUTHS, to[3], fraction;
				float normal[3], point[3];
				struct acoustic_far_wall *wall;
				int material;
				int vertical = acoustic_up_axis == 1 ? 1 : 2, across = vertical == 1 ? 2 : 1;

				to[0] = listener[0] + acoustic_echo_range * cosf(up) * cosf(angle);
				to[across] = listener[across] + acoustic_echo_range * cosf(up) * sinf(angle);
				to[vertical] = listener[vertical] + acoustic_echo_range * sinf(up);
				if (!acoustic_nearest_surface(scene, listener, to, &fraction, normal, point, &material) ||
					fraction * acoustic_echo_range <= acoustic_reflection_range || material_open(material))
					continue;
				wall = &walls->far[walls->far_count++];
				memcpy(wall->point, point, sizeof(wall->point));
				memcpy(wall->normal, normal, sizeof(wall->normal));
				wall->material = material;
				wall->solid_angle = solid;
			}
		}
	}
}

int acoustic_second_order_on = 1;

/* inhouse (survey #19): a reflection off a chain of the listener's walls
(the source's first), the image method's: each image the last mirrored in
the next wall; traced back from the listener, each wall's point on the wall
itself and seen from the one before, the source seeing the first. Its
count: 0 not heard */
static int reflection_chain(const struct acoustic_scene *scene, const struct acoustic_walls *walls, const int *chain,
	int length, const float source[3], float direct, struct acoustic_reflection *found)
{
	const float *listener = walls->listener;
	float images[ACOUSTIC_IMAGE_ORDER + 1][3], from[3], way;
	int k, axis, band, materials[ACOUSTIC_IMAGE_ORDER];

	memcpy(images[0], source, sizeof(images[0]));
	for (k = 0; k < length; k++)
	{
		const struct acoustic_wall *plane = &walls->walls[chain[k]];
		float side = dot(plane->normal, images[k]) - plane->offset;

		if (side <= 0.01f)
			return 0;
		for (axis = 0; axis < 3; axis++)
			images[k + 1][axis] = images[k][axis] - 2.0f * side * plane->normal[axis];
	}
	way = distance_between(listener, images[length]);
	memcpy(from, listener, sizeof(from));
	for (k = length - 1; k >= 0; k--)
	{
		const struct acoustic_wall *plane = &walls->walls[chain[k]];
		float side_from = dot(plane->normal, from) - plane->offset;
		float side_image = dot(plane->normal, images[k + 1]) - plane->offset, t, fraction, point[3];
		float hit_normal[3];
		int hit_material;

		if (side_from <= 0.01f || side_image >= -0.01f)
			return 0;
		t = side_from / (side_from - side_image);
		for (axis = 0; axis < 3; axis++)
			point[axis] = from[axis] + (images[k + 1][axis] - from[axis]) * t;
		if (!acoustic_nearest_surface(scene, from, images[k + 1], &fraction, hit_normal, NULL, &hit_material) ||
			material_open(hit_material) ||
			fabsf(dot(hit_normal, plane->normal) - 1.0f) > 0.001f || fabsf(fraction - t) > 0.01f)
		{
			return 0;
		}
		materials[k] = hit_material;
		if (k == length - 1)
		{
			subtract(point, listener, found->arrival);
			normalize(found->arrival);
		}
		for (axis = 0; axis < 3; axis++)
			from[axis] = point[axis] + plane->normal[axis] * 0.01f;
	}
	if (acoustic_segment(scene, source, from, 1, NULL))
		return 0;
	found->delay = (way - direct) / acoustic_speed_of_sound;
	for (band = 0; band < ACOUSTIC_BANDS; band++)
	{
		found->gain[band] = direct / way;
		for (k = 0; k < length; k++)
			found->gain[band] *= material_amplitude(materials[k], band);
	}
	return 1;
}

/* inhouse (survey #19): the second order's strongest by the image's way
and the walls' mid band (ACOUSTIC_SECOND_TRIED of them traced), and
between two parallel walls facing (flutter: closer than
ACOUSTIC_FLUTTER_SPACING) the third, each in a weaker one's place */
static void second_order_reflections(const struct acoustic_scene *scene, const struct acoustic_walls *walls,
	const float source[3], float direct, struct acoustic_reflection *reflections, int *count, int maximum)
{
	int chains[ACOUSTIC_SECOND_TRIED][ACOUSTIC_IMAGE_ORDER], lengths[ACOUSTIC_SECOND_TRIED], tried = 0, a, b, k;
	int either[ACOUSTIC_SECOND_TRIED];
	float guesses[ACOUSTIC_SECOND_TRIED], ends[ACOUSTIC_SECOND_TRIED][3], weakest = 0.0f;

	if (*count >= maximum)
	{
		weakest = reflections[0].gain[1];
		for (k = 1; k < *count; k++)
			weakest = fminf(weakest, reflections[k].gain[1]);
	}
	for (a = 0; a < walls->count; a++)
	{
		const struct acoustic_wall *first = &walls->walls[a];
		float side_a = dot(first->normal, source) - first->offset, image_a[3];
		float keep_a = material_amplitude(first->material, 1);
		int axis;

		if (side_a <= 0.01f || keep_a <= 0.0f)
			continue;
		for (axis = 0; axis < 3; axis++)
			image_a[axis] = source[axis] - 2.0f * side_a * first->normal[axis];
		for (b = 0; b < walls->count; b++)
		{
			const struct acoustic_wall *second = &walls->walls[b];
			float side_b = dot(second->normal, image_a) - second->offset, image_b[3], guess;
			float keep_b = material_amplitude(second->material, 1);
			int length = 2, slot;

			if (b == a || side_b <= 0.01f || keep_b <= 0.0f ||
				dot(second->normal, walls->listener) - second->offset <= 0.01f)
				continue;
			for (axis = 0; axis < 3; axis++)
				image_b[axis] = image_a[axis] - 2.0f * side_b * second->normal[axis];
			guess = direct / fmaxf(distance_between(walls->listener, image_b), direct) * keep_a * keep_b;
			/* (flutter: facing walls close together, the listener between;
			the way back to the first wall once more) */
			if (dot(first->normal, second->normal) < -0.999f &&
				fabsf(first->offset + second->offset) < ACOUSTIC_FLUTTER_SPACING &&
				dot(first->normal, walls->listener) - first->offset > 0.01f)
				length = 3;
			if (guess <= weakest)
				continue;
			for (k = 0; k < (length == 3 ? 2 : 1); k++)
			{
				float this_guess = k ? guess * keep_a * direct / (direct + 2.0f * fabsf(first->offset + second->offset)) :
					guess, end[3], side_c = dot(first->normal, image_b) - first->offset;
				int same = -1;

				if (this_guess <= weakest)
					break;
				for (axis = 0; axis < 3; axis++)
					end[axis] = k ? image_b[axis] - 2.0f * side_c * first->normal[axis] : image_b[axis];
				/* (two walls at a right angle give one image in either order:
				traced once, the other order tried if the first fails) */
				for (slot = 0; slot < tried; slot++)
					if (fabsf(ends[slot][0] - end[0]) + fabsf(ends[slot][1] - end[1]) + fabsf(ends[slot][2] - end[2]) < 1e-3f)
						same = slot;
				if (same >= 0)
				{
					either[same] = lengths[same] == 2;
					continue;
				}
				if (tried < ACOUSTIC_SECOND_TRIED)
					slot = tried++;
				else
				{
					slot = 0;
					for (axis = 1; axis < tried; axis++)
						if (guesses[axis] < guesses[slot])
							slot = axis;
					if (guesses[slot] >= this_guess)
						break;
				}
				guesses[slot] = this_guess;
				memcpy(ends[slot], end, sizeof(ends[slot]));
				either[slot] = 0;
				lengths[slot] = k ? 3 : 2;
				chains[slot][0] = a;
				chains[slot][1] = b;
				chains[slot][2] = a;
			}
		}
	}
	for (k = 0; k < tried; k++)
	{
		struct acoustic_reflection found;
		int swapped[2] = { chains[k][1], chains[k][0] };

		if (reflection_chain(scene, walls, chains[k], lengths[k], source, direct, &found) ||
			(either[k] && reflection_chain(scene, walls, swapped, 2, source, direct, &found)))
			acoustic_reflection_add(reflections, count, maximum, &found);
	}
}

int acoustic_early_reflections(const struct acoustic_scene *scene, const float source[3], const float listener[3],
	struct acoustic_reflection *reflections, int maximum)
{
	struct acoustic_walls walls;

	acoustic_listener_walls(scene, listener, &walls);
	return acoustic_early_reflections_from(scene, &walls, source, reflections, maximum);
}

int acoustic_early_reflections_from(const struct acoustic_scene *scene, const struct acoustic_walls *walls,
	const float source[3], struct acoustic_reflection *reflections, int maximum)
{
	const float *listener = walls->listener;
	float direct = fmaxf(distance_between(source, listener), 0.5f);
	int plane_count = walls->count, count = 0, n, band;

	for (n = 0; n < plane_count; n++)
	{
		const struct acoustic_wall *plane = &walls->walls[n];
		float side_source = dot(plane->normal, source) - plane->offset;
		float side_listener = dot(plane->normal, listener) - plane->offset;
		float image[3], point[3], along[3], hit_normal[3], fraction, length, t;
		struct acoustic_reflection found;
		int hit_material, slot;

		/* (both in front of the wall) */
		if (side_source <= 0.01f || side_listener <= 0.01f)
			continue;
		for (band = 0; band < 3; band++)
			image[band] = source[band] - 2.0f * side_source * plane->normal[band];
		/* (where the way from the listener to the image meets the wall: on
		the wall's own surface, not past its edge) */
		t = side_listener / (side_listener + side_source);
		for (band = 0; band < 3; band++)
			point[band] = listener[band] + (image[band] - listener[band]) * t;
		if (!acoustic_nearest_surface(scene, listener, image, &fraction, hit_normal, NULL, &hit_material) ||
			material_open(hit_material) ||
			fabsf(dot(hit_normal, plane->normal) - 1.0f) > 0.001f ||
			fabsf(fraction - t) > 0.01f)
		{
			continue;
		}
		/* (the source sees the point) */
		for (band = 0; band < 3; band++)
			along[band] = point[band] + plane->normal[band] * 0.01f;
		if (acoustic_segment(scene, source, along, 1, NULL))
			continue;
		length = distance_between(listener, image);
		subtract(point, listener, found.arrival);
		normalize(found.arrival);
		found.delay = (length - direct) / acoustic_speed_of_sound;
		for (band = 0; band < ACOUSTIC_BANDS; band++)
			found.gain[band] = direct / length * material_amplitude(hit_material, band);
		/* (the strongest kept) */
		if (count < maximum)
			slot = count++;
		else
		{
			slot = 0;
			for (band = 1; band < count; band++)
			{
				if (reflections[band].gain[1] < reflections[slot].gain[1])
					slot = band;
			}
			if (reflections[slot].gain[1] >= found.gain[1])
				continue;
		}
		reflections[slot] = found;
	}
	/* inhouse (survey #19; the game's leave-out letter C): the second
	order's strongest, and between close parallel walls the third */
	if (acoustic_inhouse && acoustic_second_order_on && maximum > 0)
		second_order_reflections(scene, walls, source, direct, reflections, &count, maximum);
	/* inhouse: distant walls' echoes (a cliff past the near range). Each
	far probe's patch scatters as a Lambertian surface: its energy of the
	direct sound's is R^2 solid angle cos(the source's slant) direct^2 /
	(pi the source's distance^2), the listener's own slant cancelling the
	patch's, and the
	air's over the longer way. They are gathered round the two strongest by
	delay (within 50 ms), each heard as one echo that takes a slot from the
	weakest near reflection */
	if (acoustic_inhouse && walls->far_count > 0 && maximum >= 3)
	{
		float energy[ACOUSTIC_FAR_PROBES][ACOUSTIC_BANDS], delay[ACOUSTIC_FAR_PROBES];
		float air_direct[ACOUSTIC_BANDS], air_far[ACOUSTIC_BANDS];
		int used[ACOUSTIC_FAR_PROBES], group, echo_slot = -1, axis;

		acoustic_air(direct, air_direct);
		for (n = 0; n < walls->far_count; n++)
		{
			const struct acoustic_far_wall *wall = &walls->far[n];
			float toward[3], along[3], to_source, to_listener, facing;

			used[n] = 1;
			subtract(source, wall->point, toward);
			to_source = sqrtf(dot(toward, toward));
			to_listener = distance_between(wall->point, listener);
			facing = to_source > 1e-4f ? dot(toward, wall->normal) / to_source : 0.0f;
			delay[n] = (to_source + to_listener - direct) / acoustic_speed_of_sound;
			if (facing <= 0.0f || delay[n] > ACOUSTIC_ECHO_SECONDS)
				continue;
			for (axis = 0; axis < 3; axis++)
				along[axis] = wall->point[axis] + wall->normal[axis] * 0.01f;
			if (acoustic_segment(scene, source, along, 1, NULL))
				continue;
			acoustic_air(to_source + to_listener, air_far);
			for (band = 0; band < ACOUSTIC_BANDS; band++)
			{
				float r = material_amplitude(wall->material, band), a = air_far[band] / air_direct[band];

				energy[n][band] = r * r * walls->far[n].solid_angle * facing * direct * direct /
					(3.14159265f * to_source * to_source) * a * a;
			}
			used[n] = 0;
		}
		for (group = 0; group < 2; group++)
		{
			struct acoustic_reflection echo;
			float total[ACOUSTIC_BANDS] = { 0.0f, 0.0f, 0.0f }, when = 0.0f;
			int strongest = -1, slot;

			for (n = 0; n < walls->far_count; n++)
			{
				if (!used[n] && (strongest < 0 || energy[n][1] > energy[strongest][1]))
					strongest = n;
			}
			if (strongest < 0)
				break;
			memset(&echo, 0, sizeof(echo));
			for (n = 0; n < walls->far_count; n++)
			{
				float toward[3];

				if (used[n] || fabsf(delay[n] - delay[strongest]) > 0.05f)
					continue;
				used[n] = 1;
				for (band = 0; band < ACOUSTIC_BANDS; band++)
					total[band] += energy[n][band];
				when += energy[n][1] * delay[n];
				subtract(walls->far[n].point, listener, toward);
				normalize(toward);
				for (axis = 0; axis < 3; axis++)
					echo.arrival[axis] += energy[n][1] * toward[axis];
			}
			/* (quieter than -60 dB of the direct sound: none) */
			if (total[1] < 1e-6f)
				break;
			echo.delay = when / total[1];
			normalize(echo.arrival);
			for (band = 0; band < ACOUSTIC_BANDS; band++)
				echo.gain[band] = sqrtf(total[band]);
			if (count < maximum)
				slot = count++;
			else
			{
				slot = -1;
				for (n = 0; n < count; n++)
				{
					if (n != echo_slot && (slot < 0 || reflections[n].gain[1] < reflections[slot].gain[1]))
						slot = n;
				}
			}
			reflections[slot] = echo;
			echo_slot = slot;
		}
	}
	return count;
}

/* ---------- the room's decay (S5) */

/* the air's absorption of the energy a metre, by band (ISO 9613-1 at 20 C,
50% humidity, near 500 Hz, 2 kHz and 8 kHz) */
static const float air_absorption[ACOUSTIC_BANDS] = { 0.0006f, 0.0022f, 0.0175f };

/* a deterministic random number in [0, 1) */
static float room_random(unsigned long *state)
{
	*state = *state * 1664525ul + 1013904223ul;
	return (float)((*state >> 8) & 0xFFFFFF) / 16777216.0f;
}

void acoustic_room_estimate(const struct acoustic_scene *scene, const float point[3], int rays, int bounces,
	struct acoustic_room *room)
{
	double travelled = 0.0, absorbed[ACOUSTIC_BANDS] = { 0.0, 0.0, 0.0 }, volume = 0.0;
	double way[3] = { 0.0, 0.0, 0.0 }, way_energy = 0.0;
	long hits = 0, escapes = 0;
	unsigned long state = 12345;
	float far = acoustic_reflection_range * 4.0f, metres = 343.0f / acoustic_speed_of_sound;
	int ray, bounce, band;

	memset(room, 0, sizeof(*room));
	for (ray = 0; ray < rays; ray++)
	{
		/* (starting evenly over the sphere, then bouncing diffusely: the
		mean of the lengths between bounces is the room's mean free path,
		4 V / S, whatever its shape) */
		float z = 1.0f - 2.0f * (ray + 0.5f) / rays, r = sqrtf(fmaxf(0.0f, 1.0f - z * z));
		float angle = 2.39996323f * ray, from[3], direction[3], kept = 1.0f;

		memcpy(from, point, sizeof(from));
		direction[0] = r * cosf(angle);
		direction[1] = r * sinf(angle);
		direction[2] = z;
		for (bounce = 0; bounce < bounces; bounce++)
		{
			const struct acoustic_triangle *wall;
			float to[3], fraction, tangent[3], other[3], u, phi, s, c, h;
			int hit, k;

			for (k = 0; k < 3; k++)
				to[k] = from[k] + direction[k] * far;
			hit = acoustic_nearest(scene, from, to, &fraction);
			/* (the sky's, or an invisible wall's: an escape, its energy gone) */
			if (hit >= 0 && material_open(scene->triangles[hit].material))
				hit = -1;
			if (bounce == 0)
			{
				double leg = (hit < 0 ? 1.0 : fraction) * far * metres;

				volume += 4.18879020 * leg * leg * leg;
			}
			if (hit < 0)
			{
				/* (survey #8: the way it left, by the energy it kept) */
				for (k = 0; k < 3; k++)
					way[k] += kept * direction[k];
				way_energy += kept;
				escapes++;
				break;
			}
			wall = &scene->triangles[hit];
			hits++;
			travelled += fraction * far;
			for (band = 0; band < ACOUSTIC_BANDS; band++)
				absorbed[band] += 1.0f - material_energy(wall->material, band, 0);
			kept *= material_energy(wall->material, 1, 0);
			for (k = 0; k < 3; k++)
				from[k] = from[k] + direction[k] * far * fraction + wall->normal[k] * far * 2.0f * SEGMENT_EPSILON;
			/* (a Lambertian bounce off the wall's front) */
			if (fabsf(wall->normal[0]) < 0.9f)
			{
				float x[3] = { 1.0f, 0.0f, 0.0f };

				cross(wall->normal, x, tangent);
			}
			else
			{
				float y[3] = { 0.0f, 1.0f, 0.0f };

				cross(wall->normal, y, tangent);
			}
			normalize(tangent);
			cross(wall->normal, tangent, other);
			u = room_random(&state);
			phi = 6.28318531f * room_random(&state);
			s = sqrtf(u);
			h = sqrtf(1.0f - u);
			c = cosf(phi);
			for (k = 0; k < 3; k++)
				direction[k] = tangent[k] * s * c + other[k] * s * sinf(phi) + wall->normal[k] * h;
		}
	}
	room->rays = rays;
	room->open = hits + escapes ? (float)escapes / (hits + escapes) : 1.0f;
	room->mean_free_path = hits ? (float)(travelled / hits) * metres : 0.0f;
	for (band = 0; band < 3 && way_energy > 0.0; band++)
		room->opening[band] = (float)(way[band] / way_energy);
	for (band = 0; band < ACOUSTIC_BANDS; band++)
	{
		/* (Eyring: T = 0.161 V / (-S ln(1 - a) + 4 m V), V / S the mean free
		path over 4; an escape is a bounce that takes it all) */
		double alpha = hits + escapes ? (absorbed[band] + escapes) / (hits + escapes) : 1.0;
		double loss = -log(fmax(1.0 - alpha, 1e-6)) + air_absorption[band] * room->mean_free_path;

		room->absorption[band] = (float)alpha;
		room->decay[band] = hits ? (float)(0.161 * room->mean_free_path / 4.0 / loss) : 0.0f;
		if (band == 1)
		{
			room->volume = rays ? (float)(volume / rays) : 0.0f;
			room->absorption_area = hits && room->mean_free_path > 0.0f ?
				(float)(4.0 * room->volume * loss / room->mean_free_path) : 0.0f;
		}
	}
}

/* inhouse (survey #3): a cluster's room baked from several points in it:
a grid of three by three over its box, each dropped onto the floor below it
(an upward-facing wall) and raised to the ear's height, the box's centre if
none is had; each point's estimate (acoustic_room_estimate) pooled, the
rays' shares and paths averaged and the decay worked out from them once.
Returns the points used (0: none, the room left empty) */
int acoustic_room_bake(const struct acoustic_scene *scene, int cluster, int rays, int bounces,
	struct acoustic_room *room)
{
	const struct acoustic_cluster *box;
	float points[ACOUSTIC_BAKE_POINTS][3], ear = 1.8f * acoustic_speed_of_sound / 343.0f;
	int count = 0, k, axis, up = acoustic_up_axis, across = 0, along = up == 2 ? 1 : 2;

	memset(room, 0, sizeof(*room));
	if (!scene || cluster < 0 || cluster >= scene->cluster_count)
		return 0;
	box = &scene->clusters[cluster];
	for (k = 0; k <= 9 && count < ACOUSTIC_BAKE_POINTS; k++)
	{
		float *point = points[count], below[3], fraction;
		int wall;

		if (k == 9)
		{
			/* (the centre, if no floor was found) */
			if (count)
				break;
			for (axis = 0; axis < 3; axis++)
				point[axis] = 0.5f * (box->minimum[axis] + box->maximum[axis]);
		}
		else
		{
			static const float grid[3] = { 0.2f, 0.5f, 0.8f };

			point[across] = box->minimum[across] + grid[k % 3] * (box->maximum[across] - box->minimum[across]);
			point[along] = box->minimum[along] + grid[k / 3] * (box->maximum[along] - box->minimum[along]);
			point[up] = box->minimum[up] + 0.75f * (box->maximum[up] - box->minimum[up]);
			memcpy(below, point, sizeof(below));
			below[up] = box->minimum[up] - ear;
			wall = acoustic_nearest(scene, point, below, &fraction);
			if (wall < 0 || scene->triangles[wall].normal[up] < 0.5f)
				continue;
			point[up] += (below[up] - point[up]) * fraction;
			/* (the ear's height, or halfway to the box's top in a low room) */
			point[up] += fminf(ear, 0.5f * (box->maximum[up] - point[up]));
		}
		if (acoustic_cluster_of(scene, point) == cluster)
			count++;
	}
	return acoustic_room_bake_at(scene, (const float (*)[3])points, count, rays, bounces, room);
}

int acoustic_room_bake_at(const struct acoustic_scene *scene, const float (*points)[3], int count, int rays,
	int bounces, struct acoustic_room *room)
{
	double alpha[ACOUSTIC_BANDS] = { 0.0, 0.0, 0.0 }, path = 0.0, volume = 0.0, open = 0.0;
	double way[3] = { 0.0, 0.0, 0.0 };
	int used = 0, k, band;

	memset(room, 0, sizeof(*room));
	for (k = 0; scene && k < count; k++)
	{
		struct acoustic_room one;

		acoustic_room_estimate(scene, points[k], rays, bounces, &one);
		/* (a point in a solid: no room) */
		if (one.decay[1] <= 0.0f || one.mean_free_path < 0.3f)
			continue;
		for (band = 0; band < ACOUSTIC_BANDS; band++)
			alpha[band] += one.absorption[band];
		path += one.mean_free_path;
		volume += one.volume;
		open += one.open;
		/* (survey #8: each point's opening by how open it is) */
		for (band = 0; band < 3; band++)
			way[band] += one.open * one.opening[band];
		used++;
	}
	if (!used)
		return 0;
	room->rays = rays * used;
	room->open = (float)(open / used);
	for (band = 0; band < 3 && open > 0.0; band++)
		room->opening[band] = (float)(way[band] / open);
	room->mean_free_path = (float)(path / used);
	room->volume = (float)(volume / used);
	for (band = 0; band < ACOUSTIC_BANDS; band++)
	{
		double a = alpha[band] / used, loss = -log(fmax(1.0 - a, 1e-6)) + air_absorption[band] * room->mean_free_path;

		room->absorption[band] = (float)a;
		room->decay[band] = (float)(0.161 * room->mean_free_path / 4.0 / loss);
		if (band == 1)
			room->absorption_area = (float)(4.0 * room->volume * loss / room->mean_free_path);
	}
	return used;
}

/* inhouse (survey #3): a key for a scene's bake: its walls, clusters and
the air (FNV-1a, 64 bits), the bake's version in it */
unsigned long long acoustic_bake_key(const struct acoustic_scene *scene)
{
	unsigned long long key = 1469598103934665603ULL;
	const unsigned char *bytes;
	size_t n, size;
	int part;

	for (part = 0; part < 4; part++)
	{
		static const int version = ACOUSTIC_BAKE_VERSION;

		bytes = part == 0 ? (const unsigned char *)scene->triangles : part == 1 ? (const unsigned char *)scene->clusters :
			part == 2 ? (const unsigned char *)air_absorption : (const unsigned char *)&version;
		size = part == 0 ? (size_t)scene->triangle_count * sizeof(*scene->triangles) :
			part == 1 ? (size_t)scene->cluster_count * sizeof(*scene->clusters) :
			part == 2 ? sizeof(air_absorption) : sizeof(version);
		for (n = 0; bytes && n < size; n++)
			key = (key ^ bytes[n]) * 1099511628211ULL;
	}
	return key;
}

/* inhouse (survey #20): a probe's cube's key (21 bits an axis) */
static long long probe_cell(const float point[3], float spacing)
{
	long long key = 0;
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		long long i = (long long)floorf(point[axis] / spacing) + (1LL << 20);

		key = (key << 21) | (i & ((1LL << 21) - 1));
	}
	return key;
}

/* inhouse (survey #20): each place a probe goes, floor by floor: each's
FALSE stops; the cubes taken kept in a table grown as they come (the
level's size not known first); returns the places visited, -1 out of
memory */
static int probes_visit(const struct acoustic_scene *scene, float spacing,
	int (*each)(void *context, const float point[3], long long cell), void *context)
{
	float unit = spacing * acoustic_speed_of_sound / 343.0f, ear = 1.8f * acoustic_speed_of_sound / 343.0f;
	int up = acoustic_up_axis, size = 4096, used = 0, visited = 0, n, i, j, axis;
	long long *taken;

	if (!scene)
		return 0;
	taken = malloc((size_t)size * sizeof(*taken));
	if (!taken)
		return -1;
	for (n = 0; n < size; n++)
		taken[n] = -1;
	for (n = 0; n < scene->triangle_count; n++)
	{
		const struct acoustic_triangle *floor = &scene->triangles[n];
		float edge1[3], edge2[3], edge3[3], longest;
		int steps;

		if (floor->normal[up] <= 0.7f || material_open(floor->material))
			continue;
		subtract(floor->b, floor->a, edge1);
		subtract(floor->c, floor->a, edge2);
		subtract(floor->c, floor->b, edge3);
		longest = fmaxf(sqrtf(dot(edge1, edge1)), fmaxf(sqrtf(dot(edge2, edge2)), sqrtf(dot(edge3, edge3))));
		steps = (int)ceilf(longest / unit);
		steps = steps < 1 ? 1 : steps > 512 ? 512 : steps;
		for (i = 0; i < steps; i++)
			for (j = 0; i + j < steps; j++)
			{
				float u = (i + 1.0f / 3.0f) / steps, v = (j + 1.0f / 3.0f) / steps, ground[3], point[3];
				long long cell;
				unsigned long long slot;

				for (axis = 0; axis < 3; axis++)
				{
					ground[axis] = floor->a[axis] + u * edge1[axis] + v * edge2[axis];
					point[axis] = ground[axis];
				}
				ground[up] += 0.02f * ear;
				point[up] += ear;
				cell = probe_cell(point, unit);
				slot = ((unsigned long long)cell * 11400714819323198485ULL) >> 20;
				for (slot &= (unsigned long long)(size - 1); taken[slot] >= 0 && taken[slot] != cell;
					slot = (slot + 1) & (unsigned long long)(size - 1))
				{
				}
				if (taken[slot] == cell)
					continue;
				/* (room for a head above the floor) */
				if (acoustic_segment(scene, ground, point, 1, NULL))
					continue;
				taken[slot] = cell;
				visited++;
				if (++used * 2 >= size)
				{
					long long *grown = malloc((size_t)size * 2 * sizeof(*grown));
					int k;

					if (!grown)
					{
						free(taken);
						return -1;
					}
					for (k = 0; k < size * 2; k++)
						grown[k] = -1;
					for (k = 0; k < size; k++)
						if (taken[k] >= 0)
						{
							unsigned long long at = ((unsigned long long)taken[k] * 11400714819323198485ULL) >> 20;

							for (at &= (unsigned long long)(size * 2 - 1); grown[at] >= 0;
								at = (at + 1) & (unsigned long long)(size * 2 - 1))
							{
							}
							grown[at] = taken[k];
						}
					free(taken);
					taken = grown;
					size *= 2;
				}
				if (!each(context, point, cell))
				{
					free(taken);
					return visited;
				}
			}
	}
	free(taken);
	return visited;
}

struct probes_placing
{
	struct acoustic_probe *probes;
	int most, count;
};

static int probe_place(void *context, const float point[3], long long cell)
{
	struct probes_placing *placing = context;
	struct acoustic_probe *probe = &placing->probes[placing->count++];

	memset(probe, 0, sizeof(*probe));
	memcpy(probe->point, point, sizeof(probe->point));
	probe->cell = cell;
	return placing->count < placing->most;
}

int acoustic_probes_place(const struct acoustic_scene *scene, float spacing, int most, struct acoustic_probe *probes)
{
	struct probes_placing placing = { probes, most, 0 };

	if (most <= 0 || !probes)
		return 0;
	probes_visit(scene, spacing, probe_place, &placing);
	return placing.count;
}

static int probe_order(const void *a, const void *b);

struct probes_gathering
{
	const struct acoustic_scene *scene;
	struct acoustic_probe_spot *spots;
	int count, capacity, places, failed;
	struct acoustic_probes_kept *open; /* (the bare ones' markers, if wanted) */
};

static int probe_gather(void *context, const float point[3], long long cell)
{
	struct probes_gathering *gathering = context;

	/* (a bare plane's left out here: on a big level most of them) */
	if (acoustic_probe_spot_bare(gathering->scene, point))
	{
		gathering->places++;
		if (gathering->open && !acoustic_probes_kept_open(gathering->open, point))
		{
			gathering->failed = 1;
			return 0;
		}
		return 1;
	}
	if (gathering->count >= gathering->capacity)
	{
		int capacity = gathering->capacity ? gathering->capacity * 2 : 1024;
		struct acoustic_probe_spot *grown = realloc(gathering->spots, (size_t)capacity * sizeof(*grown));

		if (!grown)
		{
			gathering->failed = 1;
			return 0;
		}
		gathering->spots = grown;
		gathering->capacity = capacity;
	}
	memcpy(gathering->spots[gathering->count].point, point, sizeof(gathering->spots[0].point));
	gathering->spots[gathering->count].index = gathering->places++;
	gathering->spots[gathering->count++].cell = cell;
	return 1;
}

/* inhouse: the reachable-floor filter's seeds (world units: the ground
where a player, a vehicle or an AI starts or stands), copied; none: every
place kept */
static float *probe_seeds;
static int probe_seed_count;
struct acoustic_probes_reach acoustic_probes_reach_last;

int acoustic_probes_seeds(const float *points, int count)
{
	float *copy = NULL;

	if (count > 0)
	{
		copy = malloc((size_t)count * 3 * sizeof(*copy));
		if (!copy)
			return 0;
		memcpy(copy, points, (size_t)count * 3 * sizeof(*copy));
	}
	free(probe_seeds);
	probe_seeds = copy;
	probe_seed_count = count > 0 ? count : 0;
	return 1;
}

/* every place, listed (the filter floods them before any is gathered) */
struct probes_listing
{
	float (*points)[3];
	long long *cells;
	int count, capacity, failed;
};

static int probe_list(void *context, const float point[3], long long cell)
{
	struct probes_listing *listing = context;

	if (listing->count >= listing->capacity)
	{
		int capacity = listing->capacity ? listing->capacity * 2 : 65536;
		float (*points)[3] = realloc(listing->points, (size_t)capacity * sizeof(*points));
		long long *cells;

		if (!points)
		{
			listing->failed = 1;
			return 0;
		}
		listing->points = points;
		cells = realloc(listing->cells, (size_t)capacity * sizeof(*cells));
		if (!cells)
		{
			listing->failed = 1;
			return 0;
		}
		listing->cells = cells;
		listing->capacity = capacity;
	}
	memcpy(listing->points[listing->count], point, sizeof(listing->points[0]));
	listing->cells[listing->count++] = cell;
	return 1;
}

/* a cube's key from its three cube numbers, and back (probe_cell's) */
static long long probe_cell_of(long long x, long long y, long long z)
{
	const long long mask = (1LL << 21) - 1;

	return ((x & mask) << 42) | ((y & mask) << 21) | (z & mask);
}

static void probe_cell_parts(long long cell, long long part[3])
{
	const long long mask = (1LL << 21) - 1;

	part[0] = (cell >> 42) & mask;
	part[1] = (cell >> 21) & mask;
	part[2] = cell & mask;
}

/* an open-addressed table of keys (cubes) to the places' numbers */
struct probe_table
{
	long long *keys;
	int *values;
	unsigned long long mask;
};

static int probe_table_make(struct probe_table *table, int count)
{
	unsigned long long size = 1024, n;

	while (size < (unsigned long long)count * 2)
		size *= 2;
	table->keys = malloc(size * sizeof(*table->keys));
	table->values = malloc(size * sizeof(*table->values));
	table->mask = size - 1;
	if (!table->keys || !table->values)
	{
		free(table->keys);
		free(table->values);
		return 0;
	}
	for (n = 0; n < size; n++)
		table->keys[n] = -1;
	return 1;
}

static unsigned long long probe_table_slot(const struct probe_table *table, long long key)
{
	unsigned long long slot = (((unsigned long long)key * 11400714819323198485ULL) >> 20) & table->mask;

	while (table->keys[slot] >= 0 && table->keys[slot] != key)
		slot = (slot + 1) & table->mask;
	return slot;
}

/* the value at key, or -1; put: the value set if the key is new (returns
1 then, 0 if it was there) */
static int probe_table_find(const struct probe_table *table, long long key)
{
	unsigned long long slot = probe_table_slot(table, key);

	return table->keys[slot] == key ? table->values[slot] : -1;
}

static int probe_table_put(struct probe_table *table, long long key, int value)
{
	unsigned long long slot = probe_table_slot(table, key);

	if (table->keys[slot] == key)
		return 0;
	table->keys[slot] = key;
	table->values[slot] = value;
	return 1;
}

/* the places reached (1) from the seeds: each seed's nearest place within
two cubes of the ear above it, then every place in the 26 cubes round one
reached (a step up or down of one cube) and those a fall of up to
ACOUSTIC_PROBE_REACH_DROP cubes lands on; returns FALSE out of memory */
static int probes_flood(const struct probes_listing *listing, float unit, unsigned char *reached,
	struct acoustic_probes_reach *stats)
{
	struct probe_table table;
	int *queue, head = 0, tail = 0, n, a, b, c;
	float ear = 1.8f * acoustic_speed_of_sound / 343.0f;
	int up = acoustic_up_axis == 1 ? 1 : 2;

	if (!probe_table_make(&table, listing->count))
		return 0;
	queue = malloc((size_t)(listing->count > 0 ? listing->count : 1) * sizeof(*queue));
	if (!queue)
	{
		free(table.keys);
		free(table.values);
		return 0;
	}
	for (n = 0; n < listing->count; n++)
		probe_table_put(&table, listing->cells[n], n);
	for (n = 0; n < probe_seed_count; n++)
	{
		float at[3];
		long long part[3];
		int best = -1;
		float best_distance = 0.0f;

		memcpy(at, &probe_seeds[n * 3], sizeof(at));
		at[up] += ear;
		probe_cell_parts(probe_cell(at, unit), part);
		for (a = -2; a <= 2; a++)
			for (b = -2; b <= 2; b++)
				for (c = -2; c <= 2; c++)
				{
					int k = probe_table_find(&table, probe_cell_of(part[0] + a, part[1] + b, part[2] + c));
					float d;

					if (k < 0)
						continue;
					d = distance_between(at, listing->points[k]);
					if (best < 0 || d < best_distance)
					{
						best = k;
						best_distance = d;
					}
				}
		if (best < 0)
			continue;
		stats->seeded++;
		if (!reached[best])
		{
			reached[best] = 1;
			queue[tail++] = best;
		}
	}
	while (head < tail)
	{
		long long part[3];

		probe_cell_parts(listing->cells[queue[head++]], part);
		for (a = -1; a <= 1; a++)
			for (b = -1; b <= 1; b++)
				for (c = -1 - ACOUSTIC_PROBE_REACH_DROP; c <= 1; c++)
				{
					/* (a and b along the floor, c up: a fall may drift a cube) */
					int across = up == 1 ? 2 : 1;
					long long at[3] = { part[0] + a, part[1], part[2] };
					int k;

					at[across] += b;
					at[up] += c;
					k = probe_table_find(&table, probe_cell_of(at[0], at[1], at[2]));
					if (k >= 0 && !reached[k])
					{
						reached[k] = 1;
						queue[tail++] = k;
					}
				}
	}
	free(queue);
	free(table.keys);
	free(table.values);
	return 1;
}

int acoustic_probes_spots_open(const struct acoustic_scene *scene, float spacing, struct acoustic_probe_spot **spots,
	int *places, struct acoustic_probe_open **open, int *open_count)
{
	struct probes_gathering gathering;
	struct acoustic_probes_kept markers;

	memset(&gathering, 0, sizeof(gathering));
	memset(&markers, 0, sizeof(markers));
	gathering.scene = scene;
	gathering.open = open ? &markers : NULL;
	*spots = NULL;
	if (places)
		*places = 0;
	if (open)
		*open = NULL;
	if (open_count)
		*open_count = 0;
	memset(&acoustic_probes_reach_last, 0, sizeof(acoustic_probes_reach_last));
	if (probe_seed_count > 0)
	{
		/* (the reachable-floor filter: every place listed, those reached
		from the seeds gathered, and of the rest one a block of
		ACOUSTIC_PROBE_COARSE cubes a side, so no part of the level is left
		without a probe or a marker near it) */
		struct probes_listing listing;
		struct probe_table blocks;
		unsigned char *reached;
		float unit = spacing * acoustic_speed_of_sound / 343.0f;
		int n, fine = 1;

		memset(&listing, 0, sizeof(listing));
		if (probes_visit(scene, spacing, probe_list, &listing) < 0 || listing.failed ||
			(reached = calloc((size_t)(listing.count > 0 ? listing.count : 1), 1)) == NULL)
		{
			free(listing.points);
			free(listing.cells);
			free(markers.open);
			return -1;
		}
		acoustic_probes_reach_last.places = listing.count;
		acoustic_probes_reach_last.seeds = probe_seed_count;
		acoustic_probes_reach_last.bytes = (long long)listing.capacity * (sizeof(listing.points[0]) + sizeof(long long) + 1);
		fine = probes_flood(&listing, unit, reached, &acoustic_probes_reach_last) && probe_table_make(&blocks, listing.count / 8 + 1);
		for (n = 0; fine && n < listing.count && !gathering.failed; n++)
		{
			if (reached[n])
				acoustic_probes_reach_last.reached++;
			else
			{
				long long part[3];

				probe_cell_parts(listing.cells[n], part);
				if (!probe_table_put(&blocks, probe_cell_of(part[0] / ACOUSTIC_PROBE_COARSE, part[1] / ACOUSTIC_PROBE_COARSE,
					part[2] / ACOUSTIC_PROBE_COARSE), n))
					continue;
				acoustic_probes_reach_last.coarse++;
			}
			if (!probe_gather(&gathering, listing.points[n], listing.cells[n]))
				break;
		}
		if (fine)
		{
			free(blocks.keys);
			free(blocks.values);
		}
		free(reached);
		free(listing.points);
		free(listing.cells);
		if (!fine || gathering.failed)
		{
			free(gathering.spots);
			free(markers.open);
			return -1;
		}
	}
	else if (probes_visit(scene, spacing, probe_gather, &gathering) < 0 || gathering.failed)
	{
		free(gathering.spots);
		free(markers.open);
		return -1;
	}
	*spots = gathering.spots;
	if (places)
		*places = gathering.places;
	if (open)
		*open = markers.open;
	if (open_count)
		*open_count = markers.open_count;
	return gathering.count;
}

int acoustic_probes_spots(const struct acoustic_scene *scene, float spacing, struct acoustic_probe_spot **spots,
	int *places)
{
	return acoustic_probes_spots_open(scene, spacing, spots, places, NULL, NULL);
}

int acoustic_probes_kept_open(struct acoustic_probes_kept *kept, const float point[3])
{
	if (kept->open_count >= kept->open_capacity)
	{
		int capacity = kept->open_capacity ? kept->open_capacity * 2 : 4096;
		struct acoustic_probe_open *grown = realloc(kept->open, (size_t)capacity * sizeof(*grown));

		if (!grown)
			return 0;
		kept->open = grown;
		kept->open_capacity = capacity;
	}
	memcpy(kept->open[kept->open_count++].point, point, sizeof(kept->open[0].point));
	return 1;
}

/* inhouse (survey #20): TRUE when every wall that is not an opening
within two of the trace's legs of point lies in one plane below it, facing
it (a sea floor, a flat plain): a ray then meets that plane at most, goes
up off it and meets nothing more, so the trace finds no room, exactly as
the quick trace would, at the cost of a look round */
int acoustic_probe_spot_bare(const struct acoustic_scene *scene, const float point[3])
{
	float reach = acoustic_reflection_range * 4.0f * 2.0f + 1.0f, low[3], high[3], plane[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	int stack[64], depth = 0, have = 0, n, k;

	if (!scene->node_count)
		return 0;
	for (k = 0; k < 3; k++)
	{
		low[k] = point[k] - reach;
		high[k] = point[k] + reach;
	}
	stack[depth++] = 0;
	while (depth)
	{
		const struct acoustic_node *node = &scene->nodes[stack[--depth]];

		for (k = 0; k < 3; k++)
			if (node->minimum[k] > high[k] || node->maximum[k] < low[k])
				break;
		if (k < 3)
			continue;
		if (!node->count)
		{
			/* (a stack too deep: not shown bare) */
			if (depth + 2 > (int)(sizeof(stack) / sizeof(stack[0])))
				return 0;
			stack[depth++] = node->children[0];
			stack[depth++] = node->children[1];
			continue;
		}
		for (n = node->first; n < node->first + node->count; n++)
		{
			const struct acoustic_triangle *wall = &scene->triangles[scene->order[n]];
			const float *corner[3] = { wall->a, wall->b, wall->c };
			float scale;

			for (k = 0; k < 3; k++)
				if (fminf(wall->a[k], fminf(wall->b[k], wall->c[k])) > high[k] ||
					fmaxf(wall->a[k], fmaxf(wall->b[k], wall->c[k])) < low[k])
					break;
			if (k < 3 || material_open(wall->material))
				continue;
			if (!have)
			{
				/* (the first: the plane, facing up and below the point) */
				if (wall->normal[acoustic_up_axis] <= 0.7f)
					return 0;
				memcpy(plane, wall->normal, sizeof(wall->normal));
				plane[3] = dot(wall->normal, wall->a);
				if (dot(plane, point) - plane[3] <= 0.0f)
					return 0;
				have = 1;
				continue;
			}
			if (dot(wall->normal, plane) < 0.99999f)
				return 0;
			scale = 1e-5f * (1.0f + fabsf(plane[3]));
			for (k = 0; k < 3; k++)
				if (fabsf(dot(plane, corner[k]) - plane[3]) > scale)
					return 0;
		}
	}
	return 1;
}

int acoustic_probe_trace_spot(const struct acoustic_scene *scene, const struct acoustic_probe_spot *spot,
	struct acoustic_probe *probe)
{
	int index = spot->index;

	memset(probe, 0, sizeof(*probe));
	memcpy(probe->point, spot->point, sizeof(probe->point));
	probe->cell = spot->cell;
	/* (a bare plane: open sky with no trace at all) */
	if (acoustic_probe_spot_bare(scene, probe->point))
		return 0;
	/* (open sky told first from a few rays: the most of a big level's
	floors, the full trace for nothing) */
	acoustic_room_trace(scene, probe->point, ACOUSTIC_PROBE_QUICK_RAYS, ACOUSTIC_PROBE_BOUNCES,
		1000003ul + (unsigned long)index + 1, &probe->room);
	if (probe->room.decay[1] <= 0.0f)
		return 0;
	acoustic_probe_bake(scene, probe, (unsigned long)index + 1);
	/* (only those that traced a room: open sky the live trace has as
	cheaply; in a solid, none) */
	if (probe->room.decay[1] <= 0.0f)
		return 1;
	if (probe->room.mean_free_path > 0.0f && probe->room.mean_free_path < 0.3f)
		return 2;
	return 3;
}

void acoustic_probes_work(struct acoustic_probes_work *work, struct acoustic_probes_kept *kept)
{
	for (;;)
	{
		struct acoustic_probe probe;
		int index, traced;

		if ((work->stop && __atomic_load_n(work->stop, __ATOMIC_ACQUIRE)) ||
			__atomic_load_n(&work->full, __ATOMIC_ACQUIRE))
			return;
		index = __atomic_fetch_add(&work->next, 1, __ATOMIC_ACQ_REL);
		if (index >= work->count)
			return;
		traced = acoustic_probe_trace_spot(work->scene, &work->spots[index], &probe);
		kept->traced += traced > 0;
		kept->solid += traced == 2;
		/* (open sky, or no room traced: a marker) */
		if (traced < 2 && !acoustic_probes_kept_open(kept, work->spots[index].point))
		{
			kept->failed = 1;
			__atomic_store_n(&work->full, 1, __ATOMIC_RELEASE);
			return;
		}
		if (traced < 3)
			continue;
		if (kept->count >= kept->capacity)
		{
			int capacity = kept->capacity ? kept->capacity * 2 : 256;
			struct acoustic_probe_kept_one *grown = realloc(kept->probes, (size_t)capacity * sizeof(*grown));

			if (!grown)
			{
				kept->failed = 1;
				__atomic_store_n(&work->full, 1, __ATOMIC_RELEASE);
				return;
			}
			kept->probes = grown;
			kept->capacity = capacity;
		}
		kept->probes[kept->count].index = work->spots[index].index;
		kept->probes[kept->count++].probe = probe;
		/* (as many as the set takes: the set is made again wider, the rest
		not needed) */
		if (__atomic_add_fetch(&work->kept, 1, __ATOMIC_ACQ_REL) >= work->most)
			__atomic_store_n(&work->full, 1, __ATOMIC_RELEASE);
	}
}

static int kept_order(const void *a, const void *b)
{
	int x = ((const struct acoustic_probe_kept_one *)a)->index, y = ((const struct acoustic_probe_kept_one *)b)->index;

	return x < y ? -1 : x > y;
}

static int open_order(const void *a, const void *b);
static float open_spacing;

int acoustic_probes_keep(struct acoustic_probes *set, struct acoustic_probes_kept *lists, int list_count, int most,
	float spacing)
{
	int total = 0, markers = 0, n, k;
	struct acoustic_probe_kept_one *all;
	struct acoustic_probe *probes;

	memset(set, 0, sizeof(*set));
	set->spacing = spacing * acoustic_speed_of_sound / 343.0f;
	for (n = 0; n < list_count; n++)
	{
		if (lists[n].failed)
			return -1;
		total += lists[n].count;
		markers += lists[n].open_count;
	}
	/* (the markers first: one set of them, in order of their cubes) */
	if (markers > 0)
	{
		set->open = malloc((size_t)markers * sizeof(*set->open));
		if (!set->open)
			return -1;
		for (n = 0; n < list_count; n++)
		{
			memcpy(set->open + set->open_count, lists[n].open, (size_t)lists[n].open_count * sizeof(*set->open));
			set->open_count += lists[n].open_count;
			free(lists[n].open);
			lists[n].open = NULL;
			lists[n].open_count = lists[n].open_capacity = 0;
		}
		acoustic_probes_open_order(set);
	}
	if (total <= 0)
		return 0;
	all = malloc((size_t)total * sizeof(*all));
	if (!all)
	{
		free(set->open);
		set->open = NULL;
		set->open_count = 0;
		return -1;
	}
	/* (each list let go as it is taken: a big level's tens of thousands) */
	for (n = 0, total = 0; n < list_count; n++)
	{
		memcpy(all + total, lists[n].probes, (size_t)lists[n].count * sizeof(*all));
		total += lists[n].count;
		free(lists[n].probes);
		lists[n].probes = NULL;
		lists[n].count = lists[n].capacity = 0;
	}
	/* (the first most in the floors' order, as one worker would have them;
	then moved down in place, each to a lower address) */
	qsort(all, (size_t)total, sizeof(*all), kept_order);
	set->count = total < most ? total : most;
	probes = (struct acoustic_probe *)(void *)all;
	for (k = 0; k < set->count; k++)
		memmove(&probes[k], &all[k].probe, sizeof(*probes));
	set->probes = realloc(probes, (size_t)set->count * sizeof(*probes));
	if (!set->probes)
		set->probes = probes;
	qsort(set->probes, (size_t)set->count, sizeof(*set->probes), probe_order);
	return set->count;
}

int acoustic_probes_build(const struct acoustic_scene *scene, float spacing, int most, const int *stop,
	struct acoustic_probes *set)
{
	struct acoustic_probes_work work;
	struct acoustic_probes_kept kept;
	struct acoustic_probe_spot *spots;
	int places, taken, count;

	memset(set, 0, sizeof(*set));
	memset(&kept, 0, sizeof(kept));
	count = acoustic_probes_spots_open(scene, spacing, &spots, &places, &kept.open, &kept.open_count);
	if (count < 0)
		return -1;
	kept.open_capacity = kept.open_count;
	memset(&work, 0, sizeof(work));
	work.scene = scene;
	work.spots = spots;
	work.count = count;
	work.most = most;
	work.stop = stop;
	acoustic_probes_work(&work, &kept);
	/* (the places visited: all, or up to the last spot taken when full) */
	taken = work.next < count ? spots[work.next - 1].index + 1 : places;
	free(spots);
	if ((stop && __atomic_load_n(stop, __ATOMIC_ACQUIRE)) || acoustic_probes_keep(set, &kept, 1, most, spacing) < 0)
	{
		free(kept.probes);
		free(kept.open);
		free(set->probes);
		free(set->open);
		memset(set, 0, sizeof(*set));
		return -1;
	}
	return taken;
}

void acoustic_probe_bake(const struct acoustic_scene *scene, struct acoustic_probe *probe, unsigned long seed)
{
	acoustic_room_trace(scene, probe->point, ACOUSTIC_PROBE_RAYS, ACOUSTIC_PROBE_BOUNCES, seed, &probe->room);
}

static int probe_order(const void *a, const void *b)
{
	long long x = ((const struct acoustic_probe *)a)->cell, y = ((const struct acoustic_probe *)b)->cell;

	return x < y ? -1 : x > y;
}

/* (markers by their cubes, then their points: the same order whichever
worker found them) */
static int open_order(const void *a, const void *b)
{
	const float *p = ((const struct acoustic_probe_open *)a)->point, *q = ((const struct acoustic_probe_open *)b)->point;
	long long x = probe_cell(p, open_spacing), y = probe_cell(q, open_spacing);
	int k;

	if (x != y)
		return x < y ? -1 : 1;
	for (k = 0; k < 3; k++)
		if (p[k] != q[k])
			return p[k] < q[k] ? -1 : 1;
	return 0;
}

void acoustic_probes_open_order(struct acoustic_probes *set)
{
	if (!set->open || set->open_count <= 0 || set->spacing <= 0.0f)
		return;
	open_spacing = set->spacing;
	qsort(set->open, (size_t)set->open_count, sizeof(*set->open), open_order);
}

/* (the first probe or marker in a cube, by halving: their lists are in
order of their cubes) */
static int probes_first_in(const struct acoustic_probes *set, int markers, long long cell)
{
	int low = 0, high = markers ? set->open_count : set->count;

	while (low < high)
	{
		int middle = (low + high) / 2;
		long long at = markers ? probe_cell(set->open[middle].point, set->spacing) : set->probes[middle].cell;

		if (at < cell)
			low = middle + 1;
		else
			high = middle;
	}
	return low;
}

/* (a disagreeing pair's spot: the midpoint dropped to the floor under it,
the ear above that, room for a head, seen from both ends; FALSE none) */
static int probe_refine_point(const struct acoustic_scene *scene, const float a[3], const float b[3], float unit,
	float point[3])
{
	float ear = 1.8f * acoustic_speed_of_sound / 343.0f, middle[3], low[3], ground[3], fraction = 1.0f;
	int up = acoustic_up_axis, wall, k;

	for (k = 0; k < 3; k++)
		middle[k] = low[k] = 0.5f * (a[k] + b[k]);
	low[up] -= ear + unit;
	wall = acoustic_nearest(scene, middle, low, &fraction);
	if (wall < 0 || scene->triangles[wall].normal[up] <= 0.7f || material_open(scene->triangles[wall].material))
		return 0;
	for (k = 0; k < 3; k++)
		ground[k] = point[k] = middle[k] + fraction * (low[k] - middle[k]);
	ground[up] += 0.02f * ear;
	point[up] += ear;
	return !acoustic_segment(scene, ground, point, 1, NULL) && !acoustic_segment(scene, a, point, 1, NULL) &&
		!acoustic_segment(scene, b, point, 1, NULL);
}

struct probe_refine_pair
{
	float point[3], score;
	int order;
};

static int refine_order(const void *a, const void *b)
{
	const struct probe_refine_pair *p = a, *q = b;

	if (p->score != q->score)
		return p->score > q->score ? -1 : 1;
	return p->order < q->order ? -1 : p->order > q->order;
}

int acoustic_probes_refine_spots(const struct acoustic_scene *scene, const struct acoustic_probes *set,
	struct acoustic_probe_spot **spots, int *pairs)
{
	const float middle = 0.5f * (ACOUSTIC_OPEN_FROM + ACOUSTIC_OPEN_TO), ratio = logf(ACOUSTIC_PROBE_REFINE_RATIO);
	struct probe_refine_pair *found = NULL;
	struct probe_table taken;
	int count = 0, capacity = 0, most, kept = 0, n, k, dx, dy, dz, markers;

	*spots = NULL;
	*pairs = 0;
	if (!scene || !set || set->count <= 0 || set->spacing <= 0.0f)
		return 0;
	/* (and the set within ACOUSTIC_PROBE_MOST, as its cache reads back) */
	most = (int)(ACOUSTIC_PROBE_REFINE_SHARE * (float)set->count);
	if (most > ACOUSTIC_PROBE_MOST - set->count)
		most = ACOUSTIC_PROBE_MOST - set->count;
	if (most <= 0)
		return 0;
	for (n = 0; n < set->count; n++)
	{
		const struct acoustic_probe *probe = &set->probes[n];
		long long part[3];

		probe_cell_parts(probe->cell, part);
		for (dx = -1; dx <= 1; dx++)
			for (dy = -1; dy <= 1; dy++)
				for (dz = -1; dz <= 1; dz++)
				{
					/* (probes: each pair once, the later cube's; markers: all
					round) */
					int later = dx > 0 || (dx == 0 && (dy > 0 || (dy == 0 && dz > 0)));
					long long cell = probe_cell_of(part[0] + dx, part[1] + dy, part[2] + dz);

					if (!dx && !dy && !dz)
						continue;
					for (markers = 0; markers < 2; markers++)
					{
						int total = markers ? set->open_count : set->count;

						if (!markers && !later)
							continue;
						for (k = probes_first_in(set, markers, cell); k < total; k++)
						{
							const float *at = markers ? set->open[k].point : set->probes[k].point;
							float d, score, open, other, point[3];

							if ((markers ? probe_cell(at, set->spacing) : set->probes[k].cell) != cell)
								break;
							d = distance_between(probe->point, at);
							if (d > 1.5f * set->spacing || d < 0.5f * set->spacing)
								continue;
							open = probe->room.open;
							other = markers ? 1.0f : set->probes[k].room.open;
							score = 0.0f;
							if ((open - middle) * (other - middle) < 0.0f)
								score = fabsf(open - other);
							if (!markers && probe->room.decay[1] > 0.0f && set->probes[k].room.decay[1] > 0.0f)
							{
								float apart = fabsf(logf(probe->room.decay[1] / set->probes[k].room.decay[1]));

								if (apart > ratio)
									score = fmaxf(score, apart / ratio - 1.0f + 0.01f);
							}
							if (score <= 0.0f || acoustic_segment(scene, probe->point, at, 1, NULL) ||
								!probe_refine_point(scene, probe->point, at, set->spacing, point))
								continue;
							(*pairs)++;
							if (count >= capacity)
							{
								int grown_capacity = capacity ? capacity * 2 : 1024;
								struct probe_refine_pair *grown = realloc(found, (size_t)grown_capacity * sizeof(*grown));

								if (!grown)
								{
									free(found);
									return -1;
								}
								found = grown;
								capacity = grown_capacity;
							}
							memcpy(found[count].point, point, sizeof(point));
							found[count].score = score;
							found[count].order = count;
							count++;
						}
					}
				}
	}
	if (!count)
		return 0;
	qsort(found, (size_t)count, sizeof(*found), refine_order);
	/* (none twice in a cube of half a spacing, the most disagreeing kept) */
	if (!probe_table_make(&taken, count))
	{
		free(found);
		return -1;
	}
	*spots = malloc((size_t)(count < most ? count : most) * sizeof(**spots));
	if (!*spots)
	{
		free(taken.keys);
		free(taken.values);
		free(found);
		return -1;
	}
	for (n = 0; n < count && kept < most; n++)
	{
		struct acoustic_probe_spot *spot;

		if (!probe_table_put(&taken, probe_cell(found[n].point, 0.5f * set->spacing), n))
			continue;
		spot = &(*spots)[kept];
		memcpy(spot->point, found[n].point, sizeof(spot->point));
		spot->cell = probe_cell(spot->point, set->spacing);
		spot->index = ACOUSTIC_PROBE_REFINE_INDEX + kept;
		kept++;
	}
	free(taken.keys);
	free(taken.values);
	free(found);
	return kept;
}

int acoustic_probes_merge(struct acoustic_probes *set, struct acoustic_probes *extra)
{
	if (extra->count > 0)
	{
		struct acoustic_probe *grown = realloc(set->probes, (size_t)(set->count + extra->count) * sizeof(*grown));

		if (!grown)
			return 0;
		set->probes = grown;
	}
	if (extra->open_count > 0)
	{
		struct acoustic_probe_open *grown = realloc(set->open,
			(size_t)(set->open_count + extra->open_count) * sizeof(*grown));

		if (!grown)
			return 0;
		set->open = grown;
	}
	if (extra->count > 0)
		memcpy(set->probes + set->count, extra->probes, (size_t)extra->count * sizeof(*set->probes));
	set->count += extra->count > 0 ? extra->count : 0;
	qsort(set->probes, (size_t)set->count, sizeof(*set->probes), probe_order);
	if (extra->open_count > 0)
	{
		memcpy(set->open + set->open_count, extra->open, (size_t)extra->open_count * sizeof(*set->open));
		set->open_count += extra->open_count;
		acoustic_probes_open_order(set);
	}
	free(extra->probes);
	free(extra->open);
	memset(extra, 0, sizeof(*extra));
	return 1;
}

int acoustic_probes_refine(const struct acoustic_scene *scene, struct acoustic_probes *set, float spacing,
	const int *stop)
{
	struct acoustic_probes_work work;
	struct acoustic_probes_kept kept;
	struct acoustic_probes extra;
	struct acoustic_probe_spot *spots;
	int pairs, count = acoustic_probes_refine_spots(scene, set, &spots, &pairs), added;

	if (count <= 0)
		return count;
	memset(&kept, 0, sizeof(kept));
	memset(&work, 0, sizeof(work));
	work.scene = scene;
	work.spots = spots;
	work.count = count;
	work.most = count;
	work.stop = stop;
	acoustic_probes_work(&work, &kept);
	free(spots);
	if ((stop && __atomic_load_n(stop, __ATOMIC_ACQUIRE)) || acoustic_probes_keep(&extra, &kept, 1, count, spacing) < 0)
	{
		free(kept.probes);
		free(kept.open);
		return -1;
	}
	added = extra.count;
	if (!acoustic_probes_merge(set, &extra))
	{
		free(extra.probes);
		free(extra.open);
		return -1;
	}
	return added;
}

int acoustic_probes_index(struct acoustic_probes *set)
{
	int kept = 0, n;

	for (n = 0; n < set->count; n++)
	{
		const struct acoustic_room *room = &set->probes[n].room;

		/* (in a solid: a tiny space; open sky, nothing traced back, is kept
		for its openness) */
		if (room->mean_free_path > 0.0f && room->mean_free_path < 0.3f)
			continue;
		set->probes[kept++] = set->probes[n];
	}
	set->count = kept;
	qsort(set->probes, (size_t)kept, sizeof(*set->probes), probe_order);
	return kept;
}

int acoustic_probes_at(const struct acoustic_scene *scene, const struct acoustic_probes *set, const float point[3],
	struct acoustic_room *room)
{
	double weights = 0.0, roomed = 0.0, decayed = 0.0, logs[2][ACOUSTIC_BANDS], sums[ACOUSTIC_BANDS * 2 + 9];
	float reach, soft;
	int used = 0, dx, dy, dz, band, k, pass;

	memset(room, 0, sizeof(*room));
	if (!set || (set->count <= 0 && set->open_count <= 0) || set->spacing <= 0.0f)
		return 0;
	soft = 0.0625f * set->spacing * set->spacing;
	memset(logs, 0, sizeof(logs));
	memset(sums, 0, sizeof(sums));
	/* (the near ones; none seen: the wider ring, where the reachable-floor
	filter's coarse probes are) */
	for (pass = 0; pass < 2 && !used; pass++)
	{
	int cubes = pass ? ACOUSTIC_PROBE_COARSE : 2;

	reach = pass ? ACOUSTIC_PROBE_COARSE * set->spacing : 1.5f * set->spacing;
	for (dx = -cubes; dx <= cubes; dx++)
		for (dy = -cubes; dy <= cubes; dy++)
			for (dz = -cubes; dz <= cubes; dz++)
			{
				float near[3] = { point[0] + dx * set->spacing, point[1] + dy * set->spacing, point[2] + dz * set->spacing };
				long long cell = probe_cell(near, set->spacing);
				int low, high;

				/* (the open-sky markers in the cube: open 1, nothing else) */
				low = 0;
				high = set->open_count;
				while (low < high)
				{
					int middle = (low + high) / 2;

					if (probe_cell(set->open[middle].point, set->spacing) < cell)
						low = middle + 1;
					else
						high = middle;
				}
				for (k = low; k < set->open_count && probe_cell(set->open[k].point, set->spacing) == cell; k++)
				{
					const float *at = set->open[k].point;
					float d = distance_between(point, at);
					double w;

					if (d > reach || acoustic_segment(scene, point, at, 1, NULL))
						continue;
					w = 1.0 / (d * d + soft);
					weights += w;
					sums[2 * ACOUSTIC_BANDS] += w;
					used++;
				}
				low = 0;
				high = set->count;
				while (low < high)
				{
					int middle = (low + high) / 2;

					if (set->probes[middle].cell < cell)
						low = middle + 1;
					else
						high = middle;
				}
				for (k = low; k < set->count && set->probes[k].cell == cell; k++)
				{
					const struct acoustic_probe *probe = &set->probes[k];
					const struct acoustic_room *one = &probe->room;
					float d = distance_between(point, probe->point);
					double w;

					if (d > reach || acoustic_segment(scene, point, probe->point, 1, NULL))
						continue;
					w = 1.0 / (d * d + soft);
					weights += w;
					roomed += w;
					/* (the decays, clarity and absorption from those that
					traced a room) */
					if (one->decay[1] > 0.0f)
					{
						decayed += w;
						for (band = 0; band < ACOUSTIC_BANDS; band++)
						{
							logs[0][band] += w * log(fmax(one->decay[band], 1e-3));
							logs[1][band] += w * log(fmax(one->edt[band], 1e-3));
							sums[band] += w * one->c50[band];
							sums[ACOUSTIC_BANDS + band] += w * one->absorption[band];
						}
					}
					sums[2 * ACOUSTIC_BANDS] += w * one->open;
					sums[2 * ACOUSTIC_BANDS + 1] += w * one->opening[0];
					sums[2 * ACOUSTIC_BANDS + 2] += w * one->opening[1];
					sums[2 * ACOUSTIC_BANDS + 3] += w * one->opening[2];
					sums[2 * ACOUSTIC_BANDS + 4] += w * one->volume;
					sums[2 * ACOUSTIC_BANDS + 5] += w * one->mean_free_path;
					sums[2 * ACOUSTIC_BANDS + 6] += w * one->absorption_area;
					sums[2 * ACOUSTIC_BANDS + 7] += w * one->heard_area;
					room->rays += one->rays;
					used++;
				}
			}
	}
	if (!used)
		return 0;
	for (band = 0; band < ACOUSTIC_BANDS && decayed > 0.0; band++)
	{
		room->decay[band] = (float)exp(logs[0][band] / decayed);
		room->edt[band] = (float)exp(logs[1][band] / decayed);
		room->c50[band] = (float)(sums[band] / decayed);
		room->absorption[band] = (float)(sums[ACOUSTIC_BANDS + band] / decayed);
	}
	room->open = (float)(sums[2 * ACOUSTIC_BANDS] / weights);
	for (k = 0; k < 3; k++)
		room->opening[k] = (float)(sums[2 * ACOUSTIC_BANDS + 1 + k] / weights);
	/* (the room's size and walls from the probes alone) */
	if (roomed > 0.0)
	{
		room->volume = (float)(sums[2 * ACOUSTIC_BANDS + 4] / roomed);
		room->mean_free_path = (float)(sums[2 * ACOUSTIC_BANDS + 5] / roomed);
		room->absorption_area = (float)(sums[2 * ACOUSTIC_BANDS + 6] / roomed);
		room->heard_area = (float)(sums[2 * ACOUSTIC_BANDS + 7] / roomed);
	}
	return used;
}

/* (inhouse) the listener's room traced: rays from the point bounce
diffusely, each bounce's energy rained back on the point (a sphere of
ACOUSTIC_TRACE_RECEIVER metres: a Lambertian patch sends cos r^2 / d^2 of
it there, if it sees the point), into a histogram by band and time; past
the time most rays have run out of bounces it goes on at the rays' own rate
of loss (their walls' and the air's, an escape taking it all). Schroeder's
backward integral of that gives the early decay (0 to -10 dB), the late
(T30: -5 to -35 dB) and the clarity (C50) */
#define ACOUSTIC_TRACE_BIN 0.005f
#define ACOUSTIC_TRACE_BINS 400
#define ACOUSTIC_TRACE_RECEIVER 1.0f

static float trace_decay_fit(const double *level, int bins, double top, double bottom)
{
	double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0, slope;
	int k, n = 0;

	for (k = 0; k < bins; k++)
	{
		if (level[k] > top)
			continue;
		if (level[k] < bottom)
			break;
		sx += k * ACOUSTIC_TRACE_BIN;
		sy += level[k];
		sxx += (double)k * k * ACOUSTIC_TRACE_BIN * ACOUSTIC_TRACE_BIN;
		sxy += k * ACOUSTIC_TRACE_BIN * level[k];
		n++;
	}
	if (n < 2)
		return 0.0f;
	slope = (n * sxy - sx * sy) / (n * sxx - sx * sx);
	return slope < -1e-3 ? (float)(-60.0 / slope) : 0.0f;
}

void acoustic_room_trace(const struct acoustic_scene *scene, const float point[3], int rays, int bounces,
	unsigned long seed, struct acoustic_room *room)
{
	static const double low = 1e-6;
	double histogram[ACOUSTIC_BANDS][ACOUSTIC_TRACE_BINS], loss[ACOUSTIC_BANDS] = { 0.0, 0.0, 0.0 };
	double absorbed[ACOUSTIC_BANDS] = { 0.0, 0.0, 0.0 };
	long chords = 0, escapes_first = 0;
	double travelled = 0.0, time_total = 0.0, volume = 0.0, ends[1024];
	float far = acoustic_reflection_range * 4.0f, metres = 343.0f / acoustic_speed_of_sound;
	float receiver = ACOUSTIC_TRACE_RECEIVER / metres, turn = 6.28318531f * (float)(seed % 997) / 997.0f;
	long hits = 0, escapes = 0;
	double way[3] = { 0.0, 0.0, 0.0 }, way_energy = 0.0;
	unsigned long state = 12345 + seed * 7919;
	int ray, bounce, band, ended = 0;

	memset(room, 0, sizeof(*room));
	memset(histogram, 0, sizeof(histogram));
	if (rays > 1024)
		rays = 1024;
	for (ray = 0; ray < rays; ray++)
	{
		float z = 1.0f - 2.0f * (ray + 0.5f) / rays, r = sqrtf(fmaxf(0.0f, 1.0f - z * z));
		float angle = 2.39996323f * ray + turn, from[3], direction[3], energy[ACOUSTIC_BANDS];
		double length = 0.0, last = 0.0;

		memcpy(from, point, sizeof(from));
		direction[0] = r * cosf(angle);
		direction[1] = r * sinf(angle);
		direction[2] = z;
		for (band = 0; band < ACOUSTIC_BANDS; band++)
			energy[band] = 1.0f / rays;
		for (bounce = 0; bounce < bounces; bounce++)
		{
			const struct acoustic_triangle *wall;
			float to[3], fraction, tangent[3], other[3], back[3], u, phi, s, h, leg, air[ACOUSTIC_BANDS], d, cosine;
			int hit, k;

			for (k = 0; k < 3; k++)
				to[k] = from[k] + direction[k] * far;
			hit = acoustic_nearest(scene, from, to, &fraction);
			if (hit >= 0 && material_open(scene->triangles[hit].material))
				hit = -1;
			if (bounce == 0)
			{
				double first = (hit < 0 ? 1.0 : fraction) * far * metres;

				volume += 4.18879020 * first * first * first;
			}
			if (hit < 0)
			{
				/* (survey #8: the way it left, by the energy it kept) */
				for (k = 0; k < 3; k++)
					way[k] += (double)energy[1] * direction[k];
				way_energy += energy[1];
				escapes++;
				escapes_first += bounce == 0;
				for (band = 0; band < ACOUSTIC_BANDS; band++)
					absorbed[band] += bounce > 0 ? 1.0 : 0.0;
				chords += bounce > 0;
				break;
			}
			wall = &scene->triangles[hit];
			hits++;
			leg = fraction * far;
			length += leg;
			travelled += leg;
			acoustic_air(leg, air);
			for (band = 0; band < ACOUSTIC_BANDS; band++)
			{
				double kept = (double)material_energy(wall->material, band, 1) * air[band] * air[band];

				energy[band] *= (float)kept;
				/* (the rate from the chords between walls, as Eyring's: the
				first leg, from inside the room, is shorter than they are; an
				escape a bounce that takes it all) */
				if (bounce > 0)
				{
					absorbed[band] += 1.0 - material_energy(wall->material, band, 1);
					loss[band] -= 2.0 * log(fmax((double)air[band], low));
				}
			}
			if (bounce > 0)
			{
				time_total += leg / acoustic_speed_of_sound;
				chords++;
			}
			for (k = 0; k < 3; k++)
				from[k] = from[k] + direction[k] * leg + wall->normal[k] * far * 2.0f * SEGMENT_EPSILON;
			/* (rained back on the point, if it sees it) */
			subtract(point, from, back);
			d = normalize(back);
			cosine = dot(back, wall->normal);
			if (cosine > 0.0f && !acoustic_segment(scene, from, point, 1, NULL))
			{
				float share, when;
				int bin;

				d = fmaxf(d, 2.0f * receiver);
				share = cosine * receiver * receiver / (d * d);
				acoustic_air(d, air);
				when = (float)(length + d) / acoustic_speed_of_sound;
				last = when;
				bin = (int)(when / ACOUSTIC_TRACE_BIN);
				if (bin < ACOUSTIC_TRACE_BINS)
				{
					for (band = 0; band < ACOUSTIC_BANDS; band++)
						histogram[band][bin] += energy[band] * share * air[band] * air[band];
				}
			}
			/* (a Lambertian bounce off the wall's front) */
			if (fabsf(wall->normal[0]) < 0.9f)
			{
				float x[3] = { 1.0f, 0.0f, 0.0f };

				cross(wall->normal, x, tangent);
			}
			else
			{
				float y[3] = { 0.0f, 1.0f, 0.0f };

				cross(wall->normal, y, tangent);
			}
			normalize(tangent);
			cross(wall->normal, tangent, other);
			u = room_random(&state);
			phi = 6.28318531f * room_random(&state);
			s = sqrtf(u);
			h = sqrtf(1.0f - u);
			for (k = 0; k < 3; k++)
				direction[k] = tangent[k] * s * cosf(phi) + other[k] * s * sinf(phi) + wall->normal[k] * h;
		}
		if (bounce == bounces)
			ends[ended++] = last > 0.0 ? last : length / acoustic_speed_of_sound;
	}
	room->rays = rays;
	room->open = hits + escapes ? (float)escapes / (hits + escapes) : 1.0f;
	room->mean_free_path = hits ? (float)(travelled / hits) * metres : 0.0f;
	room->volume = rays ? (float)(volume / rays) : 0.0f;
	for (band = 0; band < 3 && way_energy > 0.0; band++)
		room->opening[band] = (float)(way[band] / way_energy);
	if (!hits || time_total <= 0.0)
		return;
	{
		/* (the rays that ran out of bounces by each bin: the histogram
		after it is short of them, so made up for; past the time half of
		them have, it goes on at the rays' rate) */
		double out[ACOUSTIC_TRACE_BINS], gone = 0.0, heard = 0.0;
		int i, cover_bin = ACOUSTIC_TRACE_BINS;

		memset(out, 0, sizeof(out));
		for (i = 0; i < ended; i++)
		{
			int bin = (int)(ends[i] / ACOUSTIC_TRACE_BIN);

			if (bin < ACOUSTIC_TRACE_BINS)
				out[bin] += 1.0;
		}
		for (i = 0; i < ACOUSTIC_TRACE_BINS; i++)
		{
			double alive = 1.0 - gone / rays;

			if (alive < 0.5)
			{
				cover_bin = i;
				break;
			}
			for (band = 0; band < ACOUSTIC_BANDS; band++)
				histogram[band][i] /= alive;
			gone += out[i];
		}
		if (cover_bin < 8)
			cover_bin = 8;
		for (band = 0; band < ACOUSTIC_BANDS; band++)
		{
			/* (the rays' rate of loss, energy a second: the late decay) */
			double alpha = chords ? absorbed[band] / chords : 1.0;
			double walls = (double)(hits - (rays - escapes_first));
			double rate = walls > 0.0 ? (-log(fmax(1.0 - alpha, low)) * walls + loss[band]) / time_total : 0.0;
			double level = 0.0, step = exp(-rate * ACOUSTIC_TRACE_BIN);
			double schroeder[ACOUSTIC_TRACE_BINS], decibels[ACOUSTIC_TRACE_BINS], sum, early = 0.0;
			int k;

			room->decay[band] = rate > 0.0 ? (float)(13.8155106 / rate) : 0.0f;
			room->absorption[band] = (float)alpha;
			for (k = cover_bin - 4; k < cover_bin; k++)
				level += histogram[band][k] / 4.0;
			/* (on from the cover at that rate: the tail's sum, a geometric series) */
			sum = step < 1.0 ? level * step / (1.0 - step) : 0.0;
			for (k = cover_bin - 1; k >= 0; k--)
			{
				sum += histogram[band][k];
				schroeder[k] = sum;
			}
			for (k = 0; k < (int)(0.05f / ACOUSTIC_TRACE_BIN + 0.5f) && k < cover_bin; k++)
				early += histogram[band][k];
			if (schroeder[0] <= 0.0)
				continue;
			for (k = 0; k < cover_bin; k++)
				decibels[k] = 10.0 * log10(fmax(schroeder[k] / schroeder[0], 1e-12));
			room->edt[band] = trace_decay_fit(decibels, cover_bin, 0.0, -10.0);
			if (room->edt[band] <= 0.0f)
				room->edt[band] = room->decay[band];
			room->c50[band] = schroeder[0] - early > 0.0 ?
				(float)(10.0 * log10(fmax(early, 1e-30) / (schroeder[0] - early))) : 30.0f;
			if (band == 1)
				heard = schroeder[0];
		}
		if (room->decay[1] > 0.0f)
			room->absorption_area = (float)(0.161 * room->volume / room->decay[1]);
		/* (the area the energy rained back gives: Sabine's field round a
		receiver of radius r is 4 pi r^2 / A of the sound's) */
		if (heard > 0.0)
			room->heard_area = (float)(12.5663706 * ACOUSTIC_TRACE_RECEIVER * ACOUSTIC_TRACE_RECEIVER / heard);
	}
}

float acoustic_room_diffuse_ratio(const struct acoustic_room *room, float distance)
{
	if (!room || room->absorption_area <= 0.0f)
		return 0.0f;
	return 50.2654825f * distance * distance / room->absorption_area;
}

void acoustic_room_tail_direction(const struct acoustic_room *room, float direction[3])
{
	float share = room ? room->open / ACOUSTIC_OPEN_FROM : 0.0f;
	int k;

	share = share < 0.0f ? 0.0f : share > 1.0f ? 1.0f : share;
	for (k = 0; k < 3; k++)
		direction[k] = room ? ACOUSTIC_DIRECTION_MOST * share * room->opening[k] : 0.0f;
}

float acoustic_room_openness(float open, int sky, int sheltered)
{
	float o = open < 0.0f ? 0.0f : open > 1.0f ? 1.0f : open, t;

	/* (the sky's flag is the cluster's, which may hold a cave as well as a
	beach: it moves the rays' share a fifth of the way to open; a weather
	polyhedron, a shelter the designers marked inside it, halves it) */
	if (sheltered)
		o *= 0.5f;
	else if (sky > 0)
		o = 1.0f - (1.0f - o) * 0.8f;
	t = (o - ACOUSTIC_OPEN_FROM) / (ACOUSTIC_OPEN_TO - ACOUSTIC_OPEN_FROM);
	t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
	return t * t * (3.0f - 2.0f * t);
}

void acoustic_room_open_tail(float gate, float *area, float *decay)
{
	float keep = 1.0f - (gate < 0.0f ? 0.0f : gate > 1.0f ? 1.0f : gate);

	if (keep >= 1.0f)
		return;
	if (keep < 0.02f)
	{
		*area = 0.0f;
		return;
	}
	*area /= keep * keep;
	*decay *= 0.5f + 0.5f * keep;
	if (*decay < 0.1f)
		*decay = 0.1f;
}

float acoustic_room_open_echo(float gate, float delay, float gain)
{
	if (delay <= 0.08f || gate <= 0.0f)
		return gain;
	gain *= 1.0f + 0.5f * (gate > 1.0f ? 1.0f : gate);
	return gain < 1.0f ? gain : 1.0f;
}

float acoustic_room_decay_most(float volume)
{
	float most;

	if (volume <= 1.0f)
		return 0.0f;
	most = 0.32f * log10f(volume) - 0.17f;
	return most > 0.3f ? most : 0.3f;
}

/* (props: mostly hard, but uneven, so they scatter what they don't absorb;
a share of the scattered energy is lost to the room's absorbing surfaces
sooner, counted here as absorption) */
const float acoustic_furnish_absorption[ACOUSTIC_BANDS] = { 0.10f, 0.20f, 0.25f };

void acoustic_furnish_add(float radius, float area[ACOUSTIC_BANDS])
{
	int band;

	if (radius <= 0.0f)
		return;
	if (radius > ACOUSTIC_FURNISH_RADIUS)
		radius = ACOUSTIC_FURNISH_RADIUS;
	for (band = 0; band < ACOUSTIC_BANDS; band++)
		area[band] += 6.0f * radius * radius * acoustic_furnish_absorption[band];
}

void acoustic_room_furnish(struct acoustic_room *room, const float area[ACOUSTIC_BANDS])
{
	int band;

	if (!room || !area || room->volume <= 0.0f)
		return;
	for (band = 0; band < ACOUSTIC_BANDS; band++)
	{
		float bare, added, share;

		if (room->decay[band] <= 0.0f || area[band] <= 0.0f)
			continue;
		bare = 0.161f * room->volume / room->decay[band];
		added = area[band] < bare ? area[band] : bare;
		share = bare / (bare + added);
		room->decay[band] *= share;
		room->edt[band] *= share;
		if (room->absorption[band] > 0.0f && room->absorption[band] < 1.0f)
			room->absorption[band] = 1.0f - powf(1.0f - room->absorption[band], 1.0f / share);
		if (band == 1)
		{
			if (room->absorption_area > 0.0f)
				room->absorption_area += added;
			if (room->heard_area > 0.0f)
				room->heard_area += added;
		}
	}
}

int acoustic_segment_brute(const struct acoustic_scene *scene, const float from[3], const float to[3])
{
	float direction[3];
	int n, hits = 0;

	subtract(to, from, direction);
	for (n = 0; n < scene->triangle_count; n++)
		hits += segment_triangle(&scene->triangles[n], from, direction) >= 0.0f;
	return hits;
}

/* ---------- portals */

/* the portals of a cluster (all of them, the adjacency not built) */
static const int *cluster_portal_list(const struct acoustic_scene *scene, int cluster, int *count)
{
	if (scene->cluster_first && scene->adjacency_portals == scene->portal_count && cluster >= 0 &&
		cluster < scene->adjacency_clusters)
	{
		*count = scene->cluster_first[cluster + 1] - scene->cluster_first[cluster];
		return &scene->cluster_portals[scene->cluster_first[cluster]];
	}
	*count = scene->portal_count;
	return NULL; /* (all: the list's index is the portal's) */
}

static int portal_touches(const struct acoustic_portal *portal, int cluster)
{
	return portal->clusters[0] == cluster || portal->clusters[1] == cluster;
}

/* (the search's heap of portals by their best length) */
static void heap_push(int *heap, int *size, const float *best, int portal)
{
	int at = (*size)++;

	while (at > 0 && best[heap[(at - 1) / 2]] > best[portal])
	{
		heap[at] = heap[(at - 1) / 2];
		at = (at - 1) / 2;
	}
	heap[at] = portal;
}

static int heap_pop(int *heap, int *size, const float *best)
{
	int top = heap[0], last = heap[--(*size)], at = 0;

	for (;;)
	{
		int child = 2 * at + 1;

		if (child >= *size)
			break;
		if (child + 1 < *size && best[heap[child + 1]] < best[heap[child]])
			child++;
		if (best[heap[child]] >= best[last])
			break;
		heap[at] = heap[child];
		at = child;
	}
	if (*size)
		heap[at] = last;
	return top;
}

int acoustic_routes_on = 1;

/* survey #6: Dijkstra's from each portal over the portals (each joined to
the others of the two clusters it joins, as portal_route's search), the
lengths and each portal's next toward the start kept */
/* (one of the tables: open 1, the open portals' only) */
static void scene_routes_table(struct acoustic_scene *scene, int open)
{
	int count = scene->portal_count, start, n, m, side, list_count, heap_size;
	float *best;
	int *heap = malloc((4 * count + 1) * sizeof(*heap));
	unsigned char *done = malloc(count);
	const int *list;

	if (!scene->route_distance[open])
		scene->route_distance[open] = malloc((size_t)count * count * sizeof(float));
	if (!scene->route_next[open])
		scene->route_next[open] = malloc((size_t)count * count * sizeof(unsigned short));
	for (start = 0; start < count; start++)
	{
		float *row = &scene->route_distance[open][(size_t)start * count];
		unsigned short *next_row = &scene->route_next[open][(size_t)start * count];

		best = row;
		for (n = 0; n < count; n++)
		{
			best[n] = 1e30f;
			next_row[n] = (unsigned short)n;
		}
		memset(done, 0, count);
		heap_size = 0;
		if (open && !scene->portals[start].open)
			continue;
		best[start] = 0.0f;
		heap_push(heap, &heap_size, best, start);
		while (heap_size)
		{
			int at = heap_pop(heap, &heap_size, best);
			const struct acoustic_portal *portal = &scene->portals[at];

			if (done[at])
				continue;
			done[at] = 1;
			for (side = 0; side < 2; side++)
			{
				if (side && portal->clusters[1] == portal->clusters[0])
					break;
				list = cluster_portal_list(scene, portal->clusters[side], &list_count);
				for (m = 0; m < list_count; m++)
				{
					const struct acoustic_portal *other;
					float step;

					n = list ? list[m] : m;
					other = &scene->portals[n];
					if (done[n] || (!other->open && open) || (!list && !portal_touches(other, portal->clusters[side])))
						continue;
					step = best[at] + distance_between(portal->centre, other->centre);
					if (step < best[n] && heap_size < 4 * count)
					{
						best[n] = step;
						next_row[n] = (unsigned short)at; /* (toward the start) */
						heap_push(heap, &heap_size, best, n);
					}
				}
			}
		}
	}
	free(heap);
	free(done);
}

static void scene_routes(struct acoustic_scene *scene)
{
	int open;

	for (open = 0; open < 2; open++)
	{
		free(scene->route_distance[open]);
		free(scene->route_next[open]);
		scene->route_distance[open] = NULL;
		scene->route_next[open] = NULL;
	}
	scene->route_portals = 0;
	if (scene->portal_count < 1 || scene->portal_count > ACOUSTIC_ROUTES_MOST || !scene->cluster_first)
		return;
	for (open = 0; open < 2; open++)
		scene_routes_table(scene, open);
	scene->route_portals = scene->portal_count;
}

void acoustic_scene_routes_open(struct acoustic_scene *scene)
{
	if (scene->route_portals && scene->route_portals == scene->portal_count)
		scene_routes_table(scene, 1);
}

/* portal_route from the tables: the best entry portal p (touching the
source's cluster) and exit q (touching the listener's) by from-p, p-q, q-to */
static int portal_route_table(const struct acoustic_scene *scene, const float *from, int from_cluster, const float *to,
	int to_cluster, int open_only, int *route, float *route_length)
{
	int count = scene->route_portals, from_count, to_count, a, b, best_p = -1, best_q = -1, n, p;
	const int *from_list = cluster_portal_list(scene, from_cluster, &from_count);
	const int *to_list = cluster_portal_list(scene, to_cluster, &to_count);
	const float *distance = scene->route_distance[open_only ? 1 : 0];
	const unsigned short *next = scene->route_next[open_only ? 1 : 0];
	float best = 1e30f;

	for (b = 0; b < to_count; b++)
	{
		int q = to_list ? to_list[b] : b;
		const struct acoustic_portal *exit_portal = &scene->portals[q];
		float tail;

		if ((!exit_portal->open && open_only) || !portal_touches(exit_portal, to_cluster))
			continue;
		tail = distance_between(exit_portal->centre, to);
		for (a = 0; a < from_count; a++)
		{
			const struct acoustic_portal *entry;
			float total;

			p = from_list ? from_list[a] : a;
			entry = &scene->portals[p];
			if ((!entry->open && open_only) || !portal_touches(entry, from_cluster) ||
				distance[(size_t)q * count + p] >= 1e29f)
				continue;
			total = distance_between(from, entry->centre) + distance[(size_t)q * count + p] + tail;
			if (total < best)
			{
				best = total;
				best_p = p;
				best_q = q;
			}
		}
	}
	if (best_p < 0)
		return -1;
	*route_length = best;
	for (n = 0, p = best_p; n <= ACOUSTIC_ROUTE_MAXIMUM; p = next[(size_t)best_q * count + p])
	{
		if (n < ACOUSTIC_ROUTE_MAXIMUM)
			route[n] = p;
		n++;
		if (p == best_q)
			break;
	}
	return n > ACOUSTIC_ROUTE_MAXIMUM ? -1 : n;
}

/* the fewest-length way through the portals from a point in one cluster to
a point in another (by the portals' centres; open ones only if
open_only): the portals from the source's side in route (at most
ACOUSTIC_ROUTE_MAXIMUM), their number, or -1 for none; its length by the
centres in route_length. Dijkstra's over the portals, each joined to the
others of the two clusters it joins */
/* inhouse (survey #22): portal_route's working space on the stack for a
level of at most ACOUSTIC_ROUTE_STACK_PORTALS portals (some 13 kB), one
block from the heap past it: not four allocations a search */
#define ACOUSTIC_ROUTE_STACK_PORTALS 512
static int portal_route(const struct acoustic_scene *scene, const float *from, int from_cluster, const float *to,
	int to_cluster, int open_only, int *route, float *route_length)
{
	int count = scene->portal_count, n, m, last = -1, heap_size = 0, list_count, side;
	float last_length = 1e30f, *best, stack_best[ACOUSTIC_ROUTE_STACK_PORTALS];
	int *previous, *heap, stack_previous[ACOUSTIC_ROUTE_STACK_PORTALS], stack_heap[4 * ACOUSTIC_ROUTE_STACK_PORTALS + 1];
	unsigned char *done, stack_done[ACOUSTIC_ROUTE_STACK_PORTALS];
	void *block = NULL;
	const int *list;

	if (!count)
		return -1;
	if (acoustic_inhouse && acoustic_routes_on && scene->route_portals == count && scene->route_distance[0])
		return portal_route_table(scene, from, from_cluster, to, to_cluster, open_only, route, route_length);
	if (count <= ACOUSTIC_ROUTE_STACK_PORTALS)
	{
		best = stack_best;
		previous = stack_previous;
		heap = stack_heap;
		done = stack_done;
	}
	else
	{
		block = malloc((size_t)count * (sizeof(*best) + sizeof(*previous) + 4 * sizeof(*heap) + 1) + sizeof(*heap));
		if (!block)
			return -1;
		best = block;
		previous = (int *)(best + count);
		heap = previous + count;
		done = (unsigned char *)(heap + 4 * count + 1);
	}
	memset(done, 0, (size_t)count);
	for (n = 0; n < count; n++)
	{
		best[n] = 1e30f;
		previous[n] = -1;
	}
	list = cluster_portal_list(scene, from_cluster, &list_count);
	for (m = 0; m < list_count; m++)
	{
		const struct acoustic_portal *portal;

		n = list ? list[m] : m;
		portal = &scene->portals[n];
		if ((portal->open || !open_only) && portal_touches(portal, from_cluster) && best[n] >= 1e29f)
		{
			best[n] = distance_between(from, portal->centre);
			heap_push(heap, &heap_size, best, n);
		}
	}
	while (heap_size)
	{
		int next = heap_pop(heap, &heap_size, best);
		const struct acoustic_portal *portal = &scene->portals[next];

		if (done[next])
			continue;
		if (best[next] >= last_length)
			break;
		done[next] = 1;
		if (portal_touches(portal, to_cluster))
		{
			float total = best[next] + distance_between(portal->centre, to);

			if (total < last_length)
			{
				last_length = total;
				last = next;
			}
		}
		for (side = 0; side < 2; side++)
		{
			if (side && portal->clusters[1] == portal->clusters[0])
				break;
			list = cluster_portal_list(scene, portal->clusters[side], &list_count);
			for (m = 0; m < list_count; m++)
			{
				const struct acoustic_portal *other;
				float step;

				n = list ? list[m] : m;
				other = &scene->portals[n];
				if (done[n] || (!other->open && open_only) || (!list && !portal_touches(other, portal->clusters[side])))
					continue;
				step = best[next] + distance_between(portal->centre, other->centre);
				if (step < best[n] && heap_size < 4 * count)
				{
					best[n] = step;
					previous[n] = next;
					heap_push(heap, &heap_size, best, n);
				}
			}
			if (!list)
				break; /* (all portals looked at once) */
		}
	}
	n = 0;
	if (last >= 0)
	{
		*route_length = last_length;
		/* (from the listener's side back, then turned round) */
		for (m = last; m >= 0 && n <= ACOUSTIC_ROUTE_MAXIMUM; m = previous[m])
			route[n < ACOUSTIC_ROUTE_MAXIMUM ? n : 0] = m, n++;
		if (n > ACOUSTIC_ROUTE_MAXIMUM)
			n = -1;
		for (m = 0; m < n / 2; m++)
		{
			int swap = route[m];

			route[m] = route[n - 1 - m];
			route[n - 1 - m] = swap;
		}
	}
	else
		n = -1;
	free(block);
	return n;
}

static float portal_covered(const struct acoustic_scene *scene, int portal);

float acoustic_room_chain_transfer(const struct acoustic_scene *scene, const float source[3], int source_cluster,
	const float listener[3], int listener_cluster, float (*area_of)(int cluster, void *context), void *context)
{
	int route[ACOUSTIC_ROUTE_MAXIMUM], count, n, cluster = source_cluster;
	float length, transfer = 1.0f;

	if (!scene || source_cluster < 0 || listener_cluster < 0 || source_cluster == listener_cluster)
		return 0.0f;
	count = portal_route(scene, source, source_cluster, listener, listener_cluster, 1, route, &length);
	if (count < 1 || count > ACOUSTIC_CHAIN_MOST)
		return 0.0f;
	for (n = 0; n < count; n++)
	{
		const struct acoustic_portal *portal = &scene->portals[route[n]];
		float area = area_of(cluster, context), doorway, u[3], v[3], step;

		if (area <= 0.0f)
			return 0.0f;
		memcpy(u, portal->u, sizeof(u));
		memcpy(v, portal->v, sizeof(v));
		/* (its area, square metres: four half axes' rectangle) */
		doorway = 4.0f * sqrtf(dot(u, u)) * sqrtf(dot(v, v)) * 3.048f * 3.048f * (1.0f - portal_covered(scene, route[n]));
		step = doorway / area;
		transfer *= step < 1.0f ? step : 1.0f;
		cluster = portal->clusters[0] == cluster ? portal->clusters[1] : portal->clusters[0];
	}
	return transfer;
}

/* the point of the portal nearest the line from before to after: where the
line crosses its plane, kept to its rectangle */
static void portal_point(const struct acoustic_portal *portal, const float *before, const float *after, float *point)
{
	float normal[3], line[3], offset[3], s, t, u_size, v_size;
	int axis;

	cross(portal->u, portal->v, normal);
	subtract(after, before, line);
	memcpy(point, portal->centre, sizeof(float) * 3);
	if (fabsf(dot(line, normal)) > 1e-9f)
	{
		float along;

		subtract(portal->centre, before, offset);
		along = dot(offset, normal) / dot(line, normal);
		for (axis = 0; axis < 3; axis++)
			point[axis] = before[axis] + line[axis] * along;
	}
	subtract(point, portal->centre, offset);
	u_size = dot(portal->u, portal->u);
	v_size = dot(portal->v, portal->v);
	s = dot(offset, portal->u) / u_size;
	t = dot(offset, portal->v) / v_size;
	s = s < -1.0f ? -1.0f : s > 1.0f ? 1.0f : s;
	t = t < -1.0f ? -1.0f : t > 1.0f ? 1.0f : t;
	for (axis = 0; axis < 3; axis++)
		point[axis] = portal->centre[axis] + portal->u[axis] * s + portal->v[axis] * t;
}

/* ("inhouse") the loss at the edge a doorway pulls the way round taut
against, by band, as the uniform theory of diffraction has it
(Kouyoumjian and Pathak 1974): a rigid wedge, its diffracted wave against
the free field over the same unfolded length, |D| / sqrt(L), L = rho r /
(rho + r). Only the turn is known, not the wedge's faces: a corner's 90
degrees (exterior angle n pi, n = 1.5; wider when the turn needs it), the
source and the listener as far from their faces as each other. Against an
exact wedge (Biot-Tolstoy-Medwin) that is within 0.3 dB on average at a
corridor's corner, and 3 dB louder at a thin wall's edge. The bands as the
mixer uses them: the voice's level (the 125, 250 and 500 Hz octaves, by
energy), the room send (1, 2 and 4 kHz) and the HF level at its 5 kHz
reference */
#define EDGE_FREQUENCIES 3
static const float edge_frequency[ACOUSTIC_BANDS][EDGE_FREQUENCIES] = {
	{ 125.0f, 250.0f, 500.0f }, { 1000.0f, 2000.0f, 4000.0f }, { 5000.0f, 0.0f, 0.0f } };

/* the same for a wedge whose faces are known: exterior angle n pi, the
source and the listener at incident and diffracted from its face 0, and
the way skewed to the edge (sine squared of the angle between them, 1
square): Keller's cone, D over sin, L by sin squared */
static void wedge_gain(float n, float incident, float diffracted, float skew, float before, float after,
	float gain[ACOUSTIC_BANDS])
{
	const float pi = 3.14159265f;
	float length, weight[4], spread[4];
	int term, band, k;

	length = before * after / (before + after);
	/* each term's cot((pi -+ beta) / 2n) and a(beta) = 2 cos^2((2 n pi N - beta) / 2),
	N the nearest integer to (beta +- pi) / (2 n pi) */
	for (term = 0; term < 4; term++)
	{
		float beta = term < 2 ? diffracted - incident : diffracted + incident, sign = term & 1 ? -1.0f : 1.0f;
		float tangent = tanf((pi + sign * beta) / (2.0f * n)), c;
		int nearest = (int)floorf((beta + sign * pi) / (2.0f * n * pi) + 0.5f);

		weight[term] = fabsf(tangent) > 1e-6f ? 1.0f / tangent : 0.0f;
		c = cosf((2.0f * n * pi * nearest - beta) * 0.5f);
		spread[term] = 2.0f * c * c;
	}
	for (band = 0; band < ACOUSTIC_BANDS; band++)
	{
		float energy = 0.0f;
		int used = 0;

		for (k = 0; k < EDGE_FREQUENCIES && edge_frequency[band][k] > 0.0f; k++, used++)
		{
			float wave = 2.0f * pi * edge_frequency[band][k] / acoustic_speed_of_sound, re = 0.0f, im = 0.0f;

			for (term = 0; term < 4; term++)
			{
				/* the transition function F(X) = sqrt(2 pi X) (f + i g), f and g
				Abramowitz and Stegun's 7.3.32-33 at z = sqrt(2 X / pi) */
				float x = wave * length * skew * spread[term], z = sqrtf(x * 0.63661977f);
				float root = sqrtf(6.28318531f * x);
				float f = (1.0f + 0.926f * z) / (2.0f + 1.792f * z + 3.104f * z * z);
				float g = 1.0f / (2.0f + 4.142f * z + 3.492f * z * z + 6.670f * z * z * z);

				re += weight[term] * root * f;
				im += weight[term] * root * g;
			}
			/* |D|^2 / L, |D| = |sum| / (2 n sqrt(2 pi k) sin) */
			energy += (re * re + im * im) / (4.0f * n * n * 6.28318531f * wave * skew * length);
		}
		gain[band] = sqrtf(energy / used);
		gain[band] = gain[band] < 1.0f ? gain[band] : 1.0f;
	}
}

static void edge_gain(float turn, float before, float after, float gain[ACOUSTIC_BANDS])
{
	const float pi = 3.14159265f;
	float n = turn / pi + 1.02f, incident;

	n = n > 1.5f ? n : 1.5f;
	incident = 0.5f * (n * pi - pi - turn);
	wedge_gain(n, incident, incident + pi + turn, 1.0f, before, after, gain);
}

/* ("inhouse") a portal's edge (0 to 3: s = -1, +1, t = -1, +1), its
middle, its direction and the way into the doorway from it */
static void portal_edge(const struct acoustic_portal *portal, int side, float *middle, float *edge, float *inward)
{
	const float *along = side < 2 ? portal->v : portal->u, *across = side < 2 ? portal->u : portal->v;
	float sign = side & 1 ? 1.0f : -1.0f;
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		middle[axis] = portal->centre[axis] + sign * across[axis];
		edge[axis] = along[axis];
		inward[axis] = -sign * across[axis];
	}
	normalize(edge);
	/* (square to the edge) */
	{
		float lean = dot(inward, edge);

		for (axis = 0; axis < 3; axis++)
			inward[axis] -= lean * edge[axis];
		normalize(inward);
	}
}

/* the solid about a point on an edge: a circle of points round it, square
to the edge, walked from the doorway's side (open), each step's surfaces
entered and left counted (front faces both ways); one solid stretch
between two crossings is the wedge (its angles where the steps cross, by
the nearest face) */
#define WEDGE_STEPS 24
static int find_wedge(const struct acoustic_scene *scene, const float *middle, const float *edge, const float *inward,
	float radius, struct acoustic_wedge *wedge)
{
	const float step = 6.28318531f / WEDGE_STEPS;
	float side[3], previous[3], start = 0.0f, end = 0.0f;
	int k, depth = 0, stretches = 0, axis;

	cross(edge, inward, side);
	memset(wedge, 0, sizeof(*wedge));
	/* (half a step off the square: faces along the doorway's own axes
	never pass through a step's point) */
	for (axis = 0; axis < 3; axis++)
		previous[axis] = middle[axis] + radius * (cosf(0.5f * step) * inward[axis] + sinf(0.5f * step) * side[axis]);
	for (k = 1; k <= WEDGE_STEPS; k++)
	{
		float angle = (k + 0.5f) * step, point[3], fraction;
		int entered, left;

		for (axis = 0; axis < 3; axis++)
			point[axis] = middle[axis] + radius * (cosf(angle) * inward[axis] + sinf(angle) * side[axis]);
		entered = acoustic_segment(scene, previous, point, 0, NULL);
		left = acoustic_segment(scene, point, previous, 0, NULL);
		if (entered && !depth)
		{
			acoustic_nearest(scene, previous, point, &fraction);
			start = angle - step + fraction * step;
			stretches++;
		}
		depth += entered - left;
		if (depth < 0)
			return 0;
		if (left && !depth)
		{
			acoustic_nearest(scene, point, previous, &fraction);
			end = angle - fraction * step;
		}
		memcpy(previous, point, sizeof(previous));
	}
	if (depth || stretches != 1 || end <= start)
		return 0;
	wedge->n = (6.28318531f - (end - start)) / 3.14159265f;
	if (wedge->n < 1.05f || wedge->n > 2.0f)
		return 0;
	for (axis = 0; axis < 3; axis++)
	{
		wedge->face[axis] = cosf(end) * inward[axis] + sinf(end) * side[axis];
		wedge->toward[axis] = -sinf(end) * inward[axis] + cosf(end) * side[axis];
	}
	wedge->found = 1;
	return 1;
}

static void portal_wedges(struct acoustic_scene *scene)
{
	/* (about a wavelength at 1 kHz first, where a thin wall's thickness
	hardly shows, as the sound hardly sees it; then nearer) */
	static const float radii[] = { 0.15f, 0.05f };
	int n, side, r;

	free(scene->wedges);
	scene->wedges = calloc(scene->portal_count * 4 + 1, sizeof(*scene->wedges));
	if (!scene->wedges || !scene->node_count)
		return;
	for (n = 0; n < scene->portal_count; n++)
	{
		for (side = 0; side < 4; side++)
		{
			float middle[3], edge[3], inward[3];

			portal_edge(&scene->portals[n], side, middle, edge, inward);
			for (r = 0; r < (int)(sizeof(radii) / sizeof(radii[0])); r++)
			{
				if (find_wedge(scene, middle, edge, inward, radii[r], &scene->wedges[n * 4 + side]))
					break;
			}
		}
	}
}

/* ("inhouse") the loss at a portal's edge the way turns round, with the
wedge's own faces where the scene has them: the true angles of the source
and the listener from its face, its exterior angle, and the way's skew to
the edge (the thin wall's edge, n = 2, and a corridor's corner, 1.5, each
as it is); none found, edge_gain's corner. The listener on the lit side
of the wedge (the way straight past it): no loss */
#define WEDGE_INSIDE 0.2f
#define WEDGE_LIT_TURN 0.35f
#define WEDGE_FLATTEST 1.05f
static void portal_edge_gain(const struct acoustic_scene *scene, int portal_index, const float *point,
	const float *before, const float *after, float turn, float before_length, float after_length,
	float gain[ACOUSTIC_BANDS])
{
	const struct acoustic_portal *portal = &scene->portals[portal_index];
	const struct acoustic_wedge *wedge = NULL;
	float offset[3], s, t;
	int band;

	if (scene->wedges)
	{
		subtract(point, portal->centre, offset);
		s = dot(offset, portal->u) / fmaxf(dot(portal->u, portal->u), 1e-12f);
		t = dot(offset, portal->v) / fmaxf(dot(portal->v, portal->v), 1e-12f);
		if (fabsf(s) > 0.999f && scene->wedges[portal_index * 4 + (s > 0.0f)].found)
			wedge = &scene->wedges[portal_index * 4 + (s > 0.0f)];
		if (fabsf(t) > 0.999f && scene->wedges[portal_index * 4 + 2 + (t > 0.0f)].found &&
			(!wedge || scene->wedges[portal_index * 4 + 2 + (t > 0.0f)].n > wedge->n))
			wedge = &scene->wedges[portal_index * 4 + 2 + (t > 0.0f)];
	}
	/* (a wedge under a half-plane's exterior angle is a hollow, which
	diffracts nothing: as none found) */
	if (wedge && wedge->n < WEDGE_FLATTEST)
		wedge = NULL;
	if (wedge)
	{
		const float pi = 3.14159265f;
		float edge[3], in[3], out[3], incident, diffracted, cosine, skew;

		cross(wedge->face, wedge->toward, edge);
		subtract(before, point, in);
		subtract(after, point, out);
		normalize(in);
		normalize(out);
		incident = atan2f(dot(in, wedge->toward), dot(in, wedge->face));
		diffracted = atan2f(dot(out, wedge->toward), dot(out, wedge->face));
		incident = incident < 0.0f ? incident + 2.0f * pi : incident;
		diffracted = diffracted < 0.0f ? diffracted + 2.0f * pi : diffracted;
		/* (a point in the solid, a little off: on its nearer face; well
		inside it, the wedge found is not what the way turns round (a
		cluster's doorway in open space, or a bevelled frame with the wall
		beyond it): the turn's corner, as with no wedge) */
		if (fminf(incident - wedge->n * pi, 2.0f * pi - incident) > WEDGE_INSIDE ||
			fminf(diffracted - wedge->n * pi, 2.0f * pi - diffracted) > WEDGE_INSIDE)
		{
			edge_gain(turn, before_length, after_length, gain);
			return;
		}
		incident = incident > wedge->n * pi ? (incident - wedge->n * pi < 2.0f * pi - incident ? wedge->n * pi : 0.0f)
			: incident;
		diffracted = diffracted > wedge->n * pi ?
			(diffracted - wedge->n * pi < 2.0f * pi - diffracted ? wedge->n * pi : 0.0f) : diffracted;
		cosine = dot(in, edge);
		skew = fmaxf(1.0f - cosine * cosine, 0.05f);
		wedge_gain(wedge->n, fminf(incident, diffracted), fmaxf(incident, diffracted), skew, before_length,
			after_length, gain);
		/* (lit: the sound straight past the edge with the diffracted wave
		against it, 1 - |D| / sqrt(L) near the boundary, as the shadow's
		side half the sound at it) */
		if (fabsf(diffracted - incident) <= pi)
		{
			/* (but a way that turns well round at the doorway's edge is not
			lit: the edge it turns at stands in the way, not this wedge) */
			if (turn > WEDGE_LIT_TURN)
			{
				edge_gain(turn, before_length, after_length, gain);
				return;
			}
			for (band = 0; band < ACOUSTIC_BANDS; band++)
				gain[band] = fmaxf(1.0f - gain[band], 0.5f);
		}
		return;
	}
	edge_gain(turn, before_length, after_length, gain);
}

/* ---------- a sound's path */

int acoustic_adaptive_rays = 0;
long acoustic_rays_traced = 0;
int acoustic_inhouse = 0;

/* the air's absorption, dB a metre, by band: ISO 9613-1 at 20 C, 50%
humidity, standard pressure, at 500 Hz, 2 kHz and 5 kHz (the mixer's high
frequency reference) */
static const float air_decibels[ACOUSTIC_BANDS] = { 0.00273f, 0.00989f, 0.04424f };

/* inhouse: the air of the map being played (acoustic_set_air), in place of
air_decibels while it is set */
static float air_map[ACOUSTIC_BANDS];
static int air_map_set = 0;

/* the air's absorption, dB a metre, at frequency (Hz), temperature
(Celsius) and relative humidity (percent), standard pressure: ISO 9613-1 */
float acoustic_air_decibels(float frequency, float celsius, float humidity)
{
	double t = 273.15 + celsius, t0 = 293.15, t01 = 273.16, f2 = (double)frequency * frequency;
	double saturation = pow(10.0, -6.8346 * pow(t01 / t, 1.261) + 4.6151);
	double h = humidity * saturation;
	double oxygen = 24.0 + 4.04e4 * h * (0.02 + h) / (0.391 + h);
	double nitrogen = pow(t / t0, -0.5) * (9.0 + 280.0 * h * exp(-4.170 * (pow(t / t0, -1.0 / 3.0) - 1.0)));

	return (float)(8.686 * f2 * (1.84e-11 * pow(t / t0, 0.5) + pow(t / t0, -2.5) *
		(0.01275 * exp(-2239.1 / t) / (oxygen + f2 / oxygen) + 0.1068 * exp(-3352.0 / t) / (nitrogen + f2 / nitrogen))));
}

/* inhouse: the map's air, Celsius and percent humidity (a humidity of 0 or
less: back to air_decibels); xbox and enhanced keep air_decibels */
void acoustic_set_air(float celsius, float humidity)
{
	static const float frequencies[ACOUSTIC_BANDS] = { 500.0f, 2000.0f, 5000.0f };
	int band;

	air_map_set = humidity > 0.0f;
	for (band = 0; band < ACOUSTIC_BANDS && air_map_set; band++)
		air_map[band] = acoustic_air_decibels(frequencies[band], celsius, humidity);
}

void acoustic_air(float distance, float air[ACOUSTIC_BANDS])
{
	float metres = distance * (343.0f / acoustic_speed_of_sound);
	float const *decibels = acoustic_inhouse && air_map_set ? air_map : air_decibels;
	int band;

	for (band = 0; band < ACOUSTIC_BANDS; band++)
		air[band] = powf(10.0f, -decibels[band] * fmaxf(metres, 0.0f) / 20.0f);
}

/* a point of the source for ray of ACOUSTIC_RAYS: "enhanced", on a sphere
of radius about it (a Fibonacci spiral); "inhouse", on the disc of radius
it shows the listener, square to the line between them (Vogel's
sunflower, each ray the same share of the disc's area) */
static void source_point(const float *source, float radius, const float *toward_source, int ray, float *point)
{
	/* (inhouse: a ray past ACOUSTIC_RAYS, the second sixteen of a graded
	path's thirty-two: the first's radii, turned half a circle) */
	float angle = 2.39996323f * (ray % ACOUSTIC_RAYS) + (ray >= ACOUSTIC_RAYS ? 3.14159265f : 0.0f);

	ray %= ACOUSTIC_RAYS;

	if (acoustic_inhouse)
	{
		float u[3], v[3], r = radius * sqrtf((ray + 0.5f) / ACOUSTIC_RAYS);
		float axis[3] = { 0.0f, 1.0f, 0.0f };
		int k;

		if (fabsf(toward_source[1]) > 0.9f)
		{
			axis[0] = 1.0f;
			axis[1] = 0.0f;
		}
		cross(toward_source, axis, u);
		normalize(u);
		cross(toward_source, u, v);
		for (k = 0; k < 3; k++)
			point[k] = source[k] + r * (cosf(angle) * u[k] + sinf(angle) * v[k]);
	}
	else
	{
		float z = 1.0f - 2.0f * (ray + 0.5f) / ACOUSTIC_RAYS, ring = sqrtf(1.0f - z * z);

		point[0] = source[0] + radius * ring * cosf(angle);
		point[1] = source[1] + radius * z;
		point[2] = source[2] + radius * ring * sinf(angle);
	}
}

/* ("inhouse") the shut doors a straight way crosses, each a quad across its
portal that the sound goes through as through thick metal (as Steam
Audio's door quads); the count. The cluster portals know a door is shut
(the way round avoids it), but the level's own triangles have no door in
them, so without this a sound behind a shut door was heard through the
doorway as if it were open */
int acoustic_doors_on = 1;

/* (survey #7) the share of a portal a moving door covers (0: none, or not
heard) */
static float portal_covered(const struct acoustic_scene *scene, int portal)
{
	float covered;

	if (!acoustic_doors_on || !scene->portal_covered || portal < 0 || portal >= scene->portal_count ||
		!scene->portals[portal].open)
		return 0.0f;
	covered = scene->portal_covered[portal];
	return covered < 0.0f ? 0.0f : covered > 1.0f ? 1.0f : covered;
}

static int shut_doors_crossed(const struct acoustic_scene *scene, const float from[3], const float to[3],
	float through[ACOUSTIC_BANDS])
{
	int n, band, crossed = 0;

	for (n = 0; n < scene->portal_count; n++)
	{
		const struct acoustic_portal *portal = &scene->portals[n];
		float normal[3], offset[3], line[3], near_side, far_side, along, s, t, covered = portal_covered(scene, n);
		int axis;

		/* (survey #7: an open portal a moving door covers part of: the door
		across its far side along u, from s = 1 - 2 covered to 1) */
		if (portal->open && covered <= 0.0f)
			continue;
		cross(portal->u, portal->v, normal);
		subtract(from, portal->centre, offset);
		near_side = dot(offset, normal);
		subtract(to, portal->centre, offset);
		far_side = dot(offset, normal);
		if ((near_side > 0.0f) == (far_side > 0.0f) || near_side == far_side)
			continue;
		along = near_side / (near_side - far_side);
		subtract(to, from, line);
		for (axis = 0; axis < 3; axis++)
			offset[axis] = from[axis] + line[axis] * along - portal->centre[axis];
		s = dot(offset, portal->u) / dot(portal->u, portal->u);
		t = dot(offset, portal->v) / dot(portal->v, portal->v);
		if (fabsf(s) > 1.0f || fabsf(t) > 1.0f || (portal->open && s < 1.0f - 2.0f * covered))
			continue;
		crossed++;
		for (band = 0; band < ACOUSTIC_BANDS; band++)
			through[band] *= acoustic_materials[ACOUSTIC_METAL_THICK].transmission[band];
	}
	return crossed;
}

/* ("inhouse", survey #5) over or round what stands between, where no
doorway leads: points raised above the line (or off to either side of it)
at its middle, a quarter and three quarters along, each twice the last
from a quarter of a unit, until the source and the listener both see one;
the nearest such found, closed in by halves to its edge. 1 found (point,
the two legs' lengths), 0 none within twice the straight way */
int acoustic_edges_on = 1;

void acoustic_reflection_departure(const float source[3], const float listener[3], const float arrival[3],
	float delay, float toward[3])
{
	float image[3], normal[3], middle[3], along, across, way = distance_between(source, listener) +
		delay * acoustic_speed_of_sound;
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		image[axis] = listener[axis] + arrival[axis] * way;
		normal[axis] = image[axis] - source[axis];
		middle[axis] = 0.5f * (image[axis] + source[axis]);
	}
	/* (the wall's point: where the listener's line to the image meets the
	plane, n . (listener + t (image - listener) - middle) = 0) */
	across = normal[0] * (image[0] - listener[0]) + normal[1] * (image[1] - listener[1]) +
		normal[2] * (image[2] - listener[2]);
	along = across != 0.0f ? (normal[0] * (middle[0] - listener[0]) + normal[1] * (middle[1] - listener[1]) +
		normal[2] * (middle[2] - listener[2])) / across : 0.0f;
	along = along < 0.0f ? 0.0f : along > 1.0f ? 1.0f : along;
	for (axis = 0; axis < 3; axis++)
		toward[axis] = listener[axis] + along * (image[axis] - listener[axis]) - source[axis];
}

void acoustic_directivity(int kind, const float forward[3], const float toward[3], float metres, float *low,
	float *high)
{
	/* (behind: speech 1.5 dB lower below 1 kHz and 10 above; a gun's blast
	4 and 9; to the side half that, (1 - cos) / 2) */
	static const float behind[3][2] = { { 0.0f, 0.0f }, { -1.5f, -10.0f }, { -4.0f, -9.0f } };
	float facing = sqrtf(forward[0] * forward[0] + forward[1] * forward[1] + forward[2] * forward[2]);
	float leaving = sqrtf(toward[0] * toward[0] + toward[1] * toward[1] + toward[2] * toward[2]), away, near;

	*low = 0.0f;
	*high = 0.0f;
	if (kind <= ACOUSTIC_DIRECTIVITY_NONE || kind > ACOUSTIC_DIRECTIVITY_WEAPON || facing < 0.5f || leaving <= 0.0f ||
		metres <= ACOUSTIC_DIRECTIVITY_NEAR)
		return;
	away = 0.5f * (1.0f - (forward[0] * toward[0] + forward[1] * toward[1] + forward[2] * toward[2]) / (facing * leaving));
	away = away < 0.0f ? 0.0f : away > 1.0f ? 1.0f : away;
	near = metres < 2.0f * ACOUSTIC_DIRECTIVITY_NEAR ? (metres - ACOUSTIC_DIRECTIVITY_NEAR) / ACOUSTIC_DIRECTIVITY_NEAR : 1.0f;
	*low = behind[kind][0] * away * near;
	*high = behind[kind][1] * away * near;
}

void acoustic_directivity_power(int kind, float metres, float *low, float *high)
{
	/* (acoustic_directivity's table; behind, dB at away = 1) */
	static const float behind[3][2] = { { 0.0f, 0.0f }, { -1.5f, -10.0f }, { -4.0f, -9.0f } };
	float near, at_back[2];
	int band;

	*low = 0.0f;
	*high = 0.0f;
	if (kind <= ACOUSTIC_DIRECTIVITY_NONE || kind > ACOUSTIC_DIRECTIVITY_WEAPON || metres <= ACOUSTIC_DIRECTIVITY_NEAR)
		return;
	near = metres < 2.0f * ACOUSTIC_DIRECTIVITY_NEAR ? (metres - ACOUSTIC_DIRECTIVITY_NEAR) / ACOUSTIC_DIRECTIVITY_NEAR : 1.0f;
	for (band = 0; band < 2; band++)
	{
		/* (B ln 10 / 10: the exponent's rate over a) */
		double rate = (double)(behind[kind][band] * near) * 0.230258509299;

		at_back[band] = rate < -1e-6 ? (float)(10.0 * log10(expm1(rate) / rate)) : 0.0f;
	}
	*low = at_back[0];
	*high = at_back[1];
}

void acoustic_underwater(int listener_under, int source_under, float *low, float *high, float *room,
	float *reflection, float *reflection_high)
{
	/* (the game's -12 dB with the listener under counted in: across from
	under, 6 more below; from above, all 18) */
	float game = listener_under ? ACOUSTIC_GAME_UNDERWATER_DIRECT : 0.0f;

	*low = *high = *room = *reflection = *reflection_high = 0.0f;
	if (listener_under && source_under)
		*high = ACOUSTIC_UNDERWATER_HIGH;
	else if (listener_under || source_under)
	{
		*low = ACOUSTIC_ACROSS_LOW - game;
		*high = ACOUSTIC_ACROSS_HIGH - game;
		*room = *low;
		*reflection = *low;
		*reflection_high = *high - *low;
	}
	if (listener_under)
	{
		*reflection += ACOUSTIC_UNDERWATER_REFLECTION;
		*reflection_high += ACOUSTIC_UNDERWATER_REFLECTION_HIGH;
	}
}

float acoustic_occluded_share(const struct acoustic_occluder *occluders, int count, const float source[3], float radius,
	const float listener[3])
{
	float toward_source[3], length;
	int ray, n, blocked = 0, used = 0;
	const struct acoustic_occluder *near[ACOUSTIC_OCCLUDERS];

	subtract(source, listener, toward_source);
	length = normalize(toward_source);
	if (length < 1e-3f || count <= 0)
		return 0.0f;
	/* (the bodies the line passes near, none holding either end: the
	listener's own vehicle, or the sound's) */
	for (n = 0; n < count && used < ACOUSTIC_OCCLUDERS; n++)
	{
		const struct acoustic_occluder *o = &occluders[n];
		float to_centre[3], along, side[3], reach = o->radius + radius;
		int k;

		if (o->radius <= 0.0f)
			continue;
		subtract(o->centre, listener, to_centre);
		if (dot(to_centre, to_centre) <= o->radius * o->radius)
			continue;
		subtract(o->centre, source, side);
		if (dot(side, side) <= o->radius * o->radius)
			continue;
		along = dot(to_centre, toward_source);
		if (along < -o->radius || along > length + o->radius)
			continue;
		for (k = 0; k < 3; k++)
			side[k] = to_centre[k] - along * toward_source[k];
		if (dot(side, side) > reach * reach)
			continue;
		near[used++] = o;
	}
	if (!used)
		return 0.0f;
	for (ray = 0; ray < ACOUSTIC_RAYS; ray++)
	{
		float point[3], line[3], span;

		source_point(source, radius, toward_source, ray, point);
		subtract(point, listener, line);
		span = normalize(line);
		for (n = 0; n < used; n++)
		{
			float to_centre[3], along, closest[3];
			int k;

			subtract(near[n]->centre, listener, to_centre);
			along = dot(to_centre, line);
			along = along < 0.0f ? 0.0f : along > span ? span : along;
			for (k = 0; k < 3; k++)
				closest[k] = to_centre[k] - along * line[k];
			if (dot(closest, closest) < near[n]->radius * near[n]->radius)
				break;
		}
		blocked += n < used;
	}
	return (float)blocked / ACOUSTIC_RAYS;
}

void acoustic_occluder_loss(float share, float *low, float *high)
{
	share = share < 0.0f ? 0.0f : share > 1.0f ? 1.0f : share;
	*low = ACOUSTIC_OCCLUDER_LOW * share;
	*high = ACOUSTIC_OCCLUDER_HIGH * share;
}

void acoustic_turbulence(float metres, float wind, double seconds, unsigned seed, float *low, float *high)
{
	/* (three slow sines a sound, their rates apart so they never line up,
	each phase its own from the seed; their sum within -3 to 3) */
	static const double rates[3] = { 0.23, 0.41, 0.67 };
	double sum = 0.0;
	float depth;
	int k;

	depth = (metres - ACOUSTIC_TURBULENCE_FROM) / (ACOUSTIC_TURBULENCE_FULL - ACOUSTIC_TURBULENCE_FROM);
	depth = depth < 0.0f ? 0.0f : depth > 1.0f ? 1.0f : depth;
	wind = wind < 0.0f ? 0.0f : wind > 1.0f ? 1.0f : wind;
	depth *= 0.5f + 0.5f * wind;
	for (k = 0; k < 3; k++)
	{
		seed = seed * 1664525u + 1013904223u;
		sum += sin(2.0 * 3.14159265358979 * (rates[k] * seconds + (double)(seed >> 8) / 16777216.0));
	}
	/* (fades only, 0 to the depth: the mixer holds a way's gain at 0 dB) */
	*low = (float)(-ACOUSTIC_TURBULENCE_LOW * depth * (1.0 - sum / 3.0) / 2.0);
	*high = (float)(-ACOUSTIC_TURBULENCE_HIGH * depth * (1.0 - sum / 3.0) / 2.0);
}

long acoustic_rain_mask(float metres, float rain, float loud)
{
	float far = (metres - ACOUSTIC_RAIN_MASK_FROM) / (ACOUSTIC_RAIN_MASK_FULL - ACOUSTIC_RAIN_MASK_FROM);

	far = far < 0.0f ? 0.0f : far > 1.0f ? 1.0f : far;
	rain = rain < 0.0f ? 0.0f : rain > 1.0f ? 1.0f : rain;
	loud = loud < 0.0f ? 0.0f : loud > 2.0f ? 2.0f : loud;
	return (long)(ACOUSTIC_RAIN_MASK_MB * far * rain * loud + 0.5f);
}

static int edge_over(const struct acoustic_scene *scene, const float *source, const float *listener, float *point,
	float *before, float *after)
{
	static const float alongs[3] = { 0.5f, 0.25f, 0.75f };
	float line[3], up[3] = { 0.0f, 0.0f, 0.0f }, side[3], ways[3][3], best = 0.0f, distance;
	int a, w, k, found = 0, segments = 0;

	subtract(listener, source, line);
	distance = sqrtf(dot(line, line));
	if (distance < 1e-3f)
		return 0;
	up[acoustic_up_axis == 1 ? 1 : 2] = 1.0f;
	cross(line, up, side);
	memcpy(ways[0], up, sizeof(up));
	if (normalize(side) < 1e-6f)
		return 0;
	memcpy(ways[1], side, sizeof(side));
	for (k = 0; k < 3; k++)
		ways[2][k] = -side[k];
	best = ACOUSTIC_EDGE_DETOUR_MOST * distance;
	for (a = 0; a < 3; a++)
	{
		for (w = 0; w < 3; w++)
		{
			float base[3], at[3], height, lowest = 0.0f;

			for (k = 0; k < 3; k++)
				base[k] = source[k] + alongs[a] * line[k];
			for (height = ACOUSTIC_EDGE_STEP; height <= ACOUSTIC_EDGE_HEIGHT_MOST && segments < ACOUSTIC_EDGE_SEGMENTS_MOST;
				lowest = height, height *= 2.0f)
			{
				float to_source[3], to_listener[3], length;
				int clear;

				for (k = 0; k < 3; k++)
					at[k] = base[k] + height * ways[w][k];
				subtract(at, source, to_source);
				subtract(listener, at, to_listener);
				length = sqrtf(dot(to_source, to_source)) + sqrtf(dot(to_listener, to_listener));
				if (length >= best)
					break;
				segments++;
				clear = !acoustic_segment(scene, source, at, 1, NULL);
				if (clear)
				{
					segments++;
					clear = !acoustic_segment(scene, at, listener, 1, NULL);
				}
				if (!clear)
					continue;
				/* (its edge between the last height blocked and this) */
				for (k = 0; k < 4; k++)
				{
					float middle = 0.5f * (lowest + height), there[3];
					int j;

					for (j = 0; j < 3; j++)
						there[j] = base[j] + middle * ways[w][j];
					segments += 2;
					if (!acoustic_segment(scene, source, there, 1, NULL) && !acoustic_segment(scene, there, listener, 1, NULL))
						height = middle;
					else
						lowest = middle;
				}
				for (k = 0; k < 3; k++)
					at[k] = base[k] + height * ways[w][k];
				subtract(at, source, to_source);
				subtract(listener, at, to_listener);
				*before = sqrtf(dot(to_source, to_source));
				*after = sqrtf(dot(to_listener, to_listener));
				best = *before + *after;
				memcpy(point, at, sizeof(at));
				found = 1;
				break;
			}
		}
	}
	return found;
}

void acoustic_propagate(const struct acoustic_scene *scene, const float source[3], float radius,
	const float listener[3], struct acoustic_path *path)
{
	acoustic_propagate_clusters(scene, source, acoustic_cluster_of(scene, source), radius, listener,
		acoustic_cluster_of(scene, listener), path);
}

void acoustic_propagate_clusters(const struct acoustic_scene *scene, const float source[3], int source_cluster,
	float radius, const float listener[3], int listener_cluster, struct acoustic_path *path)
{
	acoustic_propagate_clusters_lod(scene, source, source_cluster, radius, listener, listener_cluster, path, 0);
}

void acoustic_propagate_clusters_lod(const struct acoustic_scene *scene, const float source[3], int source_cluster,
	float radius, const float listener[3], int listener_cluster, struct acoustic_path *path, int lod)
{
	int same = source_cluster >= 0 && source_cluster == listener_cluster;
	float straight[3], distance, energy_direct = 0.0f, energy_around = 0.0f;
	float via[3];
	int ray, band, open = 0, edged = 0;

	memset(path, 0, sizeof(*path));
	path->first_portal = -1;
	subtract(source, listener, straight);
	distance = normalize(straight);
	memcpy(via, straight, sizeof(via));
	/* through what stands in the way: rays from points over the sound's
	size (a Fibonacci sphere) to the listener; adaptive, a ray in four
	first, and the rest only if those disagree (at an edge) */
	{
		int traced = 0, step, start, first_through_set = 0, agree = 1, stride = lod ? 2 : 1, whole = 0;
		float first_through[ACOUSTIC_BANDS] = { 0.0f, 0.0f, 0.0f };

		for (step = (acoustic_adaptive_rays ? 4 : 1) * stride, start = 0; start < step; start += stride)
		{
			for (ray = start; ray < ACOUSTIC_RAYS; ray += step)
			{
				float point[3], through[ACOUSTIC_BANDS], heard[ACOUSTIC_BANDS];
				int blocked;

				source_point(source, radius, straight, ray, point);
				/* ("inhouse") a sound's size does not reach through a wall:
				a point of it the sound itself cannot reach is heard from
				the sound's centre (Steam's volumetric samples are kept to
				the ones its source sees). And a shut door stands between
				two clusters only: in one, nothing does */
				if (acoustic_inhouse && acoustic_segment(scene, source, point, 1, NULL))
					memcpy(point, source, sizeof(point));
				blocked = acoustic_segment(scene, point, listener, 0, through);
				if (acoustic_inhouse && !blocked && !same && source_cluster >= 0 && listener_cluster >= 0)
					blocked += shut_doors_crossed(scene, point, listener, through);
				traced++;
				if (!blocked)
					open++;
				for (band = 0; band < ACOUSTIC_BANDS; band++)
				{
					heard[band] = !blocked ? 1.0f
						: same && through[band] < cluster_floor[band] ? cluster_floor[band] : through[band];
					path->direct[band] += heard[band];
					if (first_through_set && heard[band] != first_through[band])
						agree = 0;
					first_through[band] = first_through_set ? first_through[band] : heard[band];
				}
				first_through_set = 1;
			}
			if (start == 0 && step > 1 && agree)
			{
				/* the first quarter agree: the rest taken as the same */
				for (band = 0; band < ACOUSTIC_BANDS; band++)
					path->direct[band] = first_through[band] * ACOUSTIC_RAYS;
				open = open ? ACOUSTIC_RAYS : 0;
				whole = 1;
				break;
			}
		}
		/* (lod: every second ray traced, each counted twice) */
		if (stride > 1 && !whole)
		{
			for (band = 0; band < ACOUSTIC_BANDS; band++)
				path->direct[band] *= (float)stride;
			open *= stride;
		}
		/* (inhouse, round 7 step 5) a graded path (open a tenth to nine
		tenths: at an edge) traced again with as many rays more, the
		first's radii turned half a circle, so an edge's grading steps by
		a thirty-second, not a sixteenth; the share stays the rays' mean */
		path->open = (float)open / ACOUSTIC_RAYS;
		if (acoustic_inhouse && !lod && path->open >= 0.1f && path->open <= 0.9f)
		{
			float more[ACOUSTIC_BANDS] = { 0.0f, 0.0f, 0.0f };
			int more_open = 0;

			for (ray = ACOUSTIC_RAYS; ray < 2 * ACOUSTIC_RAYS; ray++)
			{
				float point[3], through[ACOUSTIC_BANDS];
				int blocked;

				source_point(source, radius, straight, ray, point);
				if (acoustic_segment(scene, source, point, 1, NULL))
					memcpy(point, source, sizeof(point));
				blocked = acoustic_segment(scene, point, listener, 0, through);
				if (!blocked && !same && source_cluster >= 0 && listener_cluster >= 0)
					blocked += shut_doors_crossed(scene, point, listener, through);
				traced++;
				if (!blocked)
					more_open++;
				for (band = 0; band < ACOUSTIC_BANDS; band++)
				{
					more[band] += !blocked ? 1.0f
						: same && through[band] < cluster_floor[band] ? cluster_floor[band] : through[band];
				}
			}
			path->open = (float)(open + more_open) / (2 * ACOUSTIC_RAYS);
			for (band = 0; band < ACOUSTIC_BANDS; band++)
				path->direct[band] = 0.5f * (path->direct[band] + more[band]);
		}
		acoustic_rays_traced += traced;
	}
	for (band = 0; band < ACOUSTIC_BANDS; band++)
		path->direct[band] /= ACOUSTIC_RAYS;
	/* around it through the portals: the shortest way, pulled taut through
	each doorway, losing high frequencies at each turn and as much as the
	longer way is quieter */
	if (!same && source_cluster >= 0 && listener_cluster >= 0 && open < ACOUSTIC_RAYS)
	{
		int route[ACOUSTIC_ROUTE_MAXIMUM], count, n, pass;
		float points[ACOUSTIC_ROUTE_MAXIMUM][3], route_length, travelled, loss[ACOUSTIC_BANDS] = { 0.0f, 0.0f, 0.0f };

		count = portal_route(scene, source, source_cluster, listener, listener_cluster, 1, route, &route_length);
		if (count > 0)
		{
			for (n = 0; n < count; n++)
				memcpy(points[n], scene->portals[route[n]].centre, sizeof(points[n]));
			for (pass = 0; pass < 8; pass++)
			{
				for (n = 0; n < count; n++)
				{
					portal_point(&scene->portals[route[n]], n ? points[n - 1] : source,
						n + 1 < count ? points[n + 1] : listener, points[n]);
				}
			}
			path->path_length = 0.0f;
			for (n = 0; n <= count; n++)
				path->path_length += distance_between(n ? points[n - 1] : source, n < count ? points[n] : listener);
			for (n = 0, travelled = 0.0f; n < count; n++)
			{
				const float *before = n ? points[n - 1] : source;
				float in[3], out[3], cosine, degrees;

				travelled += distance_between(before, points[n]);
				subtract(points[n], before, in);
				subtract(n + 1 < count ? points[n + 1] : listener, points[n], out);
				normalize(in);
				normalize(out);
				cosine = dot(in, out);
				cosine = cosine > 1.0f ? 1.0f : cosine < -1.0f ? -1.0f : cosine;
				degrees = acosf(cosine) * 57.2957795f;
				/* ("inhouse") a wedge's diffraction at each edge the way turns
				round (none where it passes the doorway straight), the unfolded
				way before and after it; "enhanced", a flat loss a degree */
				if (acoustic_inhouse && degrees > 0.5f && travelled > 1e-4f && path->path_length - travelled > 1e-4f)
				{
					float edge[ACOUSTIC_BANDS];

					portal_edge_gain(scene, route[n], points[n], before, n + 1 < count ? points[n + 1] : listener,
						degrees / 57.2957795f, travelled, path->path_length - travelled, edge);
					for (band = 0; band < ACOUSTIC_BANDS; band++)
						loss[band] -= 20.0f * log10f(fmaxf(edge[band], 1e-5f));
				}
				else if (!acoustic_inhouse)
				{
					for (band = 0; band < ACOUSTIC_BANDS; band++)
						loss[band] += bend_loss[band] * degrees;
				}
			}
			path->portals_crossed = count;
			path->first_portal = route[0];
			/* (survey #7: through a doorway a moving door covers part of, as
			much as its opening's area passes) */
			{
				float gap = 1.0f;

				for (n = 0; acoustic_inhouse && n < count; n++)
					gap *= sqrtf(1.0f - portal_covered(scene, route[n]));
				for (band = 0; band < ACOUSTIC_BANDS; band++)
				{
					float farther = path->path_length > distance && path->path_length > 0.0f ? distance / path->path_length : 1.0f;

					path->around[band] = (1.0f - path->open) * powf(10.0f, -loss[band] / 20.0f) * farther * gap;
				}
			}
			/* (heard from the doorway nearest the listener) */
			subtract(points[count - 1], listener, via);
			normalize(via);
		}
	}
	/* ("inhouse", survey #5) no doorway leading round: over the hill or the
	rock between, by its edge's diffraction (as at a doorway's), as much as
	the longer way is quieter */
	if (acoustic_inhouse && acoustic_edges_on && path->portals_crossed == 0 && path->open < 1.0f && scene->triangle_count > 0)
	{
		float point[3], before, after, in[3], out[3], cosine, edge[ACOUSTIC_BANDS], length;
		int route[ACOUSTIC_ROUTE_MAXIMUM];

		/* (none where a doorway leads, open or shut: a room's walls are
		heard through, its door round) */
		if ((same || source_cluster < 0 || listener_cluster < 0 ||
			portal_route(scene, source, source_cluster, listener, listener_cluster, 0, route, &length) == 0) &&
			edge_over(scene, source, listener, point, &before, &after) && before > 1e-4f && after > 1e-4f)
		{
			subtract(point, source, in);
			subtract(listener, point, out);
			normalize(in);
			normalize(out);
			cosine = dot(in, out);
			cosine = cosine > 1.0f ? 1.0f : cosine < -1.0f ? -1.0f : cosine;
			edge_gain(acosf(cosine), before, after, edge);
			for (band = 0; band < ACOUSTIC_BANDS; band++)
				path->around[band] = (1.0f - path->open) * edge[band] * distance / (before + after);
			path->path_length = before + after;
			edged = 1;
			subtract(point, listener, via);
			normalize(via);
		}
	}
	/* "inhouse": the air's share over each way's own length */
	if (acoustic_inhouse)
	{
		float air_straight[ACOUSTIC_BANDS], air_around[ACOUSTIC_BANDS];

		acoustic_air(distance, air_straight);
		acoustic_air(path->portals_crossed > 0 || edged ? path->path_length : distance, air_around);
		for (band = 0; band < ACOUSTIC_BANDS; band++)
		{
			path->direct[band] *= air_straight[band];
			path->around[band] *= air_around[band];
		}
	}
	for (band = 0; band < ACOUSTIC_BANDS; band++)
	{
		float gain = sqrtf(path->direct[band] * path->direct[band] + path->around[band] * path->around[band]);

		path->gain[band] = gain > 1.0f ? 1.0f : gain;
		energy_direct += path->direct[band] * path->direct[band];
		energy_around += path->around[band] * path->around[band];
	}
	for (band = 0; band < 3; band++)
		path->arrival[band] = energy_direct * straight[band] + energy_around * via[band];
	if (normalize(path->arrival) < 1e-9f)
		memcpy(path->arrival, straight, sizeof(path->arrival));
}

int acoustic_reflected_around(const struct acoustic_scene *scene, const float source[3], const float listener[3],
	const struct acoustic_room *source_room, const struct acoustic_path *path, struct acoustic_reflection *tap)
{
	const struct acoustic_portal *portal;
	float normal[3], in[3], out[3], straight[3], air[ACOUSTIC_BANDS];
	float metres = 343.0f / acoustic_speed_of_sound, area, before, after, distance, cosine_in, cosine_out;
	int band, raised = 0;

	if (!acoustic_inhouse || !source_room || source_room->absorption_area <= 0.0f || source_room->decay[1] <= 0.0f ||
		path->portals_crossed != 1 || path->first_portal < 0 || path->first_portal >= scene->portal_count ||
		path->open >= 1.0f)
		return 0;
	portal = &scene->portals[path->first_portal];
	cross(portal->u, portal->v, normal);
	area = 4.0f * normalize(normal);
	subtract(portal->centre, source, in);
	subtract(listener, portal->centre, out);
	before = normalize(in);
	after = normalize(out);
	subtract(source, listener, straight);
	distance = normalize(straight);
	if (area <= 0.0f || before < 1e-3f || after < 1e-3f)
		return 0;
	cosine_in = fabsf(dot(in, normal));
	cosine_out = fabsf(dot(out, normal));
	acoustic_air(before + after, air);
	for (band = 0; band < ACOUSTIC_BANDS; band++)
	{
		/* the share of the source's power through the doorway: straight
		from it, and from its room's diffuse field (the absorption area by
		band as the decay goes, A ~ 1 / T), the part of that early */
		double decay = source_room->decay[band] > 0.0f ? source_room->decay[band] : source_room->decay[1];
		double absorption_area = source_room->absorption_area * source_room->decay[1] / decay;
		double early = 1.0 - exp(-13.8155106 * ACOUSTIC_EARLY_SECONDS / decay);
		double through = area * cosine_in / (12.5663706 * before * before) +
			area * metres * metres / absorption_area * early;
		/* radiated by the doorway (I = P cos / pi d^2), over the free field
		at the straight distance (1 / 4 pi D^2); the edge's own diffraction
		(path->around) already heard, the rest of the floor a reflection */
		double ratio = through * 4.0 * cosine_out * distance * distance / (after * after) * air[band] * air[band] *
			(1.0f - path->open) * (1.0f - path->open);
		double rest = ratio - (double)path->around[band] * path->around[band];

		tap->gain[band] = rest > 0.0 ? (float)sqrt(rest < 1.0 ? rest : 1.0) : 0.0f;
		if (tap->gain[band] > 0.0f)
			raised = 1;
	}
	if (!raised)
		return 0;
	/* (heard from the doorway, as late as the way through it is long) */
	for (band = 0; band < 3; band++)
		tap->arrival[band] = -out[band];
	tap->delay = fmaxf(before + after - distance, 0.0f) / acoustic_speed_of_sound;
	return 1;
}

void acoustic_reflection_add(struct acoustic_reflection *reflections, int *count, int maximum,
	const struct acoustic_reflection *tap)
{
	int n, slot = *count;

	if (*count >= maximum)
	{
		/* (in the weakest one's place, if it is weaker) */
		slot = 0;
		for (n = 1; n < *count; n++)
		{
			if (reflections[n].gain[1] < reflections[slot].gain[1])
				slot = n;
		}
		if (reflections[slot].gain[1] >= tap->gain[1])
			return;
	}
	else
		(*count)++;
	reflections[slot] = *tap;
}

void acoustic_smooth(struct acoustic_voice *voice, const struct acoustic_path *path, float seconds)
{
	float alpha = voice->started ? 1.0f - expf(-seconds / SMOOTHING_SECONDS) : 1.0f;
	int band, axis;

	/* (the levels in decibels, so a fade is even to the ear) */
	for (band = 0; band < ACOUSTIC_BANDS; band++)
	{
		float from = logf(voice->started ? fmaxf(voice->gain[band], 1e-5f) : 1.0f);
		float to = logf(fmaxf(path->gain[band], 1e-5f));

		voice->gain[band] = voice->started ? expf(from + (to - from) * alpha) : path->gain[band];
	}
	for (axis = 0; axis < 3; axis++)
		voice->arrival[axis] = voice->started ? voice->arrival[axis] + (path->arrival[axis] - voice->arrival[axis]) * alpha :
			path->arrival[axis];
	if (normalize(voice->arrival) < 1e-9f)
		memcpy(voice->arrival, path->arrival, sizeof(voice->arrival));
	voice->started = 1;
}

static long millibels(float gain)
{
	long level;

	if (gain <= 1e-5f)
		return -10000;
	level = (long)(2000.0f * log10f(gain));
	return level < -10000 ? -10000 : level > 0 ? 0 : level;
}

void acoustic_levels(const struct acoustic_voice *voice, const float source[3], const float listener[3],
	long room, float place[3], long *direct, long *direct_hf, long *room_out)
{
	float distance = distance_between(source, listener);
	int axis;

	for (axis = 0; axis < 3; axis++)
		place[axis] = listener[axis] + voice->arrival[axis] * distance;
	*direct = millibels(voice->gain[0]);
	*direct_hf = millibels(voice->gain[2]);
	/* (the room send lowered as the Xbox's occlusion lowered it, its LF ratio
	of the middle band's loss) */
	*room_out = room + (long)(millibels(voice->gain[1]) * 0.2f);
	if (*room_out < -10000)
		*room_out = -10000;
}

/* ---------- the Xbox's */

void acoustic_xbox_obstruction(const struct acoustic_scene *scene, const float source[3], const float listener[3],
	float *obstruction, float *occlusion)
{
	int source_cluster = acoustic_cluster_of(scene, source), listener_cluster = acoustic_cluster_of(scene, listener);
	float distance = distance_between(source, listener);

	*obstruction = 0.6f;
	*occlusion = 1.0f;
	if (source_cluster >= 0 && listener_cluster >= 0)
	{
		/* the cluster sound distance (the map's, worked out when it was
		built, doors or not): here the way through the portals' centres */
		int route[ACOUSTIC_ROUTE_MAXIMUM], count = 0;
		float cluster_distance = 0.0f;

		if (source_cluster != listener_cluster)
		{
			count = portal_route(scene, source, source_cluster, listener, listener_cluster, 0, route, &cluster_distance);
			if (count < 0)
				cluster_distance = 256.0f;
		}
		if (cluster_distance < 256.0f)
		{
			/* (in the potentially visible set: here a cluster two portals away
			at most) */
			if (count <= 2)
			{
				*obstruction = 0.45f;
				if (!acoustic_segment(scene, listener, source, 1, NULL))
				{
					*obstruction = 0.0f;
					*occlusion = 0.0f;
				}
			}
			if (*obstruction != 0.0f)
			{
				float value = (1.0f - distance / (cluster_distance + distance)) * 1.4f;

				*occlusion = value < 0.0f ? 0.0f : value > 1.0f ? 1.0f : value;
			}
		}
	}
}
