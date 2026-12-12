/* Record the real fog lane's GPU work and the image the surfaces and transparents will read. */
#include <assert.h>
#include "../xgpu_vulkan_lt2_volume.c"

struct xgpu_vulkan_image { unsigned slot; };
static struct xgpu_vulkan_image images[3], *bound;
static int allocations, fogged, screened, stamp, fail_grid, grid_dispatches, pixel_dispatches;
static struct volume_own last;

int xgpu_vulkan_lt2_settings_fresh(unsigned *seen) { return !(*seen)++; }
void host_logf(int priority, const char *format, ...) { (void)priority; (void)format; }
void xgpu_vulkan_lt2_sky_tag_mean(float sky[3]) { memset(sky, 0, 3 * sizeof(float)); }
void xgpu_vulkan_lt2_kernel_prepare(const char *kernel) { (void)kernel; }
uint32_t xgpu_vulkan_lt2_lights_air_stamp(void) { return stamp; }
void xgpu_vulkan_lt_grid_set(struct xgpu_vulkan_image *image) { bound = image; }
int xgpu_vulkan_lt_grid_bound(const struct xgpu_vulkan_image *image) { return image && image == bound; }
int xgpu_vulkan_lt2_lights_changing_beams(struct xgpu_vulkan_lt2_volume_spot *out, int capacity)
{
	(void)out;
	(void)capacity;
	return 0;
}
int xgpu_vulkan_lt2_lights_changing_point_glows(const float eye[3], const float forward[3],
	struct xgpu_vulkan_lt2_volume_spot *out, int capacity)
{
	(void)eye;
	(void)forward;
	(void)out;
	(void)capacity;
	return 0;
}
int xgpu_vulkan_lt2_bake_volume_spots(const struct xgpu_vulkan_lt2_volume_spot **out)
{
	*out = NULL;
	return 0;
}
struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_buffer(uint32_t bytes) { (void)bytes; return NULL; }
void xgpu_vulkan_lt2_buffer_free(struct xgpu_vulkan_buffer *buffer) { (void)buffer; }
void xgpu_vulkan_lt2_set_buffer(struct xgpu_vulkan_lt2_frame *frame, int slot, struct xgpu_vulkan_buffer *buffer)
{
	(void)frame;
	(void)slot;
	(void)buffer;
}
void xgpu_vulkan_buffer_write(struct xgpu_vulkan_buffer *buffer, uint32_t offset, const void *data, uint32_t size,
	int unused)
{
	(void)buffer;
	(void)offset;
	(void)data;
	(void)size;
	(void)unused;
}
void xgpu_vulkan_image_upload(struct xgpu_vulkan_image *image, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
	uint32_t z, uint32_t width, uint32_t height, uint32_t depth, const void *data, uint32_t bytes_per_row,
	uint32_t bytes_per_image)
{
	(void)image;
	(void)level;
	(void)layer;
	(void)x;
	(void)y;
	(void)z;
	(void)width;
	(void)height;
	(void)depth;
	(void)data;
	(void)bytes_per_row;
	(void)bytes_per_image;
}
int xgpu_vulkan_pt_on(void) { return 0; }
int xgpu_vulkan_lt2_lights_air_reprojected(void) { return 0; }

int xgpu_vulkan_lt_fog_now(const float eye[3], float fog[4][4])
{
	(void)eye;
	memset(fog, 0, 16 * sizeof(float));
	fog[1][2] = fogged;
	fog[3][1] = 1.0f;
	return fogged;
}

void xgpu_vulkan_lt_fog_screen_now(float ramp[4])
{
	memset(ramp, 0, 4 * sizeof(float));
	if (screened)
	{
		ramp[0] = 1.0f;
		ramp[1] = 6.0f;
	}
	/* This authored screen has zero density at the eye. */
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height)
{
	int slot = format == XGPU_VULKAN_FORMAT_RGBA32_UINT ? 1 : format == XGPU_VULKAN_FORMAT_RGBA16F ? 2 : 0;
	(void)width;
	(void)height;
	assert(!image || image == &images[slot]);
	allocations++;
	return &images[slot];
}

void xgpu_vulkan_lt2_set_image(struct xgpu_vulkan_lt2_frame *frame, int slot, struct xgpu_vulkan_image *image)
{
	(void)frame;
	assert(image == &images[slot - VOLUME_GRID]);
}

int xgpu_vulkan_lt2_dispatch(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, const uint32_t groups[3],
	const void *parameters, size_t size, const int *written, int count)
{
	(void)frame;
	assert(size == sizeof(last) && groups[2] == 1);
	memcpy(&last, parameters, sizeof(last));
	if (!strcmp(kernel, "lt2_volume_grid.comp"))
	{
		assert(written[0] == VOLUME_GRID && written[1] == VOLUME_EDGES && count == 2);
		grid_dispatches++;
		return !fail_grid;
	}
	assert(!strcmp(kernel, "lt2_volume_sun.comp") && written[0] == VOLUME_SUN && count == 1);
	assert(groups[0] == 20 && groups[1] == 12);
	pixel_dispatches++;
	return 1;
}

int main(void)
{
	struct xgpu_world_ao_pass pass = { 0 };
	struct xgpu_vulkan_lt2_common common = { 0 };
	struct xgpu_vulkan_lt2_frame frame = { .width = 160, .height = 90, .rectangle = { 0, 0, 160, 90 },
		.common = &common, .pass = &pass };

	unsetenv("HALO_LT2_VOLUME_LIT");
	unsetenv("HALO_LT2_VOLUME_SUN");
	assert(!xgpu_vulkan_lt2_volume_draw(&frame) && !allocations);
	assert(!xgpu_vulkan_lt2_volume_sun());

	frame.beam_first = 4;
	frame.beam_end = 7;
	assert(!xgpu_vulkan_lt2_volume_draw(&frame) && !grid_dispatches && pixel_dispatches == 1);
	assert(!bound && xgpu_vulkan_lt2_volume_sun() == &images[2] && last.sun[1] == 4 && last.sun[2] == 7);

	frame.beam_first = frame.beam_end = 0;
	fogged = 1;
	stamp = 33;
	assert(xgpu_vulkan_lt2_volume_draw(&frame) && bound == &images[0]);
	assert(grid_dispatches == 1 && pixel_dispatches == 1 && !xgpu_vulkan_lt2_volume_sun());
	common.lane[LT2_LANE_LIGHTS][0] = 1;
	assert(xgpu_vulkan_lt2_volume_draw(&frame) && grid_dispatches == 2 && pixel_dispatches == 2);
	assert(last.sun[0] == 33 && xgpu_vulkan_lt2_volume_sun() == &images[2]);

	fogged = 0;
	screened = 1;
	assert(xgpu_vulkan_lt2_volume_draw(&frame) && last.screen[2] == 0 && last.screen[1] == 6.0f);
	assert(bound == &images[0] && !xgpu_vulkan_lt2_volume_sun() && pixel_dispatches == 2);
	fail_grid = 1;
	assert(!xgpu_vulkan_lt2_volume_draw(&frame) && !bound && !xgpu_vulkan_lt2_volume_sun());
	fail_grid = 0;
	assert(xgpu_vulkan_lt2_volume_draw(&frame));
	screened = 0;
	assert(!xgpu_vulkan_lt2_volume_draw(&frame) && !bound && !xgpu_vulkan_lt2_volume_sun());
	return 0;
}
