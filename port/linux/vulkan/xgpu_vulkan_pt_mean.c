#include "xgpu_vulkan_pt_mean.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt2.h"

#include <string.h>

/* The replay brackets its one frame after seeking and waits for its render thread before end. */
static uint32_t requested, completed, dispatches, composed;
static struct xgpu_vulkan_image *expected_image;

void xgpu_vulkan_pt_mean_begin(uint32_t play)
{
	completed = dispatches = composed = 0;
	expected_image = NULL;
	requested = play;
}

uint32_t xgpu_vulkan_pt_mean_end(void)
{
	requested = 0;
	return dispatches == 1 && composed == 1 ? completed : 0;
}

void xgpu_vulkan_pt_mean_composed(const struct xgpu_vulkan_image *light)
{
	if (requested && light == expected_image)
		composed++;
}

struct xgpu_vulkan_image *xgpu_vulkan_pt_mean(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_image *raw)
{
	static struct xgpu_vulkan_image *light[2];
	static uint32_t width, height, last;
	static int32_t rectangle[4];
	struct xgpu_vulkan_image *materials[3];
	uint32_t next, groups[3];
	int output = LT2_IMAGE_OWN_VIS + 2;

	if (!requested)
		return NULL;
	if (++dispatches != 1 || !xgpu_vulkan_stream_material_targets(materials))
		return NULL;
	if (requested != 1 && (requested != last + 1 || width != frame->width || height != frame->height ||
		memcmp(rectangle, frame->rectangle, sizeof(rectangle))))
		return NULL;
	next = requested & 1u;
	light[next] = xgpu_vulkan_lt2_image(light[next], XGPU_VULKAN_FORMAT_RGBA32F, frame->width * 2, frame->height + 1);
	if (!light[next])
		return NULL;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_VIS, requested > 1 ? light[next ^ 1u] : NULL);
	xgpu_vulkan_lt2_set_image(frame, output, light[next]);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_FINAL, raw);
	groups[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8;
	groups[2] = 1;
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_mean.comp", groups, &requested, sizeof(requested), &output, 1))
		return NULL;
	width = frame->width;
	height = frame->height;
	memcpy(rectangle, frame->rectangle, sizeof(rectangle));
	completed = last = requested;
	expected_image = light[next];
	return light[next];
}

/* Photo Mode progressive Welford running-mean accumulation (dedicated ping-pong
RGBA32F images, independent of replay's held-play state). */
static struct xgpu_vulkan_image *photo_light[2];
static uint32_t photo_width, photo_height, photo_last;
static int32_t photo_rectangle[4];

struct xgpu_vulkan_image *xgpu_vulkan_pt_mean_photo(struct xgpu_vulkan_lt2_frame *frame,
	struct xgpu_vulkan_image *raw, uint32_t sample_index)
{
	struct xgpu_vulkan_image *materials[3];
	uint32_t play, next, groups[3];
	int output = LT2_IMAGE_OWN_VIS + 2;

	if (!frame || !raw || !sample_index)
		return NULL;
	if (!xgpu_vulkan_stream_material_targets(materials))
		return NULL;
	play = sample_index;
	if (play != 1u && (play != photo_last + 1u || photo_width != frame->width || photo_height != frame->height ||
		memcmp(photo_rectangle, frame->rectangle, sizeof(photo_rectangle)) || !photo_light[(play & 1u) ^ 1u]))
		play = 1u;
	next = play & 1u;
	photo_light[next] = xgpu_vulkan_lt2_image(photo_light[next], XGPU_VULKAN_FORMAT_RGBA32F,
		frame->width * 2, frame->height + 1);
	if (!photo_light[next])
		return NULL;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_VIS, play > 1u ? photo_light[next ^ 1u] : NULL);
	xgpu_vulkan_lt2_set_image(frame, output, photo_light[next]);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_FINAL, raw);
	groups[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8;
	groups[2] = 1;
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_mean.comp", groups, &play, sizeof(play), &output, 1))
		return NULL;
	photo_width = frame->width;
	photo_height = frame->height;
	memcpy(photo_rectangle, frame->rectangle, sizeof(photo_rectangle));
	photo_last = play;
	return photo_light[next];
}

void xgpu_vulkan_pt_mean_photo_free(void)
{
	int k;

	for (k = 0; k < 2; k++)
	{
		struct xgpu_vulkan_image *image = photo_light[k];

		photo_light[k] = NULL;
		if (image)
			xgpu_vulkan_lt2_image_free(image);
	}
	photo_width = photo_height = photo_last = 0;
	memset(photo_rectangle, 0, sizeof(photo_rectangle));
}
