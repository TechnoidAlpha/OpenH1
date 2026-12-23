/* Record references to both secondary-emitter GPU buffers across the wavefront PT lifecycle.
   A failed allocation, clear, or dispatch never becomes history. */
#include "harness.h"
#include <stddef.h>
#include <stdint.h>

typedef int pt_test_mutex_t;
#define pthread_mutex_t pt_test_mutex_t
#define PTHREAD_MUTEX_INITIALIZER 0
#define pthread_mutex_lock(m) ((void)(m))
#define pthread_mutex_unlock(m) ((void)(m))

#define XGPU_WORLD_RT_TEXTURES 2
enum
{
	LT2_BUFFER_PT_SECONDARY_READ = 1,
	LT2_BUFFER_PT_SECONDARY_WRITE = 2,
	PT_WF_SLOT_COUNTS = 10,
	PT_WF_SLOT_PIXEL_MAP = 11,
	PT_WF_SLOT_RAYS = 12,
	PT_WF_SLOT_LAMP_GRID = 13,
	PT_WF_SLOT_HITS = 14,
	PT_WF_SLOT_MODEL_META = 15,
	PT_WF_SLOT_RESULTS = 16,
	PT_WF_SLOT_SHARC = 17,
	PT_WF_SLOT_RAY_ORDER = 18
};
enum
{
	PT_TRANSIENT_DI_RES_TEMP = 0,
	PT_TRANSIENT_WF_PRIM_RAD = 1,
	PT_TRANSIENT_WF_HALF_MAT = 2,
	PT_TRANSIENT_WF_INDIRECT_HALF = 3,
	PT_TRANSIENT_RR_PRE_TRANSP = 4
};

struct xgpu_vulkan_buffer { int retired; };
struct xgpu_vulkan_image { int unused; };
struct view { int32_t corners[4], previous_corners[4]; float camera[4][4], previous[4][4]; };
struct xgpu_vulkan_lt2_frame { int cut, scale; uint32_t width, height, full_width, full_height; struct view *pass; };

#include "decls.inc"

static struct lt2_pt_state lt2_pt;
static struct lt2_pt_native_view lt2_pt_native_view;
static struct
{
	uint64_t local_vram;
	uint32_t max_storage_buffer_range;
	int upscaler_recent;
} lt2_state = { 16ull << 30, 1u << 30, 0 };
static uint32_t pt_wf_results_cap;
static int pt_wf_last_rr, pt_wf_last_fuse_rr, pt_wf_last_use_gi, pt_wf_last_use_spec, pt_wf_last_half_res;

static unsigned settings_generation = 1;
static uint64_t frame_number = 1, light_generation = 17;
static int secondary_allocs, fail_secondary_alloc, other_allocs, fills, fail_fill, fail_dispatch, flags;
static struct xgpu_vulkan_buffer secondary_buffers[16], other_buffers[64], lamp_bvh_buffer;
static struct xgpu_vulkan_buffer *read_table, *write_table;

static unsigned xgpu_vulkan_lt_settings_generation(void) { return settings_generation; }
static int xgpu_vulkan_lt2_settings_fresh(unsigned *seen)
{
	if (*seen == settings_generation) return 0;
	*seen = settings_generation;
	return 1;
}
static int xgpu_vulkan_lt_mode(void) { return 1; }
static int xgpu_vulkan_prefer_wave32(void) { return 0; }
static void pt_transient_pool_unreserve(int id) { (void)id; }
static void xgpu_vulkan_dlss_rr_output_size(uint32_t *w, uint32_t *h) { *w = 0; *h = 0; }
static int xgpu_vulkan_loading_caption_size(uint32_t *w, uint32_t *h) { *w = 0; *h = 0; return 0; }
static int pt_wf_ser_ensure(void) { return 0; }
static int pt_ser_di_unified_ready(void) { return 0; }
static int pt_wf_fuse_compose_ready(const struct xgpu_vulkan_lt2_frame *f) { (void)f; return 0; }
static int pt_wf_amd_inline_di_vis_enabled(void) { return 0; }
static int pt_wf_res_ser_inline_raygen_enabled(void) { return 0; }
static void xgpu_vulkan_buffer_async_hint(int hint) { (void)hint; }
static struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_bake_lamp_bvh(void) { return &lamp_bvh_buffer; }
static void pt_wf_ensure_hot_lamps(struct xgpu_vulkan_lt2_frame *f) { (void)f; }

static struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_buffer(uint64_t bytes)
{
	if (bytes == PT_SECONDARY_BYTES)
	{
		CHECK(secondary_allocs < 16, "unexpected secondary allocation");
		return ++secondary_allocs == fail_secondary_alloc ? NULL : &secondary_buffers[secondary_allocs - 1];
	}
	CHECK(other_allocs < 64, "unexpected transient allocation");
	return &other_buffers[other_allocs++];
}
static void xgpu_vulkan_lt2_buffer_free(struct xgpu_vulkan_buffer *b) { if (b) b->retired++; }
static void xgpu_vulkan_lt2_image_free(struct xgpu_vulkan_image *im) { (void)im; }
static void xgpu_vulkan_lt2_set_buffer(struct xgpu_vulkan_lt2_frame *f, int slot, struct xgpu_vulkan_buffer *b)
{
	(void)f;
	CHECK(b && !b->retired, "bound retired buffer");
	if (slot == LT2_BUFFER_PT_SECONDARY_READ) read_table = b;
	else if (slot == LT2_BUFFER_PT_SECONDARY_WRITE) write_table = b;
}
static int lt2_core_fill(struct xgpu_vulkan_lt2_frame *f, int slot, uint32_t offset, uint32_t size,
	uint32_t value, const char *timer)
{
	(void)f; (void)timer;
	CHECK(slot == LT2_BUFFER_PT_SECONDARY_WRITE && offset == 0 && size == PT_SECONDARY_BYTES &&
		value == 0 && read_table != write_table, "incorrect cache clear");
	fills++;
	return !fail_fill;
}

#define host_logf(...) ((void)0)
#include "under_test.inc"

static int run_frame(struct xgpu_vulkan_lt2_frame *f, struct pt_wf_transient_layout *layout)
{
	if (!pt_wf_ensure_transient_buffers(f, 64, 64, 64, 2, 0, 0, frame_number, light_generation, layout))
		return 0;
	flags = pt_wf_secondary_flags(*layout);
	if (!layout->use_secondary)
		return 0;
	if (fail_dispatch)
		return 0;
	pt_wf_commit_secondary(f, frame_number, light_generation, *layout);
	return 1;
}

int main(void)
{
	struct view view = { .corners = { 0, 0, 2560, 1440 }, .previous_corners = { 0, 0, 2560, 1440 } };
	struct xgpu_vulkan_lt2_frame f = { .scale = 1, .full_width = 2560, .full_height = 1440, .pass = &view };
	struct pt_wf_transient_layout layout;
	struct xgpu_vulkan_buffer *first, *second;
	int previous_fills;

	setenv("HALO_PT", "1", 1);
	setenv("HALO_PT_SECONDARY", "1", 1);
	setenv("HALO_PT_SECONDARY_CANDIDATES", "4", 1);
	setenv("HALO_PT_SHARC", "0", 1);
	unsetenv("HALO_PT_REFERENCE");
	CHECK(xgpu_vulkan_pt_on() && lt2_pt.secondary_mode == PT_SECONDARY_GUIDED &&
		lt2_pt.secondary_candidates == 4, "guided mode");

	fail_secondary_alloc = 2;
	CHECK(!run_frame(&f, &layout) && !fills && !lt2_pt.feedback_valid, "incomplete buffer pair");
	fail_secondary_alloc = 0;

	frame_number++;
	CHECK(run_frame(&f, &layout) && flags == 1 && fills == 1, "first trace read uninitialized history");
	first = read_table; second = write_table;

	frame_number++;
	CHECK(run_frame(&f, &layout) && flags == 3 && read_table == second && write_table == first,
		"history did not alternate");

	frame_number++; light_generation++;
	CHECK(run_frame(&f, &layout) && flags == 1, "used old light IDs");

	frame_number += 2;
	CHECK(run_frame(&f, &layout) && flags == 1, "skipped frame");

	frame_number++; view.previous[0][0] = 1.0f;
	CHECK(run_frame(&f, &layout) && flags == 1, "camera mismatch");

	frame_number++; view.previous[0][0] = 0.0f; f.cut = 1;
	CHECK(run_frame(&f, &layout) && flags == 1, "camera cut");

	frame_number++; f.cut = 0; view.corners[2] /= 2;
	previous_fills = fills;
	CHECK(!run_frame(&f, &layout) && fills == previous_fills, "split view used cache");

	frame_number++; view.corners[2] *= 2;
	CHECK(run_frame(&f, &layout) && flags == 1, "old history after split view");

	frame_number++; f.full_width = view.corners[2] = view.previous_corners[2] = 1920;
	CHECK(run_frame(&f, &layout) && flags == 1, "history survived resized frame");

	frame_number++; f.scale = 2;
	CHECK(run_frame(&f, &layout) && flags == 1, "history survived changed trace scale");

	frame_number++; fail_fill = 1; first = lt2_pt.secondary_read;
	CHECK(!run_frame(&f, &layout) && first == lt2_pt.secondary_read, "failed clear swapped buffers");

	frame_number++; fail_fill = 0;
	CHECK(run_frame(&f, &layout) && flags == 1, "failed clear retained history");

	frame_number++; fail_dispatch = 1; first = lt2_pt.secondary_read;
	CHECK(!run_frame(&f, &layout) && first == lt2_pt.secondary_read, "failed dispatch published table");

	frame_number++; fail_dispatch = 0;
	CHECK(run_frame(&f, &layout) && flags == 1, "failed trace retained history");

	setenv("HALO_PT_SECONDARY", "budget", 1); settings_generation++; xgpu_vulkan_pt_on();
	previous_fills = fills;
	CHECK(!lt2_pt.secondary_read && !lt2_pt.secondary_write && read_table->retired == 1 && write_table->retired == 1,
		"budget-only transition kept a cache");
	CHECK(run_frame(&f, &layout) && flags == 4 && fills == previous_fills, "budget-only used table");

	setenv("HALO_PT_SECONDARY", "control", 1); settings_generation++; xgpu_vulkan_pt_on();
	frame_number++; CHECK(run_frame(&f, &layout) && flags == 0, "new control history");
	frame_number++; CHECK(run_frame(&f, &layout) && flags == 2, "matched control");

	/* When both lamp grid and SHaRC are active, default guided secondary is bypassed and freed
	   unless explicitly forced via HALO_PT_SECONDARY=force. */
	setenv("HALO_PT_SECONDARY", "1", 1); setenv("HALO_PT_SHARC", "1", 1);
	settings_generation++; xgpu_vulkan_pt_on();
	frame_number++;
	CHECK(!run_frame(&f, &layout) && !lt2_pt.secondary_read && !lt2_pt.secondary_write,
		"SHaRC + lamp grid did not bypass default guided secondary table");

	setenv("HALO_PT_SECONDARY", "force", 1);
	settings_generation++; xgpu_vulkan_pt_on();
	CHECK(lt2_pt.secondary_mode == PT_SECONDARY_GUIDED && lt2_pt.secondary_force == 1, "force mode");
	frame_number++;
	CHECK(run_frame(&f, &layout) && flags == 1, "force mode did not keep guided secondary table");

	setenv("HALO_PT_REFERENCE", "1", 1); settings_generation++; xgpu_vulkan_pt_on();
	CHECK(!lt2_pt.secondary_mode && !lt2_pt.secondary_read && !lt2_pt.secondary_write && !lt2_pt.feedback_valid,
		"reference used cache");
	return 0;
}
