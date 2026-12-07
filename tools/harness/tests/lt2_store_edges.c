/* lt2's bake's edges (port/linux/vulkan/xgpu_vulkan_rt.c's rt_store_edges, read by lt/lt2_bake_stitch.comp): each
triangle's edge joined to the one across it where the surface goes on smoothly, by its welded corners' places. */

#include "harness.h"

#include <math.h>
#include <stdint.h>

#include "decls.inc"
#include "under_test.inc"

/* normals packed as the hit table's (octahedral, two snorm16s): +z, +x, +y, -z */
#define UP 0x00000000u
#define EAST 0x00007FFFu
#define NORTH 0x7FFF0000u

static uint32_t positions[64 * 3], attributes[64 * 6], corners[64 * 3], edges[64 * 3];
static uint32_t vertex_count, triangle_count;

static uint32_t vertex(float x, float y, float z, uint32_t normal)
{
	float p[3];

	p[0] = x;
	p[1] = y;
	p[2] = z;
	memcpy(positions + vertex_count * 3u, p, sizeof(p));
	memset(attributes + vertex_count * 6u, 0, 6 * sizeof(uint32_t));
	attributes[vertex_count * 6u + 2u] = normal;
	return vertex_count++;
}

static uint32_t triangle(uint32_t a, uint32_t b, uint32_t c)
{
	corners[triangle_count * 3u] = a;
	corners[triangle_count * 3u + 1u] = b;
	corners[triangle_count * 3u + 2u] = c;
	return triangle_count++;
}

static void start(void)
{
	vertex_count = triangle_count = 0;
}

static int64_t stitch(void)
{
	return rt_store_edges(corners, positions, attributes, triangle_count, edges);
}

/* the edge of triangle t from its corner k: the triangle across, its edge, whether it runs the same way */
static int across(uint32_t t, uint32_t k, uint32_t *other, uint32_t *edge, int *same)
{
	uint32_t word = edges[t * 3u + k];

	if (word == RT_STORE_EDGE_NONE)
		return 0;
	*other = word >> 3;
	*edge = word & 3u;
	*same = (int)((word >> 2) & 1u);
	return 1;
}

/* a flat quad of two triangles wound alike, its diagonal's two vertices split (other lightmap coordinates): one
edge stitched, both ways, running opposite ways; the rest borders */
static void case_split(void)
{
	uint32_t a, b, c, d, b2, d2, t0, t1, other, edge;
	int same;

	start();
	a = vertex(0, 0, 0, UP);
	b = vertex(1, 0, 0, UP);
	d = vertex(0, 1, 0, UP);
	b2 = vertex(1, 0, 0, UP);
	c = vertex(1, 1, 0, UP);
	d2 = vertex(0, 1, 0, UP);
	t0 = triangle(a, b, d);
	t1 = triangle(b2, c, d2);
	CHECK(stitch() == 1, "edges stitched");
	/* (t0's edge 1, b to d; t1's edge 2, d2 to b2) */
	CHECK(across(t0, 1, &other, &edge, &same) && other == t1 && edge == 2 && !same, "t0's diagonal: %u %u %d", other,
		edge, same);
	CHECK(across(t1, 2, &other, &edge, &same) && other == t0 && edge == 1 && !same, "t1's diagonal: %u %u %d", other,
		edge, same);
	CHECK(edges[t0 * 3u] == RT_STORE_EDGE_NONE && edges[t0 * 3u + 2u] == RT_STORE_EDGE_NONE &&
		edges[t1 * 3u] == RT_STORE_EDGE_NONE && edges[t1 * 3u + 1u] == RT_STORE_EDGE_NONE, "the borders");
}

/* the same quad with one triangle wound the other way: its edge runs the same way */
static void case_winding(void)
{
	uint32_t a, b, c, d, t0, t1, other, edge;
	int same;

	start();
	a = vertex(0, 0, 0, UP);
	b = vertex(1, 0, 0, UP);
	d = vertex(0, 1, 0, UP);
	c = vertex(1, 1, 0, UP);
	t0 = triangle(a, b, d);
	t1 = triangle(b, d, c);
	CHECK(stitch() == 1, "edges stitched");
	CHECK(across(t0, 1, &other, &edge, &same) && other == t1 && edge == 0 && same, "t0's diagonal: %u %u %d", other,
		edge, same);
}

/* a floor meeting a wall: a crease, by the faces' angle */
static void case_crease(void)
{
	uint32_t a, b, c, d;

	start();
	a = vertex(0, 0, 0, NORTH);
	b = vertex(1, 0, 0, NORTH);
	c = vertex(0, 1, 0, NORTH);
	d = vertex(0, 0, 1, NORTH);
	triangle(a, b, c);
	triangle(b, a, d);
	CHECK(stitch() == 0, "the corner stitched");
}

/* two coplanar triangles whose normals differ at one end of their edge (a hard edge the shading keeps) */
static void case_hard(void)
{
	uint32_t a, b, b2, c, d;

	start();
	a = vertex(0, 0, 0, UP);
	b = vertex(1, 0, 0, UP);
	b2 = vertex(1, 0, 0, EAST);
	c = vertex(0, 1, 0, UP);
	d = vertex(0, -1, 0, UP);
	triangle(a, b, c);
	triangle(b2, a, d);
	CHECK(stitch() == 0, "the hard edge stitched");
}

/* three triangles on one edge: none stitched there */
static void case_three(void)
{
	uint32_t a, b;

	start();
	a = vertex(0, 0, 0, UP);
	b = vertex(1, 0, 0, UP);
	triangle(a, b, vertex(0, 1, 0, UP));
	triangle(b, a, vertex(0, -1, 0, UP));
	triangle(b, a, vertex(0.5f, -1, 0.01f, UP));
	CHECK(stitch() == 0, "a shared edge stitched");
}

/* a fan of six about a vertex, each its own vertices (split as a lightmap's charts split them) with positions a
float's error apart: every spoke stitched, the walk about the centre comes round */
static void case_fan(void)
{
	uint32_t t, k, at = 0, corner = 0, cross = 0, steps;
	float jitter = 1.0e-6f;

	start();
	for (t = 0; t < 6; t++)
	{
		float a0 = (float)t * 1.0471976f, a1 = (float)(t + 1) * 1.0471976f;

		triangle(vertex(jitter * (float)t, 0, 0, UP), vertex(cosf(a0), sinf(a0), 0, UP),
			vertex(cosf(a1), sinf(a1), 0, UP));
	}
	CHECK(stitch() == 6, "spokes stitched");
	/* (as the kernel walks it: from triangle 0's corner 0 across its edge 0) */
	for (steps = 1; steps <= 6; steps++)
	{
		uint32_t other, edge, next_corner;
		int same, at_start;

		CHECK(across(at, cross, &other, &edge, &same), "the walk stopped at triangle %u", at);
		at_start = cross == corner;
		next_corner = (same ? at_start : !at_start) ? edge : (edge + 1u) % 3u;
		cross = edge == next_corner ? (next_corner + 2u) % 3u : next_corner;
		at = other;
		corner = next_corner;
		if (at == 0)
			break;
		CHECK(corner == 0, "triangle %u met at its corner %u", at, corner);
	}
	CHECK(at == 0 && corner == 0 && steps == 6, "came round in %u", steps);
	for (k = 0; k < 6; k++)
		CHECK(edges[k * 3u + 1u] == RT_STORE_EDGE_NONE, "the rim stitched");
}

int main(int argc, char **argv)
{
	if (argc < 2)
		return 2;
	if (!strcmp(argv[1], "split"))
		case_split();
	else if (!strcmp(argv[1], "winding"))
		case_winding();
	else if (!strcmp(argv[1], "crease"))
		case_crease();
	else if (!strcmp(argv[1], "hard"))
		case_hard();
	else if (!strcmp(argv[1], "three"))
		case_three();
	else if (!strcmp(argv[1], "fan"))
		case_fan();
	else
		return 2;
	return 0;
}
