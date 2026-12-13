/*
LT2_EFFECTS_CAPTURE.C

lt2's effects in reflections (xgpu_vulkan_lt2.h's lane I), the game's side.
Every effect the game draws (a particle's or a particle system's sprites, a
weapon's or a glow's, a contrail, lightning: a shader_effect's dynamic
geometry) is one transparent group, drawn by
rasterizer_xbox_transparent_geometry.c, which hands its geometry here just
before its draw. Its quads are taken into the world (a sprite's are in the
view's space, its group's inverse their way out, as the effect's vertex
shader takes them), each told how it turns toward another viewer than the
eye it was made for (xgpu_stream.h's XGPU_LT_EFFECT_FACING, _AXIAL, _FIXED),
and sent as an LT_EFFECTS record; the renderer takes the group's bitmap from
the draw that follows (its stage 0). Only what is drawn is read: nothing of
the game's state, so the simulation and the demos are as they were.

Sent with the ray-traced lighting on (the caller's lt_lights_pass_on;
HALO_LT2_EFFECTS=0 sends none).
*/

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "xgpu_stream.h"

/* the game's dynamic unlit vertex (rasterizer_geometry.h's
_rasterizer_vertex_type_dynamic_unlit: render_sprite.c's build_sprite_vertex,
render_contrails.c's contrail_vertex, lightning.c's lightning_vertex) */
#define LT2_EFFECTS_VERTEX_TYPE 6
struct lt2_effects_vertex
{
	float point[3];
	float uv[2];
	uint32_t colour;
};
_Static_assert(sizeof(struct lt2_effects_vertex) == 24, "the dynamic unlit vertex's size");

/* the caller's flags (rasterizer_xbox_transparent_geometry.c's) */
#define LT2_GROUP_LIT 1u
#define LT2_GROUP_CLAMP_U 2u
#define LT2_GROUP_CLAMP_V 4u
#define LT2_GROUP_FIRST_PERSON 8u

/* a quad parallel to the view's plane, or facing the eye: its normal within
this cosine of the view's axis or the line of sight; a quad turned about its
along axis toward the eye: its across axis within this cosine of square to
the line of sight or the view's axis */
#define LT2_FACING_COSINE 0.999f
/* the least a quad's half size over its distance from the eye (radians: a
pixel's half of a 1080p view 90 degrees wide) */
#define LT2_LEAST_ANGLE 0.0005f
#define LT2_AXIAL_COSINE 0.01f

static struct
{
	int wanted;
	int direct_wanted;
	struct xgpu_lt_effect quads[XGPU_STREAM_LT_EFFECTS_MOST];
} capture = { .wanted = -1, .direct_wanted = -1 };

static int lt2_effects_wanted(void)
{
	if (capture.wanted < 0)
	{
		const char *effects = getenv("HALO_LT2_EFFECTS");

		capture.wanted = !(effects && *effects && atoi(effects) == 0);
	}
	return capture.wanted;
}

int halo_lt2_effects_direct_wanted(void)
{
	if (!lt2_effects_wanted())
		return 0;
	if (capture.direct_wanted < 0)
	{
		const char *direct = getenv("HALO_LT2_EFFECTS_DIRECT");

		capture.direct_wanted = !(direct && *direct && atoi(direct) == 0);
	}
	return capture.direct_wanted;
}

void halo_lt2_effects_direct_submit(const void *quads, unsigned long count, const float eye[3],
	const void *texture_header)
{
	uint32_t header;

	if (!halo_lt2_effects_direct_wanted() || !quads || !count || !eye || !texture_header)
		return;
	header = (uint32_t)(uintptr_t)texture_header;
	if (!header)
		return;
	xgpu_backend_lt_effects_textured((const struct xgpu_lt_effect *)quads, count, eye, header);
}

static float lt2_dot(const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static float lt2_length(const float a[3])
{
	return sqrtf(lt2_dot(a, a));
}

static void lt2_cross(const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

/* a float as a half (round to nearest, the range clamped: a map's
coordinates and their changes) */
static uint32_t lt2_half(float value)
{
	uint32_t bits, sign, exponent, mantissa;

	if (!(value == value))
		return 0;
	if (value > 65504.0f)
		value = 65504.0f;
	if (value < -65504.0f)
		value = -65504.0f;
	memcpy(&bits, &value, sizeof(bits));
	sign = (bits >> 16) & 0x8000u;
	exponent = (bits >> 23) & 0xffu;
	mantissa = bits & 0x7fffffu;
	if (exponent < 103)
		return sign;
	if (exponent < 113)
	{
		/* (a subnormal half) */
		mantissa |= 0x800000u;
		return sign | ((mantissa >> (126 - exponent)) + ((mantissa >> (125 - exponent)) & 1u));
	}
	return sign + (((exponent - 112) << 10) | (mantissa >> 13)) + ((mantissa >> 12) & 1u);
}

static uint32_t lt2_halves(float low, float high)
{
	return lt2_half(low) | lt2_half(high) << 16;
}

/* a vertex's point in the world: the group's inverse (its rows: the view's
axes' world components and the eye; the identity for a group in the world) */
static void lt2_world(const float view_to_world[3][4], const float point[3], float out[3])
{
	int row;

	for (row = 0; row < 3; row++)
		out[row] = view_to_world[row][0] * point[0] + view_to_world[row][1] * point[1] +
			view_to_world[row][2] * point[2] + view_to_world[row][3];
}

/* the quad of corners a (s -1, t -1), b (s 1, t -1), c (s 1, t 1), d (s -1,
t 1) into the next of the quads; 0 where it is degenerate or none is left */
static int lt2_quad(int count, const struct lt2_effects_vertex *a, const struct lt2_effects_vertex *b,
	const struct lt2_effects_vertex *c, const struct lt2_effects_vertex *d, const float view_to_world[3][4],
	const float eye[3], const float forward[3], uint32_t flags)
{
	struct xgpu_lt_effect *quad = &capture.quads[count];
	float pa[3], pb[3], pc[3], pd[3], left[3], right[3], normal[3], sight[3];
	float along_length, across_length, left_length, right_length, normal_length, sight_length;
	float uv_middle[2], uv_along[2], uv_across[2];
	uint32_t kind = XGPU_LT_EFFECT_FIXED;
	int k;

	if (count >= (int)XGPU_STREAM_LT_EFFECTS_MOST)
		return 0;
	/* (a quad faded out at both ends is nothing under every
	blend function: its vertices' alpha scales what it adds and takes) */
	if (!(a->colour >> 24) && !(b->colour >> 24))
		return 0;
	lt2_world(view_to_world, a->point, pa);
	lt2_world(view_to_world, b->point, pb);
	lt2_world(view_to_world, c->point, pc);
	lt2_world(view_to_world, d->point, pd);
	for (k = 0; k < 3; k++)
	{
		quad->middle[k] = 0.25f * (pa[k] + pb[k] + pc[k] + pd[k]);
		quad->along[k] = 0.25f * ((pb[k] + pc[k]) - (pa[k] + pd[k]));
		left[k] = 0.5f * (pd[k] - pa[k]);
		right[k] = 0.5f * (pc[k] - pb[k]);
		quad->across[k] = 0.5f * (left[k] + right[k]);
		sight[k] = quad->middle[k] - eye[k];
	}
	along_length = lt2_length(quad->along);
	across_length = lt2_length(quad->across);
	left_length = lt2_length(left);
	right_length = lt2_length(right);
	if (!(along_length > 1.0e-5f) || !(across_length > 1.0e-5f) || !(left_length + right_length > 1.0e-5f))
		return 0;
	quad->taper = (right_length - left_length) / (right_length + left_length);
	lt2_cross(quad->along, quad->across, normal);
	normal_length = lt2_length(normal);
	sight_length = lt2_length(sight);
	if (!(normal_length > 1.0e-10f))
		return 0;
	/* (smaller than a pixel from the eye, it is smaller still in a flat or
	convex mirror, whose path to it is longer: a spark, a shell's glint far
	off, left out) */
	if ((along_length + across_length * (1.0f + fabsf(quad->taper))) < LT2_LEAST_ANGLE * sight_length)
		return 0;
	/* (how it turns: as the game made it toward this eye) */
	if (fabsf(lt2_dot(normal, forward)) > LT2_FACING_COSINE * normal_length * lt2_length(forward) ||
		(sight_length > 0.0f && fabsf(lt2_dot(normal, sight)) > LT2_FACING_COSINE * normal_length * sight_length))
		kind = XGPU_LT_EFFECT_FACING;
	else if ((sight_length > 0.0f &&
		fabsf(lt2_dot(quad->across, sight)) < LT2_AXIAL_COSINE * across_length * sight_length) ||
		fabsf(lt2_dot(quad->across, forward)) < LT2_AXIAL_COSINE * across_length * lt2_length(forward))
		kind = XGPU_LT_EFFECT_AXIAL;
	for (k = 0; k < 2; k++)
	{
		uv_middle[k] = 0.25f * (a->uv[k] + b->uv[k] + c->uv[k] + d->uv[k]);
		uv_along[k] = 0.25f * ((b->uv[k] + c->uv[k]) - (a->uv[k] + d->uv[k]));
		uv_across[k] = 0.25f * ((c->uv[k] + d->uv[k]) - (a->uv[k] + b->uv[k]));
	}
	quad->uv_middle = lt2_halves(uv_middle[0], uv_middle[1]);
	quad->uv_along = lt2_halves(uv_along[0], uv_along[1]);
	quad->uv_across = lt2_halves(uv_across[0], uv_across[1]);
	quad->colour[0] = a->colour;
	quad->colour[1] = b->colour;
	quad->flags = kind | flags;
	return 1;
}

/* the group's geometry: vertex_count dynamic unlit vertices; triangles
(three indices each, triangle_count of them) where it is indexed, else
vertices_per_primitive's (4: quads, 3: triangles, more: one strip of so
many); its blend function (_framebuffer_blend_function_*); the caller's
flags (LT2_GROUP_*); its inverse (the identity where its vertices are in
the world); the window's eye and its view's axis */
void halo_lt2_effects_group(const void *vertices, short vertex_type, long vertex_count, const short *triangles,
	long triangle_count, long vertices_per_primitive, short blend_function, unsigned long group_flags,
	const float view_to_world[3][4], const float eye[3], const float forward[3])
{
	const struct lt2_effects_vertex *v = vertices;
	uint32_t flags;
	long index;
	int count = 0;

	if (!lt2_effects_wanted() || !vertices || vertex_type != LT2_EFFECTS_VERTEX_TYPE || vertex_count <= 0 ||
		blend_function < 0 || blend_function > 7)
		return;
	flags = (uint32_t)blend_function << XGPU_LT_EFFECT_BLEND_SHIFT |
		(group_flags & LT2_GROUP_LIT ? XGPU_LT_EFFECT_LIT : 0) |
		(group_flags & LT2_GROUP_CLAMP_U ? XGPU_LT_EFFECT_CLAMP_U : 0) |
		(group_flags & LT2_GROUP_CLAMP_V ? XGPU_LT_EFFECT_CLAMP_V : 0) |
		(group_flags & LT2_GROUP_FIRST_PERSON ? XGPU_LT_EFFECT_FIRST_PERSON : 0);
	if (triangles || vertices_per_primitive == 3)
	{
		/* (triangles in pairs of a quad's halves, (a, b, c) and (c, b, d),
		as a contrail's: a, b at s -1, c, d at s 1; a triangle of no such
		pair left out) */
		for (index = 0; index + 1 < triangle_count; index++)
		{
			long first[3], second[3];
			int k;

			for (k = 0; k < 3; k++)
			{
				first[k] = triangles ? (unsigned short)triangles[3 * index + k] : 3 * index + k;
				second[k] = triangles ? (unsigned short)triangles[3 * index + 3 + k] : 3 * index + 3 + k;
			}
			if (second[0] != first[2] || second[1] != first[1])
				continue;
			if (first[0] >= vertex_count || first[1] >= vertex_count || first[2] >= vertex_count ||
				second[2] >= vertex_count)
				continue;
			count += lt2_quad(count, &v[first[0]], &v[first[2]], &v[second[2]], &v[first[1]], view_to_world, eye,
				forward, flags);
			index++;
		}
	}
	else if (vertices_per_primitive == 4)
	{
		for (index = 0; index + 3 < vertex_count; index += 4)
			count += lt2_quad(count, &v[index], &v[index + 1], &v[index + 2], &v[index + 3], view_to_world, eye,
				forward, flags);
	}
	else if (vertices_per_primitive > 4)
	{
		/* (a strip of pairs across it, as lightning's: 2k, 2k + 1 at s -1) */
		long last = vertices_per_primitive < vertex_count ? vertices_per_primitive : vertex_count;

		for (index = 0; index + 3 < last; index += 2)
			count += lt2_quad(count, &v[index], &v[index + 2], &v[index + 3], &v[index + 1], view_to_world, eye,
				forward, flags);
	}
	if (count)
		xgpu_backend_lt_effects(capture.quads, (unsigned long)count, eye);
}

/* ---------- the materials' names (port/linux/game/lt2_material_names.c) */

_Static_assert(sizeof(struct xgpu_lt_material_name) == 256, "a material's name's size, as the game's side has it");

/* count names (XGPU_STREAM_LT_MATERIAL_NAMES' form) sent, or (count 0)
every name forgotten: with the materials' evaluations, whatever the
lighting (the ray-traced lighting turned on later in a map finds them) */
void halo_lt2_material_names(const void *names, unsigned long count)
{
	xgpu_backend_lt_material_names(names, count);
}
