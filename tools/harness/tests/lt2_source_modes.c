/* PT source preparation exercised with a recording GPU and a pending hybrid cache read. */
#include "harness.h"
#include <stdint.h>

#include "decls.inc"

enum { LT2_BAKE_NONE, LT2_BAKE_WAITING, LT2_BAKE_STARTING, LT2_BAKE_BAKING, LT2_BAKE_WHOLE };
enum { LT2_BUFFER_OWN_STILL = 4, LT2_LANE_LIGHTS = 2 };
#define LT2_WRITES_BUFFER(slot) (slot)
struct xgpu_vulkan_buffer { int retired; };
static struct fake_common { uint32_t lane[3][4]; } common;
struct xgpu_vulkan_lt2_frame
{
	struct xgpu_vulkan_buffer *bound;
	struct fake_common *common;
	int lights;
};
static struct
{
	struct xgpu_vulkan_buffer *texels, *texels_shown, *list, *lamps_shown, *lamps;
	int sources_only, state, ready, shown, shown_held, seed, differ, list_mode, refreeze, save_pending, audit_pending;
	int boxes_count, boxes_all, holding, letting, hold_whole, hold_scene_waits, have_lattice;
	int sources_settled_logged, lamp_written;
	const char *sources_how;
	uint32_t room, texels_most, texels_bytes, audit_at, near_room, triangles, lamps_bytes, lamp_count;
	char audit_dir[2];
	int present, lamps_uploaded, glows_measured, object_glows_measured, loading;
	uint64_t made, inputs, near_made, near_wanted, grid_generation, hold_dropped, light_waited;
	uint64_t hold_asked, hold_began, hold_moved, hold_said, letting_asked;
	double hold_done, hold_most, steady, waited, audit_lattice;
	unsigned count, samples, pass;
} bake;
static struct xgpu_vulkan_buffer buffers[5];
static int have_inputs, near_ok, measurements, pt_wavefront;
static unsigned rendered_frames;
static uint64_t serial_now, completed;
static int allocated, fail_at;
static struct xgpu_vulkan_buffer allocations[32];
static uint64_t xgpu_vulkan_serial(void) { return serial_now; }
static uint64_t xgpu_vulkan_completed(void) { return completed; }
static int xgpu_vulkan_pt_wavefront(void) { return pt_wavefront; }
static int xgpu_vulkan_pt_sources_only(void) { return bake.sources_only; }
static void xgpu_vulkan_buffer_async_hint(int hint) { (void)hint; }
static int xgpu_vulkan_lt2_copy(struct xgpu_vulkan_lt2_frame *f, struct xgpu_vulkan_buffer *src,
	struct xgpu_vulkan_buffer *dst, uint32_t bytes)
{
	(void)f; (void)src; (void)dst; (void)bytes;
	return 1;
}
static struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_buffer(uint32_t bytes)
{
	CHECK(bytes && allocated < 32, "unexpected allocation");
	allocated++;
	return allocated == fail_at ? NULL : &allocations[allocated - 1];
}
static uint64_t lt2_bake_now(void) { return 1000000000ull; }
static unsigned xgpu_vulkan_lt2_whole_frames(void) { return rendered_frames; }
static int xgpu_vulkan_lt2_reflect_scale_pending(void) { return 0; }
static double lt2_bake_done(void) { return 0; }
static void lt2_bake_settings(void) {}
static int lt2_bake_writer_free(void)
{
	CHECK(!bake.sources_only, "PT load waited for a hybrid file writer");
	return 1;
}
#define host_logf(...) ((void)0)
static void lt2_bake_read_stop(void) { bake.loading = 0; }
static void xgpu_vulkan_lt2_buffer_free(struct xgpu_vulkan_buffer *b) { if (b) b->retired++; }
static int lt2_bake_inputs_whole(void) { return have_inputs; }
static void xgpu_vulkan_lt2_set_buffer(struct xgpu_vulkan_lt2_frame *f, int slot, struct xgpu_vulkan_buffer *b)
{
	CHECK(slot == LT2_BUFFER_OWN_STILL + 1 || slot == LT2_BUFFER_OWN_STILL + 2, "unexpected lamp or job slot");
	f->bound = b;
}
static void lt2_bake_glows(struct xgpu_vulkan_lt2_frame *f) { (void)f; measurements++; }
static void lt2_bake_object_glows(struct xgpu_vulkan_lt2_frame *f) { (void)f; measurements++; }
static int lt2_bake_run(struct xgpu_vulkan_lt2_frame *f, const char *kernel, uint32_t first, uint32_t count,
	uint32_t flags, uint32_t extra, int written)
{
	(void)first; (void)count; (void)flags; (void)extra; (void)written;
	if (!strcmp(kernel, "lt2_bake_near.comp"))
		CHECK(f->bound == bake.lamps && f->bound && !f->bound->retired, "local proposals must index the live table");
	return near_ok;
}
#include "under_test.inc"

static void test_switch(void)
{
	int i;

	bake.inputs = 7;
	bake.made = 42;
	bake.state = LT2_BAKE_WHOLE;
	bake.ready = bake.loading = bake.save_pending = bake.shown_held = bake.holding = 1;
	bake.near_wanted = bake.near_made = 8;
	bake.texels = &buffers[0];
	bake.texels_shown = &buffers[1];
	bake.list = &buffers[2];
	bake.lamps_shown = &buffers[3];
	bake.lamps = &buffers[4];
	bake.glows_measured = bake.object_glows_measured = 1;
	lt2_bake_mode(1);
	CHECK(bake.state == LT2_BAKE_WAITING && !bake.ready && !bake.loading && !bake.save_pending && !bake.shown_held &&
		!bake.holding, "PT entered with stale hybrid state");
	for (i = 0; i < 4; i++)
		CHECK(buffers[i].retired == 1, "hybrid buffer %d still retained", i);
	CHECK(bake.lamps == &buffers[4] && !buffers[4].retired && bake.glows_measured && bake.object_glows_measured,
		"measured emitters and their active buffer must survive the switch");
	CHECK(bake.inputs == 0 && bake.near_wanted == 9 && bake.grid_generation == 1, "PT retained hybrid lamp powers or generation");
	bake.inputs = 7;
	lt2_bake_mode(1);
	CHECK(bake.inputs == 7 && bake.near_wanted == 9 && bake.grid_generation == 1, "stable mode invalidated its source table");
	lt2_bake_mode(0);
	CHECK(!bake.sources_only && !xgpu_vulkan_lt2_bake_settled() && !bake.texels_shown &&
		bake.state == LT2_BAKE_WAITING && !bake.inputs && bake.near_wanted == 10, "hybrid kept PT lamp powers or bake");
}

static void test_publish(void)
{
	struct xgpu_vulkan_lt2_frame frame = { NULL, &common, 0 };

	lt2_bake_mode(1);
	bake.present = bake.lamps_uploaded = bake.glows_measured = bake.object_glows_measured = have_inputs = 1;
	bake.lamps = &buffers[0];
	bake.lamps_shown = &buffers[1];
	bake.inputs = 7;
	CHECK(!xgpu_vulkan_lt2_pt_sources_draw(&frame, 1) && !xgpu_vulkan_lt2_bake_settled(),
		"unexpected readiness when the GPU could not publish local proposals");
	near_ok = 1;
	CHECK(xgpu_vulkan_lt2_pt_sources_draw(&frame, 1) && measurements == 4 && xgpu_vulkan_lt2_bake_settled() &&
		xgpu_vulkan_lt2_bake_lamps_generation() == bake.near_wanted, "source generation did not become playable");
	bake.inputs = 0;
	CHECK(!xgpu_vulkan_lt2_bake_settled(), "a new glow measurement must be uploaded before releasing the hold");
	bake.inputs = 8;
	bake.near_wanted++;
	CHECK(!xgpu_vulkan_lt2_bake_settled(), "changed lamps require matching GPU proposals");
	lt2_bake_mode(0);
	CHECK(xgpu_vulkan_lt2_pt_sources_draw(&frame, 1) && measurements == 4 && frame.bound == bake.lamps,
		"PT diagnostics must sample the active table after hybrid measures its own still light");
}

static void test_load(void)
{
	lt2_bake_mode(1);
	bake.made = bake.present = bake.lamps_uploaded = bake.inputs = 1;
	bake.glows_measured = bake.object_glows_measured = have_inputs = 1;
	bake.near_made = bake.near_wanted;
	bake.hold_most = 30;
	bake.state = LT2_BAKE_WAITING;
	bake.holding = 1;
	CHECK(xgpu_vulkan_lt2_bake_settled(), "the final held dispatch has published all emitters");
	CHECK(xgpu_vulkan_lt2_bake_hold(1) & XGPU_STREAM_BAKE_HOLD_HELD,
		"released on the preparation frame before a playable frame was drawn");
	rendered_frames = LT2_BAKE_HOLD_WHOLE_FRAMES;
	CHECK(xgpu_vulkan_lt2_bake_hold(1) == 0, "the completed PT view did not release the loading screen");
}

static void test_allocation(void)
{
	int failure, start, i;
	bake.texels_most = 100;
	for (failure = 1; failure <= 3; failure++)
	{
		CHECK(lt2_bake_texel_buffers(10), "could not allocate the first lattice");
		bake.ready = bake.shown = bake.shown_held = 1;
		bake.state = LT2_BAKE_WHOLE;
		start = allocated;
		fail_at = start + failure;
		CHECK(!lt2_bake_texel_buffers(20), "partial allocation published");
		CHECK(!bake.ready && !bake.shown && !bake.shown_held && bake.state == LT2_BAKE_NONE &&
			!bake.texels && !bake.list && !bake.texels_shown && !bake.room, "retired lattice was still ready");
		for (i = start; i < fail_at - 1; i++)
			CHECK(allocations[i].retired == 1, "partial replacement leaked");
		fail_at = 0;
		CHECK(lt2_bake_texel_buffers(10) && !bake.ready && !bake.shown_held && !bake.texels->retired &&
			!bake.list->retired && !bake.texels_shown->retired, "return to the first BSP exposed invalid data");
	}
}

static void test_glow(void)
{
	struct xgpu_vulkan_lt2_frame frame = { NULL, &common, 0 };
	uint64_t use = 0;

	serial_now = 19;
	near_ok = 1;
	CHECK(lt2_bake_glow_run(&frame, "first kind", 1, &buffers[0], &use), "first glow dispatch failed");
	near_ok = 0;
	CHECK(!lt2_bake_glow_run(&frame, "second kind", 1, &buffers[1], &use) && use == serial_now &&
		lt2_bake_glow_busy(use), "partially submitted jobs lost their GPU ownership");
	completed = serial_now;
	CHECK(!lt2_bake_glow_busy(use), "a completed submission still blocked mapped-buffer reuse");
}

static void test_missing(void)
{
	struct xgpu_vulkan_lt2_frame frame = { NULL, &common, 0 };
	uint32_t *row = common.lane[LT2_LANE_LIGHTS];

	CHECK(xgpu_vulkan_lt2_pt_sources_draw(&frame, 1), "a window with no lattice can still draw");
	bake.have_lattice = 1;
	CHECK(!xgpu_vulkan_lt2_pt_sources_draw(&frame, 1), "missing required lamp buffer was counted as a playable frame");
	bake.present = 1;
	bake.lamps = &buffers[0];
	bake.near_wanted = 9;
	row[2] = 1;
	near_ok = 1;
	CHECK(!xgpu_vulkan_lt2_pt_sources_draw(&frame, 1) && !bake.near_made, "near proposals built with missing fixture rows");
	frame.lights = 1;
	CHECK(xgpu_vulkan_lt2_pt_sources_draw(&frame, 1) && bake.near_made == 9, "required fixture rows did not recover");
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "switch"))
		test_switch();
	else if (argc == 2 && !strcmp(argv[1], "load"))
		test_load();
	else if (argc == 2 && !strcmp(argv[1], "allocation"))
		test_allocation();
	else if (argc == 2 && !strcmp(argv[1], "glow"))
		test_glow();
	else if (argc == 2 && !strcmp(argv[1], "missing"))
		test_missing();
	else if (argc == 2 && !strcmp(argv[1], "publish"))
		test_publish();
	else
		return 2;
	return 0;
}
