/* The real playable PT handoff to NGX over a recording-only Vulkan backend.
   Observe which color transfer is dispatched and which image reaches presentation. */
#include <assert.h>
#include "../xgpu_vulkan_dlss.c"

enum frame_case {
	SUCCESSFUL, DIRECT, WRONG_FORMAT, LOST_STORAGE, NGX_REJECTED, MISSING_MOTION, INVALID_CAMERA, RESIZED
};

struct xgpu_vulkan_image { struct xgpu_vulkan_image_description description; };
static struct xgpu_vulkan_image scene, destination, motion, depth, normal, diffuse, specular, distance;
static unsigned transfers[2], transfer_count, evaluations;
static VkImage blit_source;
static VkImageView transfer_views[2];
static enum frame_case current_case;

const struct xgpu_vulkan_image_description *xgpu_vulkan_image_description(const struct xgpu_vulkan_image *image)
{
	return &image->description;
}

VkImage xgpu_vulkan_image_handle(const struct xgpu_vulkan_image *image) { return (VkImage)(uintptr_t)image; }
VkImageView xgpu_vulkan_image_view(const struct xgpu_vulkan_image *image) { return (VkImageView)(uintptr_t)image; }
VkFormat xgpu_vulkan_image_format(const struct xgpu_vulkan_image *image)
{
	return image == &destination && current_case == WRONG_FORMAT ? VK_FORMAT_B8G8R8A8_UNORM :
		VK_FORMAT_R16G16B16A16_SFLOAT;
}
int xgpu_vulkan_image_storage(const struct xgpu_vulkan_image *image)
{
	return current_case == DIRECT || current_case == WRONG_FORMAT;
}
struct xgpu_vulkan_image *xgpu_vulkan_image_create(const struct xgpu_vulkan_image_description *description)
{
	(void)description;
	return NULL;
}
void xgpu_vulkan_image_destroy(struct xgpu_vulkan_image *image) { (void)image; }
uint64_t xgpu_vulkan_frame_number(void) { return 63; }
uint64_t xgpu_vulkan_serial(void) { return 65; }

void xgpu_vulkan_pass_owner(const char *owner) {}
void host_logf(int priority, const char *format, ...) {}
VkCommandBuffer xgpu_vulkan_outside_begin(struct xgpu_vulkan_image *const *reads, uint32_t read_count,
	struct xgpu_vulkan_image *const *writes, uint32_t write_count)
{
	return (VkCommandBuffer)(uintptr_t)1;
}
void xgpu_vulkan_outside_end(VkCommandBuffer commands) {}

static void barrier(VkCommandBuffer commands, VkPipelineStageFlags source, VkPipelineStageFlags destination,
	VkDependencyFlags dependencies, uint32_t memory_count, const VkMemoryBarrier *memory, uint32_t buffer_count,
	const VkBufferMemoryBarrier *buffers, uint32_t image_count, const VkImageMemoryBarrier *images) {}

static void update(VkDevice device, uint32_t count, const VkWriteDescriptorSet *writes, uint32_t copies,
	const VkCopyDescriptorSet *copy)
{
	assert(count == 5 && transfer_count < 2 && writes[2].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
	transfer_views[transfer_count] = writes[2].pImageInfo->imageView;
}

static void bind_pipeline(VkCommandBuffer commands, VkPipelineBindPoint point, VkPipeline pipeline) {}
static void bind_sets(VkCommandBuffer commands, VkPipelineBindPoint point, VkPipelineLayout layout,
	uint32_t first, uint32_t count, const VkDescriptorSet *sets, uint32_t offset_count, const uint32_t *offsets) {}

static void push(VkCommandBuffer commands, VkPipelineLayout layout, VkShaderStageFlags stages,
	uint32_t offset, uint32_t size, const void *data)
{
	assert(size == sizeof(uint32_t) && transfer_count < 2);
	transfers[transfer_count++] = *(const uint32_t *)data;
}

static void dispatch(VkCommandBuffer commands, uint32_t x, uint32_t y, uint32_t z) {}
static void blit_image(VkCommandBuffer commands, VkImage source, VkImageLayout source_layout, VkImage target,
	VkImageLayout target_layout, uint32_t count, const VkImageBlit *regions, VkFilter filter)
{
	blit_source = source;
}

static int evaluate(VkCommandBuffer commands, void *feature, const struct openh1_dlss_rr_frame *frame)
{
	assert(frame->normal_roughness.image == xgpu_vulkan_image_handle(&normal) && frame->reset);
	evaluations++;
	return current_case != NGX_REJECTED;
}

static void check_frame(enum frame_case which)
{
	struct xgpu_vulkan_fsr_frame frame = {
		.color = &scene, .destination = &destination, .motion = &motion, .depth = &depth,
		.source = { 0, 0, 32, 16 }, .destination_rectangle = { 0, 0, 32, 16 },
		.near_plane = 0.1f, .far_plane = 100.0f
	};
	const struct dlss_output *corrected = NULL;
	struct xgpu_vulkan_dlss_pt_frame pt = {
		.normal_roughness = &normal, .diffuse_albedo = &diffuse, .specular_albedo = &specular, .hit_distance = &distance,
		.rectangle = { 0, 0, 32, 16 }, .camera = { { 1, 2, 3, 1 }, { 0, 0, 1, 0 }, { 1, 0, 0, 0 }, { 0, 1, 0, 0 } }
	};
	int succeeds = which == SUCCESSFUL || which == DIRECT || which == WRONG_FORMAT;

	current_case = which;
	dlss.rr.encoded.image = which == DIRECT || which == LOST_STORAGE ? VK_NULL_HANDLE : (VkImage)(uintptr_t)102;
	if (which == MISSING_MOTION) frame.motion = NULL;
	if (which == INVALID_CAMERA) frame.near_plane = 0;
	if (which == RESIZED) frame.destination_rectangle[2] = 16;
	dlss.rr.ready = dlss.rr.fresh = 1;
	xgpu_vulkan_dlss_pt_frame(&pt);
	transfer_count = evaluations = 0;
	blit_source = VK_NULL_HANDLE;

	assert(rr_upscale(&frame, &corrected) == succeeds);
	assert(!dlss.rr.pending && dlss.rr.serials[dlss.rr.reserved_pool] == xgpu_vulkan_serial());
	if (succeeds)
	{
		/* Decode, evaluate, re-encode and present. */
		assert(evaluations == 1 && transfer_count == 2 && transfers[0] == 0 && transfers[1] == 1);
		assert(!corrected && dlss.rr.ready);
		assert(transfer_views[1] == (which == DIRECT ? xgpu_vulkan_image_view(frame.destination) : dlss.rr.encoded.view));
		assert(blit_source == (which == DIRECT ? VK_NULL_HANDLE : dlss.rr.encoded.image));
	}
	else
	{
		/* A feature rejection happens after decoding; a bad input is caught before it.
		   Restore the ordinary shoulder on this frame, including at native scale. */
		assert(evaluations == (which == NGX_REJECTED));
		assert(transfer_count == 1 + evaluations && transfers[transfer_count - 1] == 2);
		if (evaluations) assert(transfers[0] == 0);
		assert(corrected == &dlss.rr.decoded && !!dlss.rr.ready == (which == RESIZED || which == LOST_STORAGE));
		frame.destination = frame.color;
		fallback_blit(&frame, corrected);
		assert(blit_source == dlss.rr.decoded.image);
	}
}

int main(void)
{
	const struct openh1_dlss calls = { .rr_evaluate = evaluate };
	struct xgpu_vulkan_image *images[] = { &scene, &destination, &motion, &depth, &normal, &diffuse, &specular, &distance };
	unsigned i;
	for (i = 0; i < sizeof(images) / sizeof(images[0]); i++)
	{
		images[i]->description.levels = 1;
		images[i]->description.width = 32;
		images[i]->description.height = 16;
	}
	dlss.calls = &calls;
	dlss.vkCmdPipelineBarrier = barrier;
	dlss.vkUpdateDescriptorSets = update;
	dlss.vkCmdBindPipeline = bind_pipeline;
	dlss.vkCmdBindDescriptorSets = bind_sets;
	dlss.vkCmdPushConstants = push;
	dlss.vkCmdDispatch = dispatch;
	dlss.vkCmdBlitImage = blit_image;
	dlss.rr.decoded = (struct dlss_output){ .image = (VkImage)(uintptr_t)101, .width = 32, .height = 16 };
	dlss.rr.encoded = (struct dlss_output){ .view = (VkImageView)(uintptr_t)102, .width = 32, .height = 16 };
	dlss.rr.denoised = (struct dlss_output){ .image = (VkImage)(uintptr_t)103, .width = 32, .height = 16 };
	check_frame(SUCCESSFUL);
	check_frame(DIRECT);
	check_frame(WRONG_FORMAT);
	check_frame(LOST_STORAGE);
	check_frame(NGX_REJECTED);
	check_frame(MISSING_MOTION);
	check_frame(INVALID_CAMERA);
	check_frame(RESIZED);
	return 0;
}
