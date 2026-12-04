/* The ray-traced light pass's camera against the raster's (test_lt_camera.py): world points projected both ways, the
raster's (the game's projection, render_cameras.c's render_camera_build_frustum; rasterizer_set_frustum_z's matrix
as Direct3D applies it; d3d8_device.c's screen conversion constants and jittered viewport offset; xgpu_spirv.c's
conversion to Vulkan's clip space with its half pixel, y turned down; the viewport in the target's pixels,
d3d8_device.c's target_pixel) and the light pass's (render.c's camera through the window's corners, made the raster's
by xgpu_vulkan_lt.c's xgpu_vulkan_lt_drawn, a pixel's point found back as lt/camera.glsl's camera_screen finds it),
must land on the same pixel to within float precision, in x and in y. */

#include "harness.h"

#include <math.h>
#include <stdint.h>

/* (the game's types, as render_cameras.c's code reads them) */
typedef union { real n[2]; struct { real x, y; }; } test_point2d;
typedef union { real n[3]; struct { real i, j, k; }; } test_vector3d;
#define real_point2d test_point2d
#define real_vector3d test_vector3d
union rectangle2d { short v[4]; struct { short y0, x0, y1, x1; }; };
typedef union rectangle2d rectangle2d;
union real_rectangle2d { real n[4]; struct { real x0; real x1; real y0; real y1; }; };
typedef union real_rectangle2d real_rectangle2d;
struct render_camera { rectangle2d viewport_bounds, window_bounds; };
struct render_frustum { real projection_matrix[4][4]; boolean projection_valid; };

#include "under_test.inc"

static unsigned int seed = 12345u;

static double random_between(double low, double high)
{
	seed = seed * 1664525u + 1013904223u;
	return low + (high - low) * (double)(seed >> 8) / 16777216.0;
}

static double dot3(double const a[3], double const b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* one window: its game units' viewport and window bounds, the display's pixels a game unit, the frame's jitter (in
the target's pixels, x right, y down, as display.temporal_aa gives it) */
struct view
{
	short viewport[4], window[4]; /* (x0, y0, x1, y1) */
	float scale[2], jitter[2];
};

static void view_case(struct view const *view, char const *name)
{
	struct render_camera camera;
	struct render_frustum frustum;
	real_rectangle2d bounds;
	double half_width, half_height, center_x, center_y, tangent_half, m00, m11, m20, m21;
	double forward[3], up[3], right[3], eye[3], length, worst[2] = { 0.0, 0.0 };
	float pass_camera[4][4], conversion[2][4], viewport_scale[4], viewport_offset[4], drawn[4];
	int32_t corners[4], viewport[4];
	int axis, trial;

	memset(&camera, 0, sizeof(camera));
	camera.viewport_bounds.x0 = view->viewport[0];
	camera.viewport_bounds.y0 = view->viewport[1];
	camera.viewport_bounds.x1 = view->viewport[2];
	camera.viewport_bounds.y1 = view->viewport[3];
	camera.window_bounds.x0 = view->window[0];
	camera.window_bounds.y0 = view->window[1];
	camera.window_bounds.x1 = view->window[2];
	camera.window_bounds.y1 = view->window[3];
	/* the game's projection (render.c's render_window: the frustum's bounds, then render_camera_build_frustum's
	projection_matrix: x and y scales, the bounds' centre the offsets) */
	render_camera_build_frustum_bounds(&camera, &bounds);
	half_width = (bounds.x1 - bounds.x0) * 0.5;
	half_height = (bounds.y1 - bounds.y0) * 0.5;
	center_x = (bounds.x0 + bounds.x1) / half_width * -0.5;
	center_y = (bounds.y0 + bounds.y1) / half_height * -0.5;
	tangent_half = tan(70.0 * 3.14159265358979 / 180.0 * 0.5);
	m00 = 1.0 / (half_width / (view->viewport[3] - view->viewport[1]) * (view->viewport[2] - view->viewport[0]) *
		tangent_half);
	m11 = 1.0 / (tangent_half * half_height);
	m20 = -center_x;
	m21 = -center_y;
	memset(&frustum, 0, sizeof(frustum));
	frustum.projection_matrix[0][0] = (real)m00;
	frustum.projection_matrix[1][1] = (real)m11;
	frustum.projection_matrix[2][0] = (real)m20;
	frustum.projection_matrix[2][1] = (real)m21;
	frustum.projection_matrix[2][3] = -1.0f;
	frustum.projection_valid = TRUE;
	/* a frame: the view's x the right, y the up, -z the forward */
	for (axis = 0; axis < 3; axis++)
	{
		forward[axis] = random_between(-1.0, 1.0);
		up[axis] = random_between(-1.0, 1.0);
		eye[axis] = random_between(-50.0, 50.0);
	}
	length = sqrt(dot3(forward, forward));
	for (axis = 0; axis < 3; axis++)
		forward[axis] /= length;
	length = dot3(up, forward);
	for (axis = 0; axis < 3; axis++)
		up[axis] -= length * forward[axis];
	length = sqrt(dot3(up, up));
	for (axis = 0; axis < 3; axis++)
		up[axis] /= length;
	right[0] = forward[1] * up[2] - forward[2] * up[1];
	right[1] = forward[2] * up[0] - forward[0] * up[2];
	right[2] = forward[0] * up[1] - forward[1] * up[0];
	/* the light pass's camera, as render.c hands it on: the view vector at the screen's middle, and its change a unit
	of the screen's x and y (render_light_pass_view through the view's axes) */
	{
		real_point2d screen;
		real_vector3d middle, step;

		screen.x = 0.0f;
		screen.y = 0.0f;
		render_light_pass_view(&frustum, &screen, &middle);
		for (axis = 0; axis < 3; axis++)
		{
			pass_camera[0][axis] = (float)eye[axis];
			pass_camera[1][axis] = (float)(middle.i * right[axis] + middle.j * up[axis] - middle.k * forward[axis]);
		}
		for (int k = 0; k < 2; k++)
		{
			screen.x = k == 0 ? 1.0f : 0.0f;
			screen.y = k == 1 ? 1.0f : 0.0f;
			render_light_pass_view(&frustum, &screen, &step);
			for (axis = 0; axis < 3; axis++)
				pass_camera[2 + k][axis] = (float)((step.i - middle.i) * right[axis] + (step.j - middle.j) * up[axis] -
					(step.k - middle.k) * forward[axis]);
		}
		pass_camera[0][3] = 0.06f;
		pass_camera[1][3] = 1024.0f;
		pass_camera[2][3] = 0.0f;
		pass_camera[3][3] = 1.0f;
	}
	/* the window's corners in the target's pixels (d3d8_device.c's view_corners), the draws' viewport (its
	dynamic->viewport: x, y, width, height) */
	for (axis = 0; axis < 2; axis++)
	{
		corners[axis] = (int32_t)scaled_pixel(view->viewport[axis], view->scale[axis]);
		corners[axis + 2] = (int32_t)scaled_pixel(view->viewport[axis + 2], view->scale[axis]);
		viewport[axis] = (int32_t)scaled_pixel((float)view->viewport[axis], view->scale[axis]);
		viewport[axis + 2] = (int32_t)scaled_pixel((float)view->viewport[axis + 2], view->scale[axis]) - viewport[axis];
	}
	/* the screen conversion (d3d8_device.c's viewport_update_constants: c[-38] the scale, c[-37] the offset; the
	draws' viewport_offset less the jitter in the game's units, motion.jitter: draw_uniforms_update) */
	memset(conversion, 0, sizeof(conversion));
	memset(viewport_scale, 0, sizeof(viewport_scale));
	memset(viewport_offset, 0, sizeof(viewport_offset));
	viewport_scale[0] = (float)(view->viewport[2] - view->viewport[0]) * 0.5f;
	viewport_scale[1] = -(float)(view->viewport[3] - view->viewport[1]) * 0.5f;
	for (axis = 0; axis < 2; axis++)
	{
		float offset = (float)view->viewport[axis] + (float)(view->viewport[axis + 2] - view->viewport[axis]) * 0.5f;

		conversion[0][axis] = viewport_scale[axis];
		conversion[1][axis] = offset;
		viewport_offset[axis] = offset - view->jitter[axis] / view->scale[axis];
	}
	/* the light pass's camera made the raster's (xgpu_vulkan_stream.c, at the pre-pass's end) */
	xgpu_vulkan_lt_drawn(corners, (float const (*)[4])conversion, viewport_scale, viewport_offset, 0.0f, viewport,
		drawn);
	xgpu_vulkan_lt_drawn_camera(pass_camera, drawn);
	for (trial = 0; trial < 2000; trial++)
	{
		double ndc[2], view_point[3], point[3], clip[3], drawn_at[2], w[3], at[2];
		double c1[3], c2[3], c3[3], offset[2], axis_vector[3], along, depth = random_between(0.5, 200.0);

		/* a point in view: the game's normalized device coordinates (y up) at a depth, through the projection */
		ndc[0] = random_between(-0.98, 0.98);
		ndc[1] = random_between(-0.98, 0.98);
		view_point[2] = -depth;
		view_point[0] = (ndc[0] + m20) / m00 * depth;
		view_point[1] = (ndc[1] + m21) / m11 * depth;
		for (axis = 0; axis < 3; axis++)
			point[axis] = eye[axis] + view_point[0] * right[axis] + view_point[1] * up[axis] - view_point[2] *
				forward[axis];
		/* the raster: Direct3D's row vector times rasterizer_set_frustum_z's matrix (the view by the projection) */
		for (axis = 0; axis < 3; axis++)
			w[axis] = point[axis] - eye[axis];
		view_point[0] = dot3(w, right);
		view_point[1] = dot3(w, up);
		view_point[2] = -dot3(w, forward);
		clip[0] = m00 * view_point[0] + m20 * view_point[2];
		clip[1] = m11 * view_point[1] + m21 * view_point[2];
		clip[2] = -view_point[2];
		for (axis = 0; axis < 2; axis++)
		{
			/* the vertex program's screen position (c[-38], c[-37]), then xgpu_spirv.c's clip position: its half
			pixel (and screen_offset, 0 in a 3D view) less the draw's viewport_offset, over viewport_scale; Vulkan's
			y turned down; the viewport's pixels */
			double screen = clip[axis] / clip[2] * conversion[0][axis] + conversion[1][axis];
			double vulkan = (screen + 0.5 - viewport_offset[axis]) / viewport_scale[axis];

			if (axis == 1)
				vulkan = -vulkan;
			drawn_at[axis] = viewport[axis] + (vulkan + 1.0) * 0.5 * viewport[axis + 2];
		}
		/* the light pass: where the point is on its screen (lt/camera.glsl's camera_screen), as pixels */
		for (axis = 0; axis < 3; axis++)
		{
			c1[axis] = pass_camera[1][axis];
			c2[axis] = pass_camera[2][axis];
			c3[axis] = pass_camera[3][axis];
		}
		offset[0] = dot3(c1, c2) / dot3(c2, c2);
		offset[1] = dot3(c1, c3) / dot3(c3, c3);
		for (axis = 0; axis < 3; axis++)
		{
			axis_vector[axis] = c1[axis] - offset[0] * c2[axis] - offset[1] * c3[axis];
			w[axis] = point[axis] - pass_camera[0][axis];
		}
		along = dot3(w, axis_vector) / dot3(axis_vector, axis_vector);
		at[0] = dot3(w, c2) / dot3(c2, c2) / along - offset[0];
		at[1] = dot3(w, c3) / dot3(c3, c3) / along - offset[1];
		for (axis = 0; axis < 2; axis++)
		{
			double pixel = corners[axis] + (at[axis] + 1.0) * 0.5 * (corners[axis + 2] - corners[axis]);
			double error = fabs(pixel - drawn_at[axis]);

			if (error > worst[axis])
				worst[axis] = error;
		}
	}
	printf("%s: the light pass's pixel off the raster's by at most %.6f (x), %.6f (y)\n", name, worst[0], worst[1]);
	/* (float precision: the camera's floats, a part in ten million of the 4K window) */
	CHECK(worst[0] < 1.0e-3 && worst[1] < 1.0e-3, "%s: the light pass's pixel off the raster's by %.4f, %.4f", name,
		worst[0], worst[1]);
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";
	/* 3840x2160: the game's 852 by 480 units (d3d8_device.c's screen_mode_choose) */
	static struct view const whole = { { 0, 0, 852, 480 }, { 0, 0, 852, 480 }, { 3840.0f / 852.0f, 4.5f },
		{ 0.0f, 0.0f } };
	static struct view const jittered = { { 0, 0, 852, 480 }, { 0, 0, 852, 480 }, { 3840.0f / 852.0f, 4.5f },
		{ 0.3125f, -0.40625f } };
	/* a split screen's lower window, its viewport its window */
	static struct view const offset = { { 0, 240, 852, 480 }, { 0, 240, 852, 480 }, { 3840.0f / 852.0f, 4.5f },
		{ -0.21875f, 0.46875f } };
	/* 1920x1080 at display.render_scale 2/3 (a scale that rounds the corners) */
	/* a split screen's upper window within its safe frame (main.c's compute_window_bounds: the viewport to the
	screen's edge, the window inset 4 at the split): an off-centre frustum */
	static struct view const split = { { 0, 0, 852, 240 }, { 0, 0, 852, 236 }, { 3840.0f / 852.0f, 4.5f },
		{ 0.1875f, -0.3125f } };
	static struct view const rounded = { { 0, 0, 852, 480 }, { 0, 0, 852, 480 }, { 1280.0f / 852.0f, 1.5f },
		{ 0.125f, 0.25f } };

	CASE("whole")
		view_case(&whole, "whole");
	CASE("jittered")
		view_case(&jittered, "jittered");
	CASE("offset")
		view_case(&offset, "offset");
	CASE("rounded")
		view_case(&rounded, "rounded");
	CASE("split")
		view_case(&split, "split");
	return 0;
}
