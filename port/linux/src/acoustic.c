/*
ACOUSTIC.C

audio.propagation "enhanced" (prototype): acoustic.h says what it is.
*/

#include <math.h>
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
	}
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

/* a node over order[first, first + count), split at the median of the
longest axis of its triangles' centres down to four */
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
	if (count <= 4)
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
	if (!scene->node_count)
		return 0;
	subtract(to, from, direction);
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
			hits++;
			if (transmission)
			{
				for (band = 0; band < ACOUSTIC_BANDS; band++)
					transmission[band] *= acoustic_materials[triangle->material].transmission[band];
			}
			if (first_only)
				return hits;
		}
	}
	return hits;
}

int acoustic_nearest(const struct acoustic_scene *scene, const float from[3], const float to[3], float *fraction)
{
	int stack[64], depth = 0, nearest = -1, n;
	float direction[3], best = 2.0f;

	if (!scene->node_count)
		return -1;
	subtract(to, from, direction);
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

#define REFLECTION_PROBES ACOUSTIC_WALL_PROBES

float acoustic_speed_of_sound = 343.0f;
float acoustic_reflection_range = 30.0f;

/* the planes of the walls round the listener, from probes evenly over the
sphere (a Fibonacci spiral) to acoustic_reflection_range, one per plane */
static int reflection_planes(const struct acoustic_scene *scene, const float listener[3], struct acoustic_wall *planes)
{
	int count = 0, n, m;

	for (n = 0; n < REFLECTION_PROBES; n++)
	{
		float z = 1.0f - (2.0f * n + 1.0f) / REFLECTION_PROBES, r = sqrtf(fmaxf(0.0f, 1.0f - z * z));
		float angle = 2.39996323f * n, to[3], fraction;
		const struct acoustic_triangle *triangle;
		int index, same = 0;

		to[0] = listener[0] + acoustic_reflection_range * r * cosf(angle);
		to[1] = listener[1] + acoustic_reflection_range * r * sinf(angle);
		to[2] = listener[2] + acoustic_reflection_range * z;
		index = acoustic_nearest(scene, listener, to, &fraction);
		if (index < 0)
			continue;
		triangle = &scene->triangles[index];
		for (m = 0; m < count && !same; m++)
		{
			same = dot(planes[m].normal, triangle->normal) > 0.999f &&
				fabsf(dot(planes[m].normal, triangle->a) - planes[m].offset) < 0.05f;
		}
		if (same)
			continue;
		memcpy(planes[count].normal, triangle->normal, sizeof(planes[count].normal));
		planes[count].offset = dot(triangle->normal, triangle->a);
		planes[count].triangle = index;
		count++;
	}
	return count;
}

void acoustic_listener_walls(const struct acoustic_scene *scene, const float listener[3], struct acoustic_walls *walls)
{
	memcpy(walls->listener, listener, sizeof(walls->listener));
	walls->count = reflection_planes(scene, listener, walls->walls);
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
		float image[3], point[3], along[3], fraction, length, t;
		struct acoustic_reflection found;
		int hit, slot;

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
		hit = acoustic_nearest(scene, listener, image, &fraction);
		if (hit < 0 || fabsf(dot(scene->triangles[hit].normal, plane->normal) - 1.0f) > 0.001f ||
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
			found.gain[band] = direct / length * reflectance[scene->triangles[hit].material][band];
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
	double travelled = 0.0, absorbed[ACOUSTIC_BANDS] = { 0.0, 0.0, 0.0 };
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
		float angle = 2.39996323f * ray, from[3], direction[3];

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
			if (hit < 0)
			{
				escapes++;
				break;
			}
			wall = &scene->triangles[hit];
			hits++;
			travelled += fraction * far;
			for (band = 0; band < ACOUSTIC_BANDS; band++)
				absorbed[band] += 1.0f - reflectance[wall->material][band];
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
	for (band = 0; band < ACOUSTIC_BANDS; band++)
	{
		/* (Eyring: T = 0.161 V / (-S ln(1 - a) + 4 m V), V / S the mean free
		path over 4; an escape is a bounce that takes it all) */
		double alpha = hits + escapes ? (absorbed[band] + escapes) / (hits + escapes) : 1.0;
		double loss = -log(fmax(1.0 - alpha, 1e-6)) + air_absorption[band] * room->mean_free_path;

		room->absorption[band] = (float)alpha;
		room->decay[band] = hits ? (float)(0.161 * room->mean_free_path / 4.0 / loss) : 0.0f;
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

/* the fewest-length way through the portals from a point in one cluster to
a point in another (by the portals' centres; open ones only if
open_only): the portals from the source's side in route (at most
ACOUSTIC_ROUTE_MAXIMUM), their number, or -1 for none; its length by the
centres in route_length. Dijkstra's over the portals, each joined to the
others of the two clusters it joins */
static int portal_route(const struct acoustic_scene *scene, const float *from, int from_cluster, const float *to,
	int to_cluster, int open_only, int *route, float *route_length)
{
	int count = scene->portal_count, n, m, last = -1, heap_size = 0, list_count, side;
	float last_length = 1e30f, *best;
	int *previous, *heap;
	unsigned char *done;
	const int *list;

	if (!count)
		return -1;
	best = malloc(count * sizeof(*best));
	previous = malloc(count * sizeof(*previous));
	heap = malloc((4 * count + 1) * sizeof(*heap));
	done = calloc(count, 1);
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
	free(best);
	free(previous);
	free(heap);
	free(done);
	return n;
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

/* ---------- a sound's path */

int acoustic_adaptive_rays = 0;
long acoustic_rays_traced = 0;

void acoustic_propagate(const struct acoustic_scene *scene, const float source[3], float radius,
	const float listener[3], struct acoustic_path *path)
{
	acoustic_propagate_clusters(scene, source, acoustic_cluster_of(scene, source), radius, listener,
		acoustic_cluster_of(scene, listener), path);
}

void acoustic_propagate_clusters(const struct acoustic_scene *scene, const float source[3], int source_cluster,
	float radius, const float listener[3], int listener_cluster, struct acoustic_path *path)
{
	int same = source_cluster >= 0 && source_cluster == listener_cluster;
	float straight[3], distance, energy_direct = 0.0f, energy_around = 0.0f;
	float via[3];
	int ray, band, open = 0;

	memset(path, 0, sizeof(*path));
	subtract(source, listener, straight);
	distance = normalize(straight);
	memcpy(via, straight, sizeof(via));
	/* through what stands in the way: rays from points over the sound's
	size (a Fibonacci sphere) to the listener; adaptive, a ray in four
	first, and the rest only if those disagree (at an edge) */
	{
		int traced = 0, step, start, first_through_set = 0, agree = 1;
		float first_through[ACOUSTIC_BANDS] = { 0.0f, 0.0f, 0.0f };

		for (step = acoustic_adaptive_rays ? 4 : 1, start = 0; start < step; start++)
		{
			for (ray = start; ray < ACOUSTIC_RAYS; ray += step)
			{
				float z = 1.0f - 2.0f * (ray + 0.5f) / ACOUSTIC_RAYS, ring = sqrtf(1.0f - z * z);
				float angle = 2.39996323f * ray, point[3], through[ACOUSTIC_BANDS], heard[ACOUSTIC_BANDS];
				int blocked;

				point[0] = source[0] + radius * ring * cosf(angle);
				point[1] = source[1] + radius * z;
				point[2] = source[2] + radius * ring * sinf(angle);
				blocked = acoustic_segment(scene, point, listener, 0, through);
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
				break;
			}
		}
		acoustic_rays_traced += traced;
	}
	path->open = (float)open / ACOUSTIC_RAYS;
	for (band = 0; band < ACOUSTIC_BANDS; band++)
		path->direct[band] /= ACOUSTIC_RAYS;
	/* around it through the portals: the shortest way, pulled taut through
	each doorway, losing high frequencies at each turn and as much as the
	longer way is quieter */
	if (!same && source_cluster >= 0 && listener_cluster >= 0 && open < ACOUSTIC_RAYS)
	{
		int route[ACOUSTIC_ROUTE_MAXIMUM], count, n, pass;
		float points[ACOUSTIC_ROUTE_MAXIMUM][3], route_length, loss[ACOUSTIC_BANDS] = { 0.0f, 0.0f, 0.0f };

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
			{
				const float *before = n ? points[n - 1] : source, *after = n < count ? points[n] : listener;

				path->path_length += distance_between(before, after);
				if (n < count)
				{
					float in[3], out[3], cosine, degrees;

					subtract(points[n], before, in);
					subtract(n + 1 < count ? points[n + 1] : listener, points[n], out);
					normalize(in);
					normalize(out);
					cosine = dot(in, out);
					cosine = cosine > 1.0f ? 1.0f : cosine < -1.0f ? -1.0f : cosine;
					degrees = acosf(cosine) * 57.2957795f;
					for (band = 0; band < ACOUSTIC_BANDS; band++)
						loss[band] += bend_loss[band] * degrees;
				}
			}
			path->portals_crossed = count;
			for (band = 0; band < ACOUSTIC_BANDS; band++)
			{
				float farther = path->path_length > distance && path->path_length > 0.0f ? distance / path->path_length : 1.0f;

				path->around[band] = (1.0f - path->open) * powf(10.0f, -loss[band] / 20.0f) * farther;
			}
			/* (heard from the doorway nearest the listener) */
			subtract(points[count - 1], listener, via);
			normalize(via);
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
