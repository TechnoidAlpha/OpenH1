/*
SPDX-License-Identifier: MIT

Copyright (c) 2026 the GOAT H1 project

This file alone is under the MIT license, not the AGPL of the rest of the
game: it is built into the NVIDIA DLSS add-on, beside NVIDIA's own files,
whose license keeps NVIDIA's SDK from an open-source license's terms
(tools/dlss_addon.py packs the add-on with this license's text,
OPENH1-DLSS-LICENSE.txt).

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to
deal in the Software without restriction, including without limitation the
rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
sell copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
IN THE SOFTWARE.

OPENH1_DLSS.C

display.temporal_aa "dlss"'s module (xgpu_vulkan_dlss.h): the game's calls
into NVIDIA's NGX (the DLSS SDK's libnvsdk_ngx.a / nvsdk_ngx_s.lib, linked
into this module alone), which loads the driver's NGX core and the DLSS
runtimes staged beside this module: Super Resolution's
(libnvidia-ngx-dlss.so.<version> / nvngx_dlss.dll), Ray Reconstruction's
(libnvidia-ngx-dlssd.so.<version> / nvngx_dlssd.dll) and Frame Generation's
(libnvidia-ngx-dlssg.so.<version> / nvngx_dlssg.dll). configure.py --dlss builds it (tools/vulkan_build.py's
dlss_module), from the SDK fetched at configure time; the repository holds
none of NVIDIA's files.

- Identified to NGX by a project ID and the custom engine type (an NVIDIA
  application ID is not needed for that).
- DLSS Super Resolution: a feature a window, made for its render size and
  output size, its quality mode the one whose range of render sizes holds
  the render scale's (render scale 1: DLAA); the motion at the render's
  resolution, not jittered; the depth reversed; display.hdr's linear light
  marked HDR, exposure 1 (no exposure texture, no auto exposure).
- DLSS Ray Reconstruction (NGX's DLSS-D, ABI 2): the ray-traced passes'
  denoiser and upscaler in one, a feature a window as Super Resolution's,
  its mode chosen the same way; the colour always linear light, the depth
  the device's (reversed), the roughness packed in the normals' w. Its
  runtime's version is read from NGX's own log of the feature's loading
  (no call gives it), else "unknown".
- DLSS Frame Generation (NGX's DLSS-G, ABI 3; NVIDIA's DLSS-FG Programming
  Guide 310.7.0): one generated frame between two drawn ones (2x; an RTX
  50's multi-frame counts left for later), from the frame drawn whole (its
  HUD too), the same frame without the HUD, the 3D view's depth (reversed)
  and motion at the render's size, and the camera. Its own parameter map
  (the guide's advice where features share NGX). The game presents the
  generated frame, then the drawn one, paced (xgpu_vulkan_framegen.c): the
  feature paces nothing itself. The instance's and the device's extensions
  it needs are added with Super Resolution's.
*/

#define OPENH1_DLSS_MODULE 1

#include <vulkan/vulkan_core.h>

#include "nvsdk_ngx.h"
#include "nvsdk_ngx_vk.h"
#include "nvsdk_ngx_defs_dlssd.h"
#include "nvsdk_ngx_defs_dlssg.h"

#include "../xgpu_vulkan_dlss.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifdef _WIN32
#include <windows.h>
#define EXPORT __declspec(dllexport)
#else
#include <dlfcn.h>
#define EXPORT __attribute__((visibility("default")))
#endif

/* the project's ID for NGX (a GUID of its own: NGX's custom engine type) */
#define PROJECT_ID "6b1d3f0e-58a2-4c7e-9f14-2d8e0a7c4b95"
#define ENGINE_VERSION "1.0"

static struct
{
	int ready, rr_ready, fg_ready;
	/* Frame Generation's most frames between two drawn ones, and its own
	parameter map */
	uint32_t fg_most;
	NVSDK_NGX_Parameter *fg_parameters;
	VkDevice device;
	/* Ray Reconstruction's runtime's version, from NGX's log */
	char rr_version[64];
	NVSDK_NGX_Parameter *parameters;
	void (*log)(int warning, const char *line);
	/* the module's folder (where the DLSS runtime is), and NGX's data
	folder, as wide strings */
	wchar_t folder[1024], data[1024];
	const wchar_t *paths[1];
	NVSDK_NGX_FeatureCommonInfo common;
	/* the extensions' names, kept: the instance's 32, the device's 32 */
	char names[64][VK_MAX_EXTENSION_NAME_SIZE];
} module;

static void say(int warning, const char *format, ...)
{
	char line[512];
	va_list arguments;

	if (!module.log)
		return;
	va_start(arguments, format);
	vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	module.log(warning, line);
}

static void NVSDK_CONV ngx_log(const char *message, NVSDK_NGX_Logging_Level level, NVSDK_NGX_Feature source)
{
	size_t length = message ? strlen(message) : 0;
	char line[512];

	(void)level;
	if (!length)
		return;
	/* (its own line end left off) */
	snprintf(line, sizeof(line), "%.*s", (int)(message[length - 1] == '\n' ? length - 1 : length), message);
	/* (Ray Reconstruction's runtime's version, as NGX logs its loading:
	"... version : 310.9.16 ...", kept from the first such line) */
	if (!module.rr_version[0] && (source == NVSDK_NGX_Feature_RayReconstruction || strstr(line, "dlssd")))
	{
		const char *found = strstr(line, "ersion");

		while (found && *found && !(*found >= '0' && *found <= '9'))
			found++;
		if (found && *found)
		{
			size_t digits = strspn(found, "0123456789.");

			if (digits > 0 && digits < sizeof(module.rr_version))
				snprintf(module.rr_version, sizeof(module.rr_version), "%.*s", (int)digits, found);
		}
	}
	if (getenv("HALO_DLSS_LOG"))
		say(0, "NGX: %s", line);
}

/* (the game's paths are UTF-8) */
static void wide(wchar_t *to, size_t capacity, const char *from)
{
#ifdef _WIN32
	int length = MultiByteToWideChar(CP_UTF8, 0, from, -1, to, (int)capacity);

	if (length <= 0)
		to[0] = 0;
#else
	size_t length = mbstowcs(to, from, capacity - 1);

	if (length == (size_t)-1)
		length = 0;
	to[length] = 0;
#endif
}

/* the module's folder, and NGX's common information: that folder searched
for the DLSS runtime, and the log (HALO_DLSS_LOG: NGX's lines too) */
static void common_make(const char *data_folder)
{
	char folder[1024];

	folder[0] = 0;
#ifdef _WIN32
	{
		HMODULE self = NULL;
		wchar_t path[1024];
		DWORD length;

		if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			(LPCWSTR)(void *)common_make, &self) && (length = GetModuleFileNameW(self, path, 1024)) > 0 && length < 1024)
		{
			while (length > 0 && path[length - 1] != L'\\' && path[length - 1] != L'/')
				length--;
			path[length] = 0;
			wcsncpy(module.folder, path, 1023);
		}
	}
#else
	{
		Dl_info info;

		if (dladdr((void *)common_make, &info) && info.dli_fname)
		{
			char *slash;

			snprintf(folder, sizeof(folder), "%s", info.dli_fname);
			slash = strrchr(folder, '/');
			if (slash)
				*slash = 0;
			else
				snprintf(folder, sizeof(folder), ".");
		}
		wide(module.folder, 1024, folder[0] ? folder : ".");
	}
#endif
	wide(module.data, 1024, data_folder && *data_folder ? data_folder : ".");
	memset(&module.common, 0, sizeof(module.common));
	module.paths[0] = module.folder;
	module.common.PathListInfo.Path = module.paths;
	module.common.PathListInfo.Length = 1;
	module.common.LoggingInfo.LoggingCallback = ngx_log;
	/* (always on, to read Ray Reconstruction's version from it: its lines
	said only with HALO_DLSS_LOG) */
	module.common.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_ON;
	module.common.LoggingInfo.DisableOtherLoggingSinks = getenv("HALO_DLSS_LOG") == NULL;
}

static void discovery(NVSDK_NGX_FeatureDiscoveryInfo *info, NVSDK_NGX_Feature feature)
{
	memset(info, 0, sizeof(*info));
	info->SDKVersion = NVSDK_NGX_Version_API;
	info->FeatureID = feature;
	info->Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Project_Id;
	info->Identifier.v.ProjectDesc.ProjectId = PROJECT_ID;
	info->Identifier.v.ProjectDesc.EngineType = NVSDK_NGX_ENGINE_TYPE_CUSTOM;
	info->Identifier.v.ProjectDesc.EngineVersion = ENGINE_VERSION;
	info->ApplicationDataPath = module.data;
	info->FeatureInfo = &module.common;
}

/* (the names kept after the kept ones, from first, those not already
there, at most capacity in all: the count now) */
static uint32_t names_kept(const VkExtensionProperties *properties, uint32_t count, uint32_t first, const char **names,
	uint32_t kept, uint32_t capacity)
{
	uint32_t index, have;

	for (index = 0; index < count && kept < capacity && kept < 32; index++)
	{
		for (have = 0; have < kept && strcmp(names[have], properties[index].extensionName); have++)
		{
		}
		if (have < kept)
			continue;
		snprintf(module.names[first + kept], VK_MAX_EXTENSION_NAME_SIZE, "%s", properties[index].extensionName);
		names[kept] = module.names[first + kept];
		kept++;
	}
	return kept;
}

/* the features whose extensions are asked for: Super Resolution's (Ray
Reconstruction's are the same), and Frame Generation's */
static const NVSDK_NGX_Feature extension_features[] = {
	NVSDK_NGX_Feature_SuperSampling, NVSDK_NGX_Feature_FrameGeneration };

static uint32_t instance_extensions(const char **names, uint32_t capacity)
{
	NVSDK_NGX_FeatureDiscoveryInfo info;
	uint32_t feature, kept = 0;

	if (!module.common.PathListInfo.Path)
		common_make(NULL);
	for (feature = 0; feature < sizeof(extension_features) / sizeof(extension_features[0]); feature++)
	{
		VkExtensionProperties *properties = NULL;
		uint32_t count = 0;

		discovery(&info, extension_features[feature]);
		if (NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements(&info, &count, &properties)))
			continue;
		/* (the instance's names first in the list, the device's after) */
		kept = names_kept(properties, count, 0, names, kept, capacity < 32 ? capacity : 32);
	}
	return kept;
}

static uint32_t device_extensions(VkInstance instance, VkPhysicalDevice physical,
	PFN_vkGetInstanceProcAddr get_instance_proc_addr, const char **names, uint32_t capacity)
{
	NVSDK_NGX_FeatureDiscoveryInfo info;
	uint32_t feature, kept = 0;

	(void)get_instance_proc_addr;
	if (!module.common.PathListInfo.Path)
		common_make(NULL);
	for (feature = 0; feature < sizeof(extension_features) / sizeof(extension_features[0]); feature++)
	{
		VkExtensionProperties *properties = NULL;
		uint32_t count = 0;

		discovery(&info, extension_features[feature]);
		if (NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements(instance, physical, &info, &count,
			&properties)))
			continue;
		kept = names_kept(properties, count, 32, names, kept, capacity < 32 ? capacity : 32);
	}
	return kept;
}

static int initialize(VkInstance instance, VkPhysicalDevice physical, VkDevice device,
	PFN_vkGetInstanceProcAddr get_instance_proc_addr, PFN_vkGetDeviceProcAddr get_device_proc_addr,
	const char *data_folder, void (*log)(int warning, const char *line))
{
	NVSDK_NGX_Result result;
	int available = 0, needs_driver = 0;

	module.log = log;
	common_make(data_folder);
	result = NVSDK_NGX_VULKAN_Init_with_ProjectID(PROJECT_ID, NVSDK_NGX_ENGINE_TYPE_CUSTOM, ENGINE_VERSION, module.data,
		instance, physical, device, get_instance_proc_addr, get_device_proc_addr, &module.common, NVSDK_NGX_Version_API);
	if (NVSDK_NGX_FAILED(result))
	{
		say(0, "NGX not begun (0x%08x): no NVIDIA driver's NGX here", (unsigned)result);
		return 0;
	}
	module.device = device;
	result = NVSDK_NGX_VULKAN_GetCapabilityParameters(&module.parameters);
	if (NVSDK_NGX_FAILED(result) || !module.parameters)
	{
		say(1, "NGX's capabilities not read (0x%08x)", (unsigned)result);
		NVSDK_NGX_VULKAN_Shutdown1(device);
		module.parameters = NULL;
		return 0;
	}
	NVSDK_NGX_Parameter_GetI(module.parameters, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needs_driver);
	result = NVSDK_NGX_Parameter_GetI(module.parameters, NVSDK_NGX_Parameter_SuperSampling_Available, &available);
	if (NVSDK_NGX_FAILED(result) || !available)
	{
		int code = 0;

		NVSDK_NGX_Parameter_GetI(module.parameters, NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &code);
		say(0, "DLSS Super Resolution not available (0x%08x%s)", (unsigned)code,
			needs_driver ? ", a newer driver needed" : "");
		NVSDK_NGX_VULKAN_DestroyParameters(module.parameters);
		NVSDK_NGX_VULKAN_Shutdown1(device);
		module.parameters = NULL;
		return 0;
	}
	module.ready = 1;
	/* (Ray Reconstruction: where its runtime is found and the GPU has it) */
	available = needs_driver = 0;
	NVSDK_NGX_Parameter_GetI(module.parameters, NVSDK_NGX_Parameter_SuperSamplingDenoising_NeedsUpdatedDriver,
		&needs_driver);
	result = NVSDK_NGX_Parameter_GetI(module.parameters, NVSDK_NGX_Parameter_SuperSamplingDenoising_Available,
		&available);
	module.rr_ready = NVSDK_NGX_SUCCEED(result) && available;
	if (!module.rr_ready)
	{
		int code = 0;

		NVSDK_NGX_Parameter_GetI(module.parameters, NVSDK_NGX_Parameter_SuperSamplingDenoising_FeatureInitResult,
			&code);
		say(0, "DLSS Ray Reconstruction not available (0x%08x%s)", (unsigned)code,
			needs_driver ? ", a newer driver needed" : "");
	}
	/* (Frame Generation: an RTX 40 or later, its runtime found; its own
	parameter map) */
	available = needs_driver = 0;
	NVSDK_NGX_Parameter_GetI(module.parameters, NVSDK_NGX_Parameter_FrameGeneration_NeedsUpdatedDriver, &needs_driver);
	result = NVSDK_NGX_Parameter_GetI(module.parameters, NVSDK_NGX_Parameter_FrameGeneration_Available, &available);
	if (NVSDK_NGX_SUCCEED(result) && available &&
		NVSDK_NGX_SUCCEED(NVSDK_NGX_VULKAN_AllocateParameters(&module.fg_parameters)) && module.fg_parameters)
	{
		unsigned int most = 0;

		module.fg_ready = 1;
		if (NVSDK_NGX_FAILED(NVSDK_NGX_Parameter_GetUI(module.parameters, NVSDK_NGX_DLSSG_Parameter_MultiFrameCountMax,
			&most)) || most < 1)
			most = 1;
		module.fg_most = most;
		say(0, "DLSS Frame Generation available (at most %u frames between two drawn ones)", most);
	}
	else
	{
		int code = 0;

		module.fg_parameters = NULL;
		NVSDK_NGX_Parameter_GetI(module.parameters, NVSDK_NGX_Parameter_FrameGeneration_FeatureInitResult, &code);
		say(0, "DLSS Frame Generation not available (0x%08x%s)", (unsigned)code,
			needs_driver ? ", a newer driver needed" : "");
	}
	return 1;
}

/* the quality mode whose range of render sizes holds the render size (the
optimal size nearest it); by the ratio where NGX gives no ranges */
static NVSDK_NGX_PerfQuality_Value mode_choose(const uint32_t render_size[2], const uint32_t output_size[2],
	const char *optimal_settings)
{
	static const NVSDK_NGX_PerfQuality_Value modes[] = {
		NVSDK_NGX_PerfQuality_Value_DLAA, NVSDK_NGX_PerfQuality_Value_MaxQuality, NVSDK_NGX_PerfQuality_Value_Balanced,
		NVSDK_NGX_PerfQuality_Value_MaxPerf, NVSDK_NGX_PerfQuality_Value_UltraPerformance };
	float ratio = (float)render_size[0] / (float)output_size[0];
	NVSDK_NGX_PerfQuality_Value chosen = ratio >= 0.99f ? NVSDK_NGX_PerfQuality_Value_DLAA :
		ratio >= 0.62f ? NVSDK_NGX_PerfQuality_Value_MaxQuality : ratio >= 0.54f ? NVSDK_NGX_PerfQuality_Value_Balanced :
		ratio >= 0.42f ? NVSDK_NGX_PerfQuality_Value_MaxPerf : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
	void *callback = NULL;
	unsigned int best = 0xffffffffu;
	size_t index;

	NVSDK_NGX_Parameter_GetVoidPointer(module.parameters, optimal_settings, &callback);
	if (!callback)
		return chosen;
	for (index = 0; index < sizeof(modes) / sizeof(modes[0]); index++)
	{
		unsigned int optimal[2] = { 0, 0 }, low[2], high[2], distance;

		NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_Width, output_size[0]);
		NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_Height, output_size[1]);
		NVSDK_NGX_Parameter_SetI(module.parameters, NVSDK_NGX_Parameter_PerfQualityValue, (int)modes[index]);
		NVSDK_NGX_Parameter_SetI(module.parameters, NVSDK_NGX_Parameter_RTXValue, 0);
		if (NVSDK_NGX_FAILED(((PFN_NVSDK_NGX_DLSS_GetOptimalSettingsCallback)callback)(module.parameters)))
			continue;
		NVSDK_NGX_Parameter_GetUI(module.parameters, NVSDK_NGX_Parameter_OutWidth, &optimal[0]);
		NVSDK_NGX_Parameter_GetUI(module.parameters, NVSDK_NGX_Parameter_OutHeight, &optimal[1]);
		if (!optimal[0] || !optimal[1])
			continue;
		low[0] = high[0] = optimal[0];
		low[1] = high[1] = optimal[1];
		NVSDK_NGX_Parameter_GetUI(module.parameters, NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Width, &high[0]);
		NVSDK_NGX_Parameter_GetUI(module.parameters, NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height, &high[1]);
		NVSDK_NGX_Parameter_GetUI(module.parameters, NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width, &low[0]);
		NVSDK_NGX_Parameter_GetUI(module.parameters, NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height, &low[1]);
		if (render_size[0] < low[0] || render_size[0] > high[0] || render_size[1] < low[1] ||
			render_size[1] > high[1])
			continue;
		distance = optimal[0] > render_size[0] ? optimal[0] - render_size[0] : render_size[0] - optimal[0];
		if (distance < best)
		{
			best = distance;
			chosen = modes[index];
		}
	}
	return chosen;
}

static void *feature_create(VkCommandBuffer commands, const struct openh1_dlss_create *create)
{
	static const char *const presets[] = {
		NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
		NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
		NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance,
		NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraQuality };
	NVSDK_NGX_Handle *handle = NULL;
	NVSDK_NGX_PerfQuality_Value mode;
	NVSDK_NGX_Result result;
	int flags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
	size_t index;

	if (!module.ready || !create->render[0] || !create->render[1] || !create->output[0] || !create->output[1])
		return NULL;
	if (create->hdr)
		flags |= NVSDK_NGX_DLSS_Feature_Flags_IsHDR;
	mode = mode_choose(create->render, create->output, NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback);
	for (index = 0; index < sizeof(presets) / sizeof(presets[0]); index++)
		NVSDK_NGX_Parameter_SetUI(module.parameters, presets[index], (unsigned int)create->preset);
	NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_CreationNodeMask, 1);
	NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_VisibilityNodeMask, 1);
	NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_Width, create->render[0]);
	NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_Height, create->render[1]);
	NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_OutWidth, create->output[0]);
	NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_OutHeight, create->output[1]);
	NVSDK_NGX_Parameter_SetI(module.parameters, NVSDK_NGX_Parameter_PerfQualityValue, (int)mode);
	NVSDK_NGX_Parameter_SetI(module.parameters, NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, flags);
	NVSDK_NGX_Parameter_SetI(module.parameters, NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 0);
	result = NVSDK_NGX_VULKAN_CreateFeature1(module.device, commands, NVSDK_NGX_Feature_SuperSampling,
		module.parameters, &handle);
	if (NVSDK_NGX_FAILED(result) || !handle)
	{
		say(1, "a DLSS feature not made, %ux%u to %ux%u, mode %d (0x%08x)", create->render[0], create->render[1],
			create->output[0], create->output[1], (int)mode, (unsigned)result);
		return NULL;
	}
	say(0, "a DLSS feature made, %ux%u to %ux%u, mode %d%s", create->render[0], create->render[1], create->output[0],
		create->output[1], (int)mode, create->hdr ? ", HDR" : "");
	return handle;
}

static NVSDK_NGX_Resource_VK resource(const struct openh1_dlss_image *image, int written)
{
	NVSDK_NGX_Resource_VK made;

	memset(&made, 0, sizeof(made));
	made.Type = NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW;
	made.Resource.ImageViewInfo.ImageView = image->view;
	made.Resource.ImageViewInfo.Image = image->image;
	made.Resource.ImageViewInfo.SubresourceRange.aspectMask = image->aspect;
	made.Resource.ImageViewInfo.SubresourceRange.levelCount = 1;
	made.Resource.ImageViewInfo.SubresourceRange.layerCount = 1;
	made.Resource.ImageViewInfo.Format = image->format;
	made.Resource.ImageViewInfo.Width = image->width;
	made.Resource.ImageViewInfo.Height = image->height;
	made.ReadWrite = written != 0;
	return made;
}

static int feature_evaluate(VkCommandBuffer commands, void *feature, const struct openh1_dlss_frame *frame)
{
	NVSDK_NGX_Parameter *parameters = module.parameters;
	NVSDK_NGX_Resource_VK color, depth, motion, output;
	NVSDK_NGX_Result result;

	if (!module.ready || !feature)
		return 0;
	color = resource(&frame->color, 0);
	depth = resource(&frame->depth, 0);
	motion = resource(&frame->motion, 0);
	output = resource(&frame->output, 1);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_Color, &color);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_Output, &output);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_Depth, &depth);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_MotionVectors, &motion);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_TransparencyMask, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_ExposureTexture, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_Mask, NULL);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_Parameter_Jitter_Offset_X, frame->jitter[0]);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_Parameter_Jitter_Offset_Y, frame->jitter[1]);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_Parameter_Sharpness, 0.0f);
	NVSDK_NGX_Parameter_SetI(parameters, NVSDK_NGX_Parameter_Reset, frame->reset ? 1 : 0);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_Parameter_MV_Scale_X, frame->motion_scale[0]);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_Parameter_MV_Scale_Y, frame->motion_scale[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X, frame->corner[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y, frame->corner[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X, frame->corner[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y, frame->corner[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X, frame->corner[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y, frame->corner[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X, 0);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y, 0);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, frame->render[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, frame->render[1]);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_Parameter_DLSS_Pre_Exposure, 1.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_Parameter_DLSS_Exposure_Scale, 1.0f);
	NVSDK_NGX_Parameter_SetI(parameters, NVSDK_NGX_Parameter_DLSS_Indicator_Invert_X_Axis, 0);
	NVSDK_NGX_Parameter_SetI(parameters, NVSDK_NGX_Parameter_DLSS_Indicator_Invert_Y_Axis, 0);
	result = NVSDK_NGX_VULKAN_EvaluateFeature_C(commands, (NVSDK_NGX_Handle *)feature, parameters, NULL);
	if (NVSDK_NGX_FAILED(result))
	{
		say(1, "a DLSS frame not recorded (0x%08x)", (unsigned)result);
		return 0;
	}
	return 1;
}

/* ---------- Ray Reconstruction */

static int rr_available(char *version, uint32_t capacity)
{
	if (version && capacity)
		snprintf(version, capacity, "%s", module.rr_version[0] ? module.rr_version : "unknown");
	return module.ready && module.rr_ready;
}

static void *rr_create(VkCommandBuffer commands, const struct openh1_dlss_rr_create *create)
{
	static const char *const presets[] = {
		NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_DLAA,
		NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Quality,
		NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Balanced,
		NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Performance,
		NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraPerformance,
		NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraQuality };
	NVSDK_NGX_Handle *handle = NULL;
	NVSDK_NGX_PerfQuality_Value mode;
	NVSDK_NGX_Result result;
	const char *ae_env = getenv("HALO_PT_RR_AUTO_EXPOSURE");
	int auto_exp = !(ae_env && strcmp(ae_env, "0") == 0);
	int linear_depth = create->linear_depth != 0;
	int flags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
		(linear_depth ? 0 : NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) |
		NVSDK_NGX_DLSS_Feature_Flags_IsHDR |
		(auto_exp ? NVSDK_NGX_DLSS_Feature_Flags_AutoExposure : 0);
	size_t index;

	if (!module.ready || !module.rr_ready || !create->render[0] || !create->render[1] || !create->output[0] ||
		!create->output[1])
		return NULL;
	mode = mode_choose(create->render, create->output, NVSDK_NGX_Parameter_DLSSDOptimalSettingsCallback);
	for (index = 0; index < sizeof(presets) / sizeof(presets[0]); index++)
		NVSDK_NGX_Parameter_SetUI(module.parameters, presets[index], (unsigned int)create->preset);
	NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_CreationNodeMask, 1);
	NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_VisibilityNodeMask, 1);
	NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_Width, create->render[0]);
	NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_Height, create->render[1]);
	NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_OutWidth, create->output[0]);
	NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_OutHeight, create->output[1]);
	NVSDK_NGX_Parameter_SetI(module.parameters, NVSDK_NGX_Parameter_PerfQualityValue, (int)mode);
	NVSDK_NGX_Parameter_SetI(module.parameters, NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, flags);
	NVSDK_NGX_Parameter_SetI(module.parameters, NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 0);
	NVSDK_NGX_Parameter_SetI(module.parameters, NVSDK_NGX_Parameter_DLSS_Denoise_Mode,
		NVSDK_NGX_DLSS_Denoise_Mode_DLUnified);
	NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_DLSS_Roughness_Mode,
		NVSDK_NGX_DLSS_Roughness_Mode_Packed);
	NVSDK_NGX_Parameter_SetUI(module.parameters, NVSDK_NGX_Parameter_Use_HW_Depth,
		linear_depth ? NVSDK_NGX_DLSS_Depth_Type_Linear : NVSDK_NGX_DLSS_Depth_Type_HW);
	result = NVSDK_NGX_VULKAN_CreateFeature1(module.device, commands, NVSDK_NGX_Feature_RayReconstruction,
		module.parameters, &handle);
	/* (the denoise mode off again for Super Resolution's next feature: the
	parameters are shared) */
	NVSDK_NGX_Parameter_SetI(module.parameters, NVSDK_NGX_Parameter_DLSS_Denoise_Mode,
		NVSDK_NGX_DLSS_Denoise_Mode_Off);
	if (NVSDK_NGX_FAILED(result) || !handle)
	{
		say(1, "a Ray Reconstruction feature not made, %ux%u to %ux%u, mode %d (0x%08x)", create->render[0],
			create->render[1], create->output[0], create->output[1], (int)mode, (unsigned)result);
		return NULL;
	}
	say(0, "a Ray Reconstruction feature made, %ux%u to %ux%u, mode %d, runtime %s", create->render[0],
		create->render[1], create->output[0], create->output[1], (int)mode,
		module.rr_version[0] ? module.rr_version : "of an unknown version");
	return handle;
}

static int rr_evaluate(VkCommandBuffer commands, void *feature, const struct openh1_dlss_rr_frame *frame)
{
	NVSDK_NGX_Parameter *parameters = module.parameters;
	NVSDK_NGX_Resource_VK color, diffuse_albedo, specular_albedo, normals, depth, motion, hit_distance, bias_mask, output;
	NVSDK_NGX_Result result;
	const uint32_t *corner = frame->corner;

	if (!module.ready || !module.rr_ready || !feature)
		return 0;
	color = resource(&frame->color, 0);
	diffuse_albedo = resource(&frame->diffuse_albedo, 0);
	specular_albedo = resource(&frame->specular_albedo, 0);
	normals = resource(&frame->normal_roughness, 0);
	depth = resource(&frame->depth, 0);
	motion = resource(&frame->motion, 0);
	hit_distance = resource(&frame->specular_hit_distance, 0);
	bias_mask = resource(&frame->bias_current_color_mask, 0);
	output = resource(&frame->output, 1);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_Color, &color);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_Output, &output);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_Depth, &depth);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_MotionVectors, &motion);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_DiffuseAlbedo, &diffuse_albedo);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_SpecularAlbedo, &specular_albedo);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_GBuffer_Normals, &normals);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_GBuffer_Roughness, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_DLSSD_SpecularHitDistance,
		frame->specular_hit_distance.view ? &hit_distance : NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_TransparencyMask, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_ExposureTexture, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_Mask,
		frame->bias_current_color_mask.view ? &bias_mask : NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_DLSS_WORLD_TO_VIEW_MATRIX,
		(void *)frame->world_to_view);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX,
		(void *)frame->view_to_clip);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_Parameter_Jitter_Offset_X, frame->jitter[0]);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_Parameter_Jitter_Offset_Y, frame->jitter[1]);
	NVSDK_NGX_Parameter_SetI(parameters, NVSDK_NGX_Parameter_Reset, frame->reset ? 1 : 0);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_Parameter_MV_Scale_X, frame->motion_scale[0]);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_Parameter_MV_Scale_Y, frame->motion_scale[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X, corner[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y, corner[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X, corner[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y, corner[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X, corner[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y, corner[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_DiffuseAlbedo_Subrect_Base_X, corner[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_DiffuseAlbedo_Subrect_Base_Y, corner[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_SpecularAlbedo_Subrect_Base_X, corner[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_SpecularAlbedo_Subrect_Base_Y, corner[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_Normals_Subrect_Base_X, corner[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_Normals_Subrect_Base_Y, corner[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSSD_SpecularHitDistance_Subrect_Base_X, corner[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSSD_SpecularHitDistance_Subrect_Base_Y, corner[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_SubrectBase_X, corner[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_SubrectBase_Y, corner[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X, 0);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y, 0);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, frame->render[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, frame->render[1]);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_Parameter_DLSS_Pre_Exposure, 1.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_Parameter_DLSS_Exposure_Scale, 1.0f);
	NVSDK_NGX_Parameter_SetI(parameters, NVSDK_NGX_Parameter_DLSS_Indicator_Invert_X_Axis, 0);
	NVSDK_NGX_Parameter_SetI(parameters, NVSDK_NGX_Parameter_DLSS_Indicator_Invert_Y_Axis, 0);
	result = NVSDK_NGX_VULKAN_EvaluateFeature_C(commands, (NVSDK_NGX_Handle *)feature, parameters, NULL);
	/* (the guides not left for Super Resolution's next frame: the
	parameters are shared, and these point at this call's locals) */
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_DiffuseAlbedo, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_SpecularAlbedo, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_GBuffer_Normals, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_DLSSD_SpecularHitDistance, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_Mask, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_DLSS_WORLD_TO_VIEW_MATRIX, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX, NULL);
	if (NVSDK_NGX_FAILED(result))
	{
		say(1, "a Ray Reconstruction frame not recorded (0x%08x)", (unsigned)result);
		return 0;
	}
	return 1;
}

/* ---------- Frame Generation */

static int fg_available(uint32_t *most)
{
	if (most)
		*most = module.fg_ready ? module.fg_most : 0;
	return module.ready && module.fg_ready;
}

static void *fg_create(VkCommandBuffer commands, const struct openh1_dlss_fg_create *create)
{
	NVSDK_NGX_Parameter *parameters = module.fg_parameters;
	NVSDK_NGX_Handle *handle = NULL;
	NVSDK_NGX_Result result;

	if (!module.ready || !module.fg_ready || !create->size[0] || !create->size[1] || !create->render[0] ||
		!create->render[1])
		return NULL;
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_CreationNodeMask, 1);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_VisibilityNodeMask, 1);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_Width, create->size[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_Height, create->size[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_Width, create->size[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_Height, create->size[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_BackbufferFormat, (unsigned int)create->format);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_InternalWidth, create->render[0]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_InternalHeight, create->render[1]);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_DynamicResolution, 0);
	result = NVSDK_NGX_VULKAN_CreateFeature1(module.device, commands, NVSDK_NGX_Feature_FrameGeneration, parameters,
		&handle);
	if (NVSDK_NGX_FAILED(result) || !handle)
	{
		say(1, "a Frame Generation feature not made, %ux%u (the view %ux%u), format %d (0x%08x)", create->size[0],
			create->size[1], create->render[0], create->render[1], (int)create->format, (unsigned)result);
		return NULL;
	}
	say(0, "a Frame Generation feature made, %ux%u (the view %ux%u), format %d", create->size[0], create->size[1],
		create->render[0], create->render[1], (int)create->format);
	return handle;
}

static void subrect(NVSDK_NGX_Parameter *parameters, const char *x, const char *y, const char *width,
	const char *height, uint32_t corner_x, uint32_t corner_y, uint32_t size_x, uint32_t size_y)
{
	NVSDK_NGX_Parameter_SetUI(parameters, x, corner_x);
	NVSDK_NGX_Parameter_SetUI(parameters, y, corner_y);
	NVSDK_NGX_Parameter_SetUI(parameters, width, size_x);
	NVSDK_NGX_Parameter_SetUI(parameters, height, size_y);
}

static int fg_evaluate(VkCommandBuffer commands, void *feature, const struct openh1_dlss_fg_frame *frame)
{
	NVSDK_NGX_Parameter *parameters = module.fg_parameters;
	NVSDK_NGX_Resource_VK color, hudless, depth, motion, output;
	NVSDK_NGX_Result result;
	uint32_t size[2];

	if (!module.ready || !module.fg_ready || !feature)
		return 0;
	size[0] = frame->color.width;
	size[1] = frame->color.height;
	color = resource(&frame->color, 0);
	hudless = resource(&frame->hudless, 0);
	depth = resource(&frame->depth, 0);
	motion = resource(&frame->motion, 0);
	output = resource(&frame->output, 1);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_Backbuffer, &color);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_Depth, &depth);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_MVecs, &motion);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess,
		frame->hudless.view ? &hudless : NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_UI, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_UIAlpha, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_BidirectionalDistortionField, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_OutputInterpolated, &output);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_OutputReal, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_OutputDisableInterpolation, NULL);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 1);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_CameraViewToClip,
		(void *)frame->view_to_clip);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_ClipToCameraView,
		(void *)frame->clip_to_view);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_ClipToLensClip, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_ClipToPrevClip,
		(void *)frame->clip_to_previous);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_PrevClipToClip,
		(void *)frame->previous_to_clip);
	/* (active frame's Halton sub-pixel jitter in render pixels [-0.5, 0.5],
	same sign/units as DLSS SR/RR Jitter_Offset_X/Y; 0 when unjittered) */
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_JitterOffsetX, frame->jitter_x);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_JitterOffsetY, frame->jitter_y);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_MvecScaleX, frame->motion_scale[0]);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_MvecScaleY, frame->motion_scale[1]);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraPinholeOffsetX, 0.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraPinholeOffsetY, 0.0f);
	/* (the camera's place and axes in its own view: the matrices hold its
	movement) */
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraPosX, 0.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraPosY, 0.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraPosZ, 0.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraUpX, 0.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraUpY, 1.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraUpZ, 0.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraRightX, 1.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraRightY, 0.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraRightZ, 0.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraFwdX, 0.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraFwdY, 0.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraFwdZ, 1.0f);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraNear, frame->near_plane);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraFar, frame->far_plane);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraFOV, frame->field_of_view);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_CameraAspectRatio, frame->aspect);
	/* (HDR10's PQ frames, display-ready: the guide's "HDR") */
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_ColorBuffersHDR, frame->hdr ? 1 : 0);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_DepthInverted, 1);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_CameraMotionIncluded, 1);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_Reset, frame->reset ? 1 : 0);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_AutomodeOverrideReset, 0);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 0);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_OrthoProjection, 0);
	NVSDK_NGX_Parameter_SetF(parameters, NVSDK_NGX_DLSSG_Parameter_MvecInvalidValue, 0.0f);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_MvecDilated, 0);
	NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_DLSSG_Parameter_MenuDetectionEnabled, 0);
	subrect(parameters, NVSDK_NGX_DLSSG_Parameter_MVecsSubrectBaseX, NVSDK_NGX_DLSSG_Parameter_MVecsSubrectBaseY,
		NVSDK_NGX_DLSSG_Parameter_MVecsSubrectWidth, NVSDK_NGX_DLSSG_Parameter_MVecsSubrectHeight, frame->corner[0],
		frame->corner[1], frame->render[0], frame->render[1]);
	subrect(parameters, NVSDK_NGX_DLSSG_Parameter_DepthSubrectBaseX, NVSDK_NGX_DLSSG_Parameter_DepthSubrectBaseY,
		NVSDK_NGX_DLSSG_Parameter_DepthSubrectWidth, NVSDK_NGX_DLSSG_Parameter_DepthSubrectHeight, frame->corner[0],
		frame->corner[1], frame->render[0], frame->render[1]);
	subrect(parameters, NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectBaseX, NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectBaseY,
		NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectWidth, NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectHeight, 0, 0,
		frame->hudless.view ? size[0] : 0, frame->hudless.view ? size[1] : 0);
	subrect(parameters, NVSDK_NGX_DLSSG_Parameter_UISubrectBaseX, NVSDK_NGX_DLSSG_Parameter_UISubrectBaseY,
		NVSDK_NGX_DLSSG_Parameter_UISubrectWidth, NVSDK_NGX_DLSSG_Parameter_UISubrectHeight, 0, 0, 0, 0);
	subrect(parameters, NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectBaseX, NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectBaseY,
		NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectWidth, NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectHeight, 0, 0, 0, 0);
	subrect(parameters, NVSDK_NGX_DLSSG_Parameter_BidirectionalDistortionFieldSubrectBaseX,
		NVSDK_NGX_DLSSG_Parameter_BidirectionalDistortionFieldSubrectBaseY,
		NVSDK_NGX_DLSSG_Parameter_BidirectionalDistortionFieldSubrectWidth,
		NVSDK_NGX_DLSSG_Parameter_BidirectionalDistortionFieldSubrectHeight, 0, 0, 0, 0);
	subrect(parameters, NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseX,
		NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectWidth,
		NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectHeight, 0, 0, size[0], size[1]);
	subrect(parameters, NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectBaseX,
		NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectBaseY,
		NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectWidth,
		NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectHeight, 0, 0, size[0], size[1]);
	subrect(parameters, NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectBaseX, NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectBaseY,
		NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectWidth, NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectHeight, 0, 0, 0,
		0);
	result = NVSDK_NGX_VULKAN_EvaluateFeature_C(commands, (NVSDK_NGX_Handle *)feature, parameters, NULL);
	/* (the resources not left pointing at this call's locals) */
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_Backbuffer, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_Depth, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_MVecs, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_OutputInterpolated, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_CameraViewToClip, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_ClipToCameraView, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_ClipToPrevClip, NULL);
	NVSDK_NGX_Parameter_SetVoidPointer(parameters, NVSDK_NGX_DLSSG_Parameter_PrevClipToClip, NULL);
	if (NVSDK_NGX_FAILED(result))
	{
		say(1, "a generated frame not recorded (0x%08x)", (unsigned)result);
		return 0;
	}
	return 1;
}

static void feature_release(void *feature)
{
	if (feature)
		NVSDK_NGX_VULKAN_ReleaseFeature((NVSDK_NGX_Handle *)feature);
}

static void shutdown_device(VkDevice device)
{
	if (module.parameters)
		NVSDK_NGX_VULKAN_DestroyParameters(module.parameters);
	if (module.fg_parameters)
		NVSDK_NGX_VULKAN_DestroyParameters(module.fg_parameters);
	module.fg_parameters = NULL;
	module.fg_ready = 0;
	if (module.ready || module.device)
		NVSDK_NGX_VULKAN_Shutdown1(device);
	module.parameters = NULL;
	module.ready = 0;
	module.rr_ready = 0;
	module.device = VK_NULL_HANDLE;
}

EXPORT const struct openh1_dlss *openh1_dlss(void)
{
	static const struct openh1_dlss calls = {
		OPENH1_DLSS_ABI, instance_extensions, device_extensions, initialize, feature_create, feature_evaluate,
		feature_release, shutdown_device, rr_available, rr_create, rr_evaluate, fg_available, fg_create,
		fg_evaluate };

	return &calls;
}
