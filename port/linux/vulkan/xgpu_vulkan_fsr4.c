/*
XGPU_VULKAN_FSR4.C

display.temporal_aa "fsr" by AMD FSR 4 (xgpu_vulkan_fsr4.h), through AMD's
FidelityFX API (its headers: ffx-vk-linux's copy, the SDK 2.4.0's):

- The DLLs: the folder HALO_FSR4_DIR names, else "fsr4" beside the
  executable, else the Linux release's lib/openh1/fsr4 (the executable in
  bin/, the folder beside its libraries). On Windows the loader DLL is
  loaded from there (LoadLibraryExW, its upscaler DLL found beside it); on
  Linux libffx_vk_linux.so (beside the executable, its rpath's) is loaded
  and given the folder (ffxvkLoad), and its exports are AMD's API, bridged
  to the DLLs' calling convention. HALO_VULKAN_NO_FSR4 as without them.
- The version: the upscaler's versions are asked for (ffxQuery's
  GET_VERSIONS) and the newest FSR 4 (a name "4.") taken, as an override of
  the version the context is made with: none, and FSR 4 is disabled,
  which is said once. The version the context got is logged.
- Each window (split screen's four) has its own context, made for its
  colour's and destination's sizes and made again (the GPU idle first) when
  they change or the colour's range does (display.hdr's linear light, else
  an SDR picture, which FSR 4 is told is sRGB's curve).
- The inputs are xgpu_vulkan_fsr.h's frame: the colour, the
  depth (reversed), the motion (a fraction of the view: scaled by the
  render's size into its pixels), the jitter, the reset, the camera; the
  exposure 1, a frame 1/60 s; no reactive mask (FSR 4's network finds
  what changed). The inputs and the output are in the general layout, as
  every image of the core is: told as unordered access. A window away from
  the inputs' top left corner is copied there first. The output is the
  context's own RGBA16F storage image, blitted into the destination's
  rectangle. The sharpening is the SDK's RCAS (display.temporal_aa_sharpness).
- On the core's command buffer between wide barriers.
- Any failure (a context not made, a dispatch refused) and FSR 4 is let go
  of for good, said once: native linear blit fallback from the next frame.
- Its picture checked once (fsr4_check_*): AMD's DLLs offer FSR 4 to a GPU
  by their own test of its family, and a context made and dispatches taken
  do not say that its picture comes out (issue #1838: an RX 6600 on AMD's
  Windows driver, offered FSR 4.1.2, gave a black view, nothing failing).
  From a context's third frame, a grid of samples of the input's rectangle
  and of FSR 4's output (before the output's blit), and of the destination's
  rectangle (after it: what is shown), blits of the nearest texel into one
  small RGBA16F image, is read back without waiting; where enough of the
  input's samples are lit and every one of them came out black (or not a
  number) where shown, FSR 4 is let go of as a failure is. Once a lit view's samples came out, never
  again; a dark view's tell nothing, and the samples are taken again a
  second later. A frame's 6 KB, no wait. HALO_VULKAN_FSR4_NO_DISPATCH=1
  leaves the dispatch out (the output never written: the check's test).
*/

#include "xgpu_vulkan_fsr4.h"
#include "host.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
/* (AMD's headers mark their entry points dllexport: nothing here) */
#define __declspec(x)
#endif
#include "../../third_party/ffx-vk-linux/ffx-vk-linux/third_party/ffx/api/include/ffx_api.h"
#include "../../third_party/ffx-vk-linux/ffx-vk-linux/third_party/ffx/api/include/ffx_api_types.h"
#include "../../third_party/ffx-vk-linux/ffx-vk-linux/third_party/ffx/api/include/vk/ffx_api_vk.h"
#include "../../third_party/ffx-vk-linux/ffx-vk-linux/third_party/ffx/upscalers/include/ffx_upscale.h"

#ifdef _WIN32
#include <windows.h>
#elif !defined(__ANDROID__) && !defined(__APPLE__)
#include <dlfcn.h>
#include <unistd.h>
#define FSR4_LINUX 1
#endif

/* AMD's DLLs: the loader's (which finds the upscaler's beside it), and the
upscaler's alone (which the bridge loads in its place) */
#define FSR4_LOADER "amd_fidelityfx_loader_vk.dll"
#define FSR4_UPSCALER "amd_fidelityfx_upscaler_vk.dll"
/* the bridge (Linux) */
#define FSR4_BRIDGE "libffx_vk_linux.so"

struct fsr4_context
{
	ffxContext context;
	int made;
	/* the sizes and range it was made for */
	uint32_t source_width, source_height, destination_width, destination_height;
	/* the last dispatched render/upscale rectangle sizes (forces reset on live change) */
	uint32_t last_render_width, last_render_height, last_upscale_width, last_upscale_height;
	int hdr;
	/* its output (RGBA16F, the destination's size, a storage image) and the
	inputs copied to the top left corner (made as a window needs them) */
	struct xgpu_vulkan_image *output, *color, *depth, *motion, *reactive;
	/* the frames it upscaled (its picture's check from the third) */
	uint32_t frames;
};

/* the check of FSR 4's picture: a grid of FSR4_CHECK by FSR4_CHECK samples
(the input's on the left of the image, the output's on the right); a
context's frame it is first taken, the frames until it is taken again after
a dark view, the lit samples a check needs, what is lit (the largest of red,
green and blue: of an SDR picture's 0 to 1) and what is black */
#define FSR4_CHECK 16
#define FSR4_CHECK_FIRST 3
#define FSR4_CHECK_AGAIN 60
#define FSR4_CHECK_LIT_SAMPLES 16
#define FSR4_CHECK_LIT 0.05f
#define FSR4_CHECK_BLACK 0.002f

static struct
{
	/* tried (0 not yet), ready, given up (said) */
	int tried, ready, failed;
	char folder[1024];
	PfnFfxCreateContext create;
	PfnFfxDestroyContext destroy;
	PfnFfxConfigure configure;
	PfnFfxQuery query;
	PfnFfxDispatch dispatch;
	int (*set_model)(const char *);
	VkDeviceContext device;
	uint64_t version;
	char version_name[64];
	int matrix_conversions, has_dot, integrated, lite, logged;
	PFN_vkCmdCopyImage copy_image;
	PFN_vkCmdBlitImage blit_image;
	PFN_vkCmdPipelineBarrier barrier;
	struct fsr4_context contexts[XGPU_VULKAN_FSR_WINDOWS];
	/* its picture's check: passed (never again), the frames until it is
	taken again, the samples' image, their readback on its way */
	int checked, no_dispatch;
	uint32_t check_wait;
	struct xgpu_vulkan_image *check_image;
	struct xgpu_vulkan_readback *check_readback;
} fsr4;

/* ---------- the DLLs' folder */

static int fsr4_file(const char *folder, const char *name)
{
	char path[1200];
	FILE *file;

	snprintf(path, sizeof(path), "%s/%s", folder, name);
	if (!(file = fopen(path, "rb")))
		return 0;
	fclose(file);
	return 1;
}

/* the folder with AMD's DLLs (its loader's, or the upscaler's alone), into
fsr4.folder: 0 none */
static int fsr4_folder_find(void)
{
	const char *given = getenv("HALO_FSR4_DIR");
	char executable[1024], candidate[1100];
	char *slash;
	int k;

	if (given && *given)
	{
		snprintf(fsr4.folder, sizeof(fsr4.folder), "%s", given);
		return fsr4_file(fsr4.folder, FSR4_LOADER) || fsr4_file(fsr4.folder, FSR4_UPSCALER);
	}
	executable[0] = 0;
#ifdef _WIN32
	{
		wchar_t wide[1024];
		DWORD length = GetModuleFileNameW(NULL, wide, 1024);

		if (!length || length >= 1024 || !WideCharToMultiByte(CP_UTF8, 0, wide, -1, executable, sizeof(executable),
			NULL, NULL))
			return 0;
		for (k = 0; executable[k]; k++)
			if (executable[k] == '\\')
				executable[k] = '/';
	}
#elif defined(FSR4_LINUX)
	{
		ssize_t length = readlink("/proc/self/exe", executable, sizeof(executable) - 1);

		if (length <= 0)
			return 0;
		executable[length] = 0;
	}
#else
	return 0;
#endif
	if (!(slash = strrchr(executable, '/')))
		return 0;
	*slash = 0;
	/* (beside the executable: a build's, Windows'; the Linux release's,
	beside its libraries) */
	for (k = 0; k < 2; k++)
	{
		snprintf(candidate, sizeof(candidate), k ? "%s/../lib/openh1/fsr4" : "%s/fsr4", executable);
		if (fsr4_file(candidate, FSR4_LOADER) || fsr4_file(candidate, FSR4_UPSCALER))
		{
			snprintf(fsr4.folder, sizeof(fsr4.folder), "%s", candidate);
			return 1;
		}
	}
	return 0;
}

int xgpu_vulkan_fsr4_wanted(uint32_t vendor)
{
#if defined(_WIN32) || defined(FSR4_LINUX)
	if (vendor != 0x1002 || getenv("HALO_VULKAN_NO_FSR4"))
		return 0;
	return fsr4_folder_find();
#else
	(void)vendor;
	return 0;
#endif
}

/* ---------- the API */

/* AMD's messages (wide characters: their ASCII kept), to the log */
static void fsr4_message(uint32_t type, const wchar_t *message)
{
	char text[512];
	size_t k;

	for (k = 0; message && message[k] && k + 1 < sizeof(text); k++)
		text[k] = message[k] > 0 && message[k] < 0x80 ? (char)message[k] : '?';
	text[k] = 0;
	host_logf(type == FFX_API_MESSAGE_TYPE_ERROR ? HOST_LOG_WARN : HOST_LOG_INFO, "vulkan: FSR 4: %s", text);
}

static void fsr4_give_up(const char *why)
{
	if (!fsr4.failed)
		host_logf(HOST_LOG_WARN, "vulkan: display.temporal_aa \"fsr\": FSR 4 %s: disabled", why);
	fsr4.failed = 1;
	fsr4.ready = 0;
}

/* AMD's API loaded from the folder: 0 where it cannot be (why said) */
static int fsr4_load(void)
{
#ifdef _WIN32
	wchar_t wide[1200];
	char path[1200];
	HMODULE library;

	snprintf(path, sizeof(path), "%s/%s", fsr4.folder, fsr4_file(fsr4.folder, FSR4_LOADER) ? FSR4_LOADER :
		FSR4_UPSCALER);
	if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, (int)(sizeof(wide) / sizeof(wide[0]))))
		return 0;
	library = LoadLibraryExW(wide, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
	if (!library)
	{
		fsr4_give_up("did not load its DLL");
		return 0;
	}
	fsr4.create = (PfnFfxCreateContext)(void *)GetProcAddress(library, "ffxCreateContext");
	fsr4.destroy = (PfnFfxDestroyContext)(void *)GetProcAddress(library, "ffxDestroyContext");
	fsr4.configure = (PfnFfxConfigure)(void *)GetProcAddress(library, "ffxConfigure");
	fsr4.query = (PfnFfxQuery)(void *)GetProcAddress(library, "ffxQuery");
	fsr4.dispatch = (PfnFfxDispatch)(void *)GetProcAddress(library, "ffxDispatch");
#elif defined(FSR4_LINUX)
	int (*load)(const char *);
	const char *(*error)(void);
	/* (beside the executable: its rpath's $ORIGIN, or the release's
	lib/openh1) */
	void *library = dlopen(FSR4_BRIDGE, RTLD_NOW | RTLD_LOCAL);

	if (!library)
	{
		host_logf(HOST_LOG_WARN, "vulkan: FSR 4: %s did not load (%s)", FSR4_BRIDGE, dlerror());
		fsr4_give_up("has no bridge to AMD's DLLs");
		return 0;
	}
	load = (int (*)(const char *))dlsym(library, "ffxvkLoad");
	error = (const char *(*)(void))dlsym(library, "ffxvkError");
	/* (the cooperative matrices' conversions the device has: the bridge's
	SPIR-V for AMD's shaders, ffx-vk-linux's FSR 4 notes) */
	setenv("FFXVK_COOPMAT_MAINTENANCE1", fsr4.matrix_conversions ? "1" : "0", 1);
	if (!load || load(fsr4.folder) != 0)
	{
		host_logf(HOST_LOG_WARN, "vulkan: FSR 4: AMD's DLLs in %s did not load (%s)", fsr4.folder,
			error ? error() : "no ffxvkLoad");
		fsr4_give_up("did not load its DLLs");
		return 0;
	}
	fsr4.create = (PfnFfxCreateContext)dlsym(library, "ffxCreateContext");
	fsr4.destroy = (PfnFfxDestroyContext)dlsym(library, "ffxDestroyContext");
	fsr4.configure = (PfnFfxConfigure)dlsym(library, "ffxConfigure");
	fsr4.query = (PfnFfxQuery)dlsym(library, "ffxQuery");
	fsr4.dispatch = (PfnFfxDispatch)dlsym(library, "ffxDispatch");
	fsr4.set_model = (int (*)(const char *))dlsym(library, "ffxvkFsr4Model");
#else
	return 0;
#endif
	if (!fsr4.create || !fsr4.destroy || !fsr4.configure || !fsr4.query || !fsr4.dispatch)
	{
		fsr4_give_up("has no API in its DLLs");
		return 0;
	}
	return 1;
}

/* the newest FSR 4 the upscaler offers this GPU, into fsr4.version: 0 none */
static int fsr4_version_choose(void)
{
	struct ffxQueryDescGetVersions versions;
	uint64_t count = 0, ids[64], index;
	const char *names[64];
	char listed[256] = "";

	memset(&versions, 0, sizeof(versions));
	versions.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
	versions.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
	versions.device = &fsr4.device;
	versions.outputCount = &count;
	if (fsr4.query(NULL, &versions.header) != FFX_API_RETURN_OK || !count)
		return 0;
	if (count > 64)
		count = 64;
	memset(names, 0, sizeof(names));
	versions.versionIds = ids;
	versions.versionNames = names;
	if (fsr4.query(NULL, &versions.header) != FFX_API_RETURN_OK)
		return 0;
	fsr4.version = 0;
	for (index = 0; index < count && index < 64; index++)
	{
		if (!names[index])
			continue;
		snprintf(listed + strlen(listed), sizeof(listed) - strlen(listed), "%s%s", listed[0] ? ", " : "",
			names[index]);
		/* (the newest of them first, in AMD's order; the first "4." taken) */
		if (!fsr4.version && names[index][0] == '4' && names[index][1] == '.')
		{
			fsr4.version = ids[index];
			snprintf(fsr4.version_name, sizeof(fsr4.version_name), "%s", names[index]);
		}
	}
	if (!fsr4.version)
		host_logf(HOST_LOG_INFO, "vulkan: FSR 4: AMD's DLLs offer this GPU no FSR 4 (%s)", listed);
	else
		host_logf(HOST_LOG_INFO, "vulkan: FSR 4: AMD's DLLs offer this GPU %s", listed);
	return fsr4.version != 0;
}

void xgpu_vulkan_fsr4_device(const struct xgpu_vulkan_fsr_device *device, VkPhysicalDevice physical,
	int matrix_conversions, int has_dot, int integrated)
{
	memset(&fsr4.device, 0, sizeof(fsr4.device));
	fsr4.device.vkDevice = device->device;
	fsr4.device.vkPhysicalDevice = physical;
	fsr4.device.vkDeviceProcAddr = device->get_device_proc_addr;
	fsr4.matrix_conversions = matrix_conversions;
	fsr4.has_dot = has_dot != 0;
	fsr4.integrated = integrated != 0;
	fsr4.lite = 0;
	fsr4.copy_image = (PFN_vkCmdCopyImage)device->get_device_proc_addr(device->device, "vkCmdCopyImage");
	fsr4.blit_image = (PFN_vkCmdBlitImage)device->get_device_proc_addr(device->device, "vkCmdBlitImage");
	fsr4.barrier = (PFN_vkCmdPipelineBarrier)device->get_device_proc_addr(device->device, "vkCmdPipelineBarrier");
	fsr4.tried = fsr4.ready = fsr4.failed = 0;
	fsr4.checked = 0;
	fsr4.check_wait = 0;
}

/* (the first frame upscaled with FSR: the DLLs, their API and a version of
FSR 4, once) */
static int fsr4_begin(void)
{
	const char *model_env;
	int want_lite = 0;

	if (fsr4.tried)
		return fsr4.ready;
	fsr4.tried = 1;
	fsr4.no_dispatch = getenv("HALO_VULKAN_FSR4_NO_DISPATCH") != NULL;
	if (!fsr4.device.vkDevice || !fsr4.copy_image || !fsr4.blit_image || !fsr4.barrier)
		return 0;
	/* (the folder found as the device was made: else not wanted) */
	if (!fsr4.folder[0] || !fsr4_load())
		return 0;
	/* Query on the real GPU first so unsupported pre-RDNA 2 GPUs cleanly
	disable FSR 4; AMD's SDK DLL natively accepts Steam Deck / Van Gogh (0x90),
	Strix Point/Halo (0x96), RDNA 2 (0x8F) and RDNA 3/4. FSR4L-i8 uses DP4A
	(shaderIntegerDotProduct + shaderFloat16) and zero cooperative matrix ops. */
	if (!fsr4_version_choose())
	{
		fsr4_give_up("is not offered for this GPU");
		return 0;
	}
	model_env = getenv("HALO_FSR4_MODEL");
	if (!model_env || !model_env[0])
		model_env = getenv("FFXVK_FSR4_MODEL");
	if (model_env && !strcmp(model_env, "full"))
		want_lite = 0;
	else if (model_env && !strcmp(model_env, "lite"))
		want_lite = fsr4.has_dot;
	else
		want_lite = fsr4.integrated && fsr4.has_dot;
	if (fsr4.set_model)
	{
		if (fsr4.set_model(want_lite ? "lite" : NULL) == 0)
			fsr4.lite = want_lite;
	}
	fsr4.ready = 1;
	return 1;
}

int xgpu_vulkan_fsr4_available(void)
{
	return fsr4_begin();
}

/* ---------- the contexts */

static struct xgpu_vulkan_image *fsr4_image(uint8_t format, uint32_t width, uint32_t height, int storage)
{
	struct xgpu_vulkan_image_description description;

	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED | (storage ? XGPU_VULKAN_USAGE_COMPUTE : 0);
	description.width = width;
	description.height = height;
	description.depth_or_layers = description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

static void fsr4_context_free(struct fsr4_context *context)
{
	if (context->made && fsr4.destroy)
		fsr4.destroy(&context->context, NULL);
	if (context->output)
		xgpu_vulkan_image_destroy(context->output);
	if (context->color)
		xgpu_vulkan_image_destroy(context->color);
	if (context->depth)
		xgpu_vulkan_image_destroy(context->depth);
	if (context->motion)
		xgpu_vulkan_image_destroy(context->motion);
	if (context->reactive)
		xgpu_vulkan_image_destroy(context->reactive);
	memset(context, 0, sizeof(*context));
}

/* the window's context made for these sizes and range (the GPU idle first
where one is let go of): 0 where it cannot be */
static int fsr4_context_make(struct fsr4_context *context, uint32_t source_width, uint32_t source_height,
	uint32_t destination_width, uint32_t destination_height, int hdr)
{
	struct ffxCreateContextDescUpscale upscale;
	struct ffxCreateBackendVKDesc backend;
	struct ffxCreateContextDescUpscaleVersion version;
	struct ffxOverrideVersion override;
	struct ffxQueryGetProviderVersion provider;

	if (context->made || context->output)
	{
		xgpu_vulkan_wait(xgpu_vulkan_fence());
		fsr4_context_free(context);
	}
	memset(&version, 0, sizeof(version));
	version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
	version.version = FFX_UPSCALER_VERSION;
	memset(&override, 0, sizeof(override));
	override.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
	override.header.pNext = &version.header;
	override.versionId = fsr4.version;
	memset(&backend, 0, sizeof(backend));
	backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
	backend.header.pNext = &override.header;
	backend.deviceContext = fsr4.device;
	memset(&upscale, 0, sizeof(upscale));
	upscale.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
	upscale.header.pNext = &backend.header;
	/* (the depth reversed; display.hdr's linear light, else an SDR picture:
	sRGB's curve) */
	upscale.flags = FFX_UPSCALE_ENABLE_DEPTH_INVERTED | (hdr ? FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE :
		FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE);
	upscale.maxRenderSize.width = source_width;
	upscale.maxRenderSize.height = source_height;
	upscale.maxUpscaleSize.width = destination_width;
	upscale.maxUpscaleSize.height = destination_height;
	upscale.fpMessage = fsr4_message;
	/* Lazy-allocate context->output in xgpu_vulkan_fsr4_upscale() only when a frame takes
	 * the non-direct path (!direct_out); steady-state full-rect storage destinations write
	 * directly into frame->destination and never touch context->output. */
	if (fsr4.create(&context->context, &upscale.header, NULL) != FFX_API_RETURN_OK)
	{
		fsr4_context_free(context);
		return 0;
	}
	context->made = 1;
	context->source_width = source_width;
	context->source_height = source_height;
	context->destination_width = destination_width;
	context->destination_height = destination_height;
	context->hdr = hdr;
	/* (the version it got, said once) */
	memset(&provider, 0, sizeof(provider));
	provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
	if (!fsr4.logged && fsr4.query(&context->context, &provider.header) == FFX_API_RETURN_OK)
	{
		host_logf(HOST_LOG_INFO, "vulkan: display.temporal_aa \"fsr\": AMD FSR %s%s (AMD's DLLs in %s), %ux%u to %ux%u",
			provider.versionName ? provider.versionName : fsr4.version_name, fsr4.lite ? " Lite" : "",
			fsr4.folder, source_width, source_height, destination_width, destination_height);
		fsr4.logged = 1;
	}
	return 1;
}

/* a format as AMD's API names it: its headers' ffxApiGetSurfaceFormatVK
(C++ alone there), for the formats the inputs and output can have; a
depth's as the SDK's backend reads it, with the depth usage: D24S8 its
R32_UINT, D32 its R32_FLOAT */
static uint32_t fsr4_format(VkFormat format)
{
	switch (format)
	{
	case VK_FORMAT_R16G16B16A16_SFLOAT: return FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
	case VK_FORMAT_R32G32B32A32_SFLOAT: return FFX_API_SURFACE_FORMAT_R32G32B32A32_FLOAT;
	case VK_FORMAT_R16G16_SFLOAT: return FFX_API_SURFACE_FORMAT_R16G16_FLOAT;
	case VK_FORMAT_R32G32_SFLOAT: return FFX_API_SURFACE_FORMAT_R32G32_FLOAT;
	case VK_FORMAT_R8G8B8A8_UNORM: return FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
	case VK_FORMAT_B8G8R8A8_UNORM: return FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM;
	case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM;
	case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return FFX_API_SURFACE_FORMAT_R11G11B10_FLOAT;
	case VK_FORMAT_R8_UNORM: return FFX_API_SURFACE_FORMAT_R8_UNORM;
	case VK_FORMAT_R16_SFLOAT: return FFX_API_SURFACE_FORMAT_R16_FLOAT;
	case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_X8_D24_UNORM_PACK32: return FFX_API_SURFACE_FORMAT_R32_UINT;
	case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_D32_SFLOAT_S8_UINT: return FFX_API_SURFACE_FORMAT_R32_FLOAT;
	default: return FFX_API_SURFACE_FORMAT_UNKNOWN;
	}
}

/* an image of the core as AMD's API takes it: in the general layout (told
as unordered access) */
static struct FfxApiResource fsr4_resource(struct xgpu_vulkan_image *image, uint32_t usage)
{
	const struct xgpu_vulkan_image_description *description = xgpu_vulkan_image_description(image);
	struct FfxApiResource resource;

	memset(&resource, 0, sizeof(resource));
	resource.resource = (void *)xgpu_vulkan_image_handle(image);
	resource.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
	resource.description.format = fsr4_format(xgpu_vulkan_image_format(image));
	resource.description.width = description->width;
	resource.description.height = description->height;
	resource.description.depth = 1;
	resource.description.mipCount = 1;
	resource.description.flags = FFX_API_RESOURCE_FLAGS_NONE;
	resource.description.usage = usage;
	resource.state = FFX_API_RESOURCE_STATE_UNORDERED_ACCESS;
	return resource;
}

/* the rectangle of an image copied to another's top left corner */
static void fsr4_copy_to_corner(VkCommandBuffer commands, struct xgpu_vulkan_image *from, VkImageAspectFlags aspect,
	const int32_t rectangle[4], struct xgpu_vulkan_image *to)
{
	VkImageCopy copy;

	memset(&copy, 0, sizeof(copy));
	copy.srcSubresource.aspectMask = copy.dstSubresource.aspectMask = aspect;
	copy.srcSubresource.layerCount = copy.dstSubresource.layerCount = 1;
	copy.srcOffset.x = rectangle[0];
	copy.srcOffset.y = rectangle[1];
	copy.extent.width = (uint32_t)(rectangle[2] - rectangle[0]);
	copy.extent.height = (uint32_t)(rectangle[3] - rectangle[1]);
	copy.extent.depth = 1;
	fsr4.copy_image(commands, xgpu_vulkan_image_handle(from), VK_IMAGE_LAYOUT_GENERAL, xgpu_vulkan_image_handle(to),
		VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
}

static void fsr4_memory_barrier(VkCommandBuffer commands, VkPipelineStageFlags from, VkPipelineStageFlags to)
{
	VkMemoryBarrier barrier;

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	fsr4.barrier(commands, from, to, 0, 1, &barrier, 0, NULL, 0, NULL);
}

/* the colour's rectangle into another image's top left corner as RGBA16F
(a blit, which converts) */
static void fsr4_convert_to_corner(VkCommandBuffer commands, struct xgpu_vulkan_image *from, const int32_t rectangle[4],
	struct xgpu_vulkan_image *to)
{
	VkImageBlit blit;

	memset(&blit, 0, sizeof(blit));
	blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
	blit.srcOffsets[0].x = rectangle[0];
	blit.srcOffsets[0].y = rectangle[1];
	blit.srcOffsets[1].x = rectangle[2];
	blit.srcOffsets[1].y = rectangle[3];
	blit.srcOffsets[1].z = 1;
	blit.dstOffsets[1].x = rectangle[2] - rectangle[0];
	blit.dstOffsets[1].y = rectangle[3] - rectangle[1];
	blit.dstOffsets[1].z = 1;
	fsr4.blit_image(commands, xgpu_vulkan_image_handle(from), VK_IMAGE_LAYOUT_GENERAL, xgpu_vulkan_image_handle(to),
		VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_NEAREST);
}

/* the inputs at the top left corner, in formats AMD's API has: the window's
own images where they are, else the context's copies (made as first
needed). A colour of a format AMD's API has no name for is converted to
RGBA16F: the SDR view's RGBA16 (UNORM: XGPU_VULKAN_FORMAT_RGBA16, the deep
SDR target), which its ffxApiGetSurfaceFormatVK does not know, was told as
FFX_API_SURFACE_FORMAT_UNKNOWN and viewed by AMD's backend as
VK_FORMAT_UNDEFINED (the validation layers' VUID-VkImageViewCreateInfo-
image-12397 and -None-02273), a view no driver need read (#1838) */
static int fsr4_inputs(VkCommandBuffer commands, struct fsr4_context *context, const struct xgpu_vulkan_fsr_frame *frame,
	struct xgpu_vulkan_image *reactive_in, struct xgpu_vulkan_image **color, struct xgpu_vulkan_image **depth,
	struct xgpu_vulkan_image **motion, struct xgpu_vulkan_image **reactive)
{
	const struct xgpu_vulkan_image_description *source = xgpu_vulkan_image_description(frame->color);
	int corner = !frame->source[0] && !frame->source[1];
	int convert = fsr4_format(xgpu_vulkan_image_format(frame->color)) == FFX_API_SURFACE_FORMAT_UNKNOWN;
	uint8_t color_format = convert ? XGPU_VULKAN_FORMAT_RGBA16F : source->format;

	*color = frame->color;
	*depth = frame->depth;
	*motion = frame->motion;
	*reactive = reactive_in;
	if (corner && !convert)
		return 1;
	/* (a colour of another format than the copy's: made again) */
	if (context->color && xgpu_vulkan_image_description(context->color)->format != color_format)
	{
		xgpu_vulkan_image_destroy(context->color);
		context->color = NULL;
	}
	if (!context->color)
		context->color = fsr4_image(color_format, source->width, source->height, 0);
	if (!corner && !context->depth)
		context->depth = fsr4_image(xgpu_vulkan_image_description(frame->depth)->format, source->width,
			source->height, 0);
	if (!corner && !context->motion)
		context->motion = fsr4_image(xgpu_vulkan_image_description(frame->motion)->format, source->width,
			source->height, 0);
	if (!corner && reactive_in)
	{
		uint8_t r_fmt = xgpu_vulkan_image_description(reactive_in)->format;

		if (context->reactive && xgpu_vulkan_image_description(context->reactive)->format != r_fmt)
		{
			xgpu_vulkan_image_destroy(context->reactive);
			context->reactive = NULL;
		}
		if (!context->reactive)
			context->reactive = fsr4_image(r_fmt, source->width, source->height, 0);
	}
	if (!context->color || (!corner && (!context->depth || !context->motion)))
		return 0;
	if (convert)
		fsr4_convert_to_corner(commands, frame->color, frame->source, context->color);
	else
		fsr4_copy_to_corner(commands, frame->color, VK_IMAGE_ASPECT_COLOR_BIT, frame->source, context->color);
	*color = context->color;
	if (!corner)
	{
		fsr4_copy_to_corner(commands, frame->depth, VK_IMAGE_ASPECT_DEPTH_BIT, frame->source, context->depth);
		fsr4_copy_to_corner(commands, frame->motion, VK_IMAGE_ASPECT_COLOR_BIT, frame->source, context->motion);
		*depth = context->depth;
		*motion = context->motion;
		if (reactive_in && context->reactive)
		{
			fsr4_copy_to_corner(commands, reactive_in, VK_IMAGE_ASPECT_COLOR_BIT, frame->source, context->reactive);
			*reactive = context->reactive;
		}
		else
			*reactive = NULL;
	}
	fsr4_memory_barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
	return 1;
}

/* ---------- its picture's check */

/* a half float's value; *finite 0 where it is an infinity or not a number */
static float fsr4_half(uint16_t half, int *finite)
{
	uint32_t exponent = (half >> 10) & 0x1f, mantissa = half & 0x3ff;
	float value;

	if (exponent == 0x1f)
	{
		*finite = 0;
		return 0.0f;
	}
	value = exponent ? (float)(mantissa | 0x400) * (float)(1u << exponent) / (float)(1u << 25) :
		(float)mantissa / (float)(1u << 24);
	return half & 0x8000 ? -value : value;
}

/* a sample's largest of red, green and blue, its magnitude's; -1 where one
is not a number */
static float fsr4_sample(const uint16_t *rgba)
{
	float largest = 0.0f, value;
	int channel, finite = 1;

	for (channel = 0; channel < 3; channel++)
	{
		value = fsr4_half(rgba[channel], &finite);
		if (value < 0.0f)
			value = -value;
		if (value > largest)
			largest = value;
	}
	return finite ? largest : -1.0f;
}

static void fsr4_check_release(void)
{
	xgpu_vulkan_readback_release(fsr4.check_readback);
	fsr4.check_readback = NULL;
}

/* whether this frame of the context takes the samples: their image then
(made as first needed), else NULL */
static struct xgpu_vulkan_image *fsr4_check_due(struct fsr4_context *context)
{
	if (fsr4.checked || fsr4.check_readback || context->frames < FSR4_CHECK_FIRST)
		return NULL;
	if (fsr4.check_wait)
	{
		fsr4.check_wait--;
		return NULL;
	}
	if (!fsr4.check_image)
		fsr4.check_image = fsr4_image(XGPU_VULKAN_FORMAT_RGBA16F, 3 * FSR4_CHECK, FSR4_CHECK, 0);
	/* (none: not checked) */
	if (!fsr4.check_image)
		fsr4.checked = 1;
	return fsr4.check_image;
}

/* a rectangle (left, top, right, bottom) of an image into the samples'
column (0 the input, 1 FSR 4's output, 2 the destination), FSR4_CHECK by
FSR4_CHECK texels, the nearest */
static void fsr4_check_blit(VkCommandBuffer commands, struct xgpu_vulkan_image *from, const int32_t rectangle[4],
	int column)
{
	VkImageBlit blit;

	memset(&blit, 0, sizeof(blit));
	blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
	blit.srcOffsets[0].x = rectangle[0];
	blit.srcOffsets[0].y = rectangle[1];
	blit.srcOffsets[1].x = rectangle[2];
	blit.srcOffsets[1].y = rectangle[3];
	blit.srcOffsets[1].z = 1;
	blit.dstOffsets[0].x = column * FSR4_CHECK;
	blit.dstOffsets[1].x = (column + 1) * FSR4_CHECK;
	blit.dstOffsets[1].y = FSR4_CHECK;
	blit.dstOffsets[1].z = 1;
	fsr4.blit_image(commands, xgpu_vulkan_image_handle(from), VK_IMAGE_LAYOUT_GENERAL,
		xgpu_vulkan_image_handle(fsr4.check_image), VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_NEAREST);
}

/* the samples read back, where the GPU has copied them: 0 where the
picture came out black where the view is lit (FSR 4 let go of). The
destination's decide (what is shown); FSR 4's own output's are said too,
which tells its failure from the blit's */
static int fsr4_check_read(void)
{
	const uint16_t *halves;
	uint32_t x, y, lit = 0, black = 0, output_black = 0;
	int index;

	if (!fsr4.check_readback || !(halves = (const uint16_t *)xgpu_vulkan_readback_done(fsr4.check_readback)))
		return 1;
	for (y = 0; y < FSR4_CHECK; y++)
	{
		for (x = 0; x < FSR4_CHECK; x++)
		{
			const uint16_t *row = halves + y * 3 * FSR4_CHECK * 4;

			if (fsr4_sample(row + x * 4) < FSR4_CHECK_LIT)
				continue;
			lit++;
			if (fsr4_sample(row + (FSR4_CHECK + x) * 4) < FSR4_CHECK_BLACK)
				output_black++;
			if (fsr4_sample(row + (2 * FSR4_CHECK + x) * 4) < FSR4_CHECK_BLACK)
				black++;
		}
	}
	fsr4_check_release();
	/* (a view too dark to tell: again a second later) */
	if (lit < FSR4_CHECK_LIT_SAMPLES)
	{
		fsr4.check_wait = FSR4_CHECK_AGAIN;
		return 1;
	}
	if (black < lit)
	{
		host_logf(HOST_LOG_INFO, "vulkan: display.temporal_aa \"fsr\": FSR 4's picture checked (of %u lit samples, %u "
			"black shown, %u in FSR 4's output)", lit, black, output_black);
		fsr4.checked = 1;
		return 1;
	}
	host_logf(HOST_LOG_WARN, "vulkan: FSR 4: its picture black where the view is lit (the %u of %u samples lit in "
		"its input all black where shown; %u black in FSR 4's own output)", lit, (uint32_t)(FSR4_CHECK * FSR4_CHECK),
		output_black);
	fsr4_give_up("gave a black picture");
	/* (its contexts let go of, the GPU idle first: linear fallback from now) */
	xgpu_vulkan_wait(xgpu_vulkan_fence());
	for (index = 0; index < XGPU_VULKAN_FSR_WINDOWS; index++)
		fsr4_context_free(&fsr4.contexts[index]);
	return 0;
}

int xgpu_vulkan_fsr4_upscale(int window, const struct xgpu_vulkan_fsr_frame *frame)
{
	struct fsr4_context *context = window >= 0 && window < XGPU_VULKAN_FSR_WINDOWS ? &fsr4.contexts[window] : NULL;
	const struct xgpu_vulkan_image_description *source, *destination;
	struct xgpu_vulkan_image *read[4], *written[2], *color, *depth, *motion, *reactive_in, *reactive, *check;
	struct ffxDispatchDescUpscale dispatch;
	VkCommandBuffer commands;
	VkImageBlit blit;
	int32_t render[2], upscale[2];
	int hdr = frame->hdr != 0, ok, format, direct_out = 0, size_changed;
	uint32_t read_count;

	if (!context || fsr4.failed || !frame->color || !frame->depth || !frame->motion || !frame->destination ||
		!fsr4_begin() || !fsr4_check_read())
		return 0;
	source = xgpu_vulkan_image_description(frame->color);
	destination = xgpu_vulkan_image_description(frame->destination);
	render[0] = frame->source[2] - frame->source[0];
	render[1] = frame->source[3] - frame->source[1];
	upscale[0] = frame->destination_rectangle[2] - frame->destination_rectangle[0];
	upscale[1] = frame->destination_rectangle[3] - frame->destination_rectangle[1];
	/* (a rectangle inside its images, the inputs of one size) */
	if (render[0] < 8 || render[1] < 8 || upscale[0] < 8 || upscale[1] < 8 || frame->source[0] < 0 ||
		frame->source[1] < 0 || frame->source[2] > (int32_t)source->width || frame->source[3] > (int32_t)source->height ||
		frame->destination_rectangle[0] < 0 || frame->destination_rectangle[1] < 0 ||
		frame->destination_rectangle[2] > (int32_t)destination->width ||
		frame->destination_rectangle[3] > (int32_t)destination->height ||
		xgpu_vulkan_image_description(frame->motion)->width != source->width ||
		xgpu_vulkan_image_description(frame->motion)->height != source->height ||
		xgpu_vulkan_image_description(frame->depth)->width != source->width ||
		xgpu_vulkan_image_description(frame->depth)->height != source->height)
		return 0;
	if (!context->made || context->source_width != source->width || context->source_height != source->height ||
		context->destination_width != destination->width || context->destination_height != destination->height ||
		context->hdr != hdr)
	{
		if (!fsr4_context_make(context, source->width, source->height, destination->width, destination->height, hdr))
		{
			fsr4_give_up("could not make its context");
			return 0;
		}
	}
	xgpu_vulkan_pass_owner("FSR");
	context->frames++;
	size_changed = (uint32_t)render[0] != context->last_render_width ||
		(uint32_t)render[1] != context->last_render_height ||
		(uint32_t)upscale[0] != context->last_upscale_width ||
		(uint32_t)upscale[1] != context->last_upscale_height;
	context->last_render_width = (uint32_t)render[0];
	context->last_render_height = (uint32_t)render[1];
	context->last_upscale_width = (uint32_t)upscale[0];
	context->last_upscale_height = (uint32_t)upscale[1];
	check = fsr4_check_due(context);
	/* FSR 4's neural network finds temporal disocclusions on its own; feeding ReBLUR's
	 * heuristic FSR 3.1 antilag reactive mask causes FSR 4 to drop temporal history on
	 * plasma flashes, lit walls/cliffs, and moving characters. */
	(void)xgpu_vulkan_fsr_take_reactive(frame->source, source->width, source->height);
	reactive_in = NULL;
	read[0] = frame->color;
	read[1] = frame->depth;
	read[2] = frame->motion;
	read_count = 3;
	written[0] = frame->destination;
	written[1] = check;
	commands = xgpu_vulkan_outside_begin(read, read_count, written, check ? 2 : 1);
	ok = fsr4_inputs(commands, context, frame, reactive_in, &color, &depth, &motion, &reactive);
	if (ok)
	{
		VkFormat dst_fmt = xgpu_vulkan_image_format(frame->destination);
		direct_out = !fsr4.no_dispatch && frame->destination != color &&
			xgpu_vulkan_image_storage(frame->destination) &&
			frame->destination_rectangle[0] == 0 && frame->destination_rectangle[1] == 0 &&
			frame->destination_rectangle[2] == (int32_t)destination->width &&
			frame->destination_rectangle[3] == (int32_t)destination->height &&
			(dst_fmt == VK_FORMAT_R16G16B16A16_SFLOAT || dst_fmt == VK_FORMAT_R8G8B8A8_UNORM ||
			 dst_fmt == VK_FORMAT_B10G11R11_UFLOAT_PACK32);
		if (!direct_out && !context->output)
			context->output = fsr4_image(XGPU_VULKAN_FORMAT_RGBA16F, context->destination_width,
				context->destination_height, 1);
		if (!direct_out && !context->output)
			ok = 0;
	}
	if (ok)
	{
		memset(&dispatch, 0, sizeof(dispatch));
		dispatch.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
		dispatch.commandList = (void *)commands;
		dispatch.color = fsr4_resource(color, FFX_API_RESOURCE_USAGE_READ_ONLY);
		/* (with its stencil, where it has one: AMD's backend views it in its
		own format then, D24S8's or D32S8's, not the depth's alone) */
		dispatch.depth = fsr4_resource(depth, FFX_API_RESOURCE_USAGE_DEPTHTARGET |
			(xgpu_vulkan_image_format(depth) == VK_FORMAT_D24_UNORM_S8_UINT ||
			xgpu_vulkan_image_format(depth) == VK_FORMAT_D32_SFLOAT_S8_UINT ? FFX_API_RESOURCE_USAGE_STENCILTARGET : 0));
		dispatch.motionVectors = fsr4_resource(motion, FFX_API_RESOURCE_USAGE_READ_ONLY);
		if (reactive)
			dispatch.reactive = fsr4_resource(reactive, FFX_API_RESOURCE_USAGE_READ_ONLY);
		dispatch.output = fsr4_resource(direct_out ? frame->destination : context->output, FFX_API_RESOURCE_USAGE_UAV);
		dispatch.jitterOffset.x = frame->jitter[0];
		dispatch.jitterOffset.y = frame->jitter[1];
		/* (the motion a fraction of the view: the render's pixels) */
		dispatch.motionVectorScale.x = (float)render[0];
		dispatch.motionVectorScale.y = (float)render[1];
		dispatch.renderSize.width = (uint32_t)render[0];
		dispatch.renderSize.height = (uint32_t)render[1];
		dispatch.upscaleSize.width = (uint32_t)upscale[0];
		dispatch.upscaleSize.height = (uint32_t)upscale[1];
		dispatch.enableSharpening = frame->sharpness > 0.0f;
		dispatch.sharpness = frame->sharpness > 1.0f ? 1.0f : frame->sharpness;
		dispatch.frameTimeDelta = 1000.0f / 60.0f;
		dispatch.preExposure = 1.0f;
		dispatch.reset = frame->reset != 0 || context->frames == 1 || size_changed;
		dispatch.cameraNear = frame->near_plane;
		dispatch.cameraFar = frame->far_plane;
		dispatch.cameraFovAngleVertical = frame->field_of_view;
		dispatch.viewSpaceToMetersFactor = frame->meters > 0.0f ? frame->meters : 1.0f;
		dispatch.flags = hdr ? 0 : FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
		ok = fsr4.no_dispatch || fsr4.dispatch(&context->context, &dispatch.header) == FFX_API_RETURN_OK;
	}
	/* the output into the destination's rectangle (its format's: a blit; skipped when
	FSR 4 wrote directly into the full-rect storage-capable destination image) */
	if (ok && direct_out && check)
	{
		/* Direct-output black-picture check: frame->destination != color is guaranteed by
		 * direct_out, so both input (frame->color) and output (frame->destination) are intact
		 * without ever allocating context->output. */
		fsr4_memory_barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
		fsr4_check_blit(commands, frame->color, frame->source, 0);
		fsr4_check_blit(commands, frame->destination, frame->destination_rectangle, 1);
		fsr4_check_blit(commands, frame->destination, frame->destination_rectangle, 2);
	}
	else if (ok && !direct_out)
	{
		int32_t output_rectangle[4] = { 0, 0, 0, 0 };

		/* (the samples of the input too, then: after AMD's own barriers, of
		any stage) */
		fsr4_memory_barrier(commands, check ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT);
		/* (the input's samples and FSR 4's output's before the blit, which
		at the native scale writes the input's image; the destination's
		after it, what is shown) */
		if (check)
		{
			output_rectangle[2] = upscale[0];
			output_rectangle[3] = upscale[1];
			fsr4_check_blit(commands, frame->color, frame->source, 0);
			fsr4_check_blit(commands, context->output, output_rectangle, 1);
			fsr4_memory_barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
		}
		memset(&blit, 0, sizeof(blit));
		blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
		blit.srcOffsets[1].x = upscale[0];
		blit.srcOffsets[1].y = upscale[1];
		blit.srcOffsets[1].z = 1;
		blit.dstOffsets[0].x = frame->destination_rectangle[0];
		blit.dstOffsets[0].y = frame->destination_rectangle[1];
		blit.dstOffsets[1].x = frame->destination_rectangle[2];
		blit.dstOffsets[1].y = frame->destination_rectangle[3];
		blit.dstOffsets[1].z = 1;
		fsr4.blit_image(commands, xgpu_vulkan_image_handle(context->output), VK_IMAGE_LAYOUT_GENERAL,
			xgpu_vulkan_image_handle(frame->destination), VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_NEAREST);
		if (check)
		{
			fsr4_memory_barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
			fsr4_check_blit(commands, frame->destination, frame->destination_rectangle, 2);
		}
	}
	xgpu_vulkan_outside_end(commands);
	xgpu_vulkan_pass_owner(NULL);
	if (!ok)
		fsr4_give_up("could not record a frame");
	/* (the samples on their way: read a frame or two later, never waited
	for; no readback free now, taken again on the next frame) */
	else if (check && (!(fsr4.check_readback = xgpu_vulkan_readback_begin(check, 0, &format)) ||
		format != XGPU_VULKAN_FORMAT_RGBA16F))
		fsr4_check_release();
	return ok;
}

void xgpu_vulkan_fsr4_stop(void)
{
	fsr4_check_release();
}

void xgpu_vulkan_fsr4_destroy(void)
{
	int index;

	for (index = 0; index < XGPU_VULKAN_FSR_WINDOWS; index++)
		fsr4_context_free(&fsr4.contexts[index]);
	fsr4_check_release();
	if (fsr4.check_image)
		xgpu_vulkan_image_destroy(fsr4.check_image);
	fsr4.check_image = NULL;
}
