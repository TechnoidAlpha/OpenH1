/*
XGPU_VULKAN.H

The Vulkan backend's core (xgpu_vulkan.c): the device, its memory, the
images, samplers and pipelines the command stream's draws need, and the
commands that draw them, in the stream's order. It runs in the host, on the
render thread that plays each frame's records (one thread: none of these
functions may be called from two at once, but where a comment says so); the
command stream's table is xgpu_vulkan_stream.c's, the guest's textures
xgpu_vulkan_textures.c's, the window host_vulkan.c's.

The core:
- loads the Vulkan loader itself (libvulkan.so.1) and its functions
  through vkGetInstanceProcAddr, so that the host links with no Vulkan
  library;
- draws with dynamic rendering (Vulkan 1.3): a pass begins at the first
  draw or clear after the targets change, loading what they hold unless
  the first operation clears the whole attachment, and ends
  where something must be done outside one (a copy, an upload ordered
  between draws, a readback, the end of a submission); every image is in
  the GENERAL layout, and the end of a pass is a barrier for what comes
  after; a draw that samples the depth attachment it is tested against
  (the VR mode's effects) draws in a pass that writes and stores no depth
  or stencil, which a draw that writes them ends;
- caches pipelines by their whole description (shaders, vertex layout,
  fixed-function state, the targets' formats), made through a
  VkPipelineCache that is saved to a file (at exit, after a map's
  preparation, as an Android app goes to the background) and read at the
  next start; and samplers by theirs;
- writes what a draw reads that the game rewrites (streamed vertices and
  indices, the vertex constants, the uniforms, uploads' texels) into an
  upload ring, a host-visible buffer reused once the GPU is done with the
  submissions that read it;
- counts visibility tests' samples with occlusion queries, read once the
  frame's submissions are done;
- carries out display.hdr's half of the contract (docs/hdr.md): draws that
  blend in their shaders read the pixel they draw over as an input
  attachment where it is drawn (VK_KHR_dynamic_rendering_local_read), in
  rasterization order where the device has it
  (VK_EXT_rasterization_order_attachment_access) or after a
  framebuffer-local barrier before each such draw, their own triangles
  over the same pixel ordered by the fragment shader interlock where the
  device has it (VK_EXT_fragment_shader_interlock: the target read and
  written as a storage image); and the frame is
  presented through an HDR swapchain (VK_EXT_swapchain_colorspace: scRGB
  or HDR10's PQ) where the frames are HDR and the window's display shows
  HDR, encoded by the options' encode, with VK_EXT_hdr_metadata's metadata
  where the device has it;
- keeps depth reversed (xgpu_backend.h, "Reversed depth"), in a float
  format where the device has one (D32_SFLOAT_S8_UINT): the pipelines'
  depth functions mirrored, the clears and the depth range as 1 - them,
  the constant depth bias the shaders' and the slope's turned; in the VR
  build (HALO_VR) too, whose eyes' passes, effects, cockpit, scope window,
  rim and compositor's depth read and write it reversed
  (host_vulkan_vr.c, xgpu_spirv.h's reversed_depth).

Submissions are numbered by a timeline semaphore: xgpu_vulkan_fence ends the
work recorded so far and returns its number, xgpu_vulkan_wait waits for it.
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_H
#define __HALO_LINUX_XGPU_VULKAN_H

#include <stddef.h>
#include <stdint.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

/* depth kept reversed (above) */
#define XGPU_VULKAN_REVERSED_DEPTH 1

/* Explicit pipeline cache schema version mixed into pipeline_cache_schema_hash().
Bump whenever pipeline/descriptor layout semantics change in a way not already
reflected by the per-binding layout metadata hashed in layouts_make(). */
#define XGPU_VULKAN_PIPELINE_CACHE_SCHEMA_VERSION 1u

/* ---------- the core's life */

struct xgpu_hdr_frame;
struct xgpu_vulkan_image;

/* the frame's last pass before the swapchain (the options' encode,
xgpu_vulkan_post.c's; xgpu_hdr.c's encoding program): its size, the
picture's rectangle in the swapchain (which the core then copies 1:1); the
sharp upscale's whole factors across and down (present_sharp's, in the
pass: 1, 1 linear alone); display.gamma's power over an SDR output (1:
none); the levels a channel is dithered to (255, 1023: the output's; 0:
none); display.color_filter's matrix rows (filter[0][3] 1; all 0: none) */
struct xgpu_vulkan_output
{
	uint32_t width, height;
	uint32_t factors[2];
	float power;
	float levels;
	float filter[3][4];
};

/* an adapter as Windows' DXGI describes it (xgpu_vulkan_options.adapters) */
struct xgpu_vulkan_adapter
{
	char name[128];
	unsigned vendor;
	/* the PCI device ID (DXGI's DeviceId, Vulkan's deviceID) */
	unsigned device;
	unsigned long long dedicated_memory;
	unsigned char luid[8];
	int software;
};

struct xgpu_vulkan_options
{
	/* the instance extensions the window's surface needs (SDL's), count of
	them; and the surface made for the instance (NULL: no window, the
	frames are not shown: SDL's offscreen driver, the tests). It is made
	again, on the render thread, when the surface is lost
	(VK_ERROR_SURFACE_LOST_KHR) or the app comes back from the background
	(xgpu_vulkan_window_suspend): VK_NULL_HANDLE while it cannot be (an
	Android app before its window is back), tried again at later frames */
	const char *const *instance_extensions;
	uint32_t instance_extension_count;
	VkSurfaceKHR (*surface_create)(VkInstance instance, void *context);
	void *surface_context;
	/* the swap interval at the start (1 or more waits for the display, 0
	does not: xgpu_vulkan_window_interval) */
	int interval;
	/* display.low_latency at the start: xgpu_vulkan_window_low_latency */
	int low_latency;
	/* display.frame_generation at the start (xgpu_vulkan_framegen.h's
	XGPU_VULKAN_FRAMEGEN_*): xgpu_vulkan_framegen_mode */
	int frame_generation;
	/* debug.vulkan_present_mode: a VkPresentModeKHR plus one, which the
swapchain takes where the surface has it (0: the swap interval's choice) */
	int present_mode;
	/* The present step's turn for a surface the display turns (a phone held
	sideways: xgpu_vulkan_post.c's): rotation_prepare makes its pipeline at
	the start, where the surface can be turned (1 if it can); rotate draws
	an image turned by quarter turns clockwise into an image of its own.
	NULL: the swapchain is the window's way up, and the compositor turns
	it. */
	int (*rotation_prepare)(void);
	struct xgpu_vulkan_image *(*rotate)(struct xgpu_vulkan_image *image, int quarter_turns);
	/* the pipeline cache's file (NULL: none) */
	const char *cache_path;
	/* the validation layers (VK_LAYER_KHRONOS_validation) and their
	messages logged */
	int validation;
	/* debug.gpu_stats: display.low_latency's statistics logged too
	(xgpu_vulkan_pacing.c) */
	int statistics;
	/* debug.vulkan_push_textures: each draw's textures pushed into the
	command buffer (VK_KHR_push_descriptor, where the device has it) rather
	than kept as descriptor sets */
	int push_textures;
	/* debug.vulkan_bar_uploads: the stream's ring and the mirror's segments
	in the device's own memory the CPU can write (a heap larger than 256 MB,
	a discrete GPU's resizable BAR) */
	int bar_uploads;
	/* display.gpu ("auto", NULL: the rule of xgpu_vulkan_gpu.h; or a
	device's index or a part of its name); and the LUID of the adapter that
	drives the window's monitor, where it is known (Windows' DXGI) */
	const char *gpu;
	int display_luid_known;
	unsigned char display_luid[8];
	/* the adapters Windows' DXGI lists (none elsewhere), logged beside the
	loader's devices: one Windows has that Vulkan does not list is told
	(#1283) */
	const struct xgpu_vulkan_adapter *adapters;
	int adapter_count;
	/* OpenXR owns device selection and augments device creation. NULL for
	the desktop path. These callbacks run before the render thread starts. */
	VkResult (*create_instance)(PFN_vkGetInstanceProcAddr, const VkInstanceCreateInfo *,
		const VkAllocationCallbacks *, VkInstance *);
	VkPhysicalDevice (*choose_physical)(VkInstance);
	VkResult (*create_device)(PFN_vkGetInstanceProcAddr, VkPhysicalDevice, const VkDeviceCreateInfo *,
		const VkAllocationCallbacks *, VkDevice *);
	void (*device_ready)(VkInstance, VkPhysicalDevice, VkDevice, uint32_t, uint32_t);
	/* display.hdr: what the backend tells of its display (the render
	thread, as it changes): whether it shows HDR (the window's display
	does, and the surface has an HDR colour space), its headroom over
	SDR white, that white in nits and whether the system gave it
	(host_render_stream_display_hdr); NULL: no HDR swapchain. And the
	frame's last pass (xgpu_vulkan_post.c's): encode_prepare makes its
	pipelines at the start (1 if it can), encode draws the frame scaled to
	the output's size, encoded for the swapchain (HDR's encoding, or
	display.gamma's curve over SDR) and dithered, into an image of its own
	of the swapchain's format (XGPU_VULKAN_FORMAT_*), and returns it, NULL if
	it cannot. NULL: none (no HDR swapchain, no curve, no dither: the VR
	build's). */
	void (*display_hdr)(int hdr, float headroom, float white_nits, int white_reported);
	int (*encode_prepare)(void);
	/* the loading screen's sharp frame drawn by the GPU (port/linux/src/
	loading_art.h): its pipelines made at the start (1 if they are;
	xgpu_vulkan_post_loading_prepare). NULL: the processor draws it. */
	int (*loading_prepare)(void);
	struct xgpu_vulkan_image *(*encode)(struct xgpu_vulkan_image *image, const struct xgpu_hdr_frame *frame,
		uint8_t format, const struct xgpu_vulkan_output *output);
	/* optional: same as encode, drawing directly into target when non-NULL
	(eliminates the 4K intermediate image + vkCmdBlitImage to the swapchain) */
	struct xgpu_vulkan_image *(*encode_into)(struct xgpu_vulkan_image *image, const struct xgpu_hdr_frame *frame,
		uint8_t format, const struct xgpu_vulkan_output *output, struct xgpu_vulkan_image *target);
	/* a frame smaller than the window (display.render_scale on a computer,
	"original" resolution scaling) scaled up sharply: nearest by whole
	multiples, then linear for the rest (present_sharp). 0: linear alone
	(Android's, whose compositor scales its smaller swapchain). */
	int sharp_upscale;
};

/* 1 on success: a device that has what the backend needs (logged if not) */
int xgpu_vulkan_initialize(const struct xgpu_vulkan_options *options);
/* saves the pipeline cache and lets go of everything */
void xgpu_vulkan_shutdown(void);
/* After xgpu_vulkan_initialize failed: lets go of what it made, so that
it can be tried again (with other options: VR's runtime refused the
device, and the game plays flat). */
void xgpu_vulkan_initialize_undo(void);
/* the pipeline cache written to its file (atomically: a temporary file
renamed over it) if pipelines were made since it was last written: after a
map's preparation, and as the app goes to the background, since Android
seldom lets an app exit cleanly. Render thread. */
void xgpu_vulkan_pipeline_cache_save(void);
/* Same as xgpu_vulkan_pipeline_cache_save, but snapshots and writes on a
background thread so map preparation never stalls the render thread on disk I/O. */
void xgpu_vulkan_pipeline_cache_save_async(void);

/* what the front end's descriptions can ask of the device */
struct xgpu_vulkan_capabilities
{
	uint32_t largest_target;
	/* the most samples a target may have (a power of 2) */
	uint32_t samples;
	uint32_t anisotropy;
	/* border colours of any colour (VK_EXT_custom_border_color): else the
	shader draws them (xgpu_spirv_options border) */
	int custom_border_colors;
	/* the vertex formats of 16-bit integers converted to float
	(R16*_SSCALED): else the shader converts them */
	int scaled_shorts;
	/* DXT textures uploaded as they are (BC1 to BC3): else decoded, or ASTC
	(port/linux/astc) where the device samples ASTC 4x4 */
	int block_compression, astc;
	/* pixel shaders can write storage buffers (the visibility tests' counts
	in the shader) */
	int fragment_stores;
	/* the visibility tests' counts are better made in the shader than by
	occlusion queries, outside VR too (a driver whose queries are costly) */
	int shader_visibility;
	/* a pixel shader that may discard gets no early depth test: the front
	end makes no alpha test that cannot fail, and draws a cut-out's depth
	first (xgpu_backend.h) */
	int alpha_test_drop, cutout_prepass;
	/* a pass is kept to the part of its target it clears and draws
	(xgpu_backend.h) */
	int clear_alone;
	/* the render thread is told when the GPU has done a frame rather than
	waiting for it (xgpu_vulkan_completion_notify) */
	int completion_told;
	/* the front end scissors the draws the game bounds (xgpu_backend.h) */
	int draw_bounds;
	uint32_t multiview_views;
	int depth_clamp;
	/* Timestamp queries on the selected graphics queue. */
	int gpu_timestamps;
	/* display.hdr: a draw can read the pixel of the colour attachment it
	draws over (VK_KHR_dynamic_rendering_local_read, and sample shading for
	a multisampled target's), and the half floats are drawn into and
	blended; and those reads are in rasterization order
	(VK_EXT_rasterization_order_attachment_access), else each such draw
	is ordered after the ones before it by a barrier (two of its own
	triangles over the same pixel, unordered) */
	int color_read, raster_order;
	/* display.hdr, where the reads are not in rasterization order: the
	device's fragment shader interlock (VK_EXT_fragment_shader_interlock)
	orders a draw's own triangles over the same pixel, the pixel's
	(pixel_interlock) or each sample's (sample_interlock), each reading and
	writing the target as a storage image (xgpu_spirv_options interlock;
	the half floats as storage images, multisampled ones too) */
	int pixel_interlock, sample_interlock;
	/* pixel shaders have the subgroups' bitwise operations (Vulkan 1.1's
	subgroup arithmetic in the fragment stage): xgpu_spirv_options
	subgroups */
	int subgroups;
	/* display.ambient_occlusion "ray_traced": the device's ray queries and
	acceleration structures (VK_KHR_ray_query, VK_KHR_acceleration_structure:
	xgpu_vulkan_rt.c), unless HALO_VULKAN_NO_RAY_QUERIES */
	int ray_queries;
	/* NVIDIA Hardware Shader Execution Reordering (VK_KHR_ray_tracing_pipeline +
	VK_NV_ray_tracing_invocation_reorder), opt-in via HALO_PT_SER=1 */
	int ray_tracing_ser;
	/* VK_KHR_ray_tracing_position_fetch: fetch hit triangle vertex positions directly
	from BVH leaves in rayQueryEXT (eliminates scattered SSBO vertex loads in trace.comp) */
	int ray_tracing_position_fetch;
	/* a shader adds floats to a storage buffer atomically
	(VK_EXT_shader_atomic_float's shaderBufferFloat32AtomicAdd: the radiance
	cache's update, the old light pass), unless
	HALO_VULKAN_NO_FLOAT_ATOMICS */
	int float_atomics;
	/* the driver is Mesa RADV or Turnip (VK_DRIVER_ID_MESA_RADV /
	VK_DRIVER_ID_MESA_TURNIP): ray queries' walks written with the proceed
	ahead of the initialize, the light pass's kernels' RADV set and
	xgpu_spirv.c's ray_walk_begin (Mesa 26.3.1: RADV's lower_rq_proceed
	reads a freed initialize; Turnip's IR3 CSE dereferences NULL dsts on
	the plain walk; other drivers keep the plain walk) */
	int ray_query_proceed_first;
	/* display.output_depth: RGBA16 (unsigned normalized) targets drawn
	into, blended, multisampled, sampled linearly and copied */
	int deep_sdr;
	/* material pass G-buffer compression: A2B10G10R10_UNORM and RGBA8_UNORM
	usable as sampled, storage (write-without-format), color attachment, and blended */
	int rgb10a2_material, rgba8_material, r11g11b10f_material;
	/* display.temporal_aa "fsr": AMD FSR 4 (xgpu_vulkan_fsr4.c: AMD's DLLs
	beside the game, an eligible AMD GPU) */
	int temporal_fsr;
	/* display.temporal_aa "dlss": NVIDIA DLSS Super Resolution through NGX
	(xgpu_vulkan_dlss.c: its module beside the game, an NVIDIA GPU) */
	int temporal_dlss;
	/* ... and the GPU an NVIDIA one where DLSS's add-on could run (Linux,
	Windows): the game offers the add-on's download there (dlss_addon.c) */
	int dlss_gpu;
	/* ... and the ray-traced lighting's denoiser and upscaler NVIDIA DLSS
	Ray Reconstruction: never now (lt2 has no denoiser), 0, kept for the
	stream's capabilities' word (xgpu_stream.h's ray_reconstruction) */
	int ray_reconstruction;
	/* the ray-traced scene's render geometry's budget (MB) by the GPU's
	class: its type and device-local memory (0 without ray queries) */
	int rt_budget;
	/* Path Tracing recommended by default in first-run setup: discrete
	NVIDIA RTX (>= 8 GB) or select newer discrete AMD RDNA 3/4 (>= 12 GB) */
	int pt_recommended;
	/* the device, its Vulkan version and driver, in a few words (a
	report's: port/linux/src/report.c) */
	char device[96];
};
void xgpu_vulkan_capabilities(struct xgpu_vulkan_capabilities *capabilities);
/* the usable devices the game could draw with, found as the device was made
(display.gpu, Settings' GRAPHICS CARD: the stream's GPUS answer; none in VR) */
struct xgpu_stream_gpus;
void xgpu_vulkan_gpus(struct xgpu_stream_gpus *gpus);

/* ---------- images

The game's render targets and textures. A target can be multisampled: it
is then two images, its texture and its multisampled attachment, resolved
into the texture (xgpu_vulkan_image_resolve) before anything reads it. */

enum
{
	XGPU_VULKAN_IMAGE_2D, XGPU_VULKAN_IMAGE_3D, XGPU_VULKAN_IMAGE_CUBE, XGPU_VULKAN_IMAGE_2D_ARRAY,
	/* (a texture's kind alone: a 2D depth/stencil image's stencil, which a
	usampler2D reads) */
	XGPU_VULKAN_IMAGE_2D_STENCIL,
};

enum
{
	XGPU_VULKAN_FORMAT_NONE,
	/* 32-bit BGRA: the targets, and the textures decoded (D3DCOLOR texels) */
	XGPU_VULKAN_FORMAT_BGRA8,
	/* depth and stencil (D24S8, else D32S8 where the device has no D24S8) */
	XGPU_VULKAN_FORMAT_D24S8,
	/* DXT1 (BC1, its 1-bit alpha), DXT2 and 3 (BC2), DXT4 and 5 (BC3) */
	XGPU_VULKAN_FORMAT_DXT1,
	XGPU_VULKAN_FORMAT_DXT3,
	XGPU_VULKAN_FORMAT_DXT5,
	/* the high-res replacements' pictures: bytes red, green, blue, alpha;
	and a byte each, white's coverage (read as 1, 1, 1, the byte) */
	XGPU_VULKAN_FORMAT_RGBA8,
	XGPU_VULKAN_FORMAT_COVERAGE,
	/* four 32-bit unsigned integers (the enhanced dynamic lights' cells) */
	XGPU_VULKAN_FORMAT_RGBA32_UINT,
	/* four half floats (display.hdr's back buffer and scRGB's swapchain,
	the VR mode's light) */
	XGPU_VULKAN_FORMAT_RGBA16F,
	/* 10-bit red, green and blue, 2-bit alpha (A2B10G10R10: HDR10's
	swapchain) */
	XGPU_VULKAN_FORMAT_RGB10A2,
	/* ASTC 4x4 (LDR): DXT textures transcoded on a device without BC
	(port/linux/astc/xgpu_astc.h) */
	XGPU_VULKAN_FORMAT_ASTC,
	/* a signed byte (display.ambient_occlusion "world"'s distance field) */
	XGPU_VULKAN_FORMAT_R8_SNORM,
	/* 8-bit unsigned integer storage/sampled image (1 B/px history length) */
	XGPU_VULKAN_FORMAT_R8_UINT,
	/* (display.ambient_occlusion "world" found once a pixel: the tiles'
	masks, two 32-bit unsigned integers; the occlusion and what the surfaces
	upsample it by, four floats) */
	XGPU_VULKAN_FORMAT_RG32_UINT,
	XGPU_VULKAN_FORMAT_RGBA32F,
	/* two signed bytes (its distance-field scene's cascades) */
	XGPU_VULKAN_FORMAT_RG8_SNORM,
	/* two unsigned normalized bytes (SMAA edges) */
	XGPU_VULKAN_FORMAT_RG8,
	/* four 16-bit unsigned normalized channels (display.output_depth's SDR
	back buffer: clamped and blended as BGRA8, 65535 levels) */
	XGPU_VULKAN_FORMAT_RGBA16,
	/* a stencil alone (S8_UINT; D24S8's format where the device draws into
	none): SMAA's marks (xgpu_vulkan_post.c), an attachment only */
	XGPU_VULKAN_FORMAT_S8,
	/* Primary specular ray distance for DLSS Ray Reconstruction, in world units. */
	XGPU_VULKAN_FORMAT_R16F,
	/* Two half floats (2D screen-space motion vectors for DLSS / FSR / FrameGen). */
	XGPU_VULKAN_FORMAT_RG16F,
	/* Linear view-space depth for DLSS Ray Reconstruction, in world units. */
	XGPU_VULKAN_FORMAT_R32F,
	/* 32-bit unsigned HDR float (VK_FORMAT_B10G11R11_UFLOAT_PACK32): PT emission MRT */
	XGPU_VULKAN_FORMAT_R11G11B10F,
	/* 4x4 block-compressed BC7 UNORM (16 bytes/block; 8 bpp RGBA) */
	XGPU_VULKAN_FORMAT_BC7,
	XGPU_VULKAN_FORMAT_COUNT
};

/* an image's usage (bits) */
enum
{
	XGPU_VULKAN_USAGE_SAMPLED = 1,
	/* drawn into */
	XGPU_VULKAN_USAGE_TARGET = 2,
	/* and read where it is drawn (an input attachment: display.hdr's back
	buffer) */
	XGPU_VULKAN_USAGE_INPUT = 4,
	/* copied into while the frames are drawn (the levels of a texture the
	game renders): with a target's, its memory is its own ("memory of its
	own", xgpu_vulkan.c) */
	XGPU_VULKAN_USAGE_COPIED = 8,
	/* written as a storage image by compute kernels (lt2's, every device's:
	xgpu_vulkan_lt2_image) */
	XGPU_VULKAN_USAGE_COMPUTE = 32,
};

struct xgpu_vulkan_image_description
{
	/* XGPU_VULKAN_IMAGE_*, XGPU_VULKAN_FORMAT_*, XGPU_VULKAN_USAGE_*, its
	samples a pixel (0 or 1: one) */
	uint8_t type, format, usage, samples;
	uint32_t width, height;
	/* a 3D image's depth, an array's layers (a cube's are 6) */
	uint32_t depth_or_layers;
	uint32_t levels;
	/* the channels sampled: 0 the format's, else 0x100 and two bits for each
	of red, green, blue and alpha (red's lowest), the format's channel each
	is taken from (a Custom Edition map's: xgpu_stream.h) */
	uint32_t channels;
};

struct xgpu_vulkan_image;
struct xgpu_vulkan_alias_heap;

/* NULL if it cannot be made (logged) */
struct xgpu_vulkan_image *xgpu_vulkan_image_create(const struct xgpu_vulkan_image_description *description);
/* (after the work recorded so far that uses it) */
void xgpu_vulkan_image_destroy(struct xgpu_vulkan_image *image);

/* Physical memory-aliasing backing for non-overlapping transient images
(VK_IMAGE_CREATE_ALIAS_BIT). Probe, heap allocation, and aliased creation fail
cleanly (return 0 / NULL without calling xgpu_vulkan_fail) so callers can fall
back to individual allocations. */
int xgpu_vulkan_image_query_alias_reqs(const struct xgpu_vulkan_image_description *description,
	uint64_t *size_out, uint64_t *align_out, uint32_t *type_bits_out, int *requires_dedicated_out);
struct xgpu_vulkan_alias_heap *xgpu_vulkan_alias_heap_create(uint64_t bytes, uint32_t memory_type_bits);
void xgpu_vulkan_alias_heap_destroy(struct xgpu_vulkan_alias_heap *heap);
struct xgpu_vulkan_image *xgpu_vulkan_image_create_aliased(const struct xgpu_vulkan_image_description *description,
	struct xgpu_vulkan_alias_heap *heap, uint64_t offset);
int xgpu_vulkan_image_is_aliased(const struct xgpu_vulkan_image *image);
void xgpu_vulkan_image_alias_acquire(VkCommandBuffer cmd, struct xgpu_vulkan_image *image);
void xgpu_vulkan_image_alias_acquire_batch(VkCommandBuffer cmd,
	struct xgpu_vulkan_image *const *images, uint32_t count);
const struct xgpu_vulkan_image_description *xgpu_vulkan_image_description(const struct xgpu_vulkan_image *image);
/* its texels' stamp: a number no other image or write of this one has had,
made new as it is made and as its texels are written outside the passes
(uploads, its levels made, copies into it); the same stamp, the same
texels. Not changed by a pass that draws into it (0: NULL) */
uint64_t xgpu_vulkan_image_content(const struct xgpu_vulkan_image *image);
/* marks an image (NULL: none) as one a vertex stage samples, before
anything is written to it, and returns it: what is written to it is then
ordered before the draws' vertex stages too, as a buffer's is, not before
their fragment stages alone (xgpu_vulkan.c's AFTER_IMAGE_STAGES) */
struct xgpu_vulkan_image *xgpu_vulkan_image_vertex_read(struct xgpu_vulkan_image *image);
/* writes a region of a level and layer (a cube's face, a 3D image's slices
z to z + depth); bytes_per_row is a compressed format's row of blocks. In
the stream's order: draws recorded before it see the old texels, draws after
it the new ones. */
void xgpu_vulkan_image_upload(struct xgpu_vulkan_image *image, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
	uint32_t z, uint32_t width, uint32_t height, uint32_t depth, const void *data, uint32_t bytes_per_row,
	uint32_t bytes_per_image);
/* its levels past from from level from - 1, each from the one before
(linear), in the stream's order */
void xgpu_vulkan_image_make_levels(struct xgpu_vulkan_image *image, uint32_t from);
/* copies a level and layer of one image into a level and layer of another
of the same format (as much as both have), in the stream's order */
void xgpu_vulkan_image_copy(struct xgpu_vulkan_image *source, uint32_t source_level, uint32_t source_layer,
	struct xgpu_vulkan_image *destination, uint32_t destination_level, uint32_t destination_layer);
/* copies the depth of one single-sampled depth image into another of the
same format, size and layers (each layer), the destination's stencil kept,
in the stream's order; 0 where it cannot */
int xgpu_vulkan_image_copy_depth(struct xgpu_vulkan_image *source, struct xgpu_vulkan_image *destination);
/* copies the stencil of one single-sampled depth/stencil image of one layer
into another of the same format and size, the destination's depth kept, in
the stream's order; 0 where it cannot */
int xgpu_vulkan_image_copy_stencil(struct xgpu_vulkan_image *source, struct xgpu_vulkan_image *destination);
/* copies a rectangle (x0, y0, x1, y1) of a colour image's layer into the
same place of another's first layer, of the same format, in the stream's
order */
void xgpu_vulkan_image_copy_rectangle(struct xgpu_vulkan_image *source, uint32_t source_layer,
	struct xgpu_vulkan_image *destination, const int32_t rectangle[4]);
/* a rectangle (x0, y0, x1, y1) of a colour image's first layer stretched
over a rectangle of another's, of the same format, one sample each
(display.render_scale's 3D view into the display's back buffer): sharply
where the options allow it (as a smaller frame is presented: nearest by
whole multiples, then linear), else linear, in the stream's order */
void xgpu_vulkan_image_stretch(struct xgpu_vulkan_image *source, const int32_t from[4],
	struct xgpu_vulkan_image *destination, const int32_t to[4]);
/* a multisampled image's samples resolved into an image of one (colour:
averaged; depth and stencil: the first sample), in the stream's order. A
colour's is the mean of each pixel's light: its samples are each made that
mean first (#1227), which loses each sample's own surface, so it is for a
view drawn to its end. _kept leaves the samples as they were drawn,
averaging their codes, for a view still being drawn into: a later pass of
a surface over its own samples (the level's textures over its lightmap,
depth-equal) would otherwise find another surface's light in them, a light
outline at every edge (#1882) */
void xgpu_vulkan_image_resolve(struct xgpu_vulkan_image *multisampled, struct xgpu_vulkan_image *image);
void xgpu_vulkan_image_resolve_kept(struct xgpu_vulkan_image *multisampled, struct xgpu_vulkan_image *image);
/* reads a layer's first level as rows of 4-byte pixels (BGRA8 images:
BGRA; display.hdr's RGBA16F ones as BGRA too, clamped to [0, 1] as an SDR
display shows them, or with tone_map tone mapped into it: xgpu_hdr.h's
xgpu_hdr_sdr_pixel) from the first, after the work recorded so far: waits
for the GPU (screenshots, tests); 1 on success */
int xgpu_vulkan_read_pixels(struct xgpu_vulkan_image *image, uint32_t layer, void *pixels, uint32_t bytes_per_row,
	int tone_map);
/* an RGBA16F image's layer (display.hdr's back buffer) as it is: its half
floats, RGBA rows from the first, into *halves (malloc'd, the caller's to
free), after the work recorded so far: waits for the GPU, but leaves the
tone mapping to the caller (the screenshot key's, on the PNG's thread:
host_screenshot.c). 1 on success, 0 if it cannot be read, -1 if the image
is not RGBA16F */
int xgpu_vulkan_read_halves(struct xgpu_vulkan_image *image, uint32_t layer, uint16_t **halves);
/* an RGBA32Uint image's layer as it is (four words a pixel, rows from the
first) into *words (malloc'd, the caller's to free), as read_halves; -1 if
the image is not RGBA32Uint (HALO_LT_MATERIAL_CHECK's words) */
int xgpu_vulkan_read_words(struct xgpu_vulkan_image *image, uint32_t layer, uint32_t **words);
/* an RGBA32F image's layer as it is (four floats a pixel) into *floats, as
read_words (-1 another format; lt2's light, the replay's views) */
int xgpu_vulkan_read_floats(struct xgpu_vulkan_image *image, uint32_t layer, float **floats);
/* a 2D colour image's bytes' digest (0: none), waiting for the GPU */
uint64_t xgpu_vulkan_image_digest(struct xgpu_vulkan_image *image);
/* a layer's first level copied, after the work recorded so far, into a
buffer of its own without waiting for the GPU (a screenshot's, a Save
Report's: a 4K display.hdr frame read back and copied held the render
thread, and the game, about 50 ms; lt2's bake for its disk cache): NULL
where it cannot be (a format other than BGRA8, RGBA16F, RGBA16 or
RGBA32_UINT, both buffers in use, no memory), for the caller to read it as
before. *format: its pixels' (XGPU_VULKAN_FORMAT_*: one of those four). xgpu_vulkan_readback_wait, on any thread but the render
thread's (whose submission it waits for), waits for the GPU to have copied
it and gives its rows from the first, NULL if they never come (the device
lost, the renderer shut down); xgpu_vulkan_readback_release, on any thread,
lets go of it, once, waited for or not; xgpu_vulkan_readback_done, on the
render thread too, its rows if the GPU has copied it, else NULL, never
waiting */
struct xgpu_vulkan_readback;
struct xgpu_vulkan_readback *xgpu_vulkan_readback_begin(struct xgpu_vulkan_image *image, uint32_t layer, int *format);
const void *xgpu_vulkan_readback_wait(struct xgpu_vulkan_readback *readback);
const void *xgpu_vulkan_readback_done(struct xgpu_vulkan_readback *readback);
void xgpu_vulkan_readback_release(struct xgpu_vulkan_readback *readback);

/* ---------- samplers */

enum
{
	XGPU_VULKAN_FILTER_POINT, XGPU_VULKAN_FILTER_LINEAR,
};

/* the mip filter: none (the first level alone), nearest level, between
levels */
enum
{
	XGPU_VULKAN_MIP_NONE, XGPU_VULKAN_MIP_POINT, XGPU_VULKAN_MIP_LINEAR,
};

enum
{
	XGPU_VULKAN_ADDRESS_WRAP, XGPU_VULKAN_ADDRESS_MIRROR, XGPU_VULKAN_ADDRESS_CLAMP, XGPU_VULKAN_ADDRESS_BORDER,
	/* XGPU_ADDRESS_REGION: the shader's (xgpu_vulkan_stream.c's
	border_axes), clamped to the edge here */
	XGPU_VULKAN_ADDRESS_REGION = 5,
	/* XGPU_ADDRESS_MSDF (on w): the shader's (xgpu_vulkan_stream.c's
	border_axes), repeated here */
	XGPU_VULKAN_ADDRESS_MSDF = 6,
};

/* zeroed before it is filled (it is compared whole) */
struct xgpu_vulkan_sampler_description
{
	uint8_t minify, magnify, mip;
	uint8_t address[3];
	/* 1 for none */
	uint8_t anisotropy;
	uint8_t pad;
	float lod_bias;
	/* the most detailed level sampled */
	float min_lod;
	/* ARGB, 8 bits each (address border) */
	uint32_t border_color;
};

/* the sampler of a description, made the first time; VK_NULL_HANDLE if it
cannot be */
VkSampler xgpu_vulkan_sampler(const struct xgpu_vulkan_sampler_description *description);

/* ---------- shaders and pipelines */

/* a shader module of SPIR-V words (count of them): the same for the same
words; VK_NULL_HANDLE if it cannot be made (logged) */
VkShaderModule xgpu_vulkan_shader(const uint32_t *words, size_t count);
/* the same, for words that never change while the game runs (the fixed
programs built into it, xgpu_vulkan_vr_shaders.c): found again by their
address, without reading the words again, as a composition draw each frame
asks for them */
VkShaderModule xgpu_vulkan_shader_constant(const uint32_t *words, size_t count);

/* the vertex inputs' bindings: the 16 streams', and the one of the inputs
no stream feeds (a vec4 each, every vertex the same) */
#define XGPU_VULKAN_BINDING_CONSTANT 16
#define XGPU_VULKAN_BINDINGS 17
/* the colour attachments a pass may have past its first (the motion's the
first of them: xgpu_vulkan_set_extra_targets); more than the device's
maxColorAttachments allows (Vulkan's least 4; desktop GPUs, RADV and
MoltenVK 8) are never bound */
#define XGPU_VULKAN_EXTRA_TARGETS 7

struct xgpu_vulkan_attribute
{
	/* VkFormat (VK_FORMAT_UNDEFINED: not read), its binding and offset */
	uint32_t format;
	uint8_t binding, pad;
	uint16_t offset;
};

/* the primitives' kinds the pipeline draws (its topology's class: the
topology itself is the draw's) */
enum
{
	XGPU_VULKAN_CLASS_POINTS, XGPU_VULKAN_CLASS_LINES, XGPU_VULKAN_CLASS_TRIANGLES,
};

/* Which VkPipelineLayout a graphics pipeline uses.
XGPU_VULKAN_LAYOUT_GAME is the Xbox D3D8 graphics layout (draw, textures,
input/empty, occlusion, optional rt_hit). XGPU_VULKAN_LAYOUT_HOST_PASS is the
dedicated lightweight layout for host-owned G-buffer passes (terrain_clutter,
future GPU-indirect/surface_sim passes) so adding host-pass bindings never
invalidates game pipelines. */
enum xgpu_vulkan_pipeline_layout_kind
{
	XGPU_VULKAN_LAYOUT_GAME = 0,
	XGPU_VULKAN_LAYOUT_HOST_PASS = 1
};

/* What a pipeline bakes in: the shaders, the vertex layout and the
pipeline key's fixed-function fields (xgpu_backend.h's XGPU_* values,
named as struct xgpu_pipeline_key names them), and the targets' formats
(XGPU_VULKAN_FORMAT_*) and samples. Zeroed before it is filled (it is
hashed and compared whole). */
struct xgpu_vulkan_pipeline_description
{
	VkShaderModule vertex_shader, pixel_shader;
	struct xgpu_vulkan_attribute attributes[16];
	uint16_t strides[XGPU_VULKAN_BINDINGS];
	uint8_t primitive_class;
	uint8_t blend, blend_source, blend_destination, blend_operation;
	uint8_t color_mask;
	uint8_t depth_test, depth_function, depth_write;
	uint8_t stencil_test, stencil_function, stencil_fail, stencil_depth_fail, stencil_pass;
	uint8_t stencil_read_mask, stencil_write_mask;
	/* raster: the Xbox screen's front winding (rows from the top, as
	Vulkan's framebuffers have them) */
	uint8_t cull, front_counter_clockwise, cull_front;
	uint8_t fill, depth_bias;
	uint8_t color_format, depth_format, samples;
	/* the pixel shader writes the sample mask, or counts samples (early
	fragment tests): nothing to the pipeline but its key */
	uint8_t view_mask, depth_clamp;
	/* the pixel shader reads the pixel it draws over and blends with it
	itself (display.hdr: capabilities color_read): the blend's fields are
	not the pipeline's */
	uint8_t color_read;
	/* and, interlocked (capabilities pixel_interlock), reads and writes it
	as a storage image: the pipeline writes no colour */
	uint8_t color_store;
	/* display.temporal_aa: the motion's attachment, the second (its format,
	XGPU_VULKAN_FORMAT_*, 0 none), and the channels written into it */
	uint8_t motion_format, motion_mask;
	/* the extra targets past the second (xgpu_vulkan_set_extra_targets):
	the third attachment's format on (0 none: no more), each written whole,
	never blended */
	uint8_t extra_formats[XGPU_VULKAN_EXTRA_TARGETS - 1];
	/* (each bit an extra target past the second its draws leave as it is:
	bit 0 the third attachment's) */
	uint8_t extra_unwritten;
	/* Track 2 layered sky capture: track exact background transmittance T_bg in
	alpha (cleared to 1.0) across opaque, alpha-blended, and additive sky draws */
	uint8_t sky_layer_alpha;
	/* the attachments past the first blended too (a decal drawn into the
	material pass's targets, xgpu_vulkan_stream.c's decal_draw): the second
	(motion_blended) and each extra target of extra_blended's bits (bit 0
	the third attachment's) with the first's blend, through their own write
	masks; each of extra_added's bits added to (source and destination
	factors one, the operation add) */
	uint8_t motion_blended, extra_blended, extra_added;
	/* enum xgpu_vulkan_pipeline_layout_kind (default 0: XGPU_VULKAN_LAYOUT_GAME) */
	uint8_t layout_kind;
};

/* the pipeline of a description, made the first time; VK_NULL_HANDLE if it
cannot be */
VkPipeline xgpu_vulkan_pipeline(const struct xgpu_vulkan_pipeline_description *description);
/* the pipeline where it is made; else none (VK_NULL_HANDLE), and it is made
apart from the draws, on the compilers, never waited for (display.ambient_
occlusion "world"'s, while their stand-ins draw) */
VkPipeline xgpu_vulkan_pipeline_ready(const struct xgpu_vulkan_pipeline_description *description);
/* every pipeline_ready a draw asks for made and waited for, as with
debug.frame_time (the replay's: what a frame draws never depends on when its
pipelines' compilers finished, so a replay played from its start again after
a reload, its pipelines all made, draws what its first play drew) */
void xgpu_vulkan_pipelines_waited(int waited);
/* Replays and fixed-step captures require the same readiness for compute. */
int xgpu_vulkan_pipelines_must_wait(void);
/* the stream in play (a map prepared; a preparation begun,
xgpu_vulkan_preparation_service's, ends it): a pipeline asked for ahead
(xgpu_vulkan_pipeline_prepare) is made on the compilers, and one
xgpu_vulkan_pipeline makes or waits for on the render thread is said */
void xgpu_vulkan_pipelines_in_play(int in_play);
/* Queue preparation without requiring the handle yet. Nonzero means the
request was accepted or already ready; PREPARED drains every accepted job. */
int xgpu_vulkan_pipeline_prepare(const struct xgpu_vulkan_pipeline_description *description);
/* cumulative distinct native pipeline requests, including failed ones */
uint64_t xgpu_vulkan_pipeline_count(void);
/* watch told of each pipeline asked for the first time, as it is asked for
(NULL: none); the stream's, after a map's preparation: what it missed */
void xgpu_vulkan_pipeline_watch(void (*watch)(const struct xgpu_vulkan_pipeline_description *description));
/* Render-owner callback while waiting for preparation queue space or results.
It must not request another pipeline or access the pipeline cache. */
void xgpu_vulkan_preparation_service(void (*service)(void));
/* the preparation's service called now (a wait of its own: lt2's kernels made on threads) */
void xgpu_vulkan_preparation_serve(void);
/* while a map's preparation has made pipelines a while: how many of how many
asked for (host_render_stream.h's preparation_progress); 0 otherwise */
int xgpu_vulkan_preparation_progress(void *context, uint32_t *done, uint32_t *total);
/* pipelines made in the pipeline cache besides the compilers' (lt2's kernels): the next save writes them */
void xgpu_vulkan_pipeline_cache_grew(unsigned made);
void xgpu_vulkan_pipeline_cache_rdlock(void);
void xgpu_vulkan_pipeline_cache_rdunlock(void);
VkPipelineCache xgpu_vulkan_worker_cache_make(void);
void xgpu_vulkan_worker_cache_destroy(VkPipelineCache cache);
void xgpu_vulkan_worker_caches_merge(const VkPipelineCache *caches, uint32_t count);
int xgpu_vulkan_pipeline_cache_probe_ok(void);
int xgpu_vulkan_pipeline_stats_on(void);
void xgpu_vulkan_pipeline_stats_log(VkPipeline pipeline, const char *name);

/* ---------- data the GPU reads */

/* a buffer range */
struct xgpu_vulkan_range
{
	VkBuffer buffer;
	VkDeviceSize offset;
};

/* size bytes of the upload ring for the work recorded from now on, aligned
to alignment (a power of 2): where to write them, and their range; NULL if
the ring cannot have them */
void *xgpu_vulkan_upload(uint32_t size, uint32_t alignment, struct xgpu_vulkan_range *range);
/* wraps the guest command stream ring in a zero-copy vertex/index VkBuffer
via VK_EXT_external_memory_host when supported (NULL/0 tears it down);
returns 1 when active, 0 when unavailable (falls back to xgpu_vulkan_upload) */
int xgpu_vulkan_set_stream_ring(void *ring, uint32_t size);
/* if [data, data + bytes) lies inside the zero-copy command stream ring and
its offset is aligned to alignment (a power of 2), populates *range and
returns 1; otherwise returns 0 */
int xgpu_vulkan_stream_ring_range(const void *data, uint32_t bytes, uint32_t alignment,
	struct xgpu_vulkan_range *range);

/* a buffer of the backend's that draws read (the mirror's segments): NULL
if it cannot be made */
struct xgpu_vulkan_buffer;
struct xgpu_vulkan_buffer *xgpu_vulkan_buffer_create(uint32_t size);
struct xgpu_vulkan_buffer *xgpu_vulkan_buffer_create_mirror(uint32_t size);
/* a small dynamic buffer in ReBAR (HOST_VISIBLE | DEVICE_LOCAL | HOST_COHERENT)
when available, falling back cleanly to BUFFER_HOST on non-ReBAR GPUs */
struct xgpu_vulkan_buffer *xgpu_vulkan_buffer_create_bar_dynamic(uint32_t size);
/* first-class zero-copy multi-buffered dynamic buffer (DEVICE_LOCAL | HOST_VISIBLE |
HOST_COHERENT on integrated UMA >= 256 MiB and discrete ReBAR >= 1 GiB, unless
HALO_VULKAN_DIRECT_UPLOAD=0): eliminates staging ring copies, vkCmdCopyBuffer,
and TRANSFER -> COMPUTE barriers; transparently falls back to DEVICE_LOCAL +
staging on non-ReBAR GPUs with zero caller-side branches.
IMPORTANT: direct-mapped pointers may be write-combined (WC) ReBAR VRAM —
callers MUST perform write-only sequential writes and NEVER read back on CPU. */
#define XGPU_VULKAN_BUFFER_DYNAMIC_DIRECT 1u
struct xgpu_vulkan_buffer *xgpu_vulkan_buffer_create_dynamic(uint32_t size, VkBufferUsageFlags usage);
int xgpu_vulkan_buffer_is_direct(const struct xgpu_vulkan_buffer *buffer);
void *xgpu_vulkan_buffer_map_direct(struct xgpu_vulkan_buffer *buffer, uint32_t size, uint32_t *out_offset);
int xgpu_vulkan_buffer_dynamic_upload(struct xgpu_vulkan_buffer *buffer, uint32_t offset, const void *data,
	uint32_t size);
int xgpu_vulkan_buffer_write_direct_idle(struct xgpu_vulkan_buffer *buffer, uint32_t offset, const void *data,
	uint32_t size);
int xgpu_vulkan_buffer_descriptor(struct xgpu_vulkan_buffer *buffer, VkDescriptorBufferInfo *info);
uint32_t xgpu_vulkan_buffer_offset(const struct xgpu_vulkan_buffer *buffer);
void xgpu_vulkan_buffer_mark_async(struct xgpu_vulkan_buffer *buffer, uint64_t async_serial);
int xgpu_vulkan_buffer_pin_offset(struct xgpu_vulkan_buffer *buffer, VkDeviceSize offset, uint32_t *out_slot);
void xgpu_vulkan_buffer_unpin_slot(struct xgpu_vulkan_buffer *buffer, uint32_t slot, uint64_t serial);
/* its handle, for a draw recorded now (which then reads it) */
VkBuffer xgpu_vulkan_buffer_handle(struct xgpu_vulkan_buffer *buffer);
/* its bytes, as the CPU last wrote them */
const void *xgpu_vulkan_buffer_contents(const struct xgpu_vulkan_buffer *buffer);
/* writes into it: in the stream's order (draws recorded before it read the
old bytes), or, unused (no work the GPU still has reads those bytes), at
once. A device buffer's (xgpu_vulkan_buffer_create_device) always in the
stream's order, outside the passes, unused or not: never renamed */
void xgpu_vulkan_buffer_write(struct xgpu_vulkan_buffer *buffer, uint32_t offset, const void *data, uint32_t size,
	int unused);
/* a non-overlapping byte region of a buffer, for xgpu_vulkan_buffer_write_ordered_batch */
struct xgpu_vulkan_buffer_region
{
	uint32_t offset;
	const void *bytes;
	uint32_t size;
};
/* writes count non-overlapping regions in the stream's order, outside the
passes (never renames), with one pair of barriers and one vkCmdCopyBuffer per
staging chunk; 1 on success, 0 on failure */
int xgpu_vulkan_buffer_write_ordered_batch(struct xgpu_vulkan_buffer *buffer,
	const struct xgpu_vulkan_buffer_region *regions, uint32_t count);

/* ---------- drawing */

/* draws go to a colour image and a depth image (NULL for none) from now
on; their layer (a layered target's) */
void xgpu_vulkan_set_targets(struct xgpu_vulkan_image *color, struct xgpu_vulkan_image *depth, uint32_t layer);
/* views is 1, 2 or 4, relative to the image view's first layer. */
void xgpu_vulkan_set_target_views(struct xgpu_vulkan_image *color, struct xgpu_vulkan_image *depth,
	uint32_t layer, uint32_t views);
/* display.temporal_aa: the motion drawn into motion (NULL none) as the second
colour attachment of the passes into color (the 3D view's target, while a
window's objects draw); whether the targets bound now draw it */
void xgpu_vulkan_set_motion_target(struct xgpu_vulkan_image *motion, struct xgpu_vulkan_image *color);
int xgpu_vulkan_motion_bound(void);
/* the colour attachments past the first, as the motion's is (the motion's
call is this one with one): count images (at most XGPU_VULKAN_EXTRA_TARGETS,
each of color's size) drawn as attachments 2 on of the passes into color
(NULL none), loaded and stored; a draw's pipeline names their formats
(motion_format, then extra_formats) */
void xgpu_vulkan_set_extra_targets(struct xgpu_vulkan_image *const *extras, uint32_t count,
	struct xgpu_vulkan_image *color);
/* Copy to a runtime image of the matching channel order or exact depth
format. It enters and leaves in COLOR_ATTACHMENT_OPTIMAL (colour) or
DEPTH_STENCIL_ATTACHMENT_OPTIMAL (depth); OpenXR owns its lifetime. */
void xgpu_vulkan_image_to_runtime(struct xgpu_vulkan_image *source, VkImage destination,
	uint32_t layers);

/* the clears' parts: the interface's XGPU_CLEAR_* (the colour's channels
are cleared where their bits are set) */
enum
{
	XGPU_VULKAN_CLEAR_RED = 1, XGPU_VULKAN_CLEAR_GREEN = 2, XGPU_VULKAN_CLEAR_BLUE = 4, XGPU_VULKAN_CLEAR_ALPHA = 8,
	XGPU_VULKAN_CLEAR_COLOR = 16, XGPU_VULKAN_CLEAR_DEPTH = 32, XGPU_VULKAN_CLEAR_STENCIL = 64,
	XGPU_VULKAN_CLEAR_ALONE = 128,
	XGPU_VULKAN_CLEAR_EXTRAS = 256,
	XGPU_VULKAN_CLEAR_SKIP_LAST_EXTRA = 512,
	XGPU_VULKAN_CLEAR_CHANNELS = 15,
};

/* rectangles (left, top, width, height in the targets' pixels; none:
nothing, as OpenGL's) of the parts XGPU_VULKAN_CLEAR_* of the bound
targets. Every channel of the colour, depth and stencil are cleared (a
whole attachment's as its pass begins); some of the colour's channels alone
are a triangle over each rectangle, drawn through their write mask, as
OpenGL's glClear writes through glColorMask. */
void xgpu_vulkan_clear(const int32_t (*rectangles)[4], uint32_t count, uint32_t parts, const float color[4], float depth,
	uint32_t stencil);
/* the pipeline xgpu_vulkan_clear draws a clear of parts with (some of the
colour's channels) into the bound targets, queued for the pipelines'
compiler (a map's preparation); nonzero if it was accepted, or none is
needed */
int xgpu_vulkan_clear_prepare(uint32_t parts);

/* the dynamic state (struct xgpu_dynamic_state), in the targets' pixels */
struct xgpu_vulkan_dynamic_state
{
	int32_t viewport[4];
	int32_t scissor[4];
	float depth_range[2];
	uint32_t stencil_reference;
	float blend_color[4];
	/* the slope factor and the offset in the depth's units (the offset
	the shaders' where depth is reversed: xgpu_reversed_depth_bias) */
	float depth_bias[2];
};

/* a stage's texture: its image (NULL: none, a stand-in of its kind is
sampled) and how it is sampled (XGPU_VULKAN_IMAGE_*, the shader's), and its
sampler */
struct xgpu_vulkan_texture
{
	struct xgpu_vulkan_image *image;
	uint8_t kind;
	VkSampler sampler;
};
/* a draw's textures: the four stages', then a model's material maps
(xgpu_spirv.h's XGPU_SPIRV_BINDING_NORMAL_MAP, _ORM_MAP; none: stand-ins),
then a seventh the game's shaders never read: the light pass's compose's
decals' light (lt/compose.frag's binding 6, xgpu_vulkan_lt_compose) */
#define XGPU_VULKAN_TEXTURES 7

enum
{
	XGPU_VULKAN_TOPOLOGY_POINTS, XGPU_VULKAN_TOPOLOGY_LINES, XGPU_VULKAN_TOPOLOGY_LINE_STRIP,
	XGPU_VULKAN_TOPOLOGY_TRIANGLES, XGPU_VULKAN_TOPOLOGY_TRIANGLE_STRIP, XGPU_VULKAN_TOPOLOGY_TRIANGLE_FAN,
};

/* a draw: its pipeline, topology and dynamic state; its vertices' bindings
(those of bindings' bits) and indices (16-bit; buffer VK_NULL_HANDLE: none);
the vertex constants and uniforms (ranges of the upload ring, or another
buffer's, at most 64 KB each); the stages' textures; and the count of
vertices or indices, the first index and the offset added to each index.
dynamic_lights: its pixel shader reads the enhanced dynamic lights' block
and cells (xgpu_vulkan_dynamic_lights_upload); reads_depth: it samples
the bound depth attachment (the VR mode's effects), and is drawn in a pass
that writes neither depth nor stencil; writes_depth: its pipeline writes
depth or stencil, and is not drawn in such a pass */
struct xgpu_vulkan_draw
{
	VkPipeline pipeline;
	uint8_t topology, dynamic_lights, reads_depth, writes_depth;
	/* its pixel shader reads display.ambient_occlusion "world"'s field and
	block (XGPU_VULKAN_SET_OCCLUSION) */
	uint8_t ambient_occlusion;
	/* its pipeline reads the colour attachment (color_read): the
	attachment bound as its input, the draw ordered after the pass's
	draws before it */
	uint8_t reads_color;
	/* its pipeline writes it as a storage image (color_store): the draw
	ordered after the pass's draws before it and before those after it */
	uint8_t stores_color;
	/* HALO_VULKAN_DRAW_TIMES (measuring): the game's draw's kind, its
	pixel key's ambient_occlusion, its pipeline key's lighting and its
	per_pixel_lighting, and XGPU_VULKAN_DRAW_GAME; zeros the backend's own */
	uint8_t kind[4];
	const struct xgpu_vulkan_dynamic_state *dynamic;
	uint32_t bindings;
	struct xgpu_vulkan_range vertices[XGPU_VULKAN_BINDINGS];
	struct xgpu_vulkan_range indices;
	struct xgpu_vulkan_range constants, uniforms;
	struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES];
	uint32_t count, first_index;
	int32_t vertex_offset;
	uint32_t instance_count, first_instance;
};

#define XGPU_VULKAN_DRAW_GAME 0x80
void xgpu_vulkan_draw(const struct xgpu_vulkan_draw *draw);


/* display.ambient_occlusion "world" (xgpu_vulkan_world_ao.c, xgpu_stream.h's
struct xgpu_world_ao_block), which the draws lighting by it read
(xgpu_vulkan_draw's ambient_occlusion) in the pipeline layout's set
XGPU_VULKAN_SET_OCCLUSION (xgpu_spirv.h's XGPU_SPIRV_SET_OCCLUSION; its
binding 0 unused): the structure's distance
field, its atlas of bricks (a 3D image of signed bytes, linear, clamped to
its edge) and its table of cells (a 3D RGBA8 image, read by texel), each a
1x1x1 far-outside stand-in where the field is not whole, and the window's
block (a uniform buffer) */
/* display.hdr's input set's binding of the colour target as a storage
image, for the interlocked draws (xgpu_spirv.h's XGPU_SPIRV_BINDING_STORE;
the input attachment is binding 0) */
#define XGPU_VULKAN_BINDING_STORE 1

#define XGPU_VULKAN_SET_OCCLUSION 3
/* (where the device has ray queries) what their hits read: the hit table
(a storage buffer) and the textures' slots (xgpu_vulkan_rt.c) */
#define XGPU_VULKAN_SET_RT_HITS 4
/* Dedicated lightweight pipeline layout set indices for XGPU_VULKAN_LAYOUT_HOST_PASS:
set 0 = draw_layout (compatible with XGPU_VULKAN_LAYOUT_GAME set 0),
set 1 = occlusion_layout, set 2 = host_pass_ext_layout, set 3 = rt_hit_layout (optional) */
#define XGPU_VULKAN_HOST_SET_DRAW 0
#define XGPU_VULKAN_HOST_SET_OCCLUSION 1
#define XGPU_VULKAN_HOST_SET_EXT 2
#define XGPU_VULKAN_HOST_SET_RT_HITS 3
#define XGPU_VULKAN_BINDING_RT_HIT_TABLE 0
#define XGPU_VULKAN_BINDING_RT_HIT_TEXTURES 1
#define XGPU_VULKAN_BINDING_WORLD_SDF 1
#define XGPU_VULKAN_BINDING_WORLD_AO 2
#define XGPU_VULKAN_BINDING_WORLD_SDF_TABLE 3
/* (and the static scenery's pages of the level's occlusion: a 2D array of
bytes, linear, clamped, a 1x1 page of none where they have not all come) */
#define XGPU_VULKAN_BINDING_WORLD_AO_SCENERY 4
/* (and the vehicles' occlusion fields' atlas: a 3D image of four halves,
linear, clamped, a texel of none where it has not all come) */
#define XGPU_VULKAN_BINDING_WORLD_AO_OBJECTS 5
/* (and the occlusion found once a pixel, which the draws that read it
read: a 2D image of four floats, read by texel, a 1x1 of 1 where none is
found) */
#define XGPU_VULKAN_BINDING_WORLD_AO_PIXELS 6
/* (and, where the device has ray queries, the ray-traced scene's top-level
acceleration structure: xgpu_vulkan_rt_scene) */
#define XGPU_VULKAN_BINDING_WORLD_AO_SCENE 8
/* (the scene again, where its twin with every object triangle a candidate
was: the walks leave an object out with gl_RayFlagsNoOpaqueEXT on the scene
itself, and no shader declares it now; xgpu_vulkan_rt_scene_candidates) */
#define XGPU_VULKAN_BINDING_WORLD_AO_SCENE_CANDIDATES 15
/* (and display.shadows "ray_traced"'s dynamic lights' shadows' mask, which
the surfaces found once a pixel read: a 2D image of four bytes, a channel a
light, read by texel, a 1x1 of every light seen where none is traced;
xgpu.h's XGPU_DYNAMIC_LIGHTS_SHADOWED) */
#define XGPU_VULKAN_BINDING_LIGHT_SHADOWS 9
/* the enhanced flashlight's shadow map in the draw set, and its size (xgpu_spirv.h's
XGPU_SPIRV_BINDING_FLASHLIGHT_SHADOW, xgpu.h's XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_SHADOW_SIZE) */
#define XGPU_VULKAN_BINDING_FLASHLIGHT_SHADOW 5
#define XGPU_VULKAN_FLASHLIGHT_SHADOW_SIZE 512
/* (and display.rt_bounce's bounced light, which the surfaces found once a
pixel add: a 2D image of four halves, read by texel, a 1x1 of none where
none is traced; xgpu_spirv.h's XGPU_SPIRV_BINDING_RT_BOUNCE) */
#define XGPU_VULKAN_BINDING_RT_BOUNCE 10
/* (and the light table the one light model's forward receivers read:
xgpu_spirv.h's XGPU_SPIRV_BINDING_LT_TABLE; lt2 has none, so always the
empty table: XGPU_VULKAN_LT_TABLE_TEXELS across, one row of
XGPU_VULKAN_LT_KIND_CLASSIC, xgpu_spirv.h's XGPU_SPIRV_LT_TABLE_TEXELS and
XGPU_SPIRV_LT_KIND_CLASSIC) */
#define XGPU_VULKAN_BINDING_LT_TABLE 11
#define XGPU_VULKAN_LT_TABLE_TEXELS 8
#define XGPU_VULKAN_LT_KIND_CLASSIC (-1)
/* (and the ray-traced lighting's light grid, which its transparents and
forward receivers read: xgpu_spirv.h's XGPU_SPIRV_BINDING_LT_GRID; the
bounced light's stand-in, a 1x1 of zeros, where there is none:
xgpu_vulkan_lt_grid_set) */
#define XGPU_VULKAN_BINDING_LT_GRID 12
/* (and forward glass's own reflections, which a glass draw's reflection
stage reads at its pixel: xgpu_spirv.h's XGPU_SPIRV_BINDING_LT_GLASS; the
bounced light's stand-in, a 1x1 of zeros (nothing reflected), where there is
none: xgpu_vulkan_lt_glass_set) */
#define XGPU_VULKAN_BINDING_LT_GLASS 13
/* (and the sky map, the visible sky's light, which the light pass's
kernels read: lt/sky.glsl's sky_map; the bounced light's stand-in, a 1x1 of
zeros (no sky light), where there is none: xgpu_vulkan_lt_sky_set) */
#define XGPU_VULKAN_BINDING_LT_SKY 14
/* (and lt2's light as the output's pixels read it, with no light image at
the output's resolution: lt/lt2_light_read.glsl. Its light at the lighting's
resolution is the bounced light's binding (XGPU_VULKAN_BINDING_RT_BOUNCE);
these XGPU_VULKAN_LT2_READS more, from XGPU_VULKAN_BINDING_LT2_READ: the
pre-pass's inputs and guides at the lighting's resolution, its inputs and
guides at the output's, lane H's reflect image, its mirrors at the output's
resolution, lane F's suns at the output's, lane V's sun in the fog at the
lighting's, and the 16x1 RGBA32F reader metadata (lt2_read_meta, binding 24);
the bounced light's stand-in where none: xgpu_vulkan_lt2_read_set) */
#define XGPU_VULKAN_BINDING_LT2_READ 16
#define XGPU_VULKAN_LT2_READS 9
/* PT model cubemap blur/tint table (2 * XGPU_WORLD_RT_TEXTURES uints = 8 KB, written by lt2_reflect_cube_mean.comp)
 * bound in XGPU_VULKAN_SET_OCCLUSION for direct PT-native model G-buffer emission in material_draw_model_pt.frag */
#define XGPU_VULKAN_BINDING_PT_CUBES 25
void xgpu_vulkan_pt_cubes_set(struct xgpu_vulkan_buffer *buffer);
/* the bounced light the occlusion's sets name from now on (NULL: the
stand-in), and whether they name this one */
void xgpu_vulkan_rt_bounce_set(struct xgpu_vulkan_image *image);
struct xgpu_vulkan_image *xgpu_vulkan_rt_bounce_image(void);
int xgpu_vulkan_rt_bounce_bound(const struct xgpu_vulkan_image *image);
/* the light grid the occlusion's sets name from now on
(XGPU_VULKAN_BINDING_LT_GRID; NULL: the stand-in, none), and whether they
name this one */
void xgpu_vulkan_lt_grid_set(struct xgpu_vulkan_image *image);
/* forward glass's own reflections the occlusion's sets name from now on
(XGPU_VULKAN_BINDING_LT_GLASS; NULL: the stand-in, none) */
void xgpu_vulkan_lt_glass_set(struct xgpu_vulkan_image *image);
/* the sky map the occlusion's sets name from now on
(XGPU_VULKAN_BINDING_LT_SKY; NULL: the stand-in, none) */
void xgpu_vulkan_lt_sky_set(struct xgpu_vulkan_image *image);
/* lt2's light's readers' images the occlusion's sets name from now on, in
XGPU_VULKAN_BINDING_LT2_READ's order (NULL each: the stand-in) */
void xgpu_vulkan_lt2_read_set(struct xgpu_vulkan_image *const images[XGPU_VULKAN_LT2_READS]);
int xgpu_vulkan_lt_grid_bound(const struct xgpu_vulkan_image *image);
/* display.rt_bounce's passes (xgpu_vulkan_gi.c): the window's lights (the
stream's RT_BOUNCE), the passes drawn after the pre-pass (its inputs and
its pass's uniforms; where the device has ray queries) and the stand-in
named again as the next pre-pass begins */
struct xgpu_stream_rt_bounce;
struct xgpu_world_ao_pass;
void xgpu_vulkan_rt_bounce_lights(const struct xgpu_stream_rt_bounce *record);
void xgpu_vulkan_rt_bounce_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass);
void xgpu_vulkan_rt_bounce_end(void);
struct xgpu_world_ao_pass;
/* the mask the occlusion's sets name from now on (NULL: the stand-in), and
whether they name this one */
void xgpu_vulkan_light_shadows_set(struct xgpu_vulkan_image *image);
int xgpu_vulkan_light_shadows_bound(const struct xgpu_vulkan_image *image);
/* display.shadows "ray_traced"'s passes (xgpu_vulkan_light_shadows.c): their
pipelines made as a map's are (ray queries: the device has them), and the
passes drawn after the pre-pass (its inputs, of the window's target's
size, and its pass's uniforms) for the shadowed lights (the cells' texels
from xgpu.h's XGPU_DYNAMIC_LIGHTS_SHADOWED: none, no pass), their mask then
what the surfaces read until the next pre-pass begins
(xgpu_vulkan_light_shadows_end: the stand-in) */
void xgpu_vulkan_light_shadows_prepare(int ray_queries);
void xgpu_vulkan_light_shadows_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const uint32_t (*shadowed)[4]);
void xgpu_vulkan_light_shadows_end(void);
/* the enhanced flashlight's shadow map (xgpu.h's XGPU_DYNAMIC_LIGHTS_FLASHLIGHT):
its image, which the draw set names (xgpu_vulkan.c), and its pass, drawn as
the frame's lights come with a shadowed slot (cells: the cells as the GPU
has them, xgpu_vulkan_stream.c), its pipeline made the first time; 1 if
it drew */
struct xgpu_vulkan_image *xgpu_vulkan_flashlight_shadow_image(void);
int xgpu_vulkan_flashlight_draw(const unsigned char *cells);
struct xgpu_world_ao_block;
/* the stand-ins and the sampler made (the core's start): 0 if they cannot be */
int xgpu_vulkan_world_ao_create(void);
/* slices z_first to z_first + z_count - 1 of a width x height x depth part
of the field (XGPU_STREAM_WORLD_AO_TABLE or _ATLAS), in the stream's order
(width 0: both let go of), and the window's block from now on (NULL: none,
zeros) */
void xgpu_vulkan_world_ao_field(uint32_t part, uint32_t width, uint32_t height, uint32_t depth, uint32_t z_first,
	uint32_t z_count, const void *data);
void xgpu_vulkan_world_ao_window(const struct xgpu_world_ao_block *block);
/* a box of the distance-field scene's cascades (xgpu_stream.h's
WORLD_AO_CASCADES; width 0 released), and their image (a stand-in of
nothing where there is none) */
void xgpu_vulkan_world_ao_cascades(uint32_t x, uint32_t y, uint32_t z, uint32_t width, uint32_t height, uint32_t depth,
	const void *data);
struct xgpu_vulkan_image *xgpu_vulkan_world_ao_cascades_image(void);
/* (the core's occlusion set) the field's atlas and table or the stand-ins,
the sampler, the block's range in the ring for the submission of that
serial (0: none), and a number that changes whenever any of them does */
struct xgpu_vulkan_image *xgpu_vulkan_world_ao_field_image(void);
struct xgpu_vulkan_image *xgpu_vulkan_world_ao_table_image(void);
struct xgpu_vulkan_image *xgpu_vulkan_world_ao_scenery_image(void);
struct xgpu_vulkan_image *xgpu_vulkan_world_ao_objects_image(void);
VkSampler xgpu_vulkan_world_ao_sampler(void);
/* the occlusion found once a pixel the draws read from now on (NULL: its
stand-in, 1), and what they read */
void xgpu_vulkan_world_ao_set_pixels(struct xgpu_vulkan_image *image);
struct xgpu_vulkan_image *xgpu_vulkan_world_ao_pixels_image(void);
int xgpu_vulkan_world_ao_block(uint64_t serial, VkDescriptorBufferInfo *info);
const struct xgpu_world_ao_block *xgpu_vulkan_world_ao_current(void);
uint64_t xgpu_vulkan_world_ao_number(void);
/* (the number changed: what the set names did, xgpu_vulkan_rt.c's scene) */
void xgpu_vulkan_world_ao_touch(void);

/* display.ambient_occlusion "ray_traced" (xgpu_vulkan_rt.c; xgpu_stream.h's
WORLD_AO_MESH, _INSTANCES), where the device has ray queries
(capabilities' ray_queries; else these do nothing): a mesh (id 0: every
mesh let go of) and the frame's instances, in the stream's order; the
frame's scene built for the pass about to read it (its meshes not yet
built, then its instances', in the early commands: 1 if there is one to
trace, 0 if not, the pass then the distance-field scene's); and the scene
the occlusion set names (the latest built, else an empty one; VK_NULL_HANDLE
without ray queries), read by the work recorded now */
struct xgpu_world_ao_instance;
void xgpu_vulkan_rt_mesh(uint32_t id, uint32_t count, const float *triangles);
/* ... one mesh let go of alone (its structure once the GPU is past the work
recorded so far) */
void xgpu_vulkan_rt_mesh_release(uint32_t id);
/* Replay hot mesh swap: reset CPU recipe caches before releasing/re-uploading
selected mesh IDs in place, and flush multi-node pending upgrades afterwards. */
void xgpu_vulkan_rt_mesh_swap_begin(void);
void xgpu_vulkan_rt_mesh_swap_end(void);
/* ... an indexed mesh, with what a ray's hit reads of it (xgpu_stream.h's
struct xgpu_world_rt_mesh: size bytes at data, checked whole), and the
textures' slots its materials name */
struct xgpu_world_rt_texture;
void xgpu_vulkan_rt_mesh_indexed(uint32_t id, const void *data, uint32_t size, int skinned);
/* ... and the poses of skinned objects that changed this frame
(xgpu_stream.h's struct xgpu_world_rt_pose: the game's node frames), each
kept by its key, which its instances name */
struct xgpu_world_rt_pose;
void xgpu_vulkan_rt_poses(const struct xgpu_world_rt_pose *poses, uint32_t count);
void xgpu_vulkan_rt_textures(const struct xgpu_world_rt_texture *textures, uint32_t count);
/* the materials' evaluations and the frame's animated values
(xgpu_stream.h's WORLD_AO_MESH _MATERIALS, _MATERIAL_FRAME), and where this
frame's animated values start in the hit table (words) */
struct xgpu_world_rt_material_eval;
struct xgpu_world_rt_material_frame;
void xgpu_vulkan_rt_material_evals(const struct xgpu_world_rt_material_eval *evals, uint32_t count);
void xgpu_vulkan_rt_material_frame(const struct xgpu_world_rt_material_frame *frames, uint32_t count);
/* the frame's instances' colours (xgpu_stream.h's WORLD_AO_MESH _INSTANCE_COLOURS), and where
the current scene's copy of them starts in the hit table (words, XGPU_SPIRV_RT_HIT_INSTANCES's; 0 none) */
void xgpu_vulkan_rt_instance_colours(const uint32_t *words, uint32_t count);
/* the frame's glows (xgpu_stream.h's WORLD_AO_MESH _GLOWS) */
struct xgpu_world_rt_glow;
void xgpu_vulkan_rt_glows(const struct xgpu_world_rt_glow *glows, uint32_t count);
uint32_t xgpu_vulkan_rt_instances_at(void);
uint32_t xgpu_vulkan_rt_eval_frame_at(void);
/* The current submitted additive draws in the hit table (word offset and record count). */
void xgpu_vulkan_rt_glow_draws(uint32_t *at, uint32_t *count);
/* where the scene's records start in the hit table (lt/scene_records.glsl's
SCENE_RECORDS_AT: xgpu_vulkan_rt.c's RT_HIT_SCENE) */
uint32_t xgpu_vulkan_rt_scene_records_at(void);
/* the frame's scene copy (lt/scene_records.glsl's SCENE_INSTANCE copies) */
uint32_t xgpu_vulkan_rt_scene_copy(void);
/* an evaluated material's map's image (its record's slots: xgpu_stream.h's
struct xgpu_world_rt_material_eval, map 4 the bump map), as a draw's stage
reads it; NULL none (the material pass's draws: xgpu_vulkan_stream.c) */
struct xgpu_vulkan_image *xgpu_vulkan_rt_material_map(uint32_t material, uint32_t map);
/* an evaluated material's record's class and switches (its class_bits:
XGPU_WORLD_RT_EVAL_CLASS_* in the low 4 bits); 0 none given */
uint32_t xgpu_vulkan_rt_material_class(uint32_t material);
/* The bound cube image's revision in the ray hit set, or zero for an empty slot. */
uint64_t xgpu_vulkan_rt_cube_version(uint32_t slot);
/* the textures' slots' images found again from the next frame, as at the
stream's start (a replay played from its start again) */
void xgpu_vulkan_rt_textures_again(void);
/* the hit set (XGPU_VULKAN_SET_RT_HITS): its layout, which the pipelines'
layout holds where the device has ray queries, and the set the draws that
trace bind beside the occlusion's (its hit table and textures as they are
now), read by the work recorded now */
VkDescriptorSetLayout xgpu_vulkan_rt_hit_layout(void);
/* (the backend's own instance mask bit beside xgpu_stream.h's XGPU_WORLD_AO_
INSTANCE_*, never sent: here, not there, so the recordings' key stands) an
object instance whose facts class it still (XGPU_WORLD_RT_FACT_STILL:
scenery that can never move) and that has not been seen to move, or a
placed object's instance (XGPU_WORLD_RT_FACT_PLACED, held: xgpu_vulkan_rt.c's
rt_held), with its OBJECT bit: lt2's bake's rays take it as the still world (lt/lt2_bake.glsl's
LT2_BAKE_MASK_STILL), every other ray as the object it is (xgpu_vulkan_rt.c's
rt_instance_of) */
#define XGPU_VULKAN_INSTANCE_STILL 64u
/* (the same, never sent) any other object instance, with its OBJECT bit:
one that can move, whose shadow on the still light the bake does not hold.
lt2's movers' shadow rays take these alone (lt/lt2_movers_main.glsl's
LT2_MOVERS_MASK); every other ray takes them by their OBJECT bit */
#define XGPU_VULKAN_INSTANCE_MOVING 128u
/* how many of the frame's instances are traced glass (xgpu_stream.h's
XGPU_WORLD_AO_INSTANCE_GLASS: their mask's bit 16 too) */
uint32_t xgpu_vulkan_rt_glass_count(void);
uint32_t xgpu_vulkan_rt_glass_screen_bounds(const float camera[4][4], const int32_t corners[4],
	const int32_t clamp_rect[4], int32_t out_rect[4]);
uint32_t xgpu_vulkan_rt_glass_screen_rects(const float camera[4][4], const int32_t corners[4],
	const int32_t clamp_rect[4], int32_t (*out_rects)[4], uint32_t max_rects, uint32_t *out_rect_count);
/* the level's emitters' list (lt/emitters.comp's form) in the hit table,
made again where the structure's instances or the materials' evaluations
changed: its word and its count; its generation (a new list a new one; 0
none) */
uint32_t xgpu_vulkan_rt_emitters(uint32_t *at, uint32_t *count);
/* the light tree's model emitters' instances this frame (the current
scene's copy in the hit table: each slot of the emitters' list its
instance's transform, row-major 3x4, and its built id at word 12), made
here; its word (0 none) */
uint32_t xgpu_vulkan_rt_emitter_slots_at(void);
/* (lt2's objects' glows: xgpu_vulkan_lt2_lights.c, lt/lt2_lights_glow.comp)
the frame's glowing object instances, as the emitters' list finds them
(rt_emitter_glows), without the list: a rigid object's material that glows
on it (its self-illumination colour not black; a held weapon's, the body
seen from in first person, one casting no shadow too), or a GLOW instance
(an object's additive parts) with its glows this frame; the
nearest the eye first, at most most. Each its words
(XGPU_VULKAN_RT_GLOW_JOB_WORDS): its transform (row-major 3x4, floats'
bits), its mesh's id (its hit record), its owner (the instance's custom
index), its built id this frame, the material (XGPU_VULKAN_RT_GLOW_ALL: a
GLOW instance's every triangle), a GLOW instance's glows' first word in the
hit table and their count (0 0 another's), and a GLOW instance's carrier's
built id (its object's instance a ray meets on the node it rides: the same
owner's at the same transform; 0xFFFFFFFF none, or another's), and a GLOW
instance's first glow's material (its logs' name); count of
them. Nothing is kept
in the hit table */
#define XGPU_VULKAN_RT_GLOW_JOB_WORDS 20u
#define XGPU_VULKAN_RT_GLOW_ALL 0xFFFFFFFFu
int xgpu_vulkan_rt_glowing(const float eye[3], uint32_t (*jobs)[XGPU_VULKAN_RT_GLOW_JOB_WORDS], int most);
/* whether a GLOW job's glows' maps are found (its words 16 and 17: their
first word in the hit table and count): one not yet found is not summed */
int xgpu_vulkan_rt_store_glow_maps_found(uint32_t at, uint32_t count);
/* (lt2's glows) the glows' maps of count records from the hit table's word
at not looked for yet found now, past rt_textures_find's spreading */
void xgpu_vulkan_rt_textures_find_glows(uint32_t at, uint32_t count);
/* (lt2's glows) an evaluated material's non-empty map slots not looked for yet
found now, past rt_textures_find's spreading */
void xgpu_vulkan_rt_textures_find_material(uint32_t material);
/* (lt2's still lights) a gel slot's cube map found now, past rt_textures_find's
spreading */
void xgpu_vulkan_rt_textures_find_gel(uint32_t slot);
/* Stable 64-bit content hash of a texture stage (metadata + mip-0 texels;
0 if empty/unreadable) and of a ray-traced texture slot (0 if empty/stand-in). */
struct xgpu_stream_texture_stage;
uint64_t xgpu_vulkan_textures_content_hash(const struct xgpu_stream_texture_stage *stage);
const struct xgpu_stream_texture_stage *xgpu_vulkan_rt_texture_stage(uint32_t slot);
uint64_t xgpu_vulkan_rt_texture_slot_hash(uint32_t slot);
/* (xgpu_vulkan_stream.c's, for xgpu_vulkan_rt.c) the skinning's compute
shader (xgpu_spirv.h's xgpu_spirv_rt_skin: its words, which the caller
frees; 0 none), of XGPU_VULKAN_RT_SKIN_GROUP invocations a group */
#define XGPU_VULKAN_RT_SKIN_GROUP 64u
int xgpu_vulkan_rt_skin_shader(uint32_t **words, uint32_t *count);
/* (xgpu_vulkan_stream.c's, for xgpu_vulkan.c, which includes windows.h and
so not the guest's xgpu_spirv.h) xgpu_spirv.h's
xgpu_spirv_ray_query_proceed_first: the capabilities' ray_query_proceed_first,
as the device is made */
void xgpu_vulkan_spirv_ray_query_proceed_first(int first);
VkDescriptorSet xgpu_vulkan_rt_hit_set(void);
/* Posed refined skinned mesh lookup for canonical Active Camouflage rendering
(returns 1 only when the object has a live GPU-skinned host-refined mesh). */
struct xgpu_vulkan_rt_camo_mesh
{
	uint32_t corners_at;
	uint32_t skinned_at;
	uint32_t triangle_count;
	uint32_t mesh_id;
	float root_transform[3][4];
};
int xgpu_vulkan_rt_camo_mesh(uint32_t key, struct xgpu_vulkan_rt_camo_mesh *out);
/* the lights' gels the light pass projects (the hit set's binding 4, an
array of cube maps: the old light pass's gels): each entry's texture slot (the
scene's, xgpu_stream.h's xgpu_world_rt_texture; 0 none, a white cube), set
each frame before the pass; and whether a slot's cube map has been found */
/* the hit set's gel cubes (set 1 binding 4): one a scene texture slot, its
cube (a stand-in where it has none), so every gel a frame names has its
entry (lt/lt2_lights.glsl's lt2_gel_cubes) */
#define XGPU_VULKAN_RT_GELS 1024u
int xgpu_vulkan_rt_gel_found(uint32_t slot);
/* the fog screen's layers' maps (the hit set's binding 1 past the scene's
slots: XGPU_VULKAN_RT_FOG_SCREEN_SLOT, one a layer, which the compose reads,
lt/compose.frag's fog_screen_noise): each layer's frame of the screen's map
as the game's screen draw sampled it (its stages; count of them, the rest
none), set before the pass */
#define XGPU_VULKAN_RT_FOG_SCREEN_SLOT 1024u
#define XGPU_VULKAN_RT_FOG_SCREEN_LAYERS 4u
struct xgpu_stream_texture_stage;
void xgpu_vulkan_rt_fog_screen_maps(const struct xgpu_stream_texture_stage *stages, uint32_t count);
void xgpu_vulkan_rt_instances(const struct xgpu_world_ao_instance *instances, uint32_t count);
/* the instances that moved since (xgpu_stream.h's WORLD_AO_MESH _INSTANCE_MOVES) */
struct xgpu_world_ao_instance_move;
void xgpu_vulkan_rt_instance_moves(const struct xgpu_world_ao_instance_move *moves, uint32_t count);
/* the scene's facts (#1699; lt/scene_records.glsl, ~/dev/rt2-scene-records.md).
Taken: the next instances' (xgpu_stream.h's WORLD_AO_MESH _INSTANCE_FACTS,
count pairs: object handle, XGPU_WORLD_RT_FACT_*) and the lightmap pages'
sizes (_TEXTURE_FACTS: slot, width | height << 16) */
void xgpu_vulkan_rt_instance_facts(const uint32_t *pairs, uint32_t count);
void xgpu_vulkan_rt_texture_facts(const uint32_t *pairs, uint32_t count);
/* Read (render thread): a given instance's (its index in the list given)
SCENE_INSTANCE_* flags (STILL: classed still by the game and never seen to
move this map; DEMOTED: classed still, seen to move; MOVED: changed in the
last change record) and its object's handle (0xFFFFFFFF the structure, or
not known); a lightmap page's size by its texture slot (width | height <<
16, each also given where asked; 0 not known); and the change record the
last xgpu_vulkan_rt_build made (once a submission: the instances moved or
new since the record before, the light list's changes), NULL none. With the
light-transport pass on, the scene's copy of the instances' records in the
hit table (SCENE_INSTANCE at SCENE_INSTANCE_AT + the scene's copy) holds the
same flags, object and transform by the built instance's id */
struct scene_changes;
uint32_t xgpu_vulkan_rt_instance_flags(uint32_t given, uint32_t *object);
uint32_t xgpu_vulkan_rt_lightmap_size(uint32_t slot, uint32_t *width, uint32_t *height);
const struct scene_changes *xgpu_vulkan_rt_changes(void);
/* "ray_traced" ambient occlusion's history (#1429): this frame's spheres
(centre, radius: the rays' reach about the objects they meet that moved,
were posed otherwise, came or went since the frame before), their count
(at most XGPU_WORLD_AO_CHANGES; -1 more: every texel's) */
int xgpu_vulkan_rt_ao_changes(const float (**spheres)[4]);
/* the scene's own kernels' pipelines made (a map's preparation) */
void xgpu_vulkan_rt_prepare(void);
/* the loading screen's state (xgpu_vulkan_loading): with the game's first
picture of a map ready, the ray-traced scene settled before play */
void xgpu_vulkan_rt_loading(int active, int ready);
void xgpu_vulkan_rt_set_eye(const float eye[3]);
int xgpu_vulkan_rt_build(void);
VkAccelerationStructureKHR xgpu_vulkan_rt_scene(void);
/* a structure's device address, as a descriptor set written with it holds
it (0: none) */
VkDeviceAddress xgpu_vulkan_rt_structure_address(VkAccelerationStructureKHR structure);
/* the scene (its binding once its twin's: one scene now) */
VkAccelerationStructureKHR xgpu_vulkan_rt_scene_candidates(void);
int xgpu_vulkan_rt_ready(void);
/* (the core's: at the device's making and end) */
struct xgpu_vulkan_rt_device
{
	VkDevice device;
	PFN_vkGetDeviceProcAddr get_device_proc_addr;
	VkPhysicalDeviceMemoryProperties memory;
	uint32_t scratch_alignment;
	/* a timestamp's nanoseconds on the queue (0: no timestamps there) */
	float timestamp_period;
	/* VK_EXT_opacity_micromap on (its 4-state maps' most subdivision
	levels) */
	int micromaps;
	uint32_t micromap_levels;
	/* the stages its hits' set is read by besides the fragment and compute
	ones (none now: the raygen kernels' went with the old light pass) */
	VkShaderStageFlags stages;
};
int xgpu_vulkan_rt_create(const struct xgpu_vulkan_rt_device *device);
/* the memory type for a buffer of bytes the CPU writes and the GPU reads
every frame: the device's own memory the CPU writes through the BAR (a
resizable BAR's, its heap's budget having room), -1 where there is none
(the host's memory) */
int xgpu_vulkan_bar_type(VkDeviceSize bytes);
/* memory type index for zero-copy direct-mapped dynamic buffers (integrated UMA
>= 256 MiB or discrete ReBAR >= 1 GiB, within VK_EXT_memory_budget), or -1 */
int xgpu_vulkan_direct_upload_type(VkDeviceSize bytes);
void xgpu_vulkan_rt_destroy(void);
/* display.temporal_aa "fsr" (xgpu_vulkan_fsr.c): the device it makes its
images, pipelines and sets on, and the pipeline cache */
struct xgpu_vulkan_fsr_device
{
	VkDevice device;
	PFN_vkGetDeviceProcAddr get_device_proc_addr;
	VkPhysicalDeviceMemoryProperties memory;
	VkPipelineCache cache;
	uint32_t max_storage_buffer_range;
	uint32_t max_compute_wg_x;
};
int xgpu_vulkan_fsr_create(const struct xgpu_vulkan_fsr_device *device);
void xgpu_vulkan_fsr_destroy(void);
/* (the core's, for xgpu_vulkan_fsr.c) work outside the passes in the main
command buffer, in the stream's order: the pass ended, the images it reads
and writes noted as used (and written), everything recorded before it done
first; _end: everything recorded after it waits for it */
VkCommandBuffer xgpu_vulkan_outside_begin(struct xgpu_vulkan_image *const *read, uint32_t read_count,
	struct xgpu_vulkan_image *const *written, uint32_t written_count);
void xgpu_vulkan_outside_end(VkCommandBuffer commands);
/* whether commands, an xgpu_vulkan_outside_begin's, may still take work
outside passes now: the buffer such work is recorded into (the main command
buffer, or with discards the open segment of it), no pass begun, and no
other work recorded through the backend since that outside_begin (a pass,
other work outside passes, a submission), which its barriers do not order
it after: 0 where it must be begun again */
int xgpu_vulkan_outside_current(VkCommandBuffer commands);
/* whether commands are inside the render pass (a dynamic rendering
instance) open now: no barrier of stages beyond the framebuffer's may be
recorded into them */
int xgpu_vulkan_inside_pass(VkCommandBuffer commands);
/* a piece of outside work its maker keeps open across calls (lt2's
dispatches, xgpu_vulkan_lt2.c's lt2_section): close, called once as the next
render pass begins, before it, so that the piece's end (its barrier,
xgpu_vulkan_outside_end) comes before the pass, never inside it, nor left
out. NULL: none (the maker ended it itself) */
void xgpu_vulkan_outside_close_before_pass(void (*close)(void));
/* (lt2's: xgpu_vulkan_lt2.c) the next outside work's name for the timings
(its kernel's source; NULL the pass owner's); the device lt2 makes its own
pipelines and sets on; a buffer in the device's memory alone (storage,
indirect, transfer; not mapped) */
void xgpu_vulkan_outside_kernel(const char *name);
void xgpu_vulkan_lt2_device(struct xgpu_vulkan_fsr_device *device);
struct xgpu_vulkan_buffer *xgpu_vulkan_buffer_create_device(uint32_t size);
/* a buffer let go of (any of the above: its memory freed once the GPU has
passed the submission being recorded, the last that may name it); the
caller forgets it now, and any descriptor set that names it is no longer
used past this submission */
void xgpu_vulkan_buffer_destroy(struct xgpu_vulkan_buffer *buffer);
/* (the core's, for the work it does not record itself: the ray-traced
scene's builds) while a frame is timed for a caller (xgpu_vulkan_timing_*),
the work recorded into commands from now (after 0) to the call with after
1 timed as name's (prefixed by the pass owner's; NULL: not timed), one at a
time; xgpu_vulkan_outside_begin and _end time theirs so, named by the
pass owner (a kernel launched: its source's name) */
void xgpu_vulkan_work_timed(VkCommandBuffer commands, const char *name, int after);
/* an image's handle, its view sampled (a depth image's depth alone) and its
format, for xgpu_vulkan_fsr.c's work (in the GENERAL layout, as all are) */
VkImage xgpu_vulkan_image_handle(const struct xgpu_vulkan_image *image);
VkImageView xgpu_vulkan_image_view(const struct xgpu_vulkan_image *image);
VkFormat xgpu_vulkan_image_format(const struct xgpu_vulkan_image *image);
/* whether it was made a storage image too (a kernel may write it in place,
through its view) */
int xgpu_vulkan_image_storage(const struct xgpu_vulkan_image *image);

/* (the core's, for xgpu_vulkan_rt.c) the early commands, begun: before the
draws of the submission being recorded, which are ordered after them; and
the latest submission the GPU is done with */
VkCommandBuffer xgpu_vulkan_early_commands(void);
uint64_t xgpu_vulkan_completed(void);

/* the backend can no longer draw what it is asked (an image's or a
buffer's memory not had: the device's memory exhausted), what failed in
what (printf's): said once as an error ("the pictures from here on are
wrong", which fails a goat-rig run), the first reason kept; the replay
fails then too (xgpu_vulkan_failed: its platform's failed) rather than
serve wrong pictures with what is missing left out */
void xgpu_vulkan_fail(const char *what, ...);
/* nonzero once it has failed, its first reason into why (why_size bytes) */
int xgpu_vulkan_failed(char *why, uint32_t why_size);

/* the enhanced dynamic lights' block (struct xgpu_dynamic_lights_block,
size bytes) and their grid's cells (32 x 32 x 16, four uints each: xgpu.h)
with the clusters' masks past them (a slice more), which the draw set holds
(xgpu_spirv.h), in the stream's order: draws recorded before it read the old
ones, draws after it these. cells is all of them, of which only the bytes
from first to end changed since the last upload (multiples of 16; first ==
end: none), which alone are uploaded (all of them the first time) */
void xgpu_vulkan_dynamic_lights_upload(const void *block, uint32_t size, const void *cells, uint32_t first,
	uint32_t end);
/* the world (xgpu.h): count texels, into the cells' texture past the
clusters' masks, in the stream's order as the cells are */
void xgpu_vulkan_dynamic_lights_world(const void *texels, uint32_t count);

/* ---------- visibility tests */

/* the draws between begin and end count their samples (each sample that
passes the tests) for the test's slot (0 to 4095), which end names; the
count is known once the frame's work is done */
void xgpu_vulkan_visibility_begin(void);
/* VR counts only peripheral views in its pixel shaders. Slots are local
 to a frame until its submission completes; no draw waits for a readback. */
void xgpu_vulkan_visibility_count_samples(int enabled);
uint32_t xgpu_vulkan_visibility_counter(void);
VkFormat xgpu_vulkan_depth_format(void);
/* area: the samples a pixel of the game's is, which the count written for
the game is divided by; number: the game's number for the test, written
with its count */
void xgpu_vulkan_visibility_end(uint32_t slot, float area, uint32_t number);
/* a counter of the frame's for a test of slot that the GPU counts itself
(a test counted by rays: none is traced now, xgpu_vulkan_stream.c's
stream_visibility_rays): its word in the
draw set's counts (binding 4, zero now), read with the frame's other
counts and published with number, in the GPU's units (area 1); -1 none */
int64_t xgpu_vulkan_visibility_counter_take(uint32_t slot, uint32_t number);
/* (lt2's visibility rays: xgpu_vulkan_lt2_visibility.c) the buffer those
words are in, as a kernel adds to them (NULL none) */
struct xgpu_vulkan_buffer *xgpu_vulkan_visibility_counts(void);
/* where each slot's latest count is written, divided by its area (a count
of the game's pixels, as the game reads it; any thread), then, after
XGPU_VULKAN_VISIBILITY_SLOTS counts, the number of the test each count is
of, written after the count (a release store: xgpu_stream.h) */
void xgpu_vulkan_set_visibility_output(volatile uint32_t *counts);
#define XGPU_VULKAN_VISIBILITY_SLOTS 4096
/* the largest count written (the game halts on a negative one:
xgpu_backend.h, XGPU_VISIBILITY_COUNT_MOST) */
#define XGPU_VULKAN_VISIBILITY_MOST 0x7fffffffU

/* ---------- hardware occlusion predication (VK_EXT_conditional_rendering)

Counts fragments passing depth/stencil in a Phase 1 layer pass via a
non-precise boolean occlusion query and predicates Phase 2 compute /
ray-tracing passes on the GPU with zero CPU readback. Clean no-ops
(returning 0) when the device lacks VK_EXT_conditional_rendering. */
uint32_t xgpu_vulkan_occlusion_predicate_begin(void);
void xgpu_vulkan_occlusion_predicate_end(uint32_t token);
void xgpu_vulkan_occlusion_predicate_discard(uint32_t token);
int xgpu_vulkan_conditional_begin(uint32_t token);
void xgpu_vulkan_conditional_end(void);

/* ---------- submissions and frames */

/* the number of the submission the work recorded from now on goes in:
what was uploaded for an earlier one is not read by this one (the ring's
bytes are reused once that one is done) */
uint64_t xgpu_vulkan_serial(void);
/* the frame being recorded's number (counted by xgpu_vulkan_frame_end) */
uint64_t xgpu_vulkan_frame_number(void);

/* ends the work recorded so far and submits it; returns its number, which
grows */
/* A frame's elapsed render GPU timeline, including uploads/composition.
Begin arms the first GPU command, excluding the runtime's frame wait.
Read returns one completed interval in milliseconds, without waiting; an
unsupported queue or a full query ring omits the sample. Begin/end must
run on the renderer's thread, with end before the frame's fence. */
void xgpu_vulkan_gpu_time_begin(void);
void xgpu_vulkan_gpu_time_end(void);
int xgpu_vulkan_gpu_time_read(double *milliseconds);
/* the tag (not 0) the frames' interval ending next is read with, and the
function the frame's end (xgpu_vulkan_frame_end) gives each interval it
reads to, by its tag: the frame's own time, however late it is read
(host_render_stream_gpu_frame's) */
void xgpu_vulkan_gpu_time_tag(uint32_t tag, void (*listener)(uint32_t tag, uint64_t nanoseconds));
int xgpu_vulkan_gpu_time_read_tagged(double *milliseconds, uint32_t *tag);
void xgpu_vulkan_gpu_time_drain(void);
/* the frames' GPU time so far (nanoseconds, a running total), and whether
it is measured (the frames timed: not the VR mode's, which reads them) */
uint64_t xgpu_vulkan_gpu_nanoseconds(int *measured);
/* (debug.pass_times) the passes begun and the work outside passes recorded
from now on belong to a graphics setting's work (its label, capitals, a
string that lives as long as the backend: "SMAA", "PANINI"...; NULL none),
as debug.pass_times sums and logs them; nothing kept while the passes are
not timed */
void xgpu_vulkan_pass_owner(const char *owner);
/* (debug.pass_times) the game's renderer's category of the draws from now
on (XGPU_STREAM_CATEGORY's value: rasterizer.h's _rasterizer_profile_*,
the port's own past them, XGPU_STREAM_CATEGORY_NONE none): an unowned
pass is timed by the categories of its draws, a timestamp where the
category changes within it (without discards) */
void xgpu_vulkan_pass_category(uint32_t category);

uint64_t xgpu_vulkan_fence(void);
/* returns once the GPU has done the submission of that number and those
before (the visibility tests' counts of the frames they end are written) */
void xgpu_vulkan_wait(uint64_t fence);
/* whether the GPU has done that submission, without waiting; and a
function called (from a thread of the backend's) after each submission of
xgpu_vulkan_fence's the GPU has done, from then on, with the newest it has
done (0 for a lost device, only a wake): nonzero if it will be
(the render thread plays the next frame while the GPU draws this one:
host_render_stream.h's fence_ready) */
int xgpu_vulkan_fence_ready(uint64_t fence);
int xgpu_vulkan_completion_notify(void (*completed)(uint64_t serial));

/* ---------- bindless & async compute */

/* nonzero when the device enabled Vulkan 1.2 descriptor indexing with
UPDATE_AFTER_BIND, PARTIALLY_BOUND and runtime descriptor arrays */
int xgpu_vulkan_update_after_bind(void);

/* dedicated async compute queue + timeline semaphore (clean no-op fallback
when unavailable, under OpenXR, or disabled via HALO_VK_ASYNC_COMPUTE=0) */
int xgpu_vulkan_async_compute_available(void);
int xgpu_vulkan_async_images_available(void);
int xgpu_vulkan_prefer_wave32(void);
void xgpu_vulkan_image_async_hint(int async_shared);
void xgpu_vulkan_buffer_async_hint(int async_shared);
void xgpu_vulkan_rt_pipeline_properties(uint32_t *handle_size, uint32_t *base_align, uint32_t *handle_align);
int xgpu_vulkan_device_addr_buffer_create(uint32_t size, VkBufferUsageFlags usage, int host_visible,
	VkBuffer *out_buf, VkDeviceMemory *out_mem, VkDeviceAddress *out_addr, void **out_mapped);
void xgpu_vulkan_device_addr_buffer_destroy(VkBuffer buf, VkDeviceMemory mem);
VkCommandBuffer xgpu_vulkan_async_compute_begin(void);
uint64_t xgpu_vulkan_async_compute_submit(VkCommandBuffer cmd, uint64_t wait_graphics_serial);
void xgpu_vulkan_async_compute_wait_main(uint64_t async_serial, VkPipelineStageFlags dst_stage);

/* the window's size in pixels changed (any thread): the swapchain is made
again */
void xgpu_vulkan_window_resized(uint32_t width, uint32_t height);
/* the swap interval (display.vsync; any thread): 1 or more waits for the
display (FIFO), 0 does not (MAILBOX where the surface has it, else
IMMEDIATE); the swapchain is made again when that changes. More than 1
(battery saver's, at most 8) shows each frame for that many refreshes: it
is presented that many times (xgpu_vulkan_frame_end) */
void xgpu_vulkan_window_interval(int interval);
/* display.low_latency (any thread): 0 auto, 1 on, 2 off; 3 display.vrr on
(xgpu_vulkan_pacing.c's HOST_RENDER_DISPLAY_VARIABLE), 4 VRR with
display.low_latency off (the frames' lead the most of the last, not the last
frame's: frame_pacing.h). On, with vsync
(the swap interval 1 or more, FIFO) and a device that says when each
present reaches the screen, the game starts each frame just in time for
the refresh it is shown at, with at most one frame waiting for the display
(xgpu_vulkan_pacing.c); auto is on where that was measured (the Linux
desktop's and the Steam Deck's drivers); from the next frame */
void xgpu_vulkan_window_low_latency(int mode);
/* The app goes to the background (1) or comes back (0), on the render
thread. Going: the GPU waited for, the swapchain and the surface let go of
(Android takes the window away), the pipeline cache saved; frames are then
drawn but not shown, never waited for. Coming back: the surface made again,
now or, while the window is not back yet, at a later frame. */
void xgpu_vulkan_window_suspend(int suspended);
/* the window hidden (1: nothing is presented to it, which could wait for a
display that never takes a frame: VR's window, until the game plays flat
in it) or shown (0), any thread */
void xgpu_vulkan_window_hidden(int hidden);

/* display.hdr. What the window's display says (any thread, as it
changes: SDL's): whether HDR is on, its SDR white in scRGB's units (1.0:
80 nits; 1.0 also where the system does not say) and its headroom over SDR
white; the swapchain is made again where its output changes. And the front
end's state (the stream's record, render thread): whether the frames are
HDR (a half-float back buffer), the mode, paper white (in nits; 0: the
system's SDR white, in percent of it: xgpu_hdr_paper_white_nits), the
UI's white (in nits; 0: paper white's). */
void xgpu_vulkan_window_hdr(int enabled, float sdr_white, float headroom);
void xgpu_vulkan_hdr_state(int active, int mode, int paper_white_nits, int paper_white, int ui_nits);
/* display.picture_position: a picture of another shape than the window
this many pixels from its top (no lower than its bottom) or centered (-1)
(present), from the next present on */
void xgpu_vulkan_picture_top(int top);
/* display.render_scale: a frame smaller than the window scaled up sharply
(where the options allow it: sharp_upscale), else smoothly, as
"original" resolution scaling's 640x480 always was (any thread) */
void xgpu_vulkan_sharp_upscale(int sharp);
/* display.hdr_sdr_curve (XGPU_HDR_SDR_CURVE_*; AUTO: sRGB's on Apple's
platforms, gamma 2.2 elsewhere), for the encoding (any thread) */
void xgpu_vulkan_hdr_sdr_curve(int curve);
/* display.hdr_peak_nits (#1122): the display's peak in nits, of the
player's (0: the window's, the system's), for the encoding (any thread) */
void xgpu_vulkan_hdr_peak_nits(int nits);
/* the window's display's black and full-frame peak in nits, where the
system reports them (Windows' DXGI; 0 none), which the tone map and the
encoding take with a peak of the player's (any thread) */
void xgpu_vulkan_window_luminance(float black_nits, float full_frame_nits);
/* display.hdr_gamut (#1124): the highlights' colours expanded past sRGB's
(any thread) */
void xgpu_vulkan_hdr_gamut(int expanded);
/* debug.timings as it changes: each pass timed every so many frames from
the next on (0: no more), where debug.pass_times does not time them */
void xgpu_vulkan_pass_times_follow(int frames);
/* the gamut the window's display's primaries make (xgpu_hdr_gamut_target:
0, P3's, where the system says none; any thread) */
void xgpu_vulkan_window_gamut(float target);
/* the device's LUID (Windows' adapter's), 0 where it has none */
int xgpu_vulkan_device_luid(unsigned char luid[8]);
/* display.gamma (the stream's record, render thread): the setting, 1 for
none, from the next present on; an SDR frame is curved by one over it
(present), an HDR swapchain's never */
void xgpu_vulkan_gamma(float gamma);
/* display.color_filter (the stream's record, render thread): the setting
(xgpu_hdr_color_filter_value's, 0 none), from the next present on: the
frame's last pass shifts its colours by the filter's matrix */
void xgpu_vulkan_color_filter(uint32_t value);
/* the tone map's and the encoding's parameters now (xgpu_hdr.h): the
swapchain's output, paper white in its units, the peak in paper whites, the
UI's white over paper white (1 and SDR where the swapchain is SDR) */
void xgpu_vulkan_hdr_frame(struct xgpu_hdr_frame *frame);

/* the frame's end: its last work submitted, and (with a window) an image
shown, letterboxed into the window (NULL: none) */
/* A held guest frame still retires its GPU work, but must not replace the
independent loading image with a blank swapchain presentation. */
void xgpu_vulkan_frame_end(struct xgpu_vulkan_image *present, int present_window);

/* Loading uses its own image and never advances the game's visibility
frame. The returned image stays owned by the backend until active becomes
zero; dimensions/format match the window panel or runtime HUD image. */
struct loading_presentation_frame;
struct xgpu_vulkan_image *xgpu_vulkan_loading_draw(const struct loading_presentation_frame *frame,
	uint32_t width, uint32_t height, uint32_t format);
void xgpu_vulkan_loading_present(struct xgpu_vulkan_image *image);
int xgpu_vulkan_loading_resources(int window);

/* statistics since the last call */
struct xgpu_vulkan_statistics
{
	/* (clears_as_draws: of some of the colour's channels, drawn; their
	triangles are among the draws) */
	uint32_t frames, submissions, passes, draws, clears, clears_as_draws;
	uint32_t pipelines_made, samplers_made, uploads_ordered, uploads_early;
	/* load actions for colour, depth and stencil (each aspect counted) */
	uint32_t attachment_loads, attachment_clears;
	/* draws' texture sets written, and found already written in their
	submission (the last draw's, which most draws reuse, not counted) */
	uint32_t texture_sets_written, texture_sets_reused;
	/* display.hdr's draws that read their colour attachment after a
	barrier (none where the device orders the reads itself) */
	uint32_t local_reads;
	/* (of them, the interlocked draws': each one's writes seen after it
	through a second barrier) */
	uint32_t color_stores;
	/* HALO_VULKAN_DISCARDS (xgpu_vulkan.c): aspects of attachments not
	stored (those at frames' ends among them), multisampled images
	resolved in the pass that drew them, and resolves of samples resolved
	already (not made again) */
	uint32_t stores_discarded, frame_end_discards, resolves_in_pass, resolves_skipped;
	/* multisampled colours whose samples were made the mean of their
	light before they were resolved (#1227: xgpu_vulkan.c's
	resolve_in_light) */
	uint32_t resolves_in_light;
	/* aside passes (xgpu_vulkan.c): passes that continued the one before
	them in one rendering, passes put aside before it, and buffers renamed
	rather than written in order */
	uint32_t passes_continued, passes_aside, buffers_renamed;
	/* debug.gpu_stats (not the VR mode's): the frames' GPU time (from each
	frame's first work to its last, waits between its submissions
	included) and the frames it is of; the time between frames' ends and
	the frames it is of */
	double gpu_milliseconds, frame_seconds;
	uint32_t gpu_frames, frames_timed;
	uint64_t ring_bytes;
	double pipeline_seconds;
	uint64_t waits;
	double wait_seconds;
};
void xgpu_vulkan_statistics(struct xgpu_vulkan_statistics *statistics);

/* The replay's ID buffer (port/tools/replay/host_render_replay.h; render
thread): begin, for a frame, each pixel's stack of depth draws; next, the
draws handed to the backend from now on (to the next call; UINT32_MAX:
none) are the frame's number'th, and they are looked at where they draw
into image or multisampled (the target the frame presents); read, at the
present, the stacks of image's pixels, rows from the top, depth numbers a
pixel, topmost first, each a draw's number plus one (0 none), malloc'd;
end, the frame's done with. */
int xgpu_vulkan_inspect_begin(uint32_t depth);
void xgpu_vulkan_inspect_next(uint32_t number, struct xgpu_vulkan_image *image, struct xgpu_vulkan_image *multisampled);
uint32_t *xgpu_vulkan_inspect_read(struct xgpu_vulkan_image *image, uint32_t *width, uint32_t *height);
void xgpu_vulkan_inspect_end(void);
void xgpu_vulkan_statistics_peek(struct xgpu_vulkan_statistics *statistics);

/* A frame's GPU time for a caller (the replay's cost: port/tools/replay/
host_render_replay.h), from timestamps at the bottom of the pipeline about
each draw and each pass (xgpu_vulkan.c, "a frame's GPU time").
xgpu_vulkan_timing_begin: (the render thread, before the frame's first
work) the frame is timed; 0 if the device has no timestamps.
xgpu_vulkan_timing_draw: (the render thread) the draws recorded from now
are the caller's index'th (UINT32_MAX: none). xgpu_vulkan_timing_wait:
(the frame ended, the render thread idle) waits up to seconds for its
GPU work, then gives its time (its passes', which sum to it), its passes
(each from the timestamp before it, ms from the frame's first; kind its
label; the early commands one, and each named work outside passes one:
xgpu_vulkan_work_timed), each draw's own time and its pass (UINT32_MAX: none), by the
caller's numbers; they are the backend's until the next begin. 0 if it
was not timed. */
struct xgpu_vulkan_pass_time
{
	const char *kind;
	uint32_t width, height, draws;
	double start_ms, end_ms, ms;
};
struct xgpu_vulkan_timing
{
	double frame_ms;
	const struct xgpu_vulkan_pass_time *passes;
	uint32_t pass_count;
	const uint32_t *draw_pass;
	const double *draw_ms;
	uint32_t draw_count;
	const char *note;
};
int xgpu_vulkan_timing_begin(void);
void xgpu_vulkan_timing_draw(uint32_t index);
int xgpu_vulkan_timing_wait(double seconds, struct xgpu_vulkan_timing *result);

/* The driver's calls a thread makes, counted and timed for a caller (the
replay's cost: its CPU time, port/tools/replay/host_render_replay.h), by
kind. xgpu_vulkan_calls_watch: (the thread watched, the render thread)
from now each Vulkan call of the backend's that it makes adds its time (in
clock's ticks, the clock read before and after it) and one to its kind's
entry of ticks and counts, and to their last (XGPU_VULKAN_CALL_KINDS: the
total); NULL: the watch ends (the calls go straight to the driver again). */
enum
{
	XGPU_VULKAN_CALL_BIND_PIPELINE,
	XGPU_VULKAN_CALL_BIND_DESCRIPTORS,
	XGPU_VULKAN_CALL_UPDATE_DESCRIPTORS,
	/* (and the pools' resets) */
	XGPU_VULKAN_CALL_ALLOCATE_DESCRIPTORS,
	XGPU_VULKAN_CALL_PUSH_CONSTANTS,
	/* (the vertex and index buffers) */
	XGPU_VULKAN_CALL_BIND_BUFFERS,
	/* (viewport, scissor, depth bias, blend constants, stencil reference,
	topology) */
	XGPU_VULKAN_CALL_DYNAMIC_STATE,
	/* (and the dispatches) */
	XGPU_VULKAN_CALL_DRAW,
	XGPU_VULKAN_CALL_CLEAR,
	/* (a command buffer begun, ended: the secondary command buffers'
	and the submissions') */
	XGPU_VULKAN_CALL_BEGIN_COMMANDS,
	XGPU_VULKAN_CALL_END_COMMANDS,
	XGPU_VULKAN_CALL_EXECUTE_COMMANDS,
	/* (vkCmdBeginRendering, vkCmdEndRendering) */
	XGPU_VULKAN_CALL_RENDERING,
	XGPU_VULKAN_CALL_BARRIER,
	/* (copies, blits, resolves) */
	XGPU_VULKAN_CALL_COPY,
	/* (queries and timestamps) */
	XGPU_VULKAN_CALL_QUERY,
	XGPU_VULKAN_CALL_SUBMIT,
	/* (the semaphores waited for and read, the device idle) */
	XGPU_VULKAN_CALL_WAIT,
	/* (samplers, views, images, buffers, memory, command buffers made) */
	XGPU_VULKAN_CALL_CREATE,
	XGPU_VULKAN_CALL_KINDS
};
extern const char *const xgpu_vulkan_call_kind_names[XGPU_VULKAN_CALL_KINDS];
void xgpu_vulkan_calls_watch(uint64_t *ticks, uint64_t *counts, uint64_t (*clock)(void));

#endif
