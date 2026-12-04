/*
XGPU_VULKAN_LT2_VISIBILITY.C

lt2's visibility tests counted by rays. With the ray-traced lighting a
glow's or a lens flare's occlusion test is not drawn: the game sends it as
rays from the eye to its rectangle's points (xgpu_stream.h's
VISIBILITY_RAYS, rasterizer_widget_port_occlusion_rays), and the renderer
counts the rays nothing stops into the test's word of the visibility
counts, which the game reads back as a drawn test's count. The old pass
traced them with its light tree's kernel, after its own light was drawn;
lt2 draws none of that, so without this every test counted 0 and every
such glow was hidden.

Here each test is one dispatch of lt/lt2_visibility_rays.comp, a thread a
ray, through the scene of the lt2 frame drawn earlier in the submission
(kept as lane I's draw entry runs: its slots, uniforms and scene, valid
until its submission ends), with lt2's shadow walk (lt2_direct.glsl's
lt2_through): opaque and alpha-tested surfaces hide the point, transparent
ones do not, the eye's own body and weapon are left out. The counts' buffer
(xgpu_vulkan_visibility_counts) is put in lane I's fourth buffer slot.
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_visibility.h"
#include "host.h"

#include <stdlib.h>
#include <string.h>

#define VISIBILITY_COUNTS (LT2_BUFFER_OWN_EFFECTS + 3)
#define VISIBILITY_GROUP 64u

static struct
{
	struct xgpu_vulkan_lt2_frame kept;
	uint64_t kept_serial;
	int kept_valid, said;
	/* (HALO_LT2_VISIBILITY_LOG=1: each test logged; 0 not read yet) */
	int log;
} visibility;

void xgpu_vulkan_lt2_visibility_keep(const struct xgpu_vulkan_lt2_frame *frame)
{
	visibility.kept = *frame;
	visibility.kept_serial = xgpu_vulkan_serial();
	visibility.kept_valid = 1;
}

int xgpu_vulkan_lt2_visibility_rays(const struct xgpu_stream_visibility_rays *rays, uint32_t counter)
{
	struct xgpu_vulkan_buffer *counts = xgpu_vulkan_visibility_counts();
	uint32_t items = rays->width * rays->height, groups[3];
	float own[4][4];
	int written = LT2_WRITES_BUFFER(VISIBILITY_COUNTS), drawn;

	if (!visibility.log)
		visibility.log = getenv("HALO_LT2_VISIBILITY_LOG") && atoi(getenv("HALO_LT2_VISIBILITY_LOG")) > 0 ? 1 : -1;
	if (visibility.log > 0)
		host_logf(HOST_LOG_INFO, "vulkan: lt2 visibility: slot %u test %u, %ux%u rays from %.2f %.2f %.2f to %.2f %.2f "
			"%.2f (kept %d, its submission %s)", rays->slot, rays->test, rays->width, rays->height, rays->eye[0],
			rays->eye[1], rays->eye[2], rays->corner[0], rays->corner[1], rays->corner[2], visibility.kept_valid,
			visibility.kept_serial == xgpu_vulkan_serial() ? "this one" : "another");
	if (!items || !counts || !visibility.kept_valid || visibility.kept_serial != xgpu_vulkan_serial())
		return 0;
	/* (the test, as lt2_visibility_rays.comp's own has it) */
	memcpy(own[0], rays->eye, sizeof(rays->eye));
	memcpy(&own[0][3], &rays->width, sizeof(rays->width));
	memcpy(own[1], rays->corner, sizeof(rays->corner));
	memcpy(&own[1][3], &counter, sizeof(counter));
	memcpy(own[2], rays->across, sizeof(rays->across));
	memcpy(&own[2][3], &rays->height, sizeof(rays->height));
	memcpy(own[3], rays->down, sizeof(rays->down));
	own[3][3] = 0.0f;
	groups[0] = (items + VISIBILITY_GROUP - 1u) / VISIBILITY_GROUP;
	groups[1] = groups[2] = 1;
	xgpu_vulkan_pass_owner("LT2");
	xgpu_vulkan_lt2_set_buffer(&visibility.kept, VISIBILITY_COUNTS, counts);
	drawn = xgpu_vulkan_lt2_dispatch(&visibility.kept, "lt2_visibility_rays.comp", groups, own, sizeof(own), &written,
		1);
	xgpu_vulkan_pass_owner(NULL);
	if (drawn && !visibility.said)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the glows' and lens flares' occlusion tests traced by lt2's walk");
	visibility.said |= drawn;
	return drawn;
}
