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

The frame's tests are kept as they come (each its word taken then:
xgpu_vulkan_visibility_counter_take) and traced together at the frame's end
(or when VISIBILITY_MOST wait), by one dispatch of
lt/lt2_visibility_rays.comp: a work group's row a test, a thread a ray,
through the frame's scene, with the slots and uniforms of the lt2 frame
drawn last in the submission (kept as lane I's draw entry runs; the kernel
reads the scene and its own two buffers), with lt2's shadow walk
(lt2_direct.glsl's lt2_through): opaque and alpha-tested surfaces hide the
point, transparent ones do not, the eye's own body and weapon are left out.
One dispatch, not one a test: a lamp-lit room's frame has tens of flares,
and a test's own dispatch cost about 10 microseconds and broke the game's
render pass. The tests are in a buffer of the host's (three in turn), put in
lane I's second buffer slot for the dispatch alone (the effects' spheres',
put back after: xgpu_vulkan_lt2_effects_slots); the counts' buffer
(xgpu_vulkan_visibility_counts) in its fourth.
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_effects.h"
#include "xgpu_vulkan_lt2_visibility.h"
#include "host.h"

#include <stdlib.h>
#include <string.h>

#define VISIBILITY_TESTS (LT2_BUFFER_OWN_EFFECTS + 1)
#define VISIBILITY_COUNTS (LT2_BUFFER_OWN_EFFECTS + 3)
#define VISIBILITY_GROUP 64u
/* the tests a dispatch traces (more waiting: the dispatch is made then),
and the buffers of them in turn */
#define VISIBILITY_MOST 256u
#define VISIBILITY_BUFFERS 3

/* a test as lt2_visibility_rays.comp reads it: the eye and the rectangle's
width, its first point and the counts' word, a pixel's step across and the
height, a pixel's step down */
struct visibility_test
{
	float eye[3];
	uint32_t width;
	float corner[3];
	uint32_t counter;
	float across[3];
	uint32_t height;
	float down[3];
	uint32_t pad;
};

static struct
{
	struct xgpu_vulkan_lt2_frame kept;
	uint64_t kept_serial;
	int kept_valid, said;
	/* (HALO_LT2_VISIBILITY_LOG=1: each test logged; 0 not read yet) */
	int log;
	/* the tests waiting, and the most rays one of them has */
	struct visibility_test tests[VISIBILITY_MOST];
	uint32_t count, most;
	struct xgpu_vulkan_buffer *buffers[VISIBILITY_BUFFERS];
	uint64_t used[VISIBILITY_BUFFERS];
} visibility;

void xgpu_vulkan_lt2_visibility_keep(const struct xgpu_vulkan_lt2_frame *frame)
{
	visibility.kept = *frame;
	visibility.kept_serial = xgpu_vulkan_serial();
	visibility.kept_valid = 1;
}

static int visibility_ready(void)
{
	return visibility.kept_valid && visibility.kept_serial == xgpu_vulkan_serial() && xgpu_vulkan_visibility_counts();
}

int xgpu_vulkan_lt2_visibility_rays(const struct xgpu_stream_visibility_rays *rays, uint32_t counter)
{
	struct visibility_test *test;
	uint32_t items = rays->width * rays->height;
	int flushed = 0;

	if (!visibility.log)
		visibility.log = getenv("HALO_LT2_VISIBILITY_LOG") && atoi(getenv("HALO_LT2_VISIBILITY_LOG")) > 0 ? 1 : -1;
	if (visibility.log > 0)
		host_logf(HOST_LOG_INFO, "vulkan: lt2 visibility: slot %u test %u, %ux%u rays from %.2f %.2f %.2f to %.2f %.2f "
			"%.2f (kept %d, its submission %s)", rays->slot, rays->test, rays->width, rays->height, rays->eye[0],
			rays->eye[1], rays->eye[2], rays->corner[0], rays->corner[1], rays->corner[2], visibility.kept_valid,
			visibility.kept_serial == xgpu_vulkan_serial() ? "this one" : "another");
	/* (none to trace them with: the test counts 0) */
	if (!items || !visibility_ready())
		return 0;
	if (visibility.count >= VISIBILITY_MOST)
		flushed = xgpu_vulkan_lt2_visibility_flush();
	test = &visibility.tests[visibility.count++];
	memcpy(test->eye, rays->eye, sizeof(test->eye));
	test->width = rays->width;
	memcpy(test->corner, rays->corner, sizeof(test->corner));
	test->counter = counter;
	memcpy(test->across, rays->across, sizeof(test->across));
	test->height = rays->height;
	memcpy(test->down, rays->down, sizeof(test->down));
	test->pad = 0;
	if (items > visibility.most)
		visibility.most = items;
	return flushed;
}

int xgpu_vulkan_lt2_visibility_flush(void)
{
	struct xgpu_vulkan_buffer *buffer = NULL;
	uint64_t completed = xgpu_vulkan_completed();
	uint32_t groups[3], own[4];
	int written = LT2_WRITES_BUFFER(VISIBILITY_COUNTS), drawn = 0, k;

	if (!visibility.count)
		return 0;
	/* (a buffer of the tests no work still reads) */
	for (k = 0; k < VISIBILITY_BUFFERS && !buffer; k++)
	{
		if (!visibility.buffers[k])
			visibility.buffers[k] = xgpu_vulkan_buffer_create(VISIBILITY_MOST * sizeof(struct visibility_test));
		if (visibility.buffers[k] && visibility.used[k] <= completed)
		{
			buffer = visibility.buffers[k];
			visibility.used[k] = xgpu_vulkan_serial();
		}
	}
	if (buffer && visibility_ready())
	{
		xgpu_vulkan_buffer_write(buffer, 0, visibility.tests, visibility.count * (uint32_t)sizeof(visibility.tests[0]),
			1);
		groups[0] = (visibility.most + VISIBILITY_GROUP - 1u) / VISIBILITY_GROUP;
		groups[1] = visibility.count;
		groups[2] = 1;
		memset(own, 0, sizeof(own));
		own[0] = visibility.count;
		xgpu_vulkan_pass_owner("LT2");
		xgpu_vulkan_lt2_set_buffer(&visibility.kept, VISIBILITY_TESTS, buffer);
		xgpu_vulkan_lt2_set_buffer(&visibility.kept, VISIBILITY_COUNTS, xgpu_vulkan_visibility_counts());
		drawn = xgpu_vulkan_lt2_dispatch(&visibility.kept, "lt2_visibility_rays.comp", groups, own, sizeof(own),
			&written, 1);
		/* (the effects' slots as their frame set them) */
		xgpu_vulkan_lt2_effects_slots(&visibility.kept);
		xgpu_vulkan_pass_owner(NULL);
		if (drawn && !visibility.said)
			host_logf(HOST_LOG_INFO, "vulkan: lt2: the glows' and lens flares' occlusion tests traced by lt2's walk");
		visibility.said |= drawn;
	}
	/* (those not traced count 0: their glows hidden) */
	visibility.count = visibility.most = 0;
	return drawn;
}
