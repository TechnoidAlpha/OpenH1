/*
XGPU_VULKAN_LT_FOG.C

The window's fog as the ray-traced lighting reads it (xgpu_vulkan_lt.h's
fog functions; lt/fog.glsl's struct Fog): the game's fog record
(xgpu_stream.h's FOG), or its fog constants and colours where a recording
has no record, the atmospheric fog's eye share, and the fog screen's depth
ramp, kept as the stream gives them and read by lt2's lit air and volume
(xgpu_vulkan_lt2_lights.c, xgpu_vulkan_lt2_volume.c). Render thread alone.
*/

#include "host.h"
#include "xgpu_vulkan_lt.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

static struct
{
	/* the window's fog constants (xgpu_vulkan_lt_fog_given), and its fogs'
	colours as its fog pass last gave them (8-bit r, g, b), and whether they
	have been (said once where not) */
	float constants[4][4];
	uint32_t colours[2];
	int colours_known, said;
	/* the game's fog record (lt/fog.glsl's three rows), which stands in for
	the constants and colours once one came */
	float recorded[3][4];
	int record;
	/* the record's share of the fog at Classic's brightness (0 lit) */
	float classic;
	/* the atmosphere dominant at the eye (0 or 1: xgpu_vulkan_lt_fog_eye_share) */
	float dominant;
	/* the fog screen's depth ramp (xgpu_vulkan_lt_fog_screen_ramp) */
	float screen[4];
} fog;

void xgpu_vulkan_lt_fog_given(const float constants[4][4])
{
	memcpy(fog.constants, constants, sizeof(fog.constants));
}

void xgpu_vulkan_lt_fog_eye_share(float share)
{
	fog.dominant = share >= 1.0f ? 1.0f : 0.0f;
}

void xgpu_vulkan_lt_fog_screen_ramp(const float ramp[4])
{
	memcpy(fog.screen, ramp, sizeof(fog.screen));
}

void xgpu_vulkan_lt_fog_colours(uint32_t atmospheric, uint32_t planar)
{
	fog.colours[0] = atmospheric & 0xffffffu;
	fog.colours[1] = planar & 0xffffffu;
	fog.colours_known = 1;
}

/* a fog colour (the tag's, 0 to 1) as 8-bit r, g, b, as the game's own
fog draws had it */
static uint32_t fog_colour(const float colour[4])
{
	uint32_t packed = 0;
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		float v = colour[axis] < 0.0f ? 0.0f : colour[axis] > 1.0f ? 1.0f : colour[axis];

		packed = packed << 8 | (uint32_t)(v * 255.0f + 0.5f);
	}
	return packed;
}

void xgpu_vulkan_lt_fog_record(const float plane[4], const float atmospheric[4], const float planar[4],
	const float colours[2][4], float classic)
{
	memcpy(fog.recorded[0], plane, sizeof(fog.recorded[0]));
	memcpy(fog.recorded[1], atmospheric, sizeof(fog.recorded[1]));
	fog.recorded[2][0] = planar[0];
	fog.recorded[2][1] = planar[1];
	fog.recorded[2][2] = (float)fog_colour(colours[0]);
	fog.recorded[2][3] = (float)fog_colour(colours[1]);
	fog.record = 1;
	fog.classic = classic >= 0.0f && classic <= 1.0f ? classic : 0.0f;
	/* (planar[2]: 1.0f clear, 2.0f atmosphere-dominant; 0.0f in older streams,
	which still deliver the eye share via xgpu_vulkan_lt_fog_eye_share) */
	if (planar[2] >= 0.5f)
		fog.dominant = planar[2] >= 1.5f ? 1.0f : 0.0f;
}

/* the fog's twelve numbers as lt/fog.glsl's struct Fog holds them, from
the window's fog constants (rasterizer_xbox.c's _rasterizer_window_fog:
c0 the view's axis over the atmospheric range and -(start + the eye's
distance along the axis) over it, c1 the plane's -n and d over the planar
depth, c2 the axis over the planar distance, c3 the atmospheric density,
the eye's planar share and the planar density, each clamped to [0, 1]) and
the eye (the view's, the game's camera's place); all zero (no fog) where
the constants hold no fog */
static void fog_rows(const float eye[3], float rows[3][4])
{
	const float (*c)[4] = (const float (*)[4])fog.constants;
	float atmospheric = sqrtf(c[0][0] * c[0][0] + c[0][1] * c[0][1] + c[0][2] * c[0][2]);
	float planar = sqrtf(c[1][0] * c[1][0] + c[1][1] * c[1][1] + c[1][2] * c[1][2]);
	float distance = sqrtf(c[2][0] * c[2][0] + c[2][1] * c[2][1] + c[2][2] * c[2][2]);
	float range, depth, along;
	int axis;

	memset(rows, 0, sizeof(float) * 12);
	/* (the game's own record, where the stream sends it: exact, this
	frame's colours) */
	if (fog.record)
	{
		memcpy(rows, fog.recorded, sizeof(fog.recorded));
		if (rows[1][2] <= 0.0f && rows[2][1] <= 0.0f)
			memset(rows, 0, sizeof(float) * 12);
		return;
	}
	if (!(atmospheric > 0.0f) || !(planar > 0.0f) || !(distance > 0.0f) || (c[3][0] <= 0.0f && c[3][2] <= 0.0f))
		return;
	range = 1.0f / atmospheric;
	depth = 1.0f / planar;
	along = 0.0f;
	for (axis = 0; axis < 3; axis++)
	{
		along += eye[axis] * c[0][axis] * range;
		rows[0][axis] = -c[1][axis] * depth;
	}
	rows[0][3] = c[1][3] * depth;
	rows[1][0] = -c[0][3] * range - along;
	rows[1][1] = rows[1][0] + range;
	rows[1][2] = c[3][0];
	rows[1][3] = depth;
	rows[2][0] = 1.0f / distance;
	rows[2][1] = c[3][2];
	rows[2][2] = (float)fog.colours[0];
	rows[2][3] = (float)fog.colours[1];
	if (!fog.colours_known && !fog.said)
	{
		fog.said = 1;
		host_logf(HOST_LOG_WARN, "vulkan: ray-traced lighting: the fog's colours not given yet (the game's fog pass "
			"not seen): the fog scatters no light until they are");
	}
}

int xgpu_vulkan_lt_fog_now(const float eye[3], float now[4][4])
{
	memset(now[3], 0, sizeof(now[3]));
	fog_rows(eye, (float (*)[4])now);
	now[3][0] = fog.dominant;
	now[3][1] = fog.record ? 1.0f - fog.classic : 1.0f;
	return now[1][2] > 0.0f || now[2][1] > 0.0f;
}

void xgpu_vulkan_lt_fog_screen_now(float ramp[4])
{
	memcpy(ramp, fog.screen, sizeof(fog.screen));
}
