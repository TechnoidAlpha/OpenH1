/* Held reference accounting against a recording-only backend. */
#include <assert.h>
#include "../xgpu_vulkan_pt_mean.c"

struct xgpu_vulkan_image { unsigned id; };
static struct xgpu_vulkan_image raw, buffers[4], *bound[LT2_IMAGES];
static uint32_t allocations, frees, last_play;
static int has_material = 1, can_dispatch = 1;

int xgpu_vulkan_stream_material_targets(struct xgpu_vulkan_image *out[3])
{
	(void)out;
	return has_material;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_image(struct xgpu_vulkan_image *image, uint8_t format,
	uint32_t width, uint32_t height)
{
	assert(format == XGPU_VULKAN_FORMAT_RGBA32F && width == 24 && height == 11);
	if (image)
		return image;
	assert(allocations < 4);
	return &buffers[allocations++];
}

void xgpu_vulkan_lt2_image_free(struct xgpu_vulkan_image *image)
{
	if (image)
		frees++;
}

void xgpu_vulkan_lt2_set_image(struct xgpu_vulkan_lt2_frame *frame, int slot, struct xgpu_vulkan_image *image)
{
	(void)frame;
	bound[slot] = image;
}

int xgpu_vulkan_lt2_dispatch(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, const uint32_t groups[3],
	const void *own, size_t bytes, const int *writes, int count)
{
	uint32_t play = *(const uint32_t *)own;
	struct xgpu_vulkan_image *previous = bound[LT2_IMAGE_OWN_VIS], *output = bound[writes[0]];

	(void)frame;
	assert(!strcmp(kernel, "lt2_pt_mean.comp") && bytes == sizeof(play) && count == 1);
	assert(groups[0] == 2 && groups[1] == 2 && groups[2] == 1);
	assert((play == 1) == !previous);
	assert(output && output != previous && output != &raw && bound[LT2_IMAGE_FINAL] == &raw);
	last_play = play;
	return can_dispatch;
}

int main(void)
{
	struct xgpu_vulkan_lt2_frame frame = { 0 };
	struct xgpu_vulkan_image *first, *second;

	frame.rectangle[2] = frame.width = 12;
	frame.rectangle[3] = frame.height = 10;
	assert(!xgpu_vulkan_pt_mean(&frame, &raw));
	xgpu_vulkan_pt_mean_begin(1);
	assert(!xgpu_vulkan_pt_mean_end()); /* The backend drew no reference. */
	assert(allocations == 0);

	xgpu_vulkan_pt_mean_begin(1);
	first = xgpu_vulkan_pt_mean(&frame, &raw);
	assert(first);
	xgpu_vulkan_pt_mean_composed(first);
	assert(xgpu_vulkan_pt_mean_end() == 1);
	xgpu_vulkan_pt_mean_begin(2);
	second = xgpu_vulkan_pt_mean(&frame, &raw);
	assert(second && second != first && bound[LT2_IMAGE_OWN_VIS] == first);
	xgpu_vulkan_pt_mean_composed(second);
	assert(xgpu_vulkan_pt_mean_end() == 2);

	xgpu_vulkan_pt_mean_begin(1);
	assert(xgpu_vulkan_pt_mean(&frame, &raw));
	xgpu_vulkan_pt_mean_composed(&raw); /* The wrong image made it to the material compose. */
	assert(!xgpu_vulkan_pt_mean_end());
	xgpu_vulkan_pt_mean_begin(1);
	first = xgpu_vulkan_pt_mean(&frame, &raw);
	xgpu_vulkan_pt_mean_composed(first);
	assert(!xgpu_vulkan_pt_mean(&frame, &raw)); /* Two views in the same play. */
	assert(!xgpu_vulkan_pt_mean_end());

	xgpu_vulkan_pt_mean_begin(2);
	frame.rectangle[2]--;
	assert(!xgpu_vulkan_pt_mean(&frame, &raw)); /* A different viewport. */
	assert(!xgpu_vulkan_pt_mean_end());
	xgpu_vulkan_pt_mean_begin(1);
	can_dispatch = 0;
	assert(!xgpu_vulkan_pt_mean(&frame, &raw));
	assert(!xgpu_vulkan_pt_mean_end());
	xgpu_vulkan_pt_mean_begin(1);
	has_material = 0;
	assert(!xgpu_vulkan_pt_mean(&frame, &raw));
	assert(!xgpu_vulkan_pt_mean_end());
	assert(!xgpu_vulkan_pt_mean(&frame, &raw));

	/* Photo Mode progressive accumulation & cleanup tests. */
	has_material = 1;
	can_dispatch = 1;
	frame.rectangle[2] = frame.width = 12;
	frame.rectangle[3] = frame.height = 10;
	assert(!xgpu_vulkan_pt_mean_photo(&frame, &raw, 0));
	first = xgpu_vulkan_pt_mean_photo(&frame, &raw, 1);
	assert(first && last_play == 1 && !bound[LT2_IMAGE_OWN_VIS]);
	second = xgpu_vulkan_pt_mean_photo(&frame, &raw, 2);
	assert(second && second != first && last_play == 2 && bound[LT2_IMAGE_OWN_VIS] == first);
	assert(xgpu_vulkan_pt_mean_photo(&frame, &raw, 3) == first && last_play == 3 && bound[LT2_IMAGE_OWN_VIS] == second);
	/* Viewport change resets cleanly to sample 1 without reading stale history. */
	frame.rectangle[2]--;
	assert(xgpu_vulkan_pt_mean_photo(&frame, &raw, 4) && last_play == 1 && !bound[LT2_IMAGE_OWN_VIS]);
	/* Freeing releases both ping-pong images and is idempotent. */
	xgpu_vulkan_pt_mean_photo_free();
	assert(frees == 2);
	xgpu_vulkan_pt_mean_photo_free();
	assert(frees == 2);
	return 0;
}
