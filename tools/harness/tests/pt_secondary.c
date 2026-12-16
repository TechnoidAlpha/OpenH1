/* Record references to both GPU buffers. A failed dispatch never becomes history. */
#include "harness.h"
#include <stdint.h>
#define XGPU_WORLD_RT_TEXTURES 2
enum { LT2_IMAGE_FINAL = 12, LT2_IMAGE_PT_FEEDBACK_SAMPLES = 16, LT2_IMAGE_META = 18,
	LT2_BUFFER_PT_SECONDARY_READ = 1, LT2_BUFFER_PT_SECONDARY_WRITE = 2, LT2_BUFFER_OWN_MOVERS = 12 };
#define LT2_WRITES_BUFFER(slot) (256 + (slot))
struct xgpu_vulkan_buffer { int retired; };
struct xgpu_vulkan_image { int unused; };
struct view { int32_t corners[4], previous_corners[4]; float camera[4][4], previous[4][4]; };
struct xgpu_vulkan_lt2_frame { int cut, scale; uint32_t width, height, full_width, full_height; struct view *pass; };
#include "decls.inc"

static unsigned settings_generation = 1;
static uint64_t frame_number = 1, light_generation = 17;
static int allocations, fail_allocation, fills, fail_fill, dispatches, fail_dispatch, flags;
static int queue_step, fail_scatter;
static struct xgpu_vulkan_buffer buffers[16], *read_table, *write_table;
static uint64_t xgpu_vulkan_frame_number(void) { return frame_number; }
static uint64_t xgpu_vulkan_lt2_bake_lamps_generation(void) { return light_generation; }
static int xgpu_vulkan_lt2_settings_fresh(unsigned *seen)
{
	if (*seen == settings_generation) return 0;
	*seen = settings_generation;
	return 1;
}
static int xgpu_vulkan_lt_mode(void) { return 1; }
static struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_buffer(uint32_t bytes)
{
	CHECK((bytes == 1u << 20 || bytes == 16u + 8u * 1920u * 1440u) && allocations < 16, "unexpected allocation");
	return ++allocations == fail_allocation ? NULL : &buffers[allocations - 1];
}
static void xgpu_vulkan_lt2_buffer_free(struct xgpu_vulkan_buffer *b) { if (b) b->retired++; }
static void xgpu_vulkan_lt2_image_free(struct xgpu_vulkan_image *im) { (void)im; }
static void xgpu_vulkan_lt2_set_buffer(struct xgpu_vulkan_lt2_frame *f, int slot, struct xgpu_vulkan_buffer *b)
{
	CHECK(b && !b->retired, "bound retired buffer");
	if (slot == LT2_BUFFER_PT_SECONDARY_READ) read_table = b;
	else if (slot == LT2_BUFFER_PT_SECONDARY_WRITE) write_table = b;
	else CHECK(slot == LT2_BUFFER_OWN_MOVERS, "unexpected binding");
}
static int lt2_fill(struct xgpu_vulkan_lt2_frame *f, int slot, uint32_t offset, uint32_t size,
	uint32_t value, const char *timer)
{
	if (slot == LT2_BUFFER_OWN_MOVERS)
	{
		CHECK(offset == 0 && size == 16 && value == 0, "incorrect queue clear"); queue_step = 1; return 1;
	}
	CHECK(slot == LT2_BUFFER_PT_SECONDARY_WRITE && offset == 0 && size == PT_SECONDARY_BYTES &&
		value == 0 && read_table != write_table, "incorrect cache clear");
	fills++;
	return !fail_fill;
}
static int xgpu_vulkan_lt2_dispatch(struct xgpu_vulkan_lt2_frame *f, const char *kernel, const uint32_t groups[3],
	const void *own, size_t bytes, const int *writes, int count)
{
	const struct pt_trace_args *args = own;
	if (!strcmp(kernel, "lt2_pt_native_select.comp"))
	{
		CHECK(queue_step == 1 && writes[0] == LT2_WRITES_BUFFER(LT2_BUFFER_OWN_MOVERS), "selection writes");
		queue_step = 2; return 1;
	}
	if (!strcmp(kernel, "lt2_pt_native_scatter.comp"))
	{
		CHECK(queue_step == 3 && writes[0] == LT2_IMAGE_FINAL, "scatter out of order");
		queue_step = 4; return !fail_scatter;
	}
	CHECK(bytes == sizeof(*args) && args->read[2] == 4 && !strcmp(kernel, "lt2_pt_rr_secondary.comp"), "wrong trace");
	CHECK(writes[0] == LT2_IMAGE_FINAL && writes[1] == LT2_IMAGE_META && ((count == 2 && args->read[3] == 4) ||
		(count == 3 && writes[2] == LT2_WRITES_BUFFER(LT2_BUFFER_PT_SECONDARY_WRITE))), "wrong writes");
	flags = args->read[3];
	dispatches++;
	return !fail_dispatch;
}
static int xgpu_vulkan_lt2_dispatch_indirect(struct xgpu_vulkan_lt2_frame *f, const char *kernel,
	int slot, uint32_t offset, const void *own, size_t bytes, const int *writes, int count)
{
	const struct pt_trace_args *args = own;
	CHECK(queue_step == 2 && slot == LT2_BUFFER_OWN_MOVERS && offset == 0 && count == 3 &&
		!strcmp(kernel, "lt2_pt_rr_native_trace.comp") && (args->seed[3] >> 2) == 4u, "wrong indirect trace");
	queue_step = 3; return 1;
}
static int pt_build_feedback(struct xgpu_vulkan_lt2_frame *f, uint32_t seed, int history) { return 0; }
#define host_logf(...) ((void)0)
#include "under_test.inc"

int main(void)
{
	struct view view = {.corners = {0, 0, 2560, 1440}, .previous_corners = {0, 0, 2560, 1440}};
	struct xgpu_vulkan_lt2_frame f = { .scale = 1, .full_width = 2560, .full_height = 1440, .pass = &view };
	struct pt_trace_args args = {0};
	uint32_t groups[] = {320, 180, 1};
	struct xgpu_vulkan_buffer *first, *second;
	int previous_dispatches, previous_fills;
#define TRACE() pt_feedback_trace(&f, groups, 1, &args)
	setenv("HALO_PT", "1", 1);
	setenv("HALO_PT_SECONDARY", "1", 1);
	setenv("HALO_PT_SECONDARY_CANDIDATES", "4", 1);
	unsetenv("HALO_PT_REFERENCE");
	unsetenv("HALO_PT_NATIVE_GROUP");
	CHECK(xgpu_vulkan_pt_on() && pt.secondary_mode == PT_SECONDARY_GUIDED, "guided mode");
	fail_allocation = 2;
	CHECK(!TRACE() && !fills && !dispatches && !pt.feedback_valid, "incomplete buffer pair");
	frame_number++;
	CHECK(TRACE() && flags == 1 && fills == 1, "first trace read uninitialized history");
	first = read_table; second = write_table;
	frame_number++;
	CHECK(TRACE() && flags == 3 && read_table == second && write_table == first, "history did not alternate");
	frame_number++; light_generation++;
	CHECK(TRACE() && flags == 1, "used old light IDs");
	frame_number += 2;
	CHECK(TRACE() && flags == 1, "skipped frame");
	frame_number++; view.previous[0][0] = 1.0f;
	CHECK(TRACE() && flags == 1, "camera mismatch");
	frame_number++; view.previous[0][0] = 0.0f; f.cut = 1;
	CHECK(TRACE() && flags == 1, "camera cut");
	frame_number++; f.cut = 0; view.corners[2] /= 2;
	previous_fills = fills;
	CHECK(!TRACE() && !pt.feedback_valid && fills == previous_fills, "split view used cache");
	frame_number++; view.corners[2] *= 2;
	CHECK(TRACE() && flags == 1, "old history after split view");
	frame_number++; f.full_width = view.corners[2] = view.previous_corners[2] = 1920;
	CHECK(TRACE() && flags == 1, "history survived resized frame");
	frame_number++; f.scale = 2;
	CHECK(TRACE() && flags == 1, "history survived changed trace scale");
	frame_number++; fail_fill = 1; first = pt.secondary_read; previous_dispatches = dispatches;
	CHECK(!TRACE() && !pt.feedback_valid && first == pt.secondary_read && dispatches == previous_dispatches, "failed clear");
	frame_number++; fail_fill = 0; fail_dispatch = 1;
	CHECK(!TRACE() && !pt.feedback_valid && first == pt.secondary_read, "failed dispatch published table");
	frame_number++; fail_dispatch = 0;
	CHECK(TRACE() && flags == 1, "failed trace retained history");
	setenv("HALO_PT_SECONDARY", "budget", 1); settings_generation++; xgpu_vulkan_pt_on();
	previous_fills = fills;
	CHECK(!pt.secondary_read && !pt.secondary_write && read_table->retired == 1 && write_table->retired == 1,
		"budget-only transition kept a cache");
	CHECK(TRACE() && flags == 4 && fills == previous_fills, "budget-only used table");
	setenv("HALO_PT_SECONDARY", "control", 1); settings_generation++; xgpu_vulkan_pt_on();
	frame_number++; CHECK(TRACE() && flags == 0, "new control history");
	frame_number++; CHECK(TRACE() && flags == 2, "matched control");
	f.scale = 1; f.width = f.full_width; f.height = f.full_height;
	setenv("HALO_PT_NATIVE_GROUP", "8", 1); settings_generation++; xgpu_vulkan_pt_on();
	frame_number++; CHECK(TRACE() && queue_step == 4 && pt.native_queue && pt.native_width == 4, "native queue skipped");
	fail_scatter = 1; previous_dispatches = dispatches; previous_fills = fills;
	frame_number++; CHECK(TRACE() && dispatches == previous_dispatches + 1 && fills == previous_fills + 2,
		"failed scatter did not clear duplicated votes before full-rate fallback");
	setenv("HALO_PT_REFERENCE", "1", 1); settings_generation++; xgpu_vulkan_pt_on();
	CHECK(!pt.secondary_mode && !pt.secondary_read && !pt.secondary_write && !pt.feedback_valid && !pt.native_queue, "reference used cache");
	return 0;
}
