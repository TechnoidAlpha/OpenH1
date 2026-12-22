/*
DRAW_BOUNDS.C

The part of a view that a pass over the level can change.

A dynamic light and an object's shadow are drawn onto the level as the
level's own surfaces, whole: every surface the light's sphere or the
shadow's volume touches (structure_render.c). A surface of the level is
often many times the size of the light or the shadow on it, and what the
pass draws beyond them changes nothing: the light's distance attenuation
and the shadow's map are sampled by their border there, which adds no light
and takes none away. Those pixels are still shaded and blended, and in a
fight, where every plasma bolt is a light and every body casts a shadow,
they were a quarter of a Raspberry Pi 5's frame.

So the pass says what it is bounded by (the light's reach as a cube, the
shadow's volume as a box, a glass or water group's mesh as a box) and its
draws are scissored to the box's place in the view (halo_draw_bounds,
port/linux/src/d3d8_device.c): the pixels drawn are the same ones, only
fewer are shaded. A box that crosses behind the eye's plane has its 12
edges clipped to w = DRAW_BOUNDS_NEAREST_CORNER so its screen-space bounds
stay tight instead of falling back to the whole viewport; only when the eye
itself lies inside (or within DRAW_BOUNDS_NEAREST_CORNER of) the box is the
pass drawn unbounded.
*/

#include "cseries.h"
#include "math/real_math.h"
#include "draw_bounds.h"
#include "rasterizer/rasterizer.h"
#include "render/render_cameras.h"

/* ---------- constants */

enum
{
	NUMBER_OF_BOX_CORNERS = 8,
	NUMBER_OF_BOX_EDGES = 12
};

enum
{
	/* (the rasterizer's files' own, each: rasterizer_xbox.c) */
	_rasterizer_target_render_primary = 0
};

/* how near the eye's plane a corner of a box may be for its place in the
view to bound anything (the projection's w, world units) */
#define DRAW_BOUNDS_NEAREST_CORNER 0.001f

/* extra viewport-unit margin when a box is clipped against the near plane,
guarding against floating-point rounding near w = DRAW_BOUNDS_NEAREST_CORNER */
#define DRAW_BOUNDS_NEAR_CLIP_MARGIN 2.0

/* ---------- private code */

/* the 12 edges of an axis-aligned corner index cube: pairs differing by 1 bit
(bit 0: forward, bit 1: left, bit 2: up) */
static short const draw_bounds_box_edges[NUMBER_OF_BOX_EDGES][2] =
{
	{ 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 },
	{ 0, 2 }, { 1, 3 }, { 4, 6 }, { 5, 7 },
	{ 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }
};

static boolean draw_bounds_finite(
	double value)
{
	return value > -1.0e30 && value < 1.0e30;
}

static void draw_bounds_cross3(
	double const a[3],
	double const b[3],
	double out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static double draw_bounds_dot3(
	double const a[3],
	double const b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* returns TRUE iff the view-space eye (0, 0, 0) is strictly outside the
oriented box (vc + u0*vf + u1*vl + u2*vu, u_a in [low[a], high[a]]) by more
than eps in Euclidean view-space distance; degenerate bases return FALSE */
static boolean draw_bounds_eye_outside_box(
	double const vc[3],
	double const vf[3],
	double const vl[3],
	double const vu[3],
	real const low[3],
	real const high[3],
	double eps)
{
	double c[3][3];
	double det;
	double det_sq;
	double eps_sq;
	short axis;

	draw_bounds_cross3(vl, vu, c[0]);
	draw_bounds_cross3(vu, vf, c[1]);
	draw_bounds_cross3(vf, vl, c[2]);
	det = draw_bounds_dot3(vf, c[0]);
	det_sq = det * det;
	if (!(det_sq > 1.0e-12))
		return FALSE;

	eps_sq = eps * eps;
	for (axis = 0; axis < 3; axis++)
	{
		double const u = -draw_bounds_dot3(vc, c[axis]) / det;
		double gap = 0.0;

		if (u < (double)low[axis])
			gap = (double)low[axis] - u;
		else if (u > (double)high[axis])
			gap = u - (double)high[axis];
		if (gap > 0.0)
		{
			double const c_len_sq = draw_bounds_dot3(c[axis], c[axis]);

			if (gap * gap * det_sq > eps_sq * c_len_sq)
				return TRUE;
		}
	}

	return FALSE;
}

static void draw_bounds_expand(
	double x,
	double y,
	boolean *has_point,
	double *min_x,
	double *min_y,
	double *max_x,
	double *max_y)
{
	if (!*has_point)
	{
		*min_x = *max_x = x;
		*min_y = *max_y = y;
		*has_point = TRUE;
	}
	else
	{
		if (x < *min_x)
			*min_x = x;
		if (y < *min_y)
			*min_y = y;
		if (x > *max_x)
			*max_x = x;
		if (y > *max_y)
			*max_y = y;
	}
}

/* ---------- public code */

void draw_bounds_box(
	real_point3d const *centre,
	real_vector3d const *forward,
	real_vector3d const *left,
	real_vector3d const *up,
	real const low[3],
	real const high[3])
{
	real const width = (real)(global_window_parameters.camera.viewport_bounds.x1 -
		global_window_parameters.camera.viewport_bounds.x0);
	real const height = (real)(global_window_parameters.camera.viewport_bounds.y1 -
		global_window_parameters.camera.viewport_bounds.y0);
	real_matrix4x3 const *wv = &global_window_parameters.frustum.world_to_view;
	double const scale = (double)wv->scale;
	double const near_w = (double)DRAW_BOUNDS_NEAREST_CORNER;
	double vc[3], vf[3], vl[3], vu[3];
	double cx[NUMBER_OF_BOX_CORNERS];
	double cy[NUMBER_OF_BOX_CORNERS];
	double w[NUMBER_OF_BOX_CORNERS];
	double min_x = 0.0, min_y = 0.0, max_x = 0.0, max_y = 0.0;
	boolean has_point = FALSE;
	float rectangle[4];
	short front_count = 0;
	short corner;

	/* (the window's view of the world alone, not a mirror's: the others
	are drawn through projections of their own) */
	if (global_window_parameters.rasterizer_target != _rasterizer_target_render_primary ||
		global_window_parameters.camera.mirrored ||
		!(width > 0.0f) || !(height > 0.0f) ||
		!(low[0] <= high[0]) || !(low[1] <= high[1]) || !(low[2] <= high[2]))
	{
		halo_draw_bounds(NULL);
		return;
	}

	vc[0] = scale * ((double)wv->forward.i * (double)centre->x + (double)wv->left.i * (double)centre->y +
		(double)wv->up.i * (double)centre->z) + (double)wv->position.x;
	vc[1] = scale * ((double)wv->forward.j * (double)centre->x + (double)wv->left.j * (double)centre->y +
		(double)wv->up.j * (double)centre->z) + (double)wv->position.y;
	vc[2] = scale * ((double)wv->forward.k * (double)centre->x + (double)wv->left.k * (double)centre->y +
		(double)wv->up.k * (double)centre->z) + (double)wv->position.z;

	vf[0] = scale * ((double)wv->forward.i * (double)forward->i + (double)wv->left.i * (double)forward->j +
		(double)wv->up.i * (double)forward->k);
	vf[1] = scale * ((double)wv->forward.j * (double)forward->i + (double)wv->left.j * (double)forward->j +
		(double)wv->up.j * (double)forward->k);
	vf[2] = scale * ((double)wv->forward.k * (double)forward->i + (double)wv->left.k * (double)forward->j +
		(double)wv->up.k * (double)forward->k);

	vl[0] = scale * ((double)wv->forward.i * (double)left->i + (double)wv->left.i * (double)left->j +
		(double)wv->up.i * (double)left->k);
	vl[1] = scale * ((double)wv->forward.j * (double)left->i + (double)wv->left.j * (double)left->j +
		(double)wv->up.j * (double)left->k);
	vl[2] = scale * ((double)wv->forward.k * (double)left->i + (double)wv->left.k * (double)left->j +
		(double)wv->up.k * (double)left->k);

	vu[0] = scale * ((double)wv->forward.i * (double)up->i + (double)wv->left.i * (double)up->j +
		(double)wv->up.i * (double)up->k);
	vu[1] = scale * ((double)wv->forward.j * (double)up->i + (double)wv->left.j * (double)up->j +
		(double)wv->up.j * (double)up->k);
	vu[2] = scale * ((double)wv->forward.k * (double)up->i + (double)wv->left.k * (double)up->j +
		(double)wv->up.k * (double)up->k);

	for (corner = 0; corner < NUMBER_OF_BOX_CORNERS; corner++)
	{
		double const along_forward = (double)((corner & 1) ? high[0] : low[0]);
		double const along_left = (double)((corner & 2) ? high[1] : low[1]);
		double const along_up = (double)((corner & 4) ? high[2] : low[2]);
		double const vx = vc[0] + vf[0] * along_forward + vl[0] * along_left + vu[0] * along_up;
		double const vy = vc[1] + vf[1] * along_forward + vl[1] * along_left + vu[1] * along_up;
		double const vz = vc[2] + vf[2] * along_forward + vl[2] * along_left + vu[2] * along_up;

		cx[corner] =
			(double)global_window_parameters.frustum.projection_matrix[0][0] * vx +
			(double)global_window_parameters.frustum.projection_matrix[1][0] * vy +
			(double)global_window_parameters.frustum.projection_matrix[2][0] * vz +
			(double)global_window_parameters.frustum.projection_matrix[3][0];
		cy[corner] =
			(double)global_window_parameters.frustum.projection_matrix[0][1] * vx +
			(double)global_window_parameters.frustum.projection_matrix[1][1] * vy +
			(double)global_window_parameters.frustum.projection_matrix[2][1] * vz +
			(double)global_window_parameters.frustum.projection_matrix[3][1];
		w[corner] =
			(double)global_window_parameters.frustum.projection_matrix[0][3] * vx +
			(double)global_window_parameters.frustum.projection_matrix[1][3] * vy +
			(double)global_window_parameters.frustum.projection_matrix[2][3] * vz +
			(double)global_window_parameters.frustum.projection_matrix[3][3];
		if (!draw_bounds_finite(cx[corner]) || !draw_bounds_finite(cy[corner]) || !draw_bounds_finite(w[corner]))
		{
			halo_draw_bounds(NULL);
			return;
		}
		if (w[corner] > near_w)
			front_count++;
	}

	if (front_count == NUMBER_OF_BOX_CORNERS)
	{
		/* Case 1: all 8 corners strictly in front of the near plane */
		for (corner = 0; corner < NUMBER_OF_BOX_CORNERS; corner++)
		{
			/* (the viewport's pixels from its left and top, by their edges; as
			rasterizer_project_billboard has a point's, by their middles) */
			double const x = (cx[corner] / w[corner] + 1.0) * (double)width * 0.5;
			double const y = (1.0 - cy[corner] / w[corner]) * (double)height * 0.5;

			draw_bounds_expand(x, y, &has_point, &min_x, &min_y, &max_x, &max_y);
		}
		/* guard a degenerate edge-on plane inside the viewport from falsely
		collapsing to empty before d3d8_device.c applies its pixel margin */
		if (has_point)
		{
			if (max_x == min_x)
			{
				min_x -= 0.5;
				max_x += 0.5;
			}
			if (max_y == min_y)
			{
				min_y -= 0.5;
				max_y += 0.5;
			}
		}
	}
	else
	{
		/* At least one corner is at or behind w = near_w. Verify the camera's
		hardware near plane is not closer than near_w and the eye itself is
		strictly outside the oriented box before clipping. */
		if (!(global_window_parameters.frustum.z_near >= DRAW_BOUNDS_NEAREST_CORNER) ||
			!draw_bounds_eye_outside_box(vc, vf, vl, vu, low, high, near_w))
		{
			halo_draw_bounds(NULL);
			return;
		}

		if (front_count == 0)
		{
			/* Case 2: all 8 corners behind the near plane (and eye outside box);
			d3d8_device.c collapses an empty rectangle cleanly to a 1x1 scissor */
			rectangle[0] = 0.0f;
			rectangle[1] = 0.0f;
			rectangle[2] = 0.0f;
			rectangle[3] = 0.0f;
			halo_draw_bounds(rectangle);
			return;
		}
		else
		{
			/* Case 3: mixed corners; project every vertex of the convex
			polytope (box intersected with w >= near_w): corners with w > near_w
			plus intersections of the 12 box edges with w = near_w */
			short edge;

			for (corner = 0; corner < NUMBER_OF_BOX_CORNERS; corner++)
			{
				if (w[corner] > near_w)
				{
					double const x = (cx[corner] / w[corner] + 1.0) * (double)width * 0.5;
					double const y = (1.0 - cy[corner] / w[corner]) * (double)height * 0.5;

					draw_bounds_expand(x, y, &has_point, &min_x, &min_y, &max_x, &max_y);
				}
			}
			for (edge = 0; edge < NUMBER_OF_BOX_EDGES; edge++)
			{
				short const a = draw_bounds_box_edges[edge][0];
				short const b = draw_bounds_box_edges[edge][1];
				boolean const a_front = w[a] > near_w;
				boolean const b_front = w[b] > near_w;

				if (a_front != b_front)
				{
					double const t = (near_w - w[a]) / (w[b] - w[a]);
					double const icx = cx[a] + t * (cx[b] - cx[a]);
					double const icy = cy[a] + t * (cy[b] - cy[a]);
					double const x = (icx / near_w + 1.0) * (double)width * 0.5;
					double const y = (1.0 - icy / near_w) * (double)height * 0.5;

					draw_bounds_expand(x, y, &has_point, &min_x, &min_y, &max_x, &max_y);
				}
			}
			if (!has_point)
			{
				halo_draw_bounds(NULL);
				return;
			}
			min_x -= DRAW_BOUNDS_NEAR_CLIP_MARGIN;
			min_y -= DRAW_BOUNDS_NEAR_CLIP_MARGIN;
			max_x += DRAW_BOUNDS_NEAR_CLIP_MARGIN;
			max_y += DRAW_BOUNDS_NEAR_CLIP_MARGIN;
		}
	}

	/* (the part of it in the viewport and a pixel around it, which the
	front end's own placing of the pixels may still bring in: none, if the
	right is not past the left or the bottom past the top) */
	if (min_x < -1.0)
		min_x = -1.0;
	if (min_y < -1.0)
		min_y = -1.0;
	if (max_x > (double)width + 1.0)
		max_x = (double)width + 1.0;
	if (max_y > (double)height + 1.0)
		max_y = (double)height + 1.0;
	if (!has_point || max_x <= min_x || max_y <= min_y)
	{
		rectangle[0] = 0.0f;
		rectangle[1] = 0.0f;
		rectangle[2] = 0.0f;
		rectangle[3] = 0.0f;
	}
	else
	{
		rectangle[0] = (float)min_x;
		rectangle[1] = (float)min_y;
		rectangle[2] = (float)max_x;
		rectangle[3] = (float)max_y;
	}
	halo_draw_bounds(rectangle);

	return;
}

void draw_bounds_cube(
	real_point3d const *centre,
	real half_width)
{
	real low[3];
	real high[3];

	low[0] = low[1] = low[2] = -half_width;
	high[0] = high[1] = high[2] = half_width;
	draw_bounds_box(centre, global_forward3d, global_left3d, global_up3d, low, high);

	return;
}

void draw_bounds_none(
	void)
{
	halo_draw_bounds(NULL);

	return;
}
