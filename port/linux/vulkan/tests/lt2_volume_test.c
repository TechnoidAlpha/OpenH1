/* Record the real fog lane's GPU work and the image the surfaces and transparents will read. */
#include <assert.h>
#include "../xgpu_vulkan_lt2_volume.c"

struct xgpu_vulkan_image { unsigned slot; };
struct xgpu_vulkan_buffer { unsigned slot; };
static struct xgpu_vulkan_image images[3], *bound;
static struct xgpu_vulkan_buffer beams_buffer;
static int allocations, fogged, screened, beams_active, stamp, fail_grid, grid_dispatches, pixel_dispatches;
static uint32_t air_generation = 1;
static char last_pixel_kernel[40];
static struct volume_own last;

int xgpu_vulkan_lt2_settings_fresh(unsigned *seen) { return !(*seen)++; }
void host_logf(int priority, const char *format, ...) { (void)priority; (void)format; }
void xgpu_vulkan_lt2_sky_tag_mean(float sky[3]) { memset(sky, 0, 3 * sizeof(float)); }
void xgpu_vulkan_lt2_kernel_prepare(const char *kernel) { (void)kernel; }
uint32_t xgpu_vulkan_lt2_lights_air_stamp(void) { return stamp; }
uint32_t xgpu_vulkan_lt2_lights_air_generation(void) { return air_generation; }
uint32_t xgpu_vulkan_lt2_lights_emitters_generation(void) { return 1; }
int xgpu_vulkan_lt2_lights_sun_absent_steady(void) { return 0; }
void xgpu_vulkan_lt_grid_set(struct xgpu_vulkan_image *image) { bound = image; }
int xgpu_vulkan_lt_grid_bound(const struct xgpu_vulkan_image *image) { return image && image == bound; }
int xgpu_vulkan_lt2_lights_changing_beams(struct xgpu_vulkan_lt2_volume_spot *out, int capacity)
{
	if (!beams_active || capacity < 1)
		return 0;
	memset(&out[0], 0, sizeof(out[0]));
	out[0].range = 10.0f;
	out[0].axis[0] = 1.0f;
	out[0].color[0] = 1.0f;
	return 1;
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
int xgpu_vulkan_lt2_lights_fog_impulses(const float center[3], float max_horiz_dist,
	float z_min, float z_max, struct xgpu_vulkan_lt2_fog_light *out, int capacity)
{
	(void)center;
	(void)max_horiz_dist;
	(void)z_min;
	(void)z_max;
	(void)out;
	(void)capacity;
	return 0;
}
int xgpu_vulkan_lt2_bake_volume_spots(const struct xgpu_vulkan_lt2_volume_spot **out)
{
	*out = NULL;
	return 0;
}
struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_buffer(uint32_t bytes) { (void)bytes; return &beams_buffer; }
void xgpu_vulkan_lt2_buffer_free(struct xgpu_vulkan_buffer *buffer) { (void)buffer; }
void xgpu_vulkan_lt2_image_free(struct xgpu_vulkan_image *image) { (void)image; }
void xgpu_vulkan_lt2_set_buffer(struct xgpu_vulkan_lt2_frame *frame, int slot, struct xgpu_vulkan_buffer *buffer)
{
	(void)frame;
	(void)slot;
	(void)buffer;
}
int xgpu_vulkan_lt2_buffer_write(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_buffer *buffer,
	uint32_t offset, const void *bytes, uint32_t size)
{
	(void)frame;
	(void)buffer;
	(void)offset;
	(void)bytes;
	(void)size;
	return 1;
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
int xgpu_vulkan_lt2_photo_mode_active(void) { return 0; }
int xgpu_vulkan_lt2_pt_unbiased(void) { return 0; }
int xgpu_vulkan_lt2_lights_air_reprojected(void) { return 0; }
void xgpu_vulkan_capabilities(struct xgpu_vulkan_capabilities *capabilities)
{
	memset(capabilities, 0, sizeof(*capabilities));
	capabilities->pt_recommended = 1;
}
uint64_t xgpu_vulkan_frame_number(void) { return 1; }
int xgpu_vulkan_lt2_bake_holding(void) { return 0; }
int xgpu_vulkan_lt2_bake_lattice(void) { return 0; }
struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_bake_lamps(void) { return NULL; }
struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_bake_lamp_bvh(void) { return NULL; }
uint32_t xgpu_vulkan_lt2_bake_lamp_count(void) { return 0; }
struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_pt_regir(void) { return NULL; }
uint32_t xgpu_vulkan_lt2_blasts_get(struct xgpu_world_rt_blast *out) { (void)out; return 0; }
int xgpu_vulkan_lt2_sky_pvs_culled(void) { return 0; }
int xgpu_vulkan_lt2_sun_absent(void) { return 0; }
int xgpu_vulkan_lt_sky_atmo_active(void) { return 0; }
float xgpu_vulkan_lt_sky_atmo_night_factor(void) { return 0.0f; }
const char *xgpu_vulkan_lt2_material_name(uint32_t material) { (void)material; return ""; }
uint32_t xgpu_vulkan_lt2_material_scenery(uint32_t material, uint32_t *out_profile)
{
	(void)material;
	if (out_profile)
		*out_profile = 0;
	return 0;
}
uint32_t xgpu_vulkan_lt2_materials_scenery_gen(void) { return 0; }
uint32_t xgpu_vulkan_scenery_detect_map_biome(const char *const *names, uint32_t count)
{
	(void)names;
	(void)count;
	return UINT32_MAX;
}
int xgpu_vulkan_scenery_water_z(float *out_water_z) { (void)out_water_z; return 0; }
uint32_t xgpu_vulkan_sim_world_get(struct xgpu_world_rt_sim_agent *out, uint32_t max_out)
{
	(void)out;
	(void)max_out;
	return 0;
}
int xgpu_vulkan_terrain_clutter_ready(uint32_t *out_biome)
{
	if (out_biome)
		*out_biome = UINT32_MAX;
	return 0;
}
int xgpu_vulkan_terrain_surface_sim_visible(const float eye[3]) { (void)eye; return 0; }
const struct xgpu_world_ao_block *xgpu_vulkan_world_ao_current(void) { return NULL; }
int pt_camera_unjittered_equal(const float a[4][4], const float b[4][4])
{
	return memcmp(a, b, 16u * sizeof(float)) == 0;
}
int pt_cluster_pvs_ready(void) { return 0; }
uint32_t pt_cluster_pvs_generation(void) { return 0; }
int pt_cluster_at_point(const float p[3]) { (void)p; return -1; }
int pt_cluster_at_lamp(const float centroid[3], const float normal[3]) { (void)centroid; (void)normal; return -1; }
void pt_cluster_pvs_mask_for_cluster(int cluster, uint32_t out_mask[PT_PVS_MASK_WORDS])
{
	(void)cluster;
	memset(out_mask, 0, PT_PVS_MASK_WORDS * sizeof(uint32_t));
}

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
	int slot = format == XGPU_VULKAN_FORMAT_RGBA32_UINT ? 1 :
		(width == 4 * XGPU_LT_GRID_WIDTH && height == XGPU_LT_GRID_ROWS) ? 0 : 2;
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
	if (!strncmp(kernel, "lt2_volume_grid.comp@", 21))
	{
		assert(written[0] == VOLUME_GRID && written[1] == VOLUME_EDGES && count == 2);
		grid_dispatches++;
		return !fail_grid;
	}
	assert(!strncmp(kernel, "lt2_volume_sun.comp@", 20) && written[0] == VOLUME_SUN && count == 1);
	assert(groups[0] == 20 && groups[1] == 12);
	snprintf(last_pixel_kernel, sizeof(last_pixel_kernel), "%s", kernel);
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

	beams_active = 1;
	frame.beam_first = 4;
	frame.beam_end = 7;
	assert(!xgpu_vulkan_lt2_volume_draw(&frame) && !grid_dispatches && pixel_dispatches == 1);
	assert(!strcmp(last_pixel_kernel, "lt2_volume_sun.comp@2"));
	assert(!bound && xgpu_vulkan_lt2_volume_sun() == &images[2] && last.sun[1] == 4 && last.sun[2] == 7);

	beams_active = 0;
	frame.beam_first = frame.beam_end = 0;
	fogged = 1;
	stamp = 33;
	assert(xgpu_vulkan_lt2_volume_draw(&frame) && bound == &images[0]);
	assert(grid_dispatches == 1 && pixel_dispatches == 1 && !xgpu_vulkan_lt2_volume_sun());
	common.lane[LT2_LANE_LIGHTS][0] = 1;
	assert(xgpu_vulkan_lt2_volume_draw(&frame) && grid_dispatches == 2 && pixel_dispatches == 2);
	assert(!strcmp(last_pixel_kernel, "lt2_volume_sun.comp@1"));
	assert(last.sun[0] == 33 && xgpu_vulkan_lt2_volume_sun() == &images[2]);

	fogged = 0;
	screened = 1;
	assert(xgpu_vulkan_lt2_volume_draw(&frame) && last.screen[2] == 0 && last.screen[1] == 6.0f);
	assert(bound == &images[0] && !xgpu_vulkan_lt2_volume_sun() && pixel_dispatches == 2);
	/* Converged stationary frame reuses the cached volume grid without re-dispatching. */
	assert(xgpu_vulkan_lt2_volume_draw(&frame) && grid_dispatches == 3 && bound == &images[0]);
	/* Advancing air generation invalidates the grid cache so a grid dispatch failure unbinds. */
	air_generation++;
	fail_grid = 1;
	assert(!xgpu_vulkan_lt2_volume_draw(&frame) && !bound && !xgpu_vulkan_lt2_volume_sun());
	fail_grid = 0;
	assert(xgpu_vulkan_lt2_volume_draw(&frame));
	screened = 0;
	assert(!xgpu_vulkan_lt2_volume_draw(&frame) && !bound && !xgpu_vulkan_lt2_volume_sun());
	return 0;
}
