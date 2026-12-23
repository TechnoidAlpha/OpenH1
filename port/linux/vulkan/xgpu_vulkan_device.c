/*
XGPU_VULKAN_DEVICE.C

Vulkan loader and instance creation, physical device selection and Windows
adapter diagnostics, logical device and queue creation, descriptor/pipeline
layouts, stand-in resources, and backend initialization/shutdown.
*/

#include "xgpu_vulkan_internal.h"

static VKAPI_ATTR VkBool32 VKAPI_CALL validation_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
	VkDebugUtilsMessageTypeFlagsEXT types, const VkDebugUtilsMessengerCallbackDataEXT *data, void *context)
{
	(void)types;
	(void)context;
	/* (any thread: counted roughly) */
	if (vk.validation_messages++ < 1000)
		host_logf(severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? HOST_LOG_ERROR : HOST_LOG_WARN,
			"vulkan validation: %s", data->pMessage ? data->pMessage : "(no message)");
	return VK_FALSE;
}


/* ---------- initialization */

/* an environment variable as the loader reads it (Windows: the process's
own block, which SetEnvironmentVariableA changes and the C library's getenv
does not see); NULL if not set */
static const char *environment_read(const char *name, char *text, size_t size)
{
#ifdef _WIN32
	DWORD length = GetEnvironmentVariableA(name, text, (DWORD)size);

	return length && length < size ? text : NULL;
#else
	const char *value = getenv(name);

	if (!value)
		return NULL;
	snprintf(text, size, "%s", value);
	return text;
#endif
}

static void environment_write(const char *name, const char *value)
{
#ifdef _WIN32
	SetEnvironmentVariableA(name, value);
#else
	setenv(name, value, 1);
#endif
}

static void environment_clear(const char *name)
{
#ifdef _WIN32
	SetEnvironmentVariableA(name, NULL);
#else
	unsetenv(name);
#endif
}

/* (the loader's layer filters' globs are not case-sensitive) */
static int text_has_folded(const char *text, const char *part)
{
	size_t length = strlen(part), index;

	for (; *text; text++)
	{
		for (index = 0; index < length && text[index] &&
			tolower((unsigned char)text[index]) == tolower((unsigned char)part[index]); index++)
			;
		if (index == length)
			return 1;
	}
	return 0;
}

/* The implicit layers that can take GPUs out of the loader's device list,
which the game turns off, as the loader looks for layers, so that every GPU
is listed and the game chooses its device itself (physical_choose):

AMD's, VK_LAYER_AMD_switchable_graphics_64 (and _32; amdvlk's on Linux
too), which a Ryzen's integrated GPU's driver brings: #1269's RTX 5070, its
monitor's, was not listed, and the game drew with the integrated Radeon.

NVIDIA's, VK_LAYER_NV_optimus (nv-vk64.json on Windows), which sorts and
can filter the devices by the GPU Windows and NVIDIA's profile give the
program (#1283, where the 5070 was still not listed with AMD's off).
Windows only: Linux's is on only for PRIME's render offload, which the
player asks for (prime-run), and is left as it is. A laptop's dGPU is then
listed with its iGPU, and the game's rule takes the discrete one, which
NVIDIA's driver presents through the iGPU's display (a device that cannot
present to the window is not usable: the iGPU then). A player who sets
__VK_LAYER_NV_optimus keeps the layer as that says.

Each by its manifest's disable_environment and by the loader's own filter,
VK_LOADER_LAYERS_DISABLE (loaders of 1.3.234 on), its glob added to any the
player's value has. A player who has set the layer's variable already keeps
the layer as that says. */
enum { LAYER_FILTER_AMD = 1, LAYER_FILTER_NV = 2 };

static const struct layer_filter
{
	int bit;
	const char *variable, *glob, *part, *name;
} layer_filters[] =
{
	{ LAYER_FILTER_AMD, "DISABLE_LAYER_AMD_SWITCHABLE_GRAPHICS_1", "VK_LAYER_AMD_switchable_graphics*",
		"switchable_graphics", "AMD's VK_LAYER_AMD_switchable_graphics" },
	{ LAYER_FILTER_NV, "DISABLE_LAYER_NV_OPTIMUS_1", "VK_LAYER_NV_optimus", "nv_optimus",
		"NVIDIA's VK_LAYER_NV_optimus" },
};

/* the loader's environment as the player had it (read once: the game's own
values are not the player's after), and the filters the game adds */
static struct
{
	int known;
	int filters;
	int disable_set;
	char disable[1024];
} loader_environment;

/* the loader's environment: the player's, with the game's filters of
filters (LAYER_FILTER_*, of loader_environment.filters) */
static void loader_environment_set(int filters)
{
	char value[1300];
	size_t index;

	snprintf(value, sizeof(value), "%s", loader_environment.disable_set ? loader_environment.disable : "");
	for (index = 0; index < sizeof(layer_filters) / sizeof(layer_filters[0]); index++)
	{
		const struct layer_filter *filter = &layer_filters[index];

		if (!(loader_environment.filters & filter->bit))
			continue;
		if (!(filters & filter->bit))
		{
			environment_clear(filter->variable);
			continue;
		}
		environment_write(filter->variable, "1");
		if (!value[0])
			snprintf(value, sizeof(value), "%s", filter->glob);
		else if (!text_has_folded(value, filter->part) && !text_has_folded(value, "~implicit~") &&
			!text_has_folded(value, "~all~"))
		{
			size_t length = strlen(value);

			snprintf(value + length, sizeof(value) - length, ",%s", filter->glob);
		}
	}
	if (value[0] || loader_environment.disable_set)
		environment_write("VK_LOADER_LAYERS_DISABLE", value);
	else
		environment_clear("VK_LOADER_LAYERS_DISABLE");
}

static int load_functions(void)
{
	char value[1024];

	if (!loader_environment.known)
	{
		loader_environment.known = 1;
		loader_environment.disable_set = environment_read("VK_LOADER_LAYERS_DISABLE", loader_environment.disable,
			sizeof(loader_environment.disable)) != NULL;
		if (!environment_read("DISABLE_LAYER_AMD_SWITCHABLE_GRAPHICS_1", value, sizeof(value)))
			loader_environment.filters |= LAYER_FILTER_AMD;
#ifdef _WIN32
		if (!environment_read("DISABLE_LAYER_NV_OPTIMUS_1", value, sizeof(value)) &&
			!environment_read("__VK_LAYER_NV_optimus", value, sizeof(value)))
			loader_environment.filters |= LAYER_FILTER_NV;
#endif
	}
	loader_environment_set(loader_environment.filters);
#ifdef _WIN32
	if (!vk.library)
		vk.library = LoadLibraryExW(L"vulkan-1.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!vk.library)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: no Vulkan loader (vulkan-1.dll, error %lu)", (unsigned long)GetLastError());
		return 0;
	}
	vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(vk.library, "vkGetInstanceProcAddr");
#else
	const char *names[] = { "libvulkan.so.1", "libvulkan.so" };
	size_t index;

	for (index = 0; index < sizeof(names) / sizeof(names[0]) && !vk.library; index++)
		vk.library = dlopen(names[index], RTLD_NOW | RTLD_LOCAL);
	if (!vk.library)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: no Vulkan loader (libvulkan.so.1): %s", dlerror());
		return 0;
	}
	vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(vk.library, "vkGetInstanceProcAddr");
#endif
	if (!vkGetInstanceProcAddr)
		return 0;
#define LOAD(name) name = (PFN_##name)vkGetInstanceProcAddr(NULL, #name);
	GLOBAL_FUNCTIONS(LOAD)
#undef LOAD
	return vkCreateInstance != NULL;
}

static int has_layer(const char *name)
{
	VkLayerProperties layers[64];
	uint32_t count = 64, index;

	if (vkEnumerateInstanceLayerProperties(&count, layers) < 0)
		return 0;
	for (index = 0; index < count; index++)
	{
		if (!strcmp(layers[index].layerName, name))
			return 1;
	}
	return 0;
}

static int has_instance_extension(const char *name)
{
	VkExtensionProperties extensions[256];
	uint32_t count = 256, index;

	if (vkEnumerateInstanceExtensionProperties(NULL, &count, extensions) < 0)
		return 0;
	for (index = 0; index < count; index++)
	{
		if (!strcmp(extensions[index].extensionName, name))
			return 1;
	}
	return 0;
}

static int instance_make(const struct xgpu_vulkan_options *options)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo info;
	const char *extensions[32];
	const char *layers[1];
	uint32_t extension_count = 0, index, version = VK_API_VERSION_1_0;
	int debug = 0;

	if (vkEnumerateInstanceVersion)
		vkEnumerateInstanceVersion(&version);
	if (version < VK_API_VERSION_1_3)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: the loader has Vulkan %u.%u; the backend needs 1.3", VK_API_VERSION_MAJOR(version),
			VK_API_VERSION_MINOR(version));
		return 0;
	}
	for (index = 0; index < options->instance_extension_count && extension_count < 30; index++)
		extensions[extension_count++] = options->instance_extensions[index];
	vk.validation = options->validation && has_layer("VK_LAYER_KHRONOS_validation");
	if (options->validation && !vk.validation)
		host_logf(HOST_LOG_WARN, "vulkan: no validation layers (VK_LAYER_KHRONOS_validation)");
	if (vk.validation && has_instance_extension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME))
	{
		extensions[extension_count++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
		debug = 1;
	}
	/* (display.hdr: a window's swapchain can be HDR) */
	if (HDR_POSSIBLE && options->surface_create && options->encode && !options->create_instance &&
		has_instance_extension(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
	{
		extensions[extension_count++] = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;
		vk.colorspaces = 1;
	}
	/* (display.temporal_aa "dlss": the instance's extensions NVIDIA's NGX
	asks for, where its module is beside the game: xgpu_vulkan_dlss.c) */
	if (!options->create_instance && xgpu_vulkan_dlss_load())
		extension_count = xgpu_vulkan_dlss_instance_extensions(extensions, extension_count, 32, has_instance_extension);
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = "OpenH1";
	application.pEngineName = "OpenH1";
	application.apiVersion = VK_API_VERSION_1_3;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pApplicationInfo = &application;
	info.enabledExtensionCount = extension_count;
	info.ppEnabledExtensionNames = extensions;
	layers[0] = "VK_LAYER_KHRONOS_validation";
	info.enabledLayerCount = vk.validation ? 1 : 0;
	info.ppEnabledLayerNames = layers;
	if (!check(options->create_instance ?
		options->create_instance(vkGetInstanceProcAddr, &info, NULL, &vk.instance) :
		vkCreateInstance(&info, NULL, &vk.instance), "vkCreateInstance"))
		return 0;
#define LOAD(name) name = (PFN_##name)vkGetInstanceProcAddr(vk.instance, #name);
	INSTANCE_FUNCTIONS(LOAD)
	SURFACE_FUNCTIONS(LOAD)
	DEBUG_FUNCTIONS(LOAD)
#undef LOAD
	if (debug && vkCreateDebugUtilsMessengerEXT)
	{
		VkDebugUtilsMessengerCreateInfoEXT messenger;

		memset(&messenger, 0, sizeof(messenger));
		messenger.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
		messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
		messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
			VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
		messenger.pfnUserCallback = validation_message;
		vkCreateDebugUtilsMessengerEXT(vk.instance, &messenger, NULL, &vk.messenger);
	}
	return 1;
}

static int device_has_extension(const char *name)
{
	VkExtensionProperties *extensions;
	uint32_t count = 0, index;
	int found = 0;

	vkEnumerateDeviceExtensionProperties(vk.physical, NULL, &count, NULL);
	extensions = malloc(count * sizeof(*extensions));
	if (!extensions)
		return 0;
	vkEnumerateDeviceExtensionProperties(vk.physical, NULL, &count, extensions);
	for (index = 0; index < count && !found; index++)
		found = !strcmp(extensions[index].extensionName, name);
	free(extensions);
	return found;
}

/* the driver's (VK_DRIVER_ID_*) */
static VkDriverId driver_id(void)
{
	VkPhysicalDeviceVulkan12Properties properties12;
	VkPhysicalDeviceProperties2 properties;

	memset(&properties12, 0, sizeof(properties12));
	memset(&properties, 0, sizeof(properties));
	properties12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES;
	properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	properties.pNext = &properties12;
	vkGetPhysicalDeviceProperties2(vk.physical, &properties);
	return properties12.driverID;
}

XGPU_VK_HIDDEN int format_has(VkFormat format, int buffer, VkFormatFeatureFlags features)
{
	VkFormatProperties properties;

	vkGetPhysicalDeviceFormatProperties(vk.physical, format, &properties);
	return ((buffer ? properties.bufferFeatures : properties.optimalTilingFeatures) & features) == features;
}

/* Depth is also read by the scope, cockpit and feedback paths. Attachment
support alone does not guarantee sampling of a combined depth/stencil format.
Reversed depth is kept in a float where the device has one: an integer
depth steps as finely near 0 as near 1, which reversed depth does not gain
from (xgpu_vulkan.h). */
static int depth_format_choose(void)
{
	VkFormatFeatureFlags features = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;

	if (XGPU_VULKAN_REVERSED_DEPTH && format_has(VK_FORMAT_D32_SFLOAT_S8_UINT, 0, features))
		vk.depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
	else if (format_has(VK_FORMAT_D24_UNORM_S8_UINT, 0, features))
		vk.depth_format = VK_FORMAT_D24_UNORM_S8_UINT;
	else if (format_has(VK_FORMAT_D32_SFLOAT_S8_UINT, 0, features))
		vk.depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
	else
	{
		vk.depth_format = VK_FORMAT_UNDEFINED;
		host_logf(HOST_LOG_ERROR, "vulkan: %s has no combined depth/stencil format supporting attachments and sampling",
			vk.properties.deviceName);
		return 0;
	}
	/* (SMAA's marks: a stencil alone, a quarter of D24S8's memory or less) */
	vk.stencil_format = format_has(VK_FORMAT_S8_UINT, 0, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) ?
		VK_FORMAT_S8_UINT : vk.depth_format;
	return 1;
}

static int required_features(const VkPhysicalDeviceFeatures2 *features,
	const VkPhysicalDeviceVulkan12Features *features12, const VkPhysicalDeviceVulkan13Features *features13)
{
	if (!features13->dynamicRendering || !features12->timelineSemaphore || !features12->hostQueryReset)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: %s has no dynamic rendering, timeline semaphores or host query reset",
			vk.properties.deviceName);
		return 0;
	}
	/* Flat rendering and VR's fallback use the actual number of visible
	samples. Boolean occlusion queries cannot provide those counts. */
	if (!features->features.occlusionQueryPrecise)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: %s has no precise occlusion queries", vk.properties.deviceName);
		return 0;
	}
	return 1;
}

/* (text appended to a list, ", " between its items; cut where it is full) */
static void list_add(char *text, size_t size, size_t *length, const char *format, ...)
{
	va_list arguments;
	int written;

	if (*length + 3 >= size)
		return;
	if (*length)
	{
		memcpy(text + *length, ", ", 3);
		*length += 2;
	}
	va_start(arguments, format);
	written = vsnprintf(text + *length, size - *length, format, arguments);
	va_end(arguments);
	if (written > 0)
		*length += (size_t)written < size - *length ? (size_t)written : size - *length - 1;
}

/* #1283: the loader's version and the layers it knows of (the implicit ones
and the explicit ones it finds), with which the instance has on (asked of a
physical device: the loader answers vkEnumerateDeviceLayerProperties with the
instance's layers), and the player's layer filter, in one line */
static void layers_log(VkPhysicalDevice device)
{
	VkLayerProperties layers[48], on[48];
	uint32_t count = 48, on_count = 0, index, other, version = VK_API_VERSION_1_0;
	PFN_vkEnumerateDeviceLayerProperties enumerate_on = (PFN_vkEnumerateDeviceLayerProperties)
		vkGetInstanceProcAddr(vk.instance, "vkEnumerateDeviceLayerProperties");
	char text[900], filter[256];
	const char *disable = environment_read("VK_LOADER_LAYERS_DISABLE", filter, sizeof(filter));
	size_t length = 0;
	int on_known = 0;

	if (vkEnumerateInstanceVersion)
		vkEnumerateInstanceVersion(&version);
	if (vkEnumerateInstanceLayerProperties(&count, layers) < 0)
		count = 0;
	if (device && enumerate_on)
	{
		on_count = 48;
		on_known = enumerate_on(device, &on_count, on) >= 0;
		if (!on_known)
			on_count = 0;
	}
	text[0] = 0;
	for (index = 0; index < count; index++)
	{
		int is_on = 0;

		for (other = 0; other < on_count; other++)
			is_on |= !strcmp(on[other].layerName, layers[index].layerName);
		list_add(text, sizeof(text), &length, "%s%s", layers[index].layerName, is_on ? " (on)" : "");
	}
	host_logf(HOST_LOG_INFO, "vulkan: the loader has Vulkan %u.%u.%u; its layers: %s%s%s%s",
		VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version), VK_API_VERSION_PATCH(version),
		count ? text : "none", count && !on_known ? " (which are on not known)" : "", disable ? "; VK_LOADER_LAYERS_DISABLE=" : "",
		disable ? disable : "");
}

/* whether the loader has any layer of a vendor's (its name's prefix:
VK_LAYER_NV_, VK_LAYER_AMD_), as the player's environment leaves it: one
fact in a missing card's log (#1293), not its cause */
static int vendor_layer_present(const char *prefix)
{
	VkLayerProperties layers[64];
	uint32_t count = 64, index;
	size_t length = strlen(prefix);
	int present = 0;

	loader_environment_set(0);
	if (vkEnumerateInstanceLayerProperties(&count, layers) < 0)
		count = 0;
	loader_environment_set(loader_environment.filters);
	for (index = 0; index < count && !present; index++)
		present = !strncmp(layers[index].layerName, prefix, length);
	return present;
}

/* #1293: what the loader itself says of the drivers (ICDs) it searches for,
finds, tries and skips, asked only where a card is missing: a small instance
of its own with a VK_EXT_debug_utils messenger chained into its create info
(the loader implements the extension and hands such a messenger all of its
messages while it makes the instance, whatever VK_LOADER_DEBUG says, which
filters only its standard error: Vulkan-Loader's log.c), and a messenger
while it lists the devices (Windows' loader asks each driver then for the
devices of each of DXGI's adapters). The lines about drivers, each once, the
first LOADER_LINES (a warning or error in an informational line's place
where they are full) */
enum { LOADER_LINES = 16, LOADER_LINE = 320 };

struct loader_lines
{
	char line[LOADER_LINES][LOADER_LINE];
	int serious[LOADER_LINES];
	int count, dropped, asked;
};

static int loader_line_relevant(const char *message)
{
	static const char *const parts[] = { "icd", "driver", "manifest", "registry", "dxgi", "library", ".dll", ".so",
		"shared object" };
	size_t index;

	/* (the layer call stack's indented lines, and the layers' own) */
	if (!message[0] || isspace((unsigned char)message[0]) ||
		(text_has_folded(message, "layer") && !text_has_folded(message, "icd")))
		return 0;
	for (index = 0; index < sizeof(parts) / sizeof(parts[0]); index++)
	{
		if (text_has_folded(message, parts[index]))
			return 1;
	}
	return 0;
}

static VKAPI_ATTR VkBool32 VKAPI_CALL loader_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
	VkDebugUtilsMessageTypeFlagsEXT types, const VkDebugUtilsMessengerCallbackDataEXT *data, void *context)
{
	struct loader_lines *lines = context;
	int serious = severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT, index, place = -1;

	(void)types;
	if (!data || !data->pMessage || !loader_line_relevant(data->pMessage))
		return VK_FALSE;
	for (index = 0; index < lines->count; index++)
	{
		if (!strncmp(lines->line[index], data->pMessage, LOADER_LINE - 1))
			return VK_FALSE;
	}
	if (lines->count < LOADER_LINES)
		place = lines->count++;
	else
	{
		for (index = 0; index < LOADER_LINES && serious && place < 0; index++)
		{
			if (!lines->serious[index])
				place = index;
		}
		lines->dropped++;
	}
	if (place >= 0)
	{
		snprintf(lines->line[place], LOADER_LINE, "%s", data->pMessage);
		lines->serious[place] = serious;
	}
	return VK_FALSE;
}

static void loader_ask(struct loader_lines *lines)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo info;
	VkDebugUtilsMessengerCreateInfoEXT messenger;
	VkInstance instance = VK_NULL_HANDLE;
	VkDebugUtilsMessengerEXT listening = VK_NULL_HANDLE;
	const char *extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
	PFN_vkCreateDebugUtilsMessengerEXT create_messenger;
	PFN_vkDestroyDebugUtilsMessengerEXT destroy_messenger;
	PFN_vkEnumeratePhysicalDevices enumerate;
	PFN_vkDestroyInstance destroy;
	uint32_t count = 0;
	VkResult result;

	if (lines->asked)
		return;
	memset(lines, 0, sizeof(*lines));
	lines->asked = 1;
	memset(&messenger, 0, sizeof(messenger));
	messenger.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
	messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT |
		VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
	messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
		VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
	messenger.pfnUserCallback = loader_message;
	messenger.pUserData = lines;
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_1;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pNext = &messenger;
	info.pApplicationInfo = &application;
	if (has_instance_extension(extension))
	{
		info.enabledExtensionCount = 1;
		info.ppEnabledExtensionNames = &extension;
	}
	result = vkCreateInstance(&info, NULL, &instance);
	if (result != VK_SUCCESS)
	{
		host_logf(HOST_LOG_INFO, "vulkan: the loader's probe instance: %s (%d)", result_name(result), (int)result);
		return;
	}
	create_messenger = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT");
	destroy_messenger = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance,
		"vkDestroyDebugUtilsMessengerEXT");
	enumerate = (PFN_vkEnumeratePhysicalDevices)vkGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices");
	destroy = (PFN_vkDestroyInstance)vkGetInstanceProcAddr(instance, "vkDestroyInstance");
	if (info.enabledExtensionCount && create_messenger && destroy_messenger &&
		create_messenger(instance, &messenger, NULL, &listening) != VK_SUCCESS)
		listening = VK_NULL_HANDLE;
	if (enumerate)
		enumerate(instance, &count, NULL);
	if (listening)
		destroy_messenger(instance, listening, NULL);
	if (destroy)
		destroy(instance, NULL);
}

/* (a path's file name: after its last slash) */
static const char *path_file(const char *path)
{
	const char *name = path;

	for (; *path; path++)
	{
		if (*path == '/' || *path == '\\')
			name = path + 1;
	}
	return name;
}

/* the loader's line that says it failed with a driver of the card's: one
naming the manifest's or the library's file (NULL: none, or neither known,
since another vendor's driver's failures are not this card's) */
static const char *loader_failure(const struct loader_lines *lines, const char *manifest, const char *library)
{
	static const char *const failures[] = { "fail", "error", "skip", "ignor", "wrong", "doesn't support", "could not",
		"unable", "invalid", "not found" };
	const char *names[2];
	int index, name;
	size_t failure;

	names[0] = manifest && manifest[0] ? path_file(manifest) : "";
	names[1] = library && library[0] ? path_file(library) : "";
	for (index = 0; index < lines->count; index++)
	{
		int named = 0, failed = 0;

		for (name = 0; name < 2; name++)
			named |= names[name][0] && text_has_folded(lines->line[index], names[name]);
		for (failure = 0; failure < sizeof(failures) / sizeof(failures[0]) && named; failure++)
			failed |= text_has_folded(lines->line[index], failures[failure]);
		if (failed)
			return lines->line[index];
	}
	return NULL;
}

/* (the loader's lines that name the manifest's or library's file, " | "
between them; "none" where none do) */
static void loader_naming(const struct loader_lines *lines, const char *manifest, const char *library, char *text,
	size_t size)
{
	const char *names[2];
	size_t length = 0;
	int index, name;

	names[0] = manifest && manifest[0] ? path_file(manifest) : "";
	names[1] = library && library[0] ? path_file(library) : "";
	text[0] = 0;
	for (index = 0; index < lines->count; index++)
	{
		int named = 0;

		for (name = 0; name < 2; name++)
			named |= names[name][0] && text_has_folded(lines->line[index], names[name]);
		if (named && length + 4 < size)
			length += (size_t)snprintf(text + length, size - length, "%s%s", length ? " | " : "", lines->line[index]);
		if (length >= size)
			length = size - 1;
	}
	if (!text[0])
		snprintf(text, size, "none of its lines names the driver's manifest or library");
}

#ifdef _WIN32
/* #1293: the card's Vulkan registration, read where the loader reads it:
the display adapter's key, by D3DKMTQueryAdapterInfo (KMTQAITYPE_QUERYREGISTRY,
the adapter key's VulkanDriverName, the paths translated) of the adapter
DXGI gives the LUID of (Vulkan-Loader's loader_windows.c,
windows_read_manifest_from_d3d_adapters); where that cannot be asked, the
display class's driver key of the card (by MatchingDeviceId, else
DriverDesc). The structures are D3DKMT's (d3dkmthk.h), given here as the
loader gives them, since not every SDK's header has them */
struct kmt_open_luid
{
	LUID luid;
	UINT adapter;
};

struct kmt_close
{
	UINT adapter;
};

struct kmt_query
{
	UINT adapter;
	int type;
	void *data;
	UINT size;
};

struct kmt_registry
{
	int query_type;
	UINT flags;
	WCHAR value_name[MAX_PATH];
	ULONG value_type, physical_adapter_index, output_value_size;
	int status;
	union
	{
		DWORD dword;
		UINT64 qword;
		WCHAR string[1];
		BYTE binary[1];
	} output;
};

typedef LONG (APIENTRY *kmt_function)(void *);

enum
{
	KMT_QUERY_REGISTRY = 48, KMT_REGISTRY_ADAPTER_KEY = 1, KMT_REGISTRY_TRANSLATE_PATH = 1,
	KMT_REGISTRY_SUCCESS = 0, KMT_REGISTRY_BUFFER_OVERFLOW = 1,
	REGISTRY_TEXT = 2048, REGISTRY_PATH = 520
};

static void wide_to_utf8(const WCHAR *wide, char *text, size_t size)
{
	if (!WideCharToMultiByte(CP_UTF8, 0, wide, -1, text, (int)size, NULL, NULL))
		text[0] = 0;
	text[size - 1] = 0;
}

static int file_present(const WCHAR *path)
{
	DWORD attributes = GetFileAttributesW(path);

	return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

/* the adapter's VulkanDriverName as the loader reads it: 1 read into text
(REG_MULTI_SZ: the paths one after another; "" where it is longer than
the room), 0 the adapter has none, -1 not asked (no D3DKMT, or no adapter
of that LUID) */
static int registration_by_luid(const unsigned char luid[8], WCHAR *text, size_t count)
{
	static const ULONG types[] = { REG_MULTI_SZ, REG_SZ };
	static const WCHAR name[] = L"VulkanDriverName";
	HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
	kmt_function open, query, close;
	struct kmt_open_luid adapter;
	struct kmt_close closing;
	struct kmt_query asking;
	struct kmt_registry *info;
	size_t size = sizeof(*info) + count * sizeof(WCHAR), type;
	int found = 0;

	if (!gdi)
		gdi = LoadLibraryExW(L"gdi32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!gdi)
		return -1;
	open = (kmt_function)(void *)GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid");
	query = (kmt_function)(void *)GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
	close = (kmt_function)(void *)GetProcAddress(gdi, "D3DKMTCloseAdapter");
	if (!open || !query || !close)
		return -1;
	memset(&adapter, 0, sizeof(adapter));
	memcpy(&adapter.luid, luid, 8);
	if (open(&adapter) != 0)
		return -1;
	info = calloc(1, size);
	for (type = 0; info && type < sizeof(types) / sizeof(types[0]) && !found; type++)
	{
		memset(info, 0, sizeof(*info));
		info->query_type = KMT_REGISTRY_ADAPTER_KEY;
		info->flags = KMT_REGISTRY_TRANSLATE_PATH;
		memcpy(info->value_name, name, sizeof(name));
		info->value_type = types[type];
		asking.adapter = adapter.adapter;
		asking.type = KMT_QUERY_REGISTRY;
		asking.data = info;
		asking.size = (UINT)size;
		if (query(&asking) != 0)
			continue;
		if (info->status == KMT_REGISTRY_SUCCESS)
		{
			size_t chars = info->output_value_size / sizeof(WCHAR);

			if (chars > count - 2)
				chars = count - 2;
			memcpy(text, info->output.string, chars * sizeof(WCHAR));
			text[chars] = text[chars + 1] = 0;
			found = 1;
		}
		else if (info->status == KMT_REGISTRY_BUFFER_OVERFLOW)
		{
			text[0] = text[1] = 0;
			found = 1;
		}
	}
	free(info);
	closing.adapter = adapter.adapter;
	close(&closing);
	return found;
}

/* the same value of the display class's driver key of the card: 1, 0 or
-1 as registration_by_luid's; where names the key */
static int registration_by_class(const struct xgpu_vulkan_adapter *adapter, WCHAR *text, size_t count, char *where,
	size_t where_size)
{
	HKEY class_key;
	WCHAR name[64], value[512];
	char wanted[32], narrow[512];
	DWORD index, length, type, bytes;
	int result = -1;

	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
		L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}", 0, KEY_READ,
		&class_key) != ERROR_SUCCESS)
		return -1;
	snprintf(wanted, sizeof(wanted), "ven_%04x&dev_%04x", adapter->vendor, adapter->device);
	for (index = 0; result < 0; index++)
	{
		HKEY key;
		LSTATUS status;
		int match = 0;

		length = sizeof(name) / sizeof(name[0]);
		if (RegEnumKeyExW(class_key, index, name, &length, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
			break;
		if (RegOpenKeyExW(class_key, name, 0, KEY_READ, &key) != ERROR_SUCCESS)
			continue;
		bytes = sizeof(value) - sizeof(WCHAR);
		if (RegQueryValueExW(key, L"MatchingDeviceId", NULL, &type, (BYTE *)value, &bytes) == ERROR_SUCCESS &&
			type == REG_SZ)
		{
			value[bytes / sizeof(WCHAR)] = 0;
			wide_to_utf8(value, narrow, sizeof(narrow));
			match = text_has_folded(narrow, wanted);
		}
		bytes = sizeof(value) - sizeof(WCHAR);
		if (!match && RegQueryValueExW(key, L"DriverDesc", NULL, &type, (BYTE *)value, &bytes) == ERROR_SUCCESS &&
			type == REG_SZ)
		{
			value[bytes / sizeof(WCHAR)] = 0;
			wide_to_utf8(value, narrow, sizeof(narrow));
			match = !strcmp(narrow, adapter->name);
		}
		if (match)
		{
			bytes = (DWORD)((count - 2) * sizeof(WCHAR));
			status = RegQueryValueExW(key, L"VulkanDriverName", NULL, &type, (BYTE *)text, &bytes);
			if (status == ERROR_SUCCESS && (type == REG_SZ || type == REG_MULTI_SZ))
			{
				text[bytes / sizeof(WCHAR)] = text[bytes / sizeof(WCHAR) + 1] = 0;
				result = 1;
			}
			else if (status == ERROR_MORE_DATA)
			{
				text[0] = text[1] = 0;
				result = 1;
			}
			else
				result = 0;
			wide_to_utf8(name, narrow, sizeof(narrow));
			snprintf(where, where_size, "the display class's driver key %s", narrow);
		}
		RegCloseKey(key);
	}
	RegCloseKey(class_key);
	return result;
}

/* the "library_path" of a driver's JSON manifest, its escapes undone; 0 if
it has none */
static int manifest_library(const char *json, char *text, size_t size)
{
	const char *at = strstr(json, "\"library_path\"");
	size_t length = 0;

	if (!at)
		return 0;
	at += strlen("\"library_path\"");
	while (isspace((unsigned char)*at))
		at++;
	if (*at++ != ':')
		return 0;
	while (isspace((unsigned char)*at))
		at++;
	if (*at++ != '"')
		return 0;
	for (; *at && *at != '"' && length + 1 < size; at++)
	{
		if (*at == '\\' && at[1])
			at++;
		text[length++] = *at;
	}
	text[length] = 0;
	return length > 0;
}

struct registration
{
	/* -1 not read, 0 no VulkanDriverName, 1 one */
	int state;
	char where[96];
	/* the first manifest the value names ("" none known), whether it is there */
	char manifest[REGISTRY_PATH];
	int manifest_present;
	/* its library_path as written ("" none), the path the loader opens,
	whether that is there (-1 not known: a bare name, which Windows'
	search finds) */
	char library[REGISTRY_PATH], library_path[REGISTRY_PATH];
	int library_present;
};

static void registration_read(const struct xgpu_vulkan_options *options, const struct xgpu_vulkan_adapter *adapter,
	struct registration *found)
{
	WCHAR text[REGISTRY_TEXT], path[REGISTRY_TEXT], full[REGISTRY_TEXT];
	int index;

	memset(found, 0, sizeof(*found));
	found->state = -1;
	found->library_present = -1;
	/* (each of DXGI's adapters of the card, by its LUID: #1293's was
	listed twice) */
	for (index = 0; index < options->adapter_count && found->state < 1; index++)
	{
		const struct xgpu_vulkan_adapter *same = &options->adapters[index];
		int state;

		if (same->vendor != adapter->vendor || same->device != adapter->device)
			continue;
		state = registration_by_luid(same->luid, text, REGISTRY_TEXT);
		if (state > found->state)
		{
			found->state = state;
			snprintf(found->where, sizeof(found->where), "the display adapter's key, by D3DKMT");
		}
	}
	if (found->state < 0)
		found->state = registration_by_class(adapter, text, REGISTRY_TEXT, found->where, sizeof(found->where));
	if (found->state < 1 || !text[0])
		return;
	wide_to_utf8(text, found->manifest, sizeof(found->manifest));
	found->manifest_present = file_present(text);
	if (found->manifest_present)
	{
		HANDLE file = CreateFileW(text, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		char json[16384];
		DWORD read = 0;

		if (file != INVALID_HANDLE_VALUE)
		{
			if (!ReadFile(file, json, sizeof(json) - 1, &read, NULL))
				read = 0;
			CloseHandle(file);
		}
		json[read] = 0;
		manifest_library(json, found->library, sizeof(found->library));
	}
	if (!found->library[0] ||
		!MultiByteToWideChar(CP_UTF8, 0, found->library, -1, path, REGISTRY_TEXT))
		return;
	/* (a full path; one relative to the manifest's folder; a bare name,
	which LoadLibrary searches for: told where System32 has it) */
	if ((path[0] && path[1] == L':') || path[0] == L'\\' || path[0] == L'/')
		wcscpy(full, path);
	else if (wcschr(path, L'\\') || wcschr(path, L'/'))
	{
		WCHAR *slash = NULL, *at;

		wcscpy(full, text);
		for (at = full; *at; at++)
		{
			if (*at == L'\\' || *at == L'/')
				slash = at;
		}
		if (slash && (size_t)(slash + 1 - full) + wcslen(path) + 1 < REGISTRY_TEXT)
			wcscpy(slash + 1, path);
		else
			wcscpy(full, path);
	}
	else
	{
		UINT length = GetSystemDirectoryW(full, REGISTRY_TEXT);

		if (!length || length + wcslen(path) + 2 >= REGISTRY_TEXT)
			return;
		full[length] = L'\\';
		wcscpy(full + length + 1, path);
		wide_to_utf8(full, found->library_path, sizeof(found->library_path));
		found->library_present = file_present(full) ? 1 : -1;
		return;
	}
	if (GetFullPathNameW(full, REGISTRY_TEXT, path, NULL))
		wcscpy(full, path);
	wide_to_utf8(full, found->library_path, sizeof(found->library_path));
	found->library_present = file_present(full);
}
#endif

/* #1293: why a card DXGI lists is not in the loader's list, from evidence:
the card's registration (Windows: its manifest and library, there or not)
and the loader's own lines; the warning says what was found, then what
follows from it. vk.adapter_missing_why: that in a few words, for the
problem report's GPU line */
static void adapter_missing_explain(const struct xgpu_vulkan_options *options, const struct xgpu_vulkan_adapter *adapter)
{
	static struct loader_lines lines;
	const char *vendor = adapter->vendor == 0x10de ? "NVIDIA" : "AMD", *why = "not in Vulkan";
	int index;

	loader_ask(&lines);
	for (index = 0; index < lines.count && !lines.dropped; index++)
		host_logf(HOST_LOG_INFO, "vulkan: the loader: %s", lines.line[index]);
	for (index = 0; index < lines.count && lines.dropped; index++)
		host_logf(HOST_LOG_INFO, "vulkan: the loader: %s%s", lines.line[index],
			index == lines.count - 1 ? " (and more lines of it, not kept)" : "");
	/* (one fact among the rest: a vendor's driver registers its layers with
	its Vulkan part) */
	if (!vendor_layer_present(adapter->vendor == 0x10de ? "VK_LAYER_NV_" : "VK_LAYER_AMD_"))
		host_logf(HOST_LOG_INFO, "vulkan: the loader has no %s layer either", vendor);
#ifdef _WIN32
	{
		struct registration found;
		const char *failure;
		char naming[600];

		registration_read(options, adapter, &found);
		if (found.state < 0)
			host_logf(HOST_LOG_INFO, "vulkan: %s's Vulkan registration: not readable (neither by D3DKMT nor in the "
				"display class's keys)", adapter->name);
		else if (!found.state)
			host_logf(HOST_LOG_INFO, "vulkan: %s's Vulkan registration (%s): no VulkanDriverName", adapter->name,
				found.where);
		else
			host_logf(HOST_LOG_INFO, "vulkan: %s's Vulkan registration (%s): VulkanDriverName %s%s; library_path "
				"%s%s%s%s", adapter->name, found.where, found.manifest[0] ? found.manifest : "(too long to read)",
				!found.manifest[0] ? "" : found.manifest_present ? " (there)" : " (missing)",
				found.library[0] ? found.library : found.manifest_present ? "none" : "not known",
				found.library_path[0] && strcmp(found.library_path, found.library) ? ", opened as " : "",
				found.library_path[0] && strcmp(found.library_path, found.library) ? found.library_path : "",
				!found.library[0] ? "" : found.library_present > 0 ? " (there)" : found.library_present < 0 ?
				" (not in System32: Windows' search finds it, or not)" : " (missing)");
		failure = loader_failure(&lines, found.manifest, found.library);
		if (found.state == 0)
		{
			host_logf(HOST_LOG_WARN, "vulkan: %s is visible to Windows but not to Vulkan: %s's Vulkan driver isn't "
				"registered for this card (%s has no VulkanDriverName). A clean reinstall of the %s driver is the fix",
				adapter->name, vendor, found.where, vendor);
			why = "Vulkan driver not registered";
		}
		else if (found.state > 0 && found.manifest[0] && !found.manifest_present)
		{
			host_logf(HOST_LOG_WARN, "vulkan: %s is visible to Windows but not to Vulkan: %s's Vulkan driver is "
				"registered at %s, but that file is missing. A clean reinstall of the %s driver is the fix",
				adapter->name, vendor, found.manifest, vendor);
			why = "Vulkan manifest missing";
		}
		else if (found.state > 0 && found.manifest_present && !found.library[0])
		{
			host_logf(HOST_LOG_WARN, "vulkan: %s is visible to Windows but not to Vulkan: %s's Vulkan driver is "
				"registered at %s, but that manifest names no library_path. A clean reinstall of the %s driver is "
				"the fix", adapter->name, vendor, found.manifest, vendor);
			why = "Vulkan manifest broken";
		}
		else if (found.state > 0 && found.library[0] && found.library_present == 0)
		{
			host_logf(HOST_LOG_WARN, "vulkan: %s is visible to Windows but not to Vulkan: %s's Vulkan driver is "
				"registered at %s, which names %s, but that file is missing. A clean reinstall of the %s driver is "
				"the fix", adapter->name, vendor, found.manifest, found.library_path, vendor);
			why = "Vulkan driver DLL missing";
		}
		else if (failure)
		{
			host_logf(HOST_LOG_WARN, "vulkan: %s is visible to Windows but not to Vulkan: the loader tried %s and it "
				"failed: %s. A clean reinstall of the %s driver is the fix", adapter->name,
				found.library_path[0] ? found.library_path : found.manifest, failure, vendor);
			why = "Vulkan driver failed to load";
		}
		else if (found.state > 0)
		{
			loader_naming(&lines, found.manifest, found.library, naming, sizeof(naming));
			host_logf(HOST_LOG_WARN, "vulkan: %s is visible to Windows but not to Vulkan: %s's Vulkan driver is "
				"registered and present (%s), but the loader didn't report the card: %s", adapter->name, vendor,
				found.library_path[0] ? found.library_path : found.manifest, naming);
			why = "Vulkan driver not reporting it";
		}
		else
			host_logf(HOST_LOG_WARN, "vulkan: %s is visible to Windows but not to Vulkan, and its Vulkan registration "
				"could not be read; the loader's own lines are above", adapter->name);
	}
#else
	(void)options;
	host_logf(HOST_LOG_WARN, "vulkan: %s is visible to the system but not to Vulkan; the loader's own lines about its "
		"drivers are above", adapter->name);
#endif
	if (!vk.adapter_missing[0])
	{
		snprintf(vk.adapter_missing, sizeof(vk.adapter_missing), "%s", adapter->name);
		snprintf(vk.adapter_missing_why, sizeof(vk.adapter_missing_why), "%s", why);
	}
}

/* #1283: the adapters Windows' DXGI lists, in one line, and for an NVIDIA
or AMD one the loader does not list (the same card by the LUID, or by its
PCI vendor and device IDs), why: adapter_missing_explain */
static void adapters_log(const struct xgpu_vulkan_options *options, const VkPhysicalDeviceProperties *properties,
	unsigned char (*luids)[8], const int *luid_valid, uint32_t count)
{
	char text[900];
	size_t length = 0;
	uint32_t device;
	int index;

	vk.adapter_missing[0] = 0;
	vk.adapter_missing_why[0] = 0;
	if (!options->adapter_count)
		return;
	text[0] = 0;
	for (index = 0; index < options->adapter_count; index++)
	{
		const struct xgpu_vulkan_adapter *adapter = &options->adapters[index];

		list_add(text, sizeof(text), &length, "%s (vendor %04x, %llu MB dedicated%s)", adapter->name, adapter->vendor,
			adapter->dedicated_memory >> 20, adapter->software ? ", software" : "");
	}
	host_logf(HOST_LOG_INFO, "vulkan: Windows' adapters (DXGI): %s", text);
	/* (the headset's runtime's one device is not the loader's list) */
	if (options->choose_physical)
		return;
	for (index = 0; index < options->adapter_count; index++)
	{
		const struct xgpu_vulkan_adapter *adapter = &options->adapters[index];
		int listed = 0, other;

		if (adapter->software || (adapter->vendor != 0x10de && adapter->vendor != 0x1002))
			continue;
		/* the same card: by the LUID, else by its PCI vendor and device IDs,
		which DXGI and Vulkan both give. #1290's RX 6600 was listed twice by
		DXGI, once by a LUID the loader's device does not have (a second
		adapter object for the same card), and was told missing */
		for (device = 0; device < count && !listed; device++)
			listed = (luid_valid[device] && !memcmp(luids[device], adapter->luid, 8)) ||
				(properties[device].vendorID == adapter->vendor && properties[device].deviceID == adapter->device);
		/* (the same card twice in DXGI's list, #1293's: told once) */
		for (other = 0; other < index && !listed; other++)
			listed = options->adapters[other].vendor == adapter->vendor &&
				options->adapters[other].device == adapter->device;
		if (!listed)
			adapter_missing_explain(options, adapter);
	}
}

#ifdef _WIN32
/* the PCI vendor and device IDs of the devices a bare instance lists with
the game's layer filters of filters alone (LAYER_FILTER_*); their count, -1
if there is no instance */
static int probe_devices(int filters, uint32_t (*ids)[2], uint32_t most)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo info;
	VkInstance instance = VK_NULL_HANDLE;
	VkPhysicalDevice devices[16];
	uint32_t count = most < 16 ? most : 16, index;
	PFN_vkEnumeratePhysicalDevices enumerate;
	PFN_vkGetPhysicalDeviceProperties describe;
	PFN_vkDestroyInstance destroy;
	VkResult result;

	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_1;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pApplicationInfo = &application;
	loader_environment_set(filters);
	result = vkCreateInstance(&info, NULL, &instance);
	if (result != VK_SUCCESS)
	{
		loader_environment_set(loader_environment.filters);
		return -1;
	}
	enumerate = (PFN_vkEnumeratePhysicalDevices)vkGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices");
	describe = (PFN_vkGetPhysicalDeviceProperties)vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties");
	destroy = (PFN_vkDestroyInstance)vkGetInstanceProcAddr(instance, "vkDestroyInstance");
	if (!enumerate || !describe || enumerate(instance, &count, devices) < 0)
		count = 0;
	for (index = 0; index < count; index++)
	{
		VkPhysicalDeviceProperties properties;

		describe(devices[index], &properties);
		ids[index][0] = properties.vendorID;
		ids[index][1] = properties.deviceID;
	}
	if (destroy)
		destroy(instance, NULL);
	loader_environment_set(loader_environment.filters);
	return (int)count;
}

static int probe_lists(const uint32_t (*ids)[2], int count, const struct xgpu_vulkan_adapter *adapter)
{
	int index;

	for (index = 0; index < count; index++)
	{
		if (ids[index][0] == adapter->vendor && ids[index][1] == adapter->device)
			return 1;
	}
	return 0;
}

/* whether a layer the game turns off is one the loader has, as the player's
environment leaves it (its layers' manifests read, no instance made) */
static int filtered_layer_present(void)
{
	VkLayerProperties layers[64];
	uint32_t count = 64, index;
	size_t filter;
	int present = 0;

	loader_environment_set(0);
	if (vkEnumerateInstanceLayerProperties(&count, layers) < 0)
		count = 0;
	loader_environment_set(loader_environment.filters);
	for (index = 0; index < count && !present; index++)
	{
		for (filter = 0; filter < sizeof(layer_filters) / sizeof(layer_filters[0]); filter++)
			present |= (loader_environment.filters & layer_filters[filter].bit) &&
				text_has_folded(layers[index].layerName, layer_filters[filter].part);
	}
	return present;
}

/* #1283: on a computer with more than one GPU, for each NVIDIA or AMD card
DXGI lists that Vulkan lists too, which of the game's layer filters made it
visible: the loader asked again (a bare instance, at the start alone) with
none of them, and then with each alone. A report's log then says which layer
hid it rather than that it is listed */
static void layer_filters_explain(const struct xgpu_vulkan_options *options,
	const VkPhysicalDeviceProperties *properties, uint32_t count)
{
	enum { MOST = 16 };
	uint32_t none[MOST][2], alone[2][MOST][2];
	int none_count = -2, alone_count[2] = { -2, -2 }, hardware = 0, index;
	uint32_t device;
	size_t filter;

	for (index = 0; index < options->adapter_count; index++)
		hardware += !options->adapters[index].software;
	if (!loader_environment.filters || hardware < 2)
		return;
	/* (the extra instances cost the start's time: only where a card is
	missing, or one of the layers the game turns off is there to turn off) */
	if (!vk.adapter_missing[0] && !filtered_layer_present())
		return;
	for (index = 0; index < options->adapter_count; index++)
	{
		const struct xgpu_vulkan_adapter *adapter = &options->adapters[index];
		char which[160];
		int listed = 0, other;

		if (adapter->software || (adapter->vendor != 0x10de && adapter->vendor != 0x1002))
			continue;
		for (device = 0; device < count && !listed; device++)
			listed = properties[device].vendorID == adapter->vendor && properties[device].deviceID == adapter->device;
		/* (the same card twice in DXGI's list: told once) */
		for (other = 0; other < index && listed; other++)
			listed = !(options->adapters[other].vendor == adapter->vendor &&
				options->adapters[other].device == adapter->device);
		if (none_count == -2)
			none_count = probe_devices(0, none, MOST);
		if (none_count < 0)
			return;
		if (!listed)
		{
			if (!probe_lists((const uint32_t (*)[2])none, none_count, adapter))
				host_logf(HOST_LOG_INFO, "vulkan: %s is not in Vulkan's list with or without the game's layer "
					"filters", adapter->name);
			continue;
		}
		if (probe_lists((const uint32_t (*)[2])none, none_count, adapter))
		{
			host_logf(HOST_LOG_INFO, "vulkan: %s is in Vulkan's list without the game's layer filters too",
				adapter->name);
			continue;
		}
		/* (each filter alone: the one that lists the card is the layer that
		hid it; neither alone, both together) */
		which[0] = 0;
		for (filter = 0; filter < sizeof(layer_filters) / sizeof(layer_filters[0]); filter++)
		{
			if (!(loader_environment.filters & layer_filters[filter].bit))
				continue;
			if (alone_count[filter] == -2)
				alone_count[filter] = probe_devices(layer_filters[filter].bit, alone[filter], MOST);
			if (alone_count[filter] >= 0 &&
				probe_lists((const uint32_t (*)[2])alone[filter], alone_count[filter], adapter))
			{
				size_t length = strlen(which);

				snprintf(which + length, sizeof(which) - length, "%s%s", length ? " and " : "",
					layer_filters[filter].name);
			}
		}
		host_logf(HOST_LOG_INFO, "vulkan: %s is in Vulkan's list because the game turned off %s; without that "
			"it is hidden (#1283)", adapter->name, which[0] ? which : "the layers it filters, both together");
	}
}
#endif

/* a physical device of Vulkan 1.3 with a graphics queue (that can present to
the surface, with one; VR's runtime's device may have none that can, and
then draws only the headset's frames), chosen by display.gpu and the rule
of xgpu_vulkan_gpu.h (#1269); every device listed in the log, with which
was chosen and why */
static int physical_choose(const struct xgpu_vulkan_options *options)
{
	enum { MOST = 32 };
	VkPhysicalDevice devices[MOST];
	VkPhysicalDeviceProperties properties[MOST];
	struct xgpu_gpu gpus[MOST];
	uint32_t families_chosen[MOST], async_families[MOST], timestamp_bits[MOST];
	const char *skipped[MOST];
	unsigned char luids[MOST][8];
	int luid_valid[MOST];
	char drivers[MOST][96];
	uint32_t count = 0, index;
	char why[256];
	int chosen;

	vk.async_family = UINT32_MAX;

	if (options->choose_physical)
	{
		devices[0] = options->choose_physical(vk.instance);
		if (!devices[0])
			return 0;
		count = 1;
	}
	else
	{
		/* Query the count before fetching handles. Some Android drivers
		leave the supplied count unchanged when the array is larger than
		the device list, so the loader then dereferences unwritten handles.
		(VK_INCOMPLETE past MOST: the first MOST.) */
		if (!check(vkEnumeratePhysicalDevices(vk.instance, &count, NULL), "vkEnumeratePhysicalDevices"))
			return 0;
		if (count > MOST)
			count = MOST;
		if (count && !check(vkEnumeratePhysicalDevices(vk.instance, &count, devices), "vkEnumeratePhysicalDevices"))
			return 0;
	}
	for (index = 0; index < count; index++)
	{
		VkPhysicalDeviceIDProperties id;
		VkPhysicalDeviceDriverProperties driver;
		VkPhysicalDeviceProperties2 properties2;
		VkPhysicalDeviceMemoryProperties memory;
		VkQueueFamilyProperties families[16];
		uint32_t family_count = 16, family, heap;
		int graphics = -1;

		memset(&id, 0, sizeof(id));
		memset(&driver, 0, sizeof(driver));
		memset(&properties2, 0, sizeof(properties2));
		id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
		driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
		properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		properties2.pNext = &id;
		vkGetPhysicalDeviceProperties(devices[index], &properties[index]);
		/* (the driver's name and version, a 1.2 device's) */
		if (properties[index].apiVersion >= VK_API_VERSION_1_2)
			id.pNext = &driver;
		memset(&gpus[index], 0, sizeof(gpus[index]));
		gpus[index].name = properties[index].deviceName;
		gpus[index].type = (int)properties[index].deviceType;
		skipped[index] = NULL;
		families_chosen[index] = timestamp_bits[index] = 0;
		async_families[index] = UINT32_MAX;
		/* (vkGetPhysicalDeviceProperties2 is the device's own 1.1's: not
		asked of an older one) */
		if (properties[index].apiVersion >= VK_API_VERSION_1_1)
		{
			vkGetPhysicalDeviceProperties2(devices[index], &properties2);
			gpus[index].drives_display = options->display_luid_known && id.deviceLUIDValid &&
				!memcmp(id.deviceLUID, options->display_luid, 8);
		}
		luid_valid[index] = id.deviceLUIDValid != 0;
		memcpy(luids[index], id.deviceLUID, 8);
		if (driver.driverName[0])
			snprintf(drivers[index], sizeof(drivers[index]), "%s%s%s", driver.driverName, driver.driverInfo[0] ? " " : "",
				driver.driverInfo);
		else
			snprintf(drivers[index], sizeof(drivers[index]), "driver %08x", properties[index].driverVersion);
		vkGetPhysicalDeviceMemoryProperties(devices[index], &memory);
		for (heap = 0; heap < memory.memoryHeapCount; heap++)
		{
			if (memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
				gpus[index].local_memory += memory.memoryHeaps[heap].size;
		}
		if (properties[index].apiVersion < VK_API_VERSION_1_3)
		{
			skipped[index] = "below Vulkan 1.3";
			continue;
		}
		vkGetPhysicalDeviceQueueFamilyProperties(devices[index], &family_count, families);
		for (family = 0; family < family_count; family++)
		{
			VkBool32 present = VK_TRUE;

			if (!(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
				continue;
			if (vk.surface)
				vkGetPhysicalDeviceSurfaceSupportKHR(devices[index], family, vk.surface, &present);
			if (graphics < 0 && options->choose_physical)
				graphics = (int)family;
			if (!present)
				continue;
			graphics = (int)family;
			break;
		}
		if (graphics < 0)
		{
			skipped[index] = vk.surface ? "no graphics queue that presents to the window" : "no graphics queue";
			continue;
		}
		gpus[index].usable = 1;
		families_chosen[index] = (uint32_t)graphics;
		timestamp_bits[index] = families[graphics].timestampValidBits;
		for (family = 0; family < family_count; family++)
		{
			if ((families[family].queueFlags & VK_QUEUE_COMPUTE_BIT) &&
				!(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
				families[family].queueCount > 0)
			{
				async_families[index] = family;
				break;
			}
		}
	}
	if (options->choose_physical)
	{
		/* (the headset's runtime's device, which OpenXR requires: VR is
		being started, host_vulkan.c) */
		chosen = gpus[0].usable ? 0 : -1;
		snprintf(why, sizeof(why), "the headset's runtime's device");
	}
	else
		chosen = xgpu_gpu_choose(gpus, (int)count, options->gpu, why, sizeof(why));
	for (index = 0; index < count; index++)
	{
		host_logf(HOST_LOG_INFO, "vulkan: GPU %u of %u: %s (%s, vendor %04x, Vulkan %u.%u.%u, %s, %llu MB device-local%s): %s%s",
			index, count, properties[index].deviceName, xgpu_gpu_type_name(gpus[index].type), properties[index].vendorID,
			VK_API_VERSION_MAJOR(properties[index].apiVersion), VK_API_VERSION_MINOR(properties[index].apiVersion),
			VK_API_VERSION_PATCH(properties[index].apiVersion), drivers[index],
			(unsigned long long)(gpus[index].local_memory >> 20),
			gpus[index].drives_display ? ", drives the window's display" : "",
			(int)index == chosen ? "chosen, " : skipped[index] ? "not usable, " : "not chosen",
			(int)index == chosen ? why : skipped[index] ? skipped[index] : "");
	}
	if (!count)
		host_logf(HOST_LOG_INFO, "vulkan: the loader lists no GPU");
	layers_log(count ? devices[0] : VK_NULL_HANDLE);
	adapters_log(options, properties, luids, luid_valid, count);
#ifdef _WIN32
	if (!options->choose_physical)
		layer_filters_explain(options, properties, count);
#endif
	if (chosen < 0)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: no device of Vulkan 1.3 with a graphics queue%s (%u listed)",
			vk.surface ? " that presents to the window" : "", count);
		return 0;
	}
	/* (the usable devices, in the loader's order, each with display.gpu's
	value that chooses it: its name, or its index beside a twin) */
	memset(&vk.gpus, 0, sizeof(vk.gpus));
	vk.gpus.chosen = -1;
	for (index = 0; index < count && !options->choose_physical; index++)
	{
		int32_t at = vk.gpus.count;

		if (!gpus[index].usable || at >= XGPU_STREAM_GPUS_MOST)
			continue;
		xgpu_gpu_setting(gpus, (int)count, (int)index, vk.gpus.values[at], sizeof(vk.gpus.values[at]));
		snprintf(vk.gpus.names[at], sizeof(vk.gpus.names[at]), "%s", properties[index].deviceName);
		if ((int)index == chosen)
			vk.gpus.chosen = at;
		vk.gpus.count++;
	}
	vk.gpu_index = (uint32_t)chosen;
	vk.gpu_count = count;
	vk.queue_family = families_chosen[chosen];
	{
		/* Wave 74 / Wave 18A: Enable async compute with strictly scoped CONCURRENT sharing by
		   default on AMD RDNA (dedicated ACE queues). On NVIDIA Ada, A/B benchmarks proved
		   a second queue + CONCURRENT buffers slow DLSS-RR (+0.31 ms) and Wavefront PT (+0.45 ms)
		   even when strictly scoped to air overlap, so keep NVIDIA opt-in (HALO_VK_ASYNC_COMPUTE=1).
		   HALO_VK_ASYNC_COMPUTE accepts "auto" (or unset = AMD default), "1" (force on), "0" (off). */
		const char *async_env = getenv("HALO_VK_ASYNC_COMPUTE");
		int is_amd = properties[chosen].vendorID == 0x1002u;
		int async_wanted = (!async_env || !*async_env || strcmp(async_env, "auto") == 0) ? is_amd :
			(strcmp(async_env, "1") == 0);
		int async_enabled = options->create_device == NULL && async_wanted;

		vk.async_images_concurrent = async_enabled;
		if (async_enabled && async_families[chosen] != UINT32_MAX &&
			async_families[chosen] != families_chosen[chosen])
			vk.async_family = async_families[chosen];
		else
			vk.async_family = UINT32_MAX;
	}
	vk.timestamp_bits = timestamp_bits[chosen];
	vk.physical = devices[chosen];
	vkGetPhysicalDeviceProperties(vk.physical, &vk.properties);
	vkGetPhysicalDeviceMemoryProperties(vk.physical, &vk.memory_properties);
	vk.capabilities.gpu_timestamps = vk.timestamp_bits > 0 && vk.properties.limits.timestampPeriod > 0.0f;
	return 1;
}

void xgpu_vulkan_gpus(struct xgpu_stream_gpus *gpus)
{
	*gpus = vk.gpus;
}

static void gpu_device_name_upper(const VkPhysicalDeviceProperties *props, char *upper, size_t capacity)
{
	size_t i;

	for (i = 0; i + 1 < capacity && props->deviceName[i]; i++)
	{
		unsigned char c = (unsigned char)props->deviceName[i];

		upper[i] = (char)(c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c);
	}
	upper[i] = 0;
}

/* Turing (1st-gen RTX: GeForce RTX 20-series, TITAN RTX, Quadro RTX 3000-8000, TU102/TU104/TU106/TU116).
 * PCI device IDs 0x1E00..0x1FFF and 0x2180..0x21FF cover Turing SKUs; Ampere starts at 0x2200,
 * Ada at 0x2680, Blackwell at 0x2B00. */
static int gpu_is_nvidia_turing(const VkPhysicalDeviceProperties *props)
{
	char upper[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];

	if (props->vendorID != 0x10DEu)
		return 0;
	if ((props->deviceID >= 0x1E00u && props->deviceID <= 0x1FFFu) ||
		(props->deviceID >= 0x2180u && props->deviceID <= 0x21FFu))
		return 1;
	gpu_device_name_upper(props, upper, sizeof(upper));
	return strstr(upper, "RTX 20") != NULL ||
		strstr(upper, "TITAN RTX") != NULL ||
		strstr(upper, "QUADRO RTX") != NULL;
}

/* Entry-level NVIDIA RTX GPUs (Turing 1st-gen RT cores and RTX 3050): use the tuned lean PT
 * tier (!pt_recommended: PT_FLAG_INTEGRATED_TIER, quad_di, 3-pass ReBLUR with 3 MiB L2-sized
 * bands, vol_scale=3, 2x2 wavefront glass, tighter skin BLAS LOD) while RTX 3060+/40/50 stay full. */
static int gpu_is_entry_rtx(const VkPhysicalDeviceProperties *props)
{
	char upper[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];

	if (props->vendorID != 0x10DEu)
		return 0;
	if (gpu_is_nvidia_turing(props))
		return 1;
	gpu_device_name_upper(props, upper, sizeof(upper));
	return strstr(upper, "RTX 3050") != NULL;
}

static int device_make(const struct xgpu_vulkan_options *options)
{
	VkPhysicalDeviceFeatures2 available;
	VkPhysicalDeviceVulkan11Features available11;
	VkPhysicalDeviceVulkan12Features available12;
	VkPhysicalDeviceVulkan13Features available13;
	VkPhysicalDeviceCustomBorderColorFeaturesEXT available_border;
	VkPhysicalDeviceNonSeamlessCubeMapFeaturesEXT available_cube, cube;
	VkPhysicalDeviceFeatures2 features;
	VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR executable_info;
	VkPhysicalDeviceMultiviewFeatures multiview;
	VkPhysicalDeviceTimelineSemaphoreFeatures timeline;
	VkPhysicalDeviceHostQueryResetFeatures query_reset;
	VkPhysicalDeviceDynamicRenderingFeatures rendering;
	VkPhysicalDeviceSynchronization2Features sync2;
	VkPhysicalDevicePipelineCreationCacheControlFeatures cache_control;
	VkPhysicalDeviceCustomBorderColorFeaturesEXT border;
	VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR available_local_read, local_read;
	VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT available_order, order;
	VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT available_interlock, interlock;
	VkPhysicalDeviceImageCompressionControlFeaturesEXT available_compression, compression;
	VkDriverId driver = driver_id();
	VkDeviceQueueCreateInfo queues[2];
	uint32_t queue_count = 1;
	VkDeviceCreateInfo info;
	const char *extensions[64];
	uint32_t extension_count = 0;
	float priority = 1.0f;
	/* (display.temporal_aa "dlss": NVIDIA's NGX on an NVIDIA GPU, its
	module loaded: xgpu_vulkan_dlss.c) */
	int dlss = vk.properties.vendorID == 0x10de && xgpu_vulkan_dlss_load();
	/* (HALO_VULKAN_NO_CUSTOM_BORDER_COLORS: as a device without them, whose
	shaders draw the border colours, Metal's way: to test that path) */
	int custom_border = device_has_extension(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME) &&
		!getenv("HALO_VULKAN_NO_CUSTOM_BORDER_COLORS");
	int non_seamless = device_has_extension(VK_EXT_NON_SEAMLESS_CUBE_MAP_EXTENSION_NAME);
	/* (display.hdr's: the colour attachment read where it is drawn, in
	rasterization order where the device can; the swapchain's metadata) */
	int local_reads = HDR_POSSIBLE && device_has_extension(VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME);
	int ordered = local_reads && device_has_extension(VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME);
	/* (else the fragment shader interlock, where the targets the interlocked
	draws write as storage images can be made uncompressed, or the driver is
	NVIDIA's, whose compression they were right with (an RTX 4090, 615.78);
	HALO_VULKAN_NO_INTERLOCK: as a device without it, whose draws' own
	triangles are unordered) */
	int interlocks = local_reads && device_has_extension(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME) &&
		!getenv("HALO_VULKAN_NO_INTERLOCK");
	int compression_control = interlocks && device_has_extension(VK_EXT_IMAGE_COMPRESSION_CONTROL_EXTENSION_NAME);
	int metadata = HDR_POSSIBLE && vk.colorspaces && device_has_extension(VK_EXT_HDR_METADATA_EXTENSION_NAME);
	/* (display.low_latency: when each present reaches the screen, and NVIDIA Reflex) */
	int present_ids = device_has_extension(VK_KHR_PRESENT_ID_EXTENSION_NAME) &&
		device_has_extension(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
	int display_timing = device_has_extension(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
#ifdef VK_NV_low_latency2
	int low_latency2 = (vk.surface || vk.surface_create) &&
		device_has_extension(VK_NV_LOW_LATENCY_2_EXTENSION_NAME) &&
		!getenv("HALO_VULKAN_NO_REFLEX");
#endif
	/* (debug.vulkan_push_textures: the per-draw texture set pushed into the
	command buffer, where the device offers it: its images need no descriptor
	set or descriptor-pool space) */
	int push_descriptors = options->push_textures && device_has_extension(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
#ifdef VK_EXT_external_memory_host
	const char *no_zero_copy_ring = getenv("HALO_VULKAN_NO_ZERO_COPY_RING");
	int external_memory_host = !(no_zero_copy_ring && *no_zero_copy_ring && strcmp(no_zero_copy_ring, "0")) &&
		device_has_extension(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
#endif
#ifdef VK_EXT_conditional_rendering
	const char *no_cond_env = getenv("HALO_VULKAN_NO_CONDITIONAL_RENDERING");
	const char *cond_env = getenv("HALO_VULKAN_CONDITIONAL_RENDERING");
	int conditional_rendering = !(no_cond_env && *no_cond_env && strcmp(no_cond_env, "0") != 0) &&
		!(cond_env && *cond_env && strcmp(cond_env, "0") == 0) &&
		device_has_extension(VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);
	VkPhysicalDeviceConditionalRenderingFeaturesEXT available_cond, cond_features;
#endif
#if defined(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) && defined(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)
	const char *gpl_env = getenv("HALO_VULKAN_GPL");
	VkDriverId gpl_driver = driver_id();
	/* AMD's proprietary Windows driver (amdvlk64.dll) and open-source AMDVLK share a
	   driver NULL-dereference crash in vkCreateGraphicsPipelines when building
	   FRAGMENT_SHADER_BIT_EXT GPL libraries during shader preparation (build-2566).
	   Default GPL off on AMDVLK while keeping it active on Mesa RADV and NVIDIA. */
	int gpl_amdvlk = (gpl_driver == VK_DRIVER_ID_AMD_PROPRIETARY ||
		gpl_driver == VK_DRIVER_ID_AMD_OPEN_SOURCE);
	int gpl_wanted = (gpl_env && *gpl_env ? strcmp(gpl_env, "0") != 0 : !gpl_amdvlk) &&
		device_has_extension(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME) &&
		device_has_extension(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
	VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT available_gpl, gpl_features;
#endif
#ifdef VK_KHR_performance_query
	const char *perf_query_env = getenv("HALO_VK_PERF_QUERY");
	int perf_query_requested = pq_mode_wanted(perf_query_env);
	int perf_query_wanted = perf_query_requested &&
		device_has_extension(VK_KHR_PERFORMANCE_QUERY_EXTENSION_NAME);
	VkPhysicalDevicePerformanceQueryFeaturesKHR available_perf_query, perf_query_features;
#endif
	VkPhysicalDevicePresentIdFeaturesKHR available_id, present_id;
	VkPhysicalDevicePresentWaitFeaturesKHR available_wait, present_wait;
	/* (display.ambient_occlusion "ray_traced": ray queries through
	acceleration structures, where the device has them, xgpu_vulkan_rt.c;
	HALO_VULKAN_NO_RAY_QUERIES as a device without them. Not a processor's
	(llvmpipe's): its ray tracing is no faster than the distance field's
	rays, and Mesa 25's crashed in its own code as the scene was built
	again each frame, on the Spark) */
	int ray_queries = device_has_extension(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) &&
		device_has_extension(VK_KHR_RAY_QUERY_EXTENSION_NAME) &&
		device_has_extension(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) &&
		vk.properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU && !getenv("HALO_VULKAN_NO_RAY_QUERIES");
	VkPhysicalDeviceAccelerationStructureFeaturesKHR available_structures, structures;
	VkPhysicalDeviceRayQueryFeaturesKHR available_queries, queries;
	/* (and the alpha-tested triangles' opacity micromaps where the device
	has them, xgpu_vulkan_rt.c's rt_omm_*; HALO_VULKAN_NO_MICROMAPS as a
	device without them) */
	int micromaps = ray_queries && device_has_extension(VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME) &&
		!getenv("HALO_VULKAN_NO_MICROMAPS");
	VkPhysicalDeviceOpacityMicromapFeaturesEXT available_micromaps, micromap_features;
#ifdef VK_KHR_ray_tracing_position_fetch
	/* Wave 67: Wave 63D's 1-load precomputed oct16 face normal replaces position_fetch +
	 * 2 extra SSBO loads + cross/inversesqrt AND drops ALLOW_DATA_ACCESS_BIT_KHR on all
	 * BLASes for tighter BVH leaves on both NVIDIA Ada and AMD RDNA; keep opt-in. */
	const char *pf_env = getenv("HALO_VULKAN_POSITION_FETCH");
	int position_fetch = ray_queries && driver != VK_DRIVER_ID_MESA_RADV &&
		device_has_extension(VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME) &&
		pf_env && strcmp(pf_env, "1") == 0;
	VkPhysicalDeviceRayTracingPositionFetchFeaturesKHR available_pos_fetch, pos_fetch_features;
#endif
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	const char *ser_env = getenv("HALO_PT_SER");
	/* Multi-stage Hardware SER (rgen+rahit+lean 358 KiB bsp/model.rchit + 2-bounce GI)
	 * matches or beats 1-bounce compute wavefront on RTX 4090 (3.25 ms vs 3.26 ms); enable
	 * by default when VK_NV_ray_tracing_invocation_reorder is present (HALO_PT_SER=0 off). */
	int ray_tracing_ser = ray_queries &&
		device_has_extension(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME) &&
		device_has_extension(VK_NV_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME) &&
		(!ser_env || strcmp(ser_env, "0") != 0);
	VkPhysicalDeviceRayTracingPipelineFeaturesKHR available_rt_pipeline, rt_pipeline_features;
	VkPhysicalDeviceRayTracingInvocationReorderFeaturesNV available_ser, ser_features;
#endif
	/* (floats added atomically in a storage buffer: the radiance cache's
	update; HALO_VULKAN_NO_FLOAT_ATOMICS as a device without them) */
	int float_atomics = device_has_extension(VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME) &&
		!getenv("HALO_VULKAN_NO_FLOAT_ATOMICS");
	VkPhysicalDeviceShaderAtomicFloatFeaturesEXT available_floats, float_features;
	/* (display.temporal_aa "fsr" by AMD's FSR 4, xgpu_vulkan_fsr4.c: on an
	AMD GPU with AMD's DLLs found alone, the features its shaders use, as
	ffx-vk-linux's probe asks for them, those the device has: 16-bit floats
	and 8-bit integers, their storage, integer dot products, the subgroups'
	size, the memory model, compute shaders' derivatives, AMD's coherent
	memory, cooperative matrices and 8-bit floats. Elsewhere none of it: the
	device as it was) */
	int fsr4 = xgpu_vulkan_fsr4_wanted(vk.properties.vendorID);
	int fsr4_derivatives_have = fsr4 && device_has_extension(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME);
	int fsr4_coherent_have = fsr4 && device_has_extension(VK_AMD_DEVICE_COHERENT_MEMORY_EXTENSION_NAME);
	int fsr4_matrix_have = fsr4 && device_has_extension(VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);
	int fsr4_float8_have = fsr4 && device_has_extension(VK_EXT_SHADER_FLOAT8_EXTENSION_NAME);
	int fsr4_maintenance_have = fsr4_matrix_have &&
		device_has_extension(VK_EXT_COOPERATIVE_MATRIX_MAINTENANCE_1_EXTENSION_NAME);
	int fsr4_conversions = 0;
	VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR available_derivatives, fsr4_derivatives;
	VkPhysicalDeviceCoherentMemoryFeaturesAMD available_coherent, fsr4_coherent;
	VkPhysicalDeviceCooperativeMatrixFeaturesKHR available_matrix, fsr4_matrix;
	VkPhysicalDeviceShaderFloat8FeaturesEXT available_float8, fsr4_float8;
	VkPhysicalDeviceCooperativeMatrixMaintenance1FeaturesEXT available_maintenance, fsr4_maintenance;
	VkPhysicalDeviceShaderFloat16Int8Features fsr4_float16;
	VkPhysicalDevice16BitStorageFeatures fsr4_storage16;
	VkPhysicalDevice8BitStorageFeatures fsr4_storage8;
	VkPhysicalDeviceShaderIntegerDotProductFeatures fsr4_dot;
	VkPhysicalDeviceSubgroupSizeControlFeatures fsr4_subgroups;
	VkPhysicalDeviceVulkanMemoryModelFeatures fsr4_memory_model;
	VkPhysicalDeviceShaderSubgroupExtendedTypesFeatures fsr4_subgroup_types;
	VkPhysicalDeviceSeparateDepthStencilLayoutsFeatures fsr4_layouts;
	VkPhysicalDeviceBufferDeviceAddressFeatures addresses;
	VkPhysicalDeviceDescriptorIndexingFeatures indexing;
	int indexing_chained = 0;
	void **chain;

	memset(&available, 0, sizeof(available));
	memset(&available11, 0, sizeof(available11));
	memset(&available12, 0, sizeof(available12));
	memset(&available13, 0, sizeof(available13));
	memset(&available_border, 0, sizeof(available_border));
	available.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	available11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
	available12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
	available13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
	available_border.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT;
	memset(&available_cube, 0, sizeof(available_cube));
	available_cube.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NON_SEAMLESS_CUBE_MAP_FEATURES_EXT;
	available.pNext = &available11;
	available11.pNext = &available12;
	available12.pNext = &available13;
	chain = &available13.pNext;
	if (custom_border)
	{
		*chain = &available_border;
		chain = &available_border.pNext;
	}
	if (non_seamless)
	{
		*chain = &available_cube;
		chain = &available_cube.pNext;
	}
	memset(&available_local_read, 0, sizeof(available_local_read));
	available_local_read.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR;
	memset(&available_order, 0, sizeof(available_order));
	available_order.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT;
	if (local_reads)
	{
		*chain = &available_local_read;
		chain = &available_local_read.pNext;
	}
	if (ordered)
	{
		*chain = &available_order;
		chain = &available_order.pNext;
	}
	memset(&available_interlock, 0, sizeof(available_interlock));
	available_interlock.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT;
	if (interlocks)
	{
		*chain = &available_interlock;
		chain = &available_interlock.pNext;
	}
	memset(&available_compression, 0, sizeof(available_compression));
	available_compression.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_COMPRESSION_CONTROL_FEATURES_EXT;
	if (compression_control)
	{
		*chain = &available_compression;
		chain = &available_compression.pNext;
	}
	memset(&available_structures, 0, sizeof(available_structures));
	available_structures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
	memset(&available_queries, 0, sizeof(available_queries));
	available_queries.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
	if (ray_queries)
	{
		*chain = &available_structures;
		available_structures.pNext = &available_queries;
		chain = &available_queries.pNext;
	}
	memset(&available_micromaps, 0, sizeof(available_micromaps));
	available_micromaps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT;
	if (micromaps)
	{
		*chain = &available_micromaps;
		chain = &available_micromaps.pNext;
	}
#ifdef VK_KHR_ray_tracing_position_fetch
	memset(&available_pos_fetch, 0, sizeof(available_pos_fetch));
	available_pos_fetch.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_POSITION_FETCH_FEATURES_KHR;
	if (position_fetch)
	{
		*chain = &available_pos_fetch;
		chain = &available_pos_fetch.pNext;
	}
#endif
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	memset(&available_rt_pipeline, 0, sizeof(available_rt_pipeline));
	available_rt_pipeline.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
	memset(&available_ser, 0, sizeof(available_ser));
	available_ser.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_NV;
	if (ray_tracing_ser)
	{
		*chain = &available_rt_pipeline;
		available_rt_pipeline.pNext = &available_ser;
		chain = &available_ser.pNext;
	}
#endif
	memset(&available_floats, 0, sizeof(available_floats));
	available_floats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT;
	if (float_atomics)
	{
		*chain = &available_floats;
		chain = &available_floats.pNext;
	}
	memset(&available_id, 0, sizeof(available_id));
	available_id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR;
	memset(&available_wait, 0, sizeof(available_wait));
	available_wait.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR;
	if (present_ids)
	{
		*chain = &available_id;
		available_id.pNext = &available_wait;
		chain = &available_wait.pNext;
	}
	memset(&available_derivatives, 0, sizeof(available_derivatives));
	available_derivatives.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR;
	memset(&available_coherent, 0, sizeof(available_coherent));
	available_coherent.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COHERENT_MEMORY_FEATURES_AMD;
	memset(&available_matrix, 0, sizeof(available_matrix));
	available_matrix.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR;
	memset(&available_float8, 0, sizeof(available_float8));
	available_float8.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT;
	memset(&available_maintenance, 0, sizeof(available_maintenance));
	available_maintenance.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_MAINTENANCE_1_FEATURES_EXT;
	if (fsr4_derivatives_have)
	{
		*chain = &available_derivatives;
		chain = &available_derivatives.pNext;
	}
	if (fsr4_coherent_have)
	{
		*chain = &available_coherent;
		chain = &available_coherent.pNext;
	}
	if (fsr4_matrix_have)
	{
		*chain = &available_matrix;
		chain = &available_matrix.pNext;
	}
	if (fsr4_float8_have)
	{
		*chain = &available_float8;
		chain = &available_float8.pNext;
	}
	if (fsr4_maintenance_have)
	{
		*chain = &available_maintenance;
		chain = &available_maintenance.pNext;
	}
#if defined(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) && defined(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)
	memset(&available_gpl, 0, sizeof(available_gpl));
	available_gpl.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT;
	if (gpl_wanted)
	{
		*chain = &available_gpl;
		chain = &available_gpl.pNext;
	}
#endif
#ifdef VK_KHR_performance_query
	memset(&available_perf_query, 0, sizeof(available_perf_query));
	available_perf_query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PERFORMANCE_QUERY_FEATURES_KHR;
	if (perf_query_wanted)
	{
		*chain = &available_perf_query;
		chain = &available_perf_query.pNext;
	}
#endif
#ifdef VK_EXT_conditional_rendering
	memset(&available_cond, 0, sizeof(available_cond));
	available_cond.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT;
	if (conditional_rendering)
	{
		*chain = &available_cond;
		chain = &available_cond.pNext;
	}
#endif
	vkGetPhysicalDeviceFeatures2(vk.physical, &available);
	if (!required_features(&available, &available12, &available13) || !depth_format_choose())
		return 0;

	memset(&features, 0, sizeof(features));
	memset(&multiview, 0, sizeof(multiview));
	memset(&timeline, 0, sizeof(timeline));
	memset(&query_reset, 0, sizeof(query_reset));
	memset(&rendering, 0, sizeof(rendering));
	memset(&border, 0, sizeof(border));
	features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	multiview.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES;
	timeline.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;
	query_reset.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES;
	rendering.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES;
	border.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT;
	/* OpenXR runtimes may add their own required features. The individual
	structures let them find ours without mixing a promoted feature with
	its aggregate Vulkan 1.2 structure (as Monado does for timelines). */
	features.pNext = &multiview;
	multiview.pNext = &timeline;
	timeline.pNext = &query_reset;
	query_reset.pNext = &rendering;
	multiview.multiview = available11.multiview;
	features.features.depthClamp = available.features.depthClamp;
	vk.capabilities.depth_clamp = available.features.depthClamp;
	features.features.fillModeNonSolid = available.features.fillModeNonSolid;
	features.features.samplerAnisotropy = available.features.samplerAnisotropy;
	/* (attachments blended or written each their own way: the material
	pass's targets, a decal's into them) */
	features.features.independentBlend = available.features.independentBlend;
	features.features.largePoints = available.features.largePoints;
	features.features.occlusionQueryPrecise = available.features.occlusionQueryPrecise;
	features.features.textureCompressionBC = available.features.textureCompressionBC;
	features.features.textureCompressionASTC_LDR = available.features.textureCompressionASTC_LDR;
	features.features.fragmentStoresAndAtomics = available.features.fragmentStoresAndAtomics;
	features.features.shaderImageGatherExtended = VK_FALSE;
	/* (compute passes' storage images of extended formats, written and read
	without a format: material pass, path tracing, post passes) */
	features.features.shaderStorageImageExtendedFormats = available.features.shaderStorageImageExtendedFormats;
	features.features.shaderStorageImageReadWithoutFormat = available.features.shaderStorageImageReadWithoutFormat;
	features.features.shaderStorageImageWriteWithoutFormat = available.features.shaderStorageImageWriteWithoutFormat;
	features.features.multiDrawIndirect = available.features.multiDrawIndirect;
	features.features.drawIndirectFirstInstance = available.features.drawIndirectFirstInstance;
	timeline.timelineSemaphore = VK_TRUE;
	query_reset.hostQueryReset = VK_TRUE;
	rendering.dynamicRendering = VK_TRUE;
	/* (a window that has no surface now may have one later: the swapchain
	where the device has it) */
	if (vk.surface || (vk.surface_create && device_has_extension(VK_KHR_SWAPCHAIN_EXTENSION_NAME)))
		extensions[extension_count++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
	if (push_descriptors)
		extensions[extension_count++] = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
	if (available12.drawIndirectCount && device_has_extension(VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME))
		extensions[extension_count++] = VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME;
	chain = &rendering.pNext;
	if (available13.synchronization2)
	{
		memset(&sync2, 0, sizeof(sync2));
		sync2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES;
		sync2.synchronization2 = VK_TRUE;
		*chain = &sync2;
		chain = &sync2.pNext;
	}
	if (vk.properties.apiVersion >= VK_API_VERSION_1_3 && available13.pipelineCreationCacheControl)
	{
		memset(&cache_control, 0, sizeof(cache_control));
		cache_control.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES;
		cache_control.pipelineCreationCacheControl = VK_TRUE;
		*chain = &cache_control;
		chain = &cache_control.pNext;
		vk.pipeline_cache_control = 1;
	}
	if (custom_border && available_border.customBorderColors && available_border.customBorderColorWithoutFormat)
	{
		extensions[extension_count++] = VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME;
		border.customBorderColors = VK_TRUE;
		border.customBorderColorWithoutFormat = VK_TRUE;
		*chain = &border;
		chain = &border.pNext;
		vk.capabilities.custom_border_colors = 1;
	}
	if (non_seamless && available_cube.nonSeamlessCubeMap)
	{
		memset(&cube, 0, sizeof(cube));
		cube.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NON_SEAMLESS_CUBE_MAP_FEATURES_EXT;
		cube.nonSeamlessCubeMap = VK_TRUE;
		extensions[extension_count++] = VK_EXT_NON_SEAMLESS_CUBE_MAP_EXTENSION_NAME;
		*chain = &cube;
		chain = &cube.pNext;
		vk.non_seamless = 1;
	}
	/* display.hdr: draws that read the pixel they draw over (and each
	sample's own, of a multisampled target: sample shading), into half
	floats they blend */
	if (local_reads && available_local_read.dynamicRenderingLocalRead && available.features.sampleRateShading &&
		format_has(VK_FORMAT_R16G16B16A16_SFLOAT, 0, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
		VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT))
	{
		memset(&local_read, 0, sizeof(local_read));
		local_read.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR;
		local_read.dynamicRenderingLocalRead = VK_TRUE;
		extensions[extension_count++] = VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME;
		*chain = &local_read;
		chain = &local_read.pNext;
		features.features.sampleRateShading = VK_TRUE;
		vk.capabilities.color_read = 1;
		if (ordered && available_order.rasterizationOrderColorAttachmentAccess)
		{
			memset(&order, 0, sizeof(order));
			order.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT;
			order.rasterizationOrderColorAttachmentAccess = VK_TRUE;
			extensions[extension_count++] = VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME;
			*chain = &order;
			chain = &order.pNext;
			vk.capabilities.raster_order = 1;
		}
		else if (interlocks && available_interlock.fragmentShaderPixelInterlock &&
			available.features.shaderStorageImageMultisample &&
			format_has(VK_FORMAT_R16G16B16A16_SFLOAT, 0, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) &&
			(available_compression.imageCompressionControl || driver == VK_DRIVER_ID_NVIDIA_PROPRIETARY))
		{
			memset(&interlock, 0, sizeof(interlock));
			interlock.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT;
			interlock.fragmentShaderPixelInterlock = VK_TRUE;
			interlock.fragmentShaderSampleInterlock = available_interlock.fragmentShaderSampleInterlock;
			extensions[extension_count++] = VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME;
			*chain = &interlock;
			chain = &interlock.pNext;
			features.features.shaderStorageImageMultisample = VK_TRUE;
			vk.capabilities.pixel_interlock = 1;
			/* Only disable DCC compression on RADV (Mesa RDNA 3.5 interlock bug);
			   keep full hardware lossless Delta Color Compression active on NVIDIA. */
			if (available_compression.imageCompressionControl && driver != VK_DRIVER_ID_NVIDIA_PROPRIETARY)
			{
				memset(&compression, 0, sizeof(compression));
				compression.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_COMPRESSION_CONTROL_FEATURES_EXT;
				compression.imageCompressionControl = VK_TRUE;
				extensions[extension_count++] = VK_EXT_IMAGE_COMPRESSION_CONTROL_EXTENSION_NAME;
				*chain = &compression;
				chain = &compression.pNext;
				vk.compression_control = 1;
			}
			vk.capabilities.sample_interlock = available_interlock.fragmentShaderSampleInterlock != 0;
		}
	}
	if (metadata && (vk.surface || vk.surface_create))
	{
		extensions[extension_count++] = VK_EXT_HDR_METADATA_EXTENSION_NAME;
		vk.hdr_metadata = 1;
	}
	vk.present_wait = vk.display_timing = 0;
	if ((vk.surface || vk.surface_create) && present_ids && available_id.presentId && available_wait.presentWait)
	{
		memset(&present_id, 0, sizeof(present_id));
		present_id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR;
		present_id.presentId = VK_TRUE;
		memset(&present_wait, 0, sizeof(present_wait));
		present_wait.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR;
		present_wait.presentWait = VK_TRUE;
		present_id.pNext = &present_wait;
		*chain = &present_id;
		chain = &present_wait.pNext;
		extensions[extension_count++] = VK_KHR_PRESENT_ID_EXTENSION_NAME;
		extensions[extension_count++] = VK_KHR_PRESENT_WAIT_EXTENSION_NAME;
		vk.present_wait = 1;
	}
	/* (display timing only where present wait is not, Android's, unless
	asked for: gamescope's layer on the Steam Deck answered its past times
	VK_INCOMPLETE without end, and crashed as a swapchain was made from one
	whose times had been asked for; present wait alone paces the frames
	there, its return gamescope's latch, HALO_VULKAN_DISPLAY_TIMING=1 asks
	for both) */
	if ((vk.surface || vk.surface_create) && display_timing && !getenv("HALO_VULKAN_NO_DISPLAY_TIMING") &&
		(!vk.present_wait || getenv("HALO_VULKAN_NO_PRESENT_WAIT") || getenv("HALO_VULKAN_DISPLAY_TIMING")))
	{
		extensions[extension_count++] = VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME;
		vk.display_timing = 1;
	}
	vk.low_latency2 = 0;
#ifdef VK_NV_low_latency2
	if (low_latency2)
	{
		extensions[extension_count++] = VK_NV_LOW_LATENCY_2_EXTENSION_NAME;
		vk.low_latency2 = 1;
	}
#endif
	vk.capabilities.float_atomics = 0;
	if (float_atomics && available_floats.shaderBufferFloat32AtomicAdd)
	{
		memset(&float_features, 0, sizeof(float_features));
		float_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT;
		float_features.shaderBufferFloat32AtomicAdd = VK_TRUE;
		*chain = &float_features;
		chain = &float_features.pNext;
		extensions[extension_count++] = VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME;
		vk.capabilities.float_atomics = 1;
	}
	memset(&indexing, 0, sizeof(indexing));
	indexing.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES;
	vk.capabilities.ray_queries = 0;
	/* (and the hit set's textures indexed per pixel: xgpu_vulkan_rt.c) */
	if (ray_queries && available_structures.accelerationStructure && available_queries.rayQuery &&
		available12.bufferDeviceAddress && available12.shaderSampledImageArrayNonUniformIndexing)
	{
		memset(&structures, 0, sizeof(structures));
		structures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
		structures.accelerationStructure = VK_TRUE;
		memset(&queries, 0, sizeof(queries));
		queries.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
		queries.rayQuery = VK_TRUE;
		memset(&addresses, 0, sizeof(addresses));
		addresses.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
		addresses.bufferDeviceAddress = VK_TRUE;
		indexing.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
		structures.pNext = &queries;
		queries.pNext = &addresses;
		addresses.pNext = &indexing;
		*chain = &structures;
		chain = &indexing.pNext;
		indexing_chained = 1;
		extensions[extension_count++] = VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME;
		extensions[extension_count++] = VK_KHR_RAY_QUERY_EXTENSION_NAME;
		extensions[extension_count++] = VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME;
		vk.capabilities.ray_queries = 1;
		vk.capabilities.ray_tracing_position_fetch = 0;
#ifdef VK_KHR_ray_tracing_position_fetch
		if (position_fetch && available_pos_fetch.rayTracingPositionFetch)
		{
			memset(&pos_fetch_features, 0, sizeof(pos_fetch_features));
			pos_fetch_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_POSITION_FETCH_FEATURES_KHR;
			pos_fetch_features.rayTracingPositionFetch = VK_TRUE;
			*chain = &pos_fetch_features;
			chain = &pos_fetch_features.pNext;
			extensions[extension_count++] = VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME;
			vk.capabilities.ray_tracing_position_fetch = 1;
		}
#endif
		vk.capabilities.ray_tracing_ser = 0;
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
		if (ray_tracing_ser && available_rt_pipeline.rayTracingPipeline &&
			available_rt_pipeline.rayTracingPipelineTraceRaysIndirect &&
			available_ser.rayTracingInvocationReorder)
		{
			/* VK_NV_ray_tracing_invocation_reorder is exposed on Turing/Ampere as a software
			 * no-op (reorderingHint == NONE_NV), where the 3-role SBT RT pipeline is slower
			 * than the inline RayQuery compute wavefront. Only enable by default when actual
			 * hardware SER reordering is supported (Ada RTX 40 / Blackwell RTX 50); HALO_PT_SER=1
			 * forces SER on for benchmarking. */
			VkPhysicalDeviceRayTracingInvocationReorderPropertiesNV ser_properties;
			VkPhysicalDeviceProperties2 ser_props2;
			int ser_forced = ser_env && strcmp(ser_env, "1") == 0;

			memset(&ser_properties, 0, sizeof(ser_properties));
			ser_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_PROPERTIES_NV;
			memset(&ser_props2, 0, sizeof(ser_props2));
			ser_props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
			ser_props2.pNext = &ser_properties;
			vkGetPhysicalDeviceProperties2(vk.physical, &ser_props2);
			if (ser_properties.rayTracingInvocationReorderReorderingHint ==
				VK_RAY_TRACING_INVOCATION_REORDER_MODE_REORDER_NV || ser_forced)
			{
				memset(&rt_pipeline_features, 0, sizeof(rt_pipeline_features));
				rt_pipeline_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
				rt_pipeline_features.rayTracingPipeline = VK_TRUE;
				rt_pipeline_features.rayTracingPipelineTraceRaysIndirect = VK_TRUE;
				memset(&ser_features, 0, sizeof(ser_features));
				ser_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_NV;
				ser_features.rayTracingInvocationReorder = VK_TRUE;
				*chain = &rt_pipeline_features;
				rt_pipeline_features.pNext = &ser_features;
				chain = &ser_features.pNext;
				extensions[extension_count++] = VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME;
				extensions[extension_count++] = VK_NV_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME;
				vk.capabilities.ray_tracing_ser = 1;
			}
			else
			{
				host_logf(HOST_LOG_INFO,
					"vulkan: skipping software-emulated SER (reorderingHint=%d); using compute wavefront (HALO_PT_SER=1 to override)",
					(int)ser_properties.rayTracingInvocationReorderReorderingHint);
			}
		}
#endif
		vk.micromaps = 0;
		if (micromaps && available_micromaps.micromap)
		{
			memset(&micromap_features, 0, sizeof(micromap_features));
			micromap_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT;
			micromap_features.micromap = VK_TRUE;
			*chain = &micromap_features;
			chain = &micromap_features.pNext;
			extensions[extension_count++] = VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME;
			vk.micromaps = 1;
		}
	}
	/* (bindless UPDATE_AFTER_BIND descriptor indexing for RT hit textures: DX8-3) */
	vk.update_after_bind = 0;
	{
		const char *bindless_env = getenv("HALO_VK_BINDLESS");

		if (available12.descriptorBindingSampledImageUpdateAfterBind &&
			available12.descriptorBindingPartiallyBound &&
			available12.runtimeDescriptorArray &&
			(!bindless_env || strcmp(bindless_env, "0") != 0))
		{
			indexing.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
			indexing.descriptorBindingPartiallyBound = VK_TRUE;
			indexing.runtimeDescriptorArray = VK_TRUE;
			if (!indexing_chained)
			{
				*chain = &indexing;
				chain = &indexing.pNext;
				indexing_chained = 1;
			}
			vk.update_after_bind = 1;
			host_logf(HOST_LOG_INFO, "vulkan: bindless update-after-bind descriptors enabled");
		}
	}
	/* Enable Vulkan 1.2 shaderFloat16 on all devices that support it (used by wavefront PT
	kernels for reduced VGPR pressure; FSR 4 also requests shaderInt8 in the same struct). */
	memset(&fsr4_float16, 0, sizeof(fsr4_float16));
	fsr4_float16.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES;
	fsr4_float16.shaderFloat16 = available12.shaderFloat16;
	fsr4_float16.shaderInt8 = fsr4 ? available12.shaderInt8 : VK_FALSE;
	if (fsr4_float16.shaderFloat16 || fsr4_float16.shaderInt8)
	{
		*chain = &fsr4_float16;
		chain = &fsr4_float16.pNext;
	}
	/* (display.temporal_aa "fsr" by AMD's FSR 4: above, "fsr4") */
	if (fsr4)
	{
		features.features.shaderInt16 = available.features.shaderInt16;
		features.features.shaderInt64 = available.features.shaderInt64;
		memset(&fsr4_storage16, 0, sizeof(fsr4_storage16));
		fsr4_storage16.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES;
		fsr4_storage16.storageBuffer16BitAccess = available11.storageBuffer16BitAccess;
		fsr4_storage16.uniformAndStorageBuffer16BitAccess = available11.uniformAndStorageBuffer16BitAccess;
		fsr4_storage16.storagePushConstant16 = available11.storagePushConstant16;
		memset(&fsr4_storage8, 0, sizeof(fsr4_storage8));
		fsr4_storage8.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES;
		fsr4_storage8.storageBuffer8BitAccess = available12.storageBuffer8BitAccess;
		fsr4_storage8.uniformAndStorageBuffer8BitAccess = available12.uniformAndStorageBuffer8BitAccess;
		fsr4_storage8.storagePushConstant8 = available12.storagePushConstant8;
		memset(&fsr4_dot, 0, sizeof(fsr4_dot));
		fsr4_dot.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES;
		fsr4_dot.shaderIntegerDotProduct = available13.shaderIntegerDotProduct;
		memset(&fsr4_subgroups, 0, sizeof(fsr4_subgroups));
		fsr4_subgroups.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
		fsr4_subgroups.subgroupSizeControl = available13.subgroupSizeControl;
		fsr4_subgroups.computeFullSubgroups = available13.computeFullSubgroups;
		memset(&fsr4_memory_model, 0, sizeof(fsr4_memory_model));
		fsr4_memory_model.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES;
		fsr4_memory_model.vulkanMemoryModel = available12.vulkanMemoryModel;
		fsr4_memory_model.vulkanMemoryModelDeviceScope = available12.vulkanMemoryModelDeviceScope;
		memset(&fsr4_subgroup_types, 0, sizeof(fsr4_subgroup_types));
		fsr4_subgroup_types.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_EXTENDED_TYPES_FEATURES;
		fsr4_subgroup_types.shaderSubgroupExtendedTypes = available12.shaderSubgroupExtendedTypes;
		/* (AMD's backend's barriers of a depth with a stencil name its depth
		alone; its descriptor set layouts' bindings are partially bound) */
		memset(&fsr4_layouts, 0, sizeof(fsr4_layouts));
		fsr4_layouts.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES;
		fsr4_layouts.separateDepthStencilLayouts = available12.separateDepthStencilLayouts;
		fsr4_subgroup_types.pNext = &fsr4_layouts;
		fsr4_storage16.pNext = &fsr4_storage8;
		fsr4_storage8.pNext = &fsr4_dot;
		fsr4_dot.pNext = &fsr4_subgroups;
		fsr4_subgroups.pNext = &fsr4_memory_model;
		fsr4_memory_model.pNext = &fsr4_subgroup_types;
		*chain = &fsr4_storage16;
		chain = &fsr4_layouts.pNext;
		/* (the descriptor indexing the ray queries' hit set asks for, where
		they are on, and partial binding with it; else that alone) */
		if (indexing_chained)
		{
			if (available12.descriptorBindingPartiallyBound)
				indexing.descriptorBindingPartiallyBound = VK_TRUE;
		}
		else
		{
			indexing.descriptorBindingPartiallyBound = available12.descriptorBindingPartiallyBound;
			*chain = &indexing;
			chain = &indexing.pNext;
			indexing_chained = 1;
		}
		if (fsr4_derivatives_have)
		{
			fsr4_derivatives = available_derivatives;
			fsr4_derivatives.pNext = NULL;
			*chain = &fsr4_derivatives;
			chain = &fsr4_derivatives.pNext;
			extensions[extension_count++] = VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME;
		}
		if (fsr4_coherent_have && available_coherent.deviceCoherentMemory)
		{
			fsr4_coherent = available_coherent;
			fsr4_coherent.pNext = NULL;
			*chain = &fsr4_coherent;
			chain = &fsr4_coherent.pNext;
			extensions[extension_count++] = VK_AMD_DEVICE_COHERENT_MEMORY_EXTENSION_NAME;
		}
		if (fsr4_matrix_have && available_matrix.cooperativeMatrix)
		{
			fsr4_matrix = available_matrix;
			fsr4_matrix.pNext = NULL;
			*chain = &fsr4_matrix;
			chain = &fsr4_matrix.pNext;
			extensions[extension_count++] = VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME;
			/* (its conversions: the bridge is told of them, as its probe does) */
			if (fsr4_maintenance_have && available_maintenance.cooperativeMatrixConversions)
			{
				fsr4_maintenance = available_maintenance;
				fsr4_maintenance.pNext = NULL;
				*chain = &fsr4_maintenance;
				chain = &fsr4_maintenance.pNext;
				extensions[extension_count++] = VK_EXT_COOPERATIVE_MATRIX_MAINTENANCE_1_EXTENSION_NAME;
				fsr4_conversions = 1;
			}
		}
		if (fsr4_float8_have && available_float8.shaderFloat8)
		{
			fsr4_float8 = available_float8;
			fsr4_float8.pNext = NULL;
			*chain = &fsr4_float8;
			chain = &fsr4_float8.pNext;
			extensions[extension_count++] = VK_EXT_SHADER_FLOAT8_EXTENSION_NAME;
		}
		host_logf(HOST_LOG_INFO, "vulkan: AMD's FSR 4 DLLs found: the device made with the features it uses");
	}
	else if (vk.properties.vendorID == 0x1002u && vk.properties.apiVersion >= VK_API_VERSION_1_3 &&
		available13.subgroupSizeControl)
	{
		memset(&fsr4_subgroups, 0, sizeof(fsr4_subgroups));
		fsr4_subgroups.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
		fsr4_subgroups.subgroupSizeControl = VK_TRUE;
		*chain = &fsr4_subgroups;
		chain = &fsr4_subgroups.pNext;
	}
	vk.fsr4_dot = fsr4 && available13.shaderIntegerDotProduct && available12.shaderFloat16;
	vk.fsr4_conversions = fsr4_conversions;
	/* (HALO_VK_PIPELINE_STATS: pipeline_stats_log) */
	memset(&executable_info, 0, sizeof(executable_info));
	executable_info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR;
	if (getenv("HALO_VK_PIPELINE_STATS") && device_has_extension(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME))
	{
		executable_info.pipelineExecutableInfo = VK_TRUE;
		*chain = &executable_info;
		chain = &executable_info.pNext;
		extensions[extension_count++] = VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME;
		pipeline_stats_enable();
	}
#ifdef VK_KHR_performance_query
	/* (HALO_VK_PERF_QUERY: per-kernel hardware performance counters) */
	memset(&perf_query_features, 0, sizeof(perf_query_features));
	perf_query_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PERFORMANCE_QUERY_FEATURES_KHR;
	if (perf_query_wanted && available_perf_query.performanceCounterQueryPools && extension_count < 64)
	{
		perf_query_features.performanceCounterQueryPools = VK_TRUE;
		*chain = &perf_query_features;
		chain = &perf_query_features.pNext;
		extensions[extension_count++] = VK_KHR_PERFORMANCE_QUERY_EXTENSION_NAME;
		pq_enable(perf_query_env);
	}
	else if (perf_query_requested)
	{
		host_logf(HOST_LOG_WARN, "vulkan: perf_query: disabled (%s)",
			!perf_query_wanted ? "VK_KHR_performance_query not supported" :
			!available_perf_query.performanceCounterQueryPools ? "performanceCounterQueryPools feature unsupported" :
			"device extension list full");
	}
#endif
#ifdef VK_EXT_external_memory_host
	if (external_memory_host && extension_count < 64)
		extensions[extension_count++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
	else
		external_memory_host = 0;
#endif
	vk.conditional_rendering = 0;
#ifdef VK_EXT_conditional_rendering
	if (conditional_rendering && available_cond.conditionalRendering && extension_count < 64)
	{
		memset(&cond_features, 0, sizeof(cond_features));
		cond_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT;
		cond_features.conditionalRendering = VK_TRUE;
		*chain = &cond_features;
		chain = &cond_features.pNext;
		extensions[extension_count++] = VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME;
		vk.conditional_rendering = 1;
	}
#endif
	vk.has_gpl = 0;
	vk.gpl_independent_interp = 0;
#if defined(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) && defined(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)
	if (gpl_wanted && available_gpl.graphicsPipelineLibrary && extension_count + 2 <= 64)
	{
		VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT gpl_props;
		VkPhysicalDeviceProperties2 props2;

		memset(&gpl_props, 0, sizeof(gpl_props));
		memset(&props2, 0, sizeof(props2));
		gpl_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT;
		props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		props2.pNext = &gpl_props;
		vkGetPhysicalDeviceProperties2(vk.physical, &props2);
		if (gpl_props.graphicsPipelineLibraryFastLinking)
		{
			memset(&gpl_features, 0, sizeof(gpl_features));
			gpl_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT;
			gpl_features.graphicsPipelineLibrary = VK_TRUE;
			*chain = &gpl_features;
			chain = &gpl_features.pNext;
			extensions[extension_count++] = VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME;
			extensions[extension_count++] = VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME;
			vk.has_gpl = 1;
			vk.gpl_independent_interp = gpl_props.graphicsPipelineLibraryIndependentInterpolationDecoration != 0;
		}
	}
#endif
	/* (display.temporal_aa "dlss": the device's extensions NGX asks for, and
	buffer addresses, which it uses; nothing of it without its module) */
	if (dlss)
	{
		extension_count = xgpu_vulkan_dlss_device_extensions(vk.instance, vk.physical, vkGetInstanceProcAddr, extensions,
			extension_count, 64, device_has_extension);
		if (!vk.capabilities.ray_queries && available12.bufferDeviceAddress)
		{
			memset(&addresses, 0, sizeof(addresses));
			addresses.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
			addresses.bufferDeviceAddress = VK_TRUE;
			*chain = &addresses;
			chain = &addresses.pNext;
		}
	}

	memset(queues, 0, sizeof(queues));
	queues[0].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queues[0].queueFamilyIndex = vk.queue_family;
	queues[0].queueCount = 1;
	queues[0].pQueuePriorities = &priority;
	if (vk.async_family != UINT32_MAX && vk.async_family != vk.queue_family)
	{
		queues[1].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
		queues[1].queueFamilyIndex = vk.async_family;
		queues[1].queueCount = 1;
		queues[1].pQueuePriorities = &priority;
		queue_count = 2;
	}
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	info.pNext = &features;
	info.queueCreateInfoCount = queue_count;
	info.pQueueCreateInfos = queues;
	info.enabledExtensionCount = extension_count;
	info.ppEnabledExtensionNames = extensions;
	if (!check(options->create_device ?
		options->create_device(vkGetInstanceProcAddr, vk.physical, &info, NULL, &vk.device) :
		vkCreateDevice(vk.physical, &info, NULL, &vk.device), "vkCreateDevice"))
		return 0;
#define LOAD(name) name = (PFN_##name)vkGetDeviceProcAddr(vk.device, #name);
	DEVICE_FUNCTIONS(LOAD)
	if (vk.surface || vk.surface_create)
	{
		SWAPCHAIN_FUNCTIONS(LOAD)
	}
	if (vk.hdr_metadata)
		LOAD(vkSetHdrMetadataEXT)
#ifdef VK_NV_low_latency2
	if (vk.low_latency2)
	{
		LOAD(vkSetLatencySleepModeNV)
		LOAD(vkLatencySleepNV)
		LOAD(vkSetLatencyMarkerNV)
		if (!vkSetLatencySleepModeNV || !vkLatencySleepNV || !vkSetLatencyMarkerNV)
			vk.low_latency2 = 0;
	}
#endif
	vkGetImageMemoryRequirements2_fn = (PFN_vkGetImageMemoryRequirements2)vkGetDeviceProcAddr(vk.device,
		"vkGetImageMemoryRequirements2");
#ifdef VK_EXT_external_memory_host
	vkGetMemoryHostPointerPropertiesEXT = NULL;
	if (external_memory_host)
	{
		LOAD(vkGetMemoryHostPointerPropertiesEXT)
		if (vkGetMemoryHostPointerPropertiesEXT)
		{
			VkPhysicalDeviceExternalMemoryHostPropertiesEXT host_props;
			VkPhysicalDeviceProperties2 props2;

			memset(&host_props, 0, sizeof(host_props));
			memset(&props2, 0, sizeof(props2));
			host_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT;
			props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
			props2.pNext = &host_props;
			vkGetPhysicalDeviceProperties2(vk.physical, &props2);
			if (host_props.minImportedHostPointerAlignment &&
				(host_props.minImportedHostPointerAlignment & (host_props.minImportedHostPointerAlignment - 1)) == 0)
			{
				vk.external_memory_host = 1;
				vk.host_pointer_alignment = host_props.minImportedHostPointerAlignment;
			}
		}
	}
#endif
#ifdef VK_EXT_conditional_rendering
	vkCmdBeginConditionalRenderingEXT = NULL;
	vkCmdEndConditionalRenderingEXT = NULL;
	if (vk.conditional_rendering)
	{
		LOAD(vkCmdBeginConditionalRenderingEXT)
		LOAD(vkCmdEndConditionalRenderingEXT)
		if (!vkCmdBeginConditionalRenderingEXT || !vkCmdEndConditionalRenderingEXT || !vkCmdCopyQueryPoolResults)
			vk.conditional_rendering = 0;
	}
#endif
#undef LOAD
	pipeline_stats_load();
	pq_load();
	if (vk.has_gpl)
		host_logf(HOST_LOG_INFO, "vulkan: graphics pipeline library (VK_EXT_graphics_pipeline_library) active (fast-linking)");
#if defined(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) && defined(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)
	else if (gpl_amdvlk && (!gpl_env || !*gpl_env))
		host_logf(HOST_LOG_INFO, "vulkan: graphics pipeline library (VK_EXT_graphics_pipeline_library) disabled on AMDVLK (HALO_VULKAN_GPL=1 to override)");
#endif
	if (vk.conditional_rendering)
		host_logf(HOST_LOG_INFO, "vulkan: hardware occlusion predication (VK_EXT_conditional_rendering) active");
	vk.push_textures = push_descriptors && vkCmdPushDescriptorSetKHR != NULL;
	vk.prefer_wave32 = 0;
	if (vk.properties.vendorID == 0x1002u && vk.properties.apiVersion >= VK_API_VERSION_1_3 &&
		available13.subgroupSizeControl)
	{
		const char *w32 = getenv("HALO_VK_WAVE32");

		if (!w32 || !*w32 || strcmp(w32, "0") != 0)
		{
			VkPhysicalDeviceSubgroupSizeControlProperties sg_props;
			VkPhysicalDeviceProperties2 props2;

			memset(&sg_props, 0, sizeof(sg_props));
			memset(&props2, 0, sizeof(props2));
			sg_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES;
			props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
			props2.pNext = &sg_props;
			vkGetPhysicalDeviceProperties2(vk.physical, &props2);
			if (sg_props.minSubgroupSize <= 32u && sg_props.maxSubgroupSize >= 32u &&
				(sg_props.requiredSubgroupSizeStages & VK_SHADER_STAGE_COMPUTE_BIT) != 0u)
			{
				vk.prefer_wave32 = 1;
				host_logf(HOST_LOG_INFO, "vulkan: AMD RDNA Wave32 subgroup size control enabled for divergent RT kernels");
			}
		}
	}
	vkGetDeviceQueue(vk.device, vk.queue_family, 0, &vk.queue);
	vk.async_queue = VK_NULL_HANDLE;
	if (queue_count == 2)
	{
		VkSemaphoreTypeCreateInfo async_sem_type;
		VkSemaphoreCreateInfo async_sem;
		VkCommandPoolCreateInfo async_pool;
		VkCommandBufferAllocateInfo async_alloc;
		uint32_t async_idx;
		int async_ok = 1;

		vkGetDeviceQueue(vk.device, vk.async_family, 0, &vk.async_queue);
		memset(&async_sem_type, 0, sizeof(async_sem_type));
		async_sem_type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
		async_sem_type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
		async_sem_type.initialValue = 0;
		memset(&async_sem, 0, sizeof(async_sem));
		async_sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		async_sem.pNext = &async_sem_type;
		if (!check(vkCreateSemaphore(vk.device, &async_sem, NULL, &vk.async_timeline), "vkCreateSemaphore(async)"))
			async_ok = 0;
		memset(&async_pool, 0, sizeof(async_pool));
		async_pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
		async_pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
		async_pool.queueFamilyIndex = vk.async_family;
		for (async_idx = 0; async_ok && async_idx < SLOTS; async_idx++)
		{
			if (!check(vkCreateCommandPool(vk.device, &async_pool, NULL, &vk.async_pools[async_idx]),
				"vkCreateCommandPool(async)"))
			{
				async_ok = 0;
				break;
			}
			memset(&async_alloc, 0, sizeof(async_alloc));
			async_alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
			async_alloc.commandPool = vk.async_pools[async_idx];
			async_alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
			async_alloc.commandBufferCount = 1;
			if (!check(vkAllocateCommandBuffers(vk.device, &async_alloc, &vk.async_cmds[async_idx]),
				"vkAllocateCommandBuffers(async)"))
			{
				async_ok = 0;
				break;
			}
			vk.async_serials[async_idx] = 0;
			vk.async_graphics_serials[async_idx] = 0;
		}
		if (async_ok)
		{
			vk.async_serial = 0;
			vk.async_completed = 0;
			vk.async_slot = 0;
			vk.async_wait_serial = 0;
			vk.async_wait_stage = 0;
			host_logf(HOST_LOG_INFO, "vulkan: async compute queue ready (family %u, %u slots)",
				vk.async_family, (unsigned)SLOTS);
		}
		else
		{
			host_logf(HOST_LOG_WARN, "vulkan: async compute setup failed; falling back to graphics queue");
			async_compute_destroy();
		}
	}
	if (vk.capabilities.ray_queries)
	{
		VkPhysicalDeviceAccelerationStructurePropertiesKHR structure_properties;
		VkPhysicalDeviceProperties2 properties;
		VkPhysicalDeviceOpacityMicromapPropertiesEXT micromap_properties;
#ifdef VK_KHR_ray_tracing_pipeline
		VkPhysicalDeviceRayTracingPipelinePropertiesKHR rt_pipeline_properties;
#endif
		struct xgpu_vulkan_rt_device device;
		void **prop_tail;

		memset(&structure_properties, 0, sizeof(structure_properties));
		structure_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
		memset(&micromap_properties, 0, sizeof(micromap_properties));
		micromap_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_PROPERTIES_EXT;
		prop_tail = &structure_properties.pNext;
		if (vk.micromaps)
		{
			*prop_tail = &micromap_properties;
			prop_tail = &micromap_properties.pNext;
		}
#ifdef VK_KHR_ray_tracing_pipeline
		memset(&rt_pipeline_properties, 0, sizeof(rt_pipeline_properties));
		rt_pipeline_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR;
		if (vk.capabilities.ray_tracing_ser)
		{
			*prop_tail = &rt_pipeline_properties;
			prop_tail = &rt_pipeline_properties.pNext;
		}
#endif
		memset(&properties, 0, sizeof(properties));
		properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		properties.pNext = &structure_properties;
		vkGetPhysicalDeviceProperties2(vk.physical, &properties);
#ifdef VK_KHR_ray_tracing_pipeline
		if (vk.capabilities.ray_tracing_ser)
		{
			vk.ser_handle_size = rt_pipeline_properties.shaderGroupHandleSize;
			vk.ser_base_align = rt_pipeline_properties.shaderGroupBaseAlignment;
			vk.ser_handle_align = rt_pipeline_properties.shaderGroupHandleAlignment;
			if (!vk.ser_handle_size || !vk.ser_base_align || !vk.ser_handle_align)
				vk.capabilities.ray_tracing_ser = 0;
			else
				host_logf(HOST_LOG_INFO, "vulkan: NVIDIA Hardware SER enabled (handle %u, align %u/%u)",
					vk.ser_handle_size, vk.ser_handle_align, vk.ser_base_align);
		}
#endif
		memset(&device, 0, sizeof(device));
		device.device = vk.device;
		device.get_device_proc_addr = vkGetDeviceProcAddr;
		device.memory = vk.memory_properties;
		device.scratch_alignment = structure_properties.minAccelerationStructureScratchOffsetAlignment;
		device.micromaps = vk.micromaps;
		device.micromap_levels = micromap_properties.maxOpacity4StateSubdivisionLevel;
		device.timestamp_period = vk.capabilities.gpu_timestamps ? vk.properties.limits.timestampPeriod : 0.0f;
#ifdef VK_KHR_ray_tracing_pipeline
		device.stages = vk.capabilities.ray_tracing_ser
			? (VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR |
				VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR)
			: 0;
#endif
		vk.capabilities.ray_queries = xgpu_vulkan_rt_create(&device);
		/* (the render geometry's budget by the GPU's class: a discrete
		card's by its memory, an integrated one's, which shares the
		system's, smaller; the Steam Deck's class the least) */
		if (vk.capabilities.ray_queries)
		{
			VkDeviceSize local = 0;
			uint32_t heap;
			int discrete = vk.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;

			for (heap = 0; heap < vk.memory_properties.memoryHeapCount; heap++)
			{
				if (vk.memory_properties.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
					local += vk.memory_properties.memoryHeaps[heap].size;
			}
			if (discrete)
				vk.capabilities.rt_budget = local >= ((VkDeviceSize)12 << 30) ? 512 : local >= ((VkDeviceSize)6 << 30) ?
					256 : 128;
			else
				vk.capabilities.rt_budget = local >= ((VkDeviceSize)8 << 30) ? 256 : local >= ((VkDeviceSize)2 << 30) ?
					128 : 64;
			/* Recommend Path Tracing by default only on discrete NVIDIA RTX
			(>= 8 GB VRAM, 7 GiB threshold for driver carveout) and select newer
			discrete AMD RDNA 3/4 cards (RX 7700/7800/7900, RX 9000, W7700+, >= 12 GB).
			Integrated GPUs (Steam Deck, Strix Halo, Snapdragon/Adreno, laptop iGPUs)
			and older cards keep the tuned integrated PT tier (half-res / quad_di /
			prebuilt ReBLUR guide) for 120+ FPS on APUs. */
			vk.capabilities.pt_recommended = 0;
			if (discrete)
			{
				char upper[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];

				gpu_device_name_upper(&vk.properties, upper, sizeof(upper));
				if (vk.properties.vendorID == 0x10DE && local >= ((VkDeviceSize)7 << 30) &&
					strstr(upper, "RTX") && !gpu_is_entry_rtx(&vk.properties))
					vk.capabilities.pt_recommended = 1;
				else if (vk.properties.vendorID == 0x1002 && local >= ((VkDeviceSize)10 << 30) &&
					(strstr(upper, "RX 90") || strstr(upper, "RX 79") || strstr(upper, "RX 78") ||
					 strstr(upper, "RX 77") || strstr(upper, "W79") || strstr(upper, "W78") ||
					 strstr(upper, "W77") || strstr(upper, "NAVI31") || strstr(upper, "NAVI32") ||
					 strstr(upper, "NAVI4") || strstr(upper, "GFX1100") || strstr(upper, "GFX1101") ||
					 strstr(upper, "GFX12")))
				{
					vk.capabilities.pt_recommended = 1;
				}
			}
			host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's budget %d MB (%s, %.1f GB device-local, pt_recommended=%d)",
				vk.capabilities.rt_budget, discrete ? "discrete" : "integrated", (double)local / 1073741824.0,
				vk.capabilities.pt_recommended);
		}
	}

	vk.capabilities.largest_target = vk.properties.limits.maxImageDimension2D;
	{
		VkSampleCountFlags counts = vk.properties.limits.framebufferColorSampleCounts &
			vk.properties.limits.framebufferDepthSampleCounts;

		vk.capabilities.samples = 1;
		while (vk.capabilities.samples < 16 && (counts & (vk.capabilities.samples * 2)))
			vk.capabilities.samples *= 2;
	}
	vk.capabilities.anisotropy = available.features.samplerAnisotropy ?
		(uint32_t)vk.properties.limits.maxSamplerAnisotropy : 1;
	vk.capabilities.block_compression = available.features.textureCompressionBC;
	vk.capabilities.astc = available.features.textureCompressionASTC_LDR && format_has(VK_FORMAT_ASTC_4x4_UNORM_BLOCK, 0,
		VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
		VK_FORMAT_FEATURE_TRANSFER_DST_BIT);
	vk.capabilities.fragment_stores = available.features.fragmentStoresAndAtomics;
	vk.capabilities.deep_sdr = format_has(VK_FORMAT_R16G16B16A16_UNORM, 0, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
		VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
		VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT |
		VK_FORMAT_FEATURE_BLIT_DST_BIT);
	vk.capabilities.rgb10a2_material = available.features.shaderStorageImageExtendedFormats &&
		available.features.shaderStorageImageWriteWithoutFormat &&
		format_has(VK_FORMAT_A2B10G10R10_UNORM_PACK32, 0,
			VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
			VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
	vk.capabilities.rgba8_material = available.features.shaderStorageImageWriteWithoutFormat &&
		format_has(VK_FORMAT_R8G8B8A8_UNORM, 0,
			VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
			VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
	vk.capabilities.r11g11b10f_material = available.features.shaderStorageImageExtendedFormats &&
		available.features.shaderStorageImageWriteWithoutFormat &&
		format_has(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 0,
			VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
			VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
	/* (Broadcom's v3dv marks each occlusion query available with a compute
	job, and the kernel cleans the GPU's caches after each: a view of lens
	flares had seventeen of each a frame. Mesa 26.2 crashes ending a pass of
	secondary command buffers with such a query in it, HALO_VULKAN_DISCARDS's
	passes. HALO_VULKAN_VISIBILITY=queries or shader: whatever the GPU) */
	{
		const char *visibility = getenv("HALO_VULKAN_VISIBILITY");

		vk.capabilities.shader_visibility = vk.capabilities.fragment_stores &&
			(visibility && *visibility ? !strcmp(visibility, "shader") : vk.properties.vendorID == 0x14e4);
	}
	/* (the front end makes no alpha test that no texel fails, the same
	pixels by a shader that cannot discard: a GPU whose early depth test is
	not made for a shader that may, Broadcom's V3D, shaded a campaign view a
	third longer with the tests. An alpha-tested model's depth drawn first
	is for who asks: a few of its pixels can differ, d3d8_device.c's "a
	cut-out's depth first". HALO_VULKAN_ALPHA_TEST_DROP=0: the game's tests;
	HALO_VULKAN_CUTOUT_PREPASS=1) */
	{
		const char *drop = getenv("HALO_VULKAN_ALPHA_TEST_DROP"), *prepass = getenv("HALO_VULKAN_CUTOUT_PREPASS");

		vk.capabilities.alpha_test_drop = !(drop && *drop) || atoi(drop) != 0;
		vk.capabilities.cutout_prepass = prepass && *prepass && atoi(prepass) != 0;
	}
	/* (what draws the same pixels with less work on any GPU, on unless
	switched off: a dynamic light's and a shadow's draws over the level
	scissored to where they can change pixels, d3d8_device.c's "the draws'
	bounds"; a barrier that names the vertex stages only after a write they
	can read, AFTER_IMAGE_STAGES; "the transfers a pass waits for".
	HALO_VULKAN_DRAW_BOUNDS, HALO_VULKAN_NARROW_BARRIERS,
	HALO_VULKAN_PASS_TRANSFERS =0.
	And what answers Broadcom's V3D and its drivers, on there alone: a pass
	kept to the part of its target it covers, pass_clear_end (a tile-based
	GPU's cost; rectangles cleared in place of the pass's one clear
	elsewhere); "memory of its own" (the kernel's driver's jobs waiting by
	the block of memory); the render thread told of a frame's completion,
	xgpu_vulkan_completion_notify. HALO_VULKAN_CLEAR_ALONE,
	HALO_VULKAN_OWN_MEMORY =0 or =1: whatever the GPU.
	The render thread told of the frames' completion on every GPU (unless
	HALO_VULKAN_FENCE_WAIT=1): where it waited for the oldest frame's fence
	whenever it had played what was committed, the frames the game committed
	meanwhile waited with it, and the game, its frames in flight unretired,
	waited for the render thread to play them after the GPU was done (an
	RTX 4090 at 4K uncapped, the a30 stress fight: 2.3% of its frames over
	4.17 ms, the game waiting about 2 ms with the render thread playing the
	two frames it had been held from) */
	{
		const char *alone = getenv("HALO_VULKAN_CLEAR_ALONE"), *bounds = getenv("HALO_VULKAN_DRAW_BOUNDS");
		const char *narrow = getenv("HALO_VULKAN_NARROW_BARRIERS"), *pass_transfers = getenv("HALO_VULKAN_PASS_TRANSFERS");
		const char *own_memory = getenv("HALO_VULKAN_OWN_MEMORY"), *fence_wait = getenv("HALO_VULKAN_FENCE_WAIT");
		const char *direct_write = getenv("HALO_VK_DIRECT_BUFFER_WRITE");
		int v3d = vk.properties.vendorID == 0x14e4;

		vk.capabilities.clear_alone = alone && *alone ? atoi(alone) != 0 : v3d;
		vk.capabilities.draw_bounds = !(bounds && *bounds) || atoi(bounds) != 0;
		vk.narrow_barriers = !(narrow && *narrow) || atoi(narrow) != 0;
		vk.no_resolve_light = getenv("HALO_VULKAN_RESOLVE_LIGHT") && !atoi(getenv("HALO_VULKAN_RESOLVE_LIGHT"));
		vk.pass_transfers = !(pass_transfers && *pass_transfers) || atoi(pass_transfers) != 0;
		vk.own_memory = own_memory && *own_memory ? atoi(own_memory) != 0 : v3d;
		vk.capabilities.completion_told = !(fence_wait && *fence_wait) || atoi(fence_wait) == 0;
		vk.no_direct_buffer_write = direct_write && *direct_write && !atoi(direct_write);
	}
	/* (bar memory: the ring and the mirror's segments, which the CPU writes
and the GPU reads every frame (and the ray-traced scene's such buffers,
xgpu_vulkan_bar_type), in the device's own memory where the CPU can
write all of it, a heap larger than the old 256 MB window, and where the
host's memory isn't the device's already (not an integrated GPU).
debug.vulkan_bar_uploads, on by default; off, neither) */
	vk.bar_type = -1;
	vk.ring_size = RING_SIZE_DEFAULT;
	vk.uma = vk.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
	if (options->bar_uploads)
	{
		int host = memory_type(~0u, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
		uint32_t index;

		/* (not on an integrated GPU, whose "device" memory is the host's own:
		omarchy's Radeon 8060S measured no faster with it, a little slower
		(1% low 122 against 131 fps), and the Steam Deck's is a small carve-out
		the textures need; RADV lists the host's GTT type first, so the test
		below on the first host type does not catch it) */
		int integrated = vk.uma;

		vk.bar_uploads = integrated ? 0 : BAR_RING | BAR_MIRROR;
		for (index = 0; vk.bar_uploads && host >= 0 && index < vk.memory_properties.memoryTypeCount; index++)
		{
			const VkMemoryType *type = &vk.memory_properties.memoryTypes[index];
			VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
				VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

			if (vk.memory_properties.memoryTypes[host].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
				break;
			if ((type->propertyFlags & wanted) == wanted &&
				vk.memory_properties.memoryHeaps[type->heapIndex].size > BAR_HEAP_LEAST)
			{
				vk.bar_type = (int)index;
				break;
			}
		}
		vk.memory_budget = vk.bar_type >= 0 && vkGetPhysicalDeviceMemoryProperties2 &&
			device_has_extension(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
		if (vk.bar_type >= 0)
		{
			VkDeviceSize bar_heap_size = vk.memory_properties.memoryHeaps[
				vk.memory_properties.memoryTypes[vk.bar_type].heapIndex].size;

			if ((vk.bar_uploads & BAR_RING) && bar_heap_size >= RING_REBAR_HEAP_LEAST)
				vk.ring_size = RING_SIZE_REBAR;
			host_logf(HOST_LOG_INFO, "vulkan: bar memory (type %d, heap of %llu MB, ring %u MB) for the%s%s%s",
				vk.bar_type, (unsigned long long)(bar_heap_size >> 20), vk.ring_size >> 20,
				vk.bar_uploads & BAR_RING ? " ring" : "", vk.bar_uploads == (BAR_RING | BAR_MIRROR) ? " and the" : "",
				vk.bar_uploads & BAR_MIRROR ? " mirror" : "");
		}
		else
			host_logf(HOST_LOG_INFO, "vulkan: no bar memory used (%s)", integrated ? "an integrated GPU" :
				host >= 0 && (vk.memory_properties.memoryTypes[host].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ?
				"the host's memory is the device's" : "none larger than 384 MB");
	}
	/* Zero-copy direct-mapped dynamic buffers (XGPU_VULKAN_BUFFER_DYNAMIC_DIRECT):
	   detect DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT memory whose backing heap
	   is >= 256 MiB on integrated UMA GPUs (Strix Halo 80 GB, Steam Deck/Frame,
	   Android UMA) or >= 1 GiB on discrete ReBAR GPUs (RTX 4090 24 GB), cleanly
	   excluding legacy 256 MiB non-ReBAR BAR windows. HALO_VULKAN_DIRECT_UPLOAD=0
	   disables it and falls back cleanly to staging. */
	vk.direct_upload_type = -1;
	vk.direct_upload_heap = 0;
	{
		const char *direct_env = getenv("HALO_VULKAN_DIRECT_UPLOAD");
		const char *stats_env = getenv("HALO_VULKAN_STATS");

		vk.direct_upload_disabled = direct_env && *direct_env && !strcmp(direct_env, "0");
		vk.direct_stats_env = (options->statistics != 0) || (stats_env && *stats_env && strcmp(stats_env, "0") != 0);
		if (!vk.direct_upload_disabled)
		{
			const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
				VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
			const VkDeviceSize min_heap = vk.uma ? DIRECT_UPLOAD_UMA_HEAP_LEAST : DIRECT_UPLOAD_REBAR_HEAP_LEAST;
			int pass, best = -1;
			VkDeviceSize best_heap = 0;

			/* Pass 0 avoids AMD's device-uncached type bit (0x80); pass 1 accepts any match. */
			for (pass = 0; pass < 2 && best < 0; pass++)
			{
				uint32_t index;

				for (index = 0; index < vk.memory_properties.memoryTypeCount; index++)
				{
					const VkMemoryType *type = &vk.memory_properties.memoryTypes[index];
					VkDeviceSize heap_size;

					if ((type->propertyFlags & wanted) != wanted)
						continue;
					if (pass == 0 && (type->propertyFlags & 0x00000080u))
						continue;
					if (type->heapIndex >= vk.memory_properties.memoryHeapCount)
						continue;
					heap_size = vk.memory_properties.memoryHeaps[type->heapIndex].size;
					if (heap_size < min_heap)
						continue;
					if (best < 0 || heap_size > best_heap)
					{
						best = (int)index;
						best_heap = heap_size;
					}
				}
			}
			if (best >= 0)
			{
				vk.direct_upload_type = best;
				vk.direct_upload_heap = best_heap;
				if (!vk.memory_budget && vkGetPhysicalDeviceMemoryProperties2 &&
					device_has_extension(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME))
					vk.memory_budget = 1;
				host_logf(HOST_LOG_INFO, "vulkan: zero-copy direct-mapped dynamic buffers active (heap %llu MB, %s)",
					(unsigned long long)(vk.direct_upload_heap >> 20), vk.uma ? "integrated" : "ReBAR");
			}
			else
			{
				host_logf(HOST_LOG_INFO, "vulkan: zero-copy direct-mapped dynamic buffers unavailable (fallback to staging)");
			}
		}
		else
		{
			host_logf(HOST_LOG_INFO, "vulkan: zero-copy direct-mapped dynamic buffers disabled (HALO_VULKAN_DIRECT_UPLOAD=0)");
		}
	}
	vk.capabilities.scaled_shorts = format_has(VK_FORMAT_R16G16_SSCALED, 1, VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) &&
		format_has(VK_FORMAT_R16G16B16_SSCALED, 1, VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) &&
		format_has(VK_FORMAT_R16G16B16A16_SSCALED, 1, VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) &&
		format_has(VK_FORMAT_R16_SSCALED, 1, VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
	{
		VkPhysicalDeviceVulkan11Properties properties11;
		VkPhysicalDeviceVulkan12Properties properties12;
		VkPhysicalDeviceProperties2 properties;

		memset(&properties11, 0, sizeof(properties11));
		memset(&properties12, 0, sizeof(properties12));
		memset(&properties, 0, sizeof(properties));
		properties11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES;
		properties12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES;
		properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		properties.pNext = &properties11;
		properties11.pNext = &properties12;
		vkGetPhysicalDeviceProperties2(vk.physical, &properties);
		vk.capabilities.multiview_views = available11.multiview ? properties11.maxMultiviewViewCount : 0;
		vk.capabilities.subgroups = (properties11.subgroupSupportedStages & VK_SHADER_STAGE_FRAGMENT_BIT) &&
			(properties11.subgroupSupportedOperations & VK_SUBGROUP_FEATURE_ARITHMETIC_BIT) &&
			!getenv("HALO_VULKAN_NO_SUBGROUPS");
		vk.nvidia = properties12.driverID == VK_DRIVER_ID_NVIDIA_PROPRIETARY;
		/* (Mesa's ray-query lowering: RADV 26.3.1 radv_nir_lower_ray_queries.c
		reads a freed initialize in lower_rq_proceed; Turnip 26.3.1's IR3 CSE
		pass dereferences a NULL dsts on the plain initialize-before-while walk
		in lt2_pt.comp, lt2_glass.comp, lt2_reflect_water.comp and
		lt2_reference.comp. Both compile cleanly with the proceed-first walk;
		other drivers keep the plain walk (NVIDIA faults on proceed-first).) */
		vk.capabilities.ray_query_proceed_first =
			properties12.driverID == VK_DRIVER_ID_MESA_RADV ||
			properties12.driverID == VK_DRIVER_ID_MESA_TURNIP;
		xgpu_vulkan_spirv_ray_query_proceed_first(vk.capabilities.ray_query_proceed_first);
		/* (the problem report's GPU line: which of the GPUs listed was
		chosen first, where the driver's long text cannot cut it off) */
		if (vk.adapter_missing[0])
			/* (#1283, #1293: the GPU Windows has that Vulkan does not list,
			and why, in place of the driver's text and Vulkan's version,
			which the line's room would cut them off by; the why before
			the name, which the room may cut instead) */
			snprintf(vk.capabilities.device, sizeof(vk.capabilities.device), "%s (GPU %u of %u); %s: %s",
				vk.properties.deviceName, vk.gpu_index, vk.gpu_count, vk.adapter_missing_why, vk.adapter_missing);
		else
			snprintf(vk.capabilities.device, sizeof(vk.capabilities.device), "%s (GPU %u of %u, Vulkan %u.%u.%u, %s%s%s)",
				vk.properties.deviceName, vk.gpu_index, vk.gpu_count, VK_API_VERSION_MAJOR(vk.properties.apiVersion),
				VK_API_VERSION_MINOR(vk.properties.apiVersion), VK_API_VERSION_PATCH(vk.properties.apiVersion),
				properties12.driverName[0] ? properties12.driverName : "driver", properties12.driverInfo[0] ? " " : "",
				properties12.driverInfo);
	}
	host_logf(HOST_LOG_INFO, "vulkan: %s (Vulkan %u.%u.%u, driver %08x)%s%s%s%s%s%s%s", vk.properties.deviceName,
		VK_API_VERSION_MAJOR(vk.properties.apiVersion), VK_API_VERSION_MINOR(vk.properties.apiVersion),
		VK_API_VERSION_PATCH(vk.properties.apiVersion), vk.properties.driverVersion,
		vk.capabilities.custom_border_colors ? ", custom border colours" : "",
		vk.capabilities.block_compression ? ", BC" : "", vk.capabilities.astc ? ", ASTC" : "",
		vk.capabilities.color_read ? (vk.capabilities.raster_order ? ", local reads (ordered)" :
		vk.capabilities.pixel_interlock ? ", local reads (interlocked)" : ", local reads") : "",
		vk.colorspaces ? ", swapchain colour spaces" : "", vk.capabilities.ray_queries ? ", ray queries" : "",
		vk.validation ? ", validated" : "");
	return 1;
}

/* Deterministic 32-bit FNV-1a helpers for pipeline cache layout schema hashing */
XGPU_VK_HIDDEN uint32_t schema_hash_u32(uint32_t h, uint32_t v)
{
	unsigned i;

	for (i = 0; i < 4; i++)
	{
		h ^= (v >> (i * 8u)) & 0xFFu;
		h *= 16777619u;
	}
	return h;
}

static uint32_t schema_hash_layout_info(uint32_t h, uint32_t tag, const VkDescriptorSetLayoutCreateInfo *info)
{
	uint32_t i;

	h = schema_hash_u32(h, tag);
	h = schema_hash_u32(h, (uint32_t)info->flags);
	h = schema_hash_u32(h, info->bindingCount);
	for (i = 0; i < info->bindingCount; i++)
	{
		const VkDescriptorSetLayoutBinding *b = &info->pBindings[i];

		h = schema_hash_u32(h, b->binding);
		h = schema_hash_u32(h, (uint32_t)b->descriptorType);
		h = schema_hash_u32(h, b->descriptorCount);
		h = schema_hash_u32(h, (uint32_t)b->stageFlags);
	}
	return h;
}

static void layouts_destroy(void)
{
	if (!vk.device)
		return;
	if (vkDestroyPipelineLayout)
	{
		if (vk.host_pass_layout)
		{
			vkDestroyPipelineLayout(vk.device, vk.host_pass_layout, NULL);
			vk.host_pass_layout = VK_NULL_HANDLE;
		}
		if (vk.pipeline_layout)
		{
			vkDestroyPipelineLayout(vk.device, vk.pipeline_layout, NULL);
			vk.pipeline_layout = VK_NULL_HANDLE;
		}
	}
	if (vkDestroyDescriptorSetLayout)
	{
		if (vk.host_pass_ext_layout)
		{
			vkDestroyDescriptorSetLayout(vk.device, vk.host_pass_ext_layout, NULL);
			vk.host_pass_ext_layout = VK_NULL_HANDLE;
		}
		if (vk.occlusion_layout)
		{
			vkDestroyDescriptorSetLayout(vk.device, vk.occlusion_layout, NULL);
			vk.occlusion_layout = VK_NULL_HANDLE;
		}
		if (vk.empty_layout)
		{
			vkDestroyDescriptorSetLayout(vk.device, vk.empty_layout, NULL);
			vk.empty_layout = VK_NULL_HANDLE;
		}
		if (vk.input_layout)
		{
			vkDestroyDescriptorSetLayout(vk.device, vk.input_layout, NULL);
			vk.input_layout = VK_NULL_HANDLE;
		}
		if (vk.texture_layout)
		{
			vkDestroyDescriptorSetLayout(vk.device, vk.texture_layout, NULL);
			vk.texture_layout = VK_NULL_HANDLE;
		}
		if (vk.draw_layout)
		{
			vkDestroyDescriptorSetLayout(vk.device, vk.draw_layout, NULL);
			vk.draw_layout = VK_NULL_HANDLE;
		}
	}
}

static int layouts_make(void)
{
	VkDescriptorSetLayoutBinding draw[6], textures[OCCLUSION_BINDINGS], host_ext[2];
	VkDescriptorSetLayoutCreateInfo info;
	VkPipelineLayoutCreateInfo layout, host_layout;
	VkDescriptorSetLayout sets[5], host_sets[4];
	uint32_t schema = 2166136261u;
	int index;

	memset(draw, 0, sizeof(draw));
	draw[0].binding = 0;
	draw[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	draw[0].descriptorCount = 1;
	/* (the vertex constants; display.shadows "ray_traced"'s pixel shader
	reads its casters there too: a binding its stage cannot see is
	undefined, and hung the GPU on NVIDIA's drivers, Xid 109) */
	draw[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	draw[1].binding = 1;
	draw[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	draw[1].descriptorCount = 1;
	draw[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	draw[2].binding = 2;
	draw[2].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	draw[2].descriptorCount = 1;
	draw[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	draw[3].binding = 3;
	draw[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	draw[3].descriptorCount = 1;
	draw[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	draw[4].binding = 4;
	draw[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	draw[4].descriptorCount = 1;
	draw[4].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	/* (the enhanced flashlight's shadow map: xgpu.h's XGPU_DYNAMIC_LIGHTS_FLASHLIGHT) */
	draw[5].binding = XGPU_VULKAN_BINDING_FLASHLIGHT_SHADOW;
	draw[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	draw[5].descriptorCount = 1;
	draw[5].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	info.bindingCount = 6;
	info.pBindings = draw;
	if (!check(vkCreateDescriptorSetLayout(vk.device, &info, NULL, &vk.draw_layout), "vkCreateDescriptorSetLayout"))
		return 0;
	schema = schema_hash_layout_info(schema, 1u, &info);
	memset(textures, 0, sizeof(textures));
	for (index = 0; index < XGPU_VULKAN_TEXTURES; index++)
	{
		textures[index].binding = (uint32_t)index;
		textures[index].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		textures[index].descriptorCount = 1;
		textures[index].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	info.bindingCount = XGPU_VULKAN_TEXTURES;
	info.pBindings = textures;
	info.flags = vk.push_textures ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0;
	if (!check(vkCreateDescriptorSetLayout(vk.device, &info, NULL, &vk.texture_layout), "vkCreateDescriptorSetLayout"))
		return 0;
	schema = schema_hash_layout_info(schema, 2u, &info);
	sets[0] = vk.draw_layout;
	sets[1] = vk.texture_layout;
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.setLayoutCount = 2;
	layout.pSetLayouts = sets;
	/* (display.hdr: the colour attachment read where it is drawn, where
	the device can: XGPU_SPIRV_SET_INPUT) */
	if (vk.capabilities.color_read)
	{
		info.flags = 0;
		textures[0].binding = 0;
		textures[0].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
		textures[0].descriptorCount = 1;
		textures[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		textures[1] = textures[0];
		textures[1].binding = XGPU_VULKAN_BINDING_STORE;
		textures[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		info.bindingCount = vk.capabilities.pixel_interlock ? 2 : 1;
		info.pBindings = textures;
		if (!check(vkCreateDescriptorSetLayout(vk.device, &info, NULL, &vk.input_layout), "vkCreateDescriptorSetLayout"))
			return 0;
		schema = schema_hash_layout_info(schema, 3u, &info);
		sets[2] = vk.input_layout;
	}
	else
	{
		info.flags = 0;
		info.bindingCount = 0;
		info.pBindings = NULL;
		if (!check(vkCreateDescriptorSetLayout(vk.device, &info, NULL, &vk.empty_layout), "vkCreateDescriptorSetLayout"))
			return 0;
		schema = schema_hash_layout_info(schema, 3u, &info);
		sets[2] = vk.empty_layout;
	}
	/* (display.ambient_occlusion "world"'s: XGPU_VULKAN_SET_OCCLUSION, the
	field and block, xgpu_vulkan_world_ao.c) */
	textures[0].binding = XGPU_VULKAN_BINDING_WORLD_SDF;
	textures[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	textures[0].descriptorCount = 1;
	textures[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	textures[1].binding = XGPU_VULKAN_BINDING_WORLD_AO;
	textures[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	textures[1].descriptorCount = 1;
	textures[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	textures[2].binding = XGPU_VULKAN_BINDING_WORLD_SDF_TABLE;
	textures[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	textures[2].descriptorCount = 1;
	textures[2].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	textures[3].binding = XGPU_VULKAN_BINDING_WORLD_AO_SCENERY;
	textures[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	textures[3].descriptorCount = 1;
	textures[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	textures[4].binding = XGPU_VULKAN_BINDING_WORLD_AO_OBJECTS;
	textures[4].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	textures[4].descriptorCount = 1;
	textures[4].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	textures[5].binding = XGPU_VULKAN_BINDING_WORLD_AO_PIXELS;
	textures[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	textures[5].descriptorCount = 1;
	textures[5].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	/* (and display.shadows "ray_traced"'s dynamic lights' shadows' mask) */
	textures[6] = textures[5];
	textures[6].binding = XGPU_VULKAN_BINDING_LIGHT_SHADOWS;
	/* (and display.rt_bounce's bounced light) */
	textures[7] = textures[5];
	textures[7].binding = XGPU_VULKAN_BINDING_RT_BOUNCE;
	/* (and the light-transport pass's light table, for the one light
	model's forward receivers) */
	textures[8] = textures[5];
	textures[8].binding = XGPU_VULKAN_BINDING_LT_TABLE;
	/* (and the ray-traced lighting's light grid, for its transparents) */
	textures[9] = textures[5];
	textures[9].binding = XGPU_VULKAN_BINDING_LT_GRID;
	/* (and forward glass's own reflections) */
	textures[10] = textures[5];
	textures[10].binding = XGPU_VULKAN_BINDING_LT_GLASS;
	/* (and the sky map, the visible sky's light) */
	textures[11] = textures[5];
	textures[11].binding = XGPU_VULKAN_BINDING_LT_SKY;
	/* (and lt2's light's readers' images, lt/lt2_light_read.glsl) */
	for (index = 0; index < XGPU_VULKAN_LT2_READS; index++)
	{
		textures[12 + index] = textures[5];
		textures[12 + index].binding = XGPU_VULKAN_BINDING_LT2_READ + (uint32_t)index;
	}
	textures[12 + XGPU_VULKAN_LT2_READS].binding = XGPU_VULKAN_BINDING_PT_CUBES;
	textures[12 + XGPU_VULKAN_LT2_READS].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	textures[12 + XGPU_VULKAN_LT2_READS].descriptorCount = 1;
	textures[12 + XGPU_VULKAN_LT2_READS].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	textures[12 + XGPU_VULKAN_LT2_READS].pImmutableSamplers = NULL;
	info.flags = 0;
	info.bindingCount = OCCLUSION_IMAGES;
	/* (and display.ambient_occlusion "ray_traced"'s scene, where the device
	has ray queries) */
	if (vk.capabilities.ray_queries)
	{
		textures[OCCLUSION_IMAGES].binding = XGPU_VULKAN_BINDING_WORLD_AO_SCENE;
		textures[OCCLUSION_IMAGES].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		textures[OCCLUSION_IMAGES].descriptorCount = 1;
		textures[OCCLUSION_IMAGES].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		textures[OCCLUSION_IMAGES].pImmutableSamplers = NULL;
		/* (and its twin, every object triangle a candidate) */
		textures[OCCLUSION_IMAGES + 1] = textures[OCCLUSION_IMAGES];
		textures[OCCLUSION_IMAGES + 1].binding = XGPU_VULKAN_BINDING_WORLD_AO_SCENE_CANDIDATES;
		info.bindingCount = OCCLUSION_BINDINGS;
	}
	info.pBindings = textures;
	if (!check(vkCreateDescriptorSetLayout(vk.device, &info, NULL, &vk.occlusion_layout), "vkCreateDescriptorSetLayout"))
		return 0;
	schema = schema_hash_layout_info(schema, 4u, &info);
	sets[XGPU_VULKAN_SET_OCCLUSION] = vk.occlusion_layout;
	layout.setLayoutCount = 4;
	/* (and what a ray's hit reads, where the device has ray queries:
	XGPU_VULKAN_SET_RT_HITS, xgpu_vulkan_rt.c) */
	if (vk.capabilities.ray_queries && xgpu_vulkan_rt_hit_layout())
	{
		sets[XGPU_VULKAN_SET_RT_HITS] = xgpu_vulkan_rt_hit_layout();
		layout.setLayoutCount = 5;
	}
	if (!check(vkCreatePipelineLayout(vk.device, &layout, NULL, &vk.pipeline_layout), "vkCreatePipelineLayout"))
		return 0;
	/* Dedicated lightweight pipeline layout for host-owned G-buffer passes
	(terrain_clutter, future surface_sim / GPU-indirect passes), decoupled from
	Xbox D3D8 textures_layout and input_layout:
	  set 0: draw_layout (compatible with game set 0)
	  set 1: occlusion_layout (WorldBlock etc.)
	  set 2: host_pass_ext_layout (extensible host-pass resources)
	  set 3: rt_hit_layout (optional, when ray_queries && rt_hit_layout) */
	memset(host_ext, 0, sizeof(host_ext));
	host_ext[0].binding = 0;
	host_ext[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	host_ext[0].descriptorCount = 1;
	host_ext[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	host_ext[1].binding = 1;
	host_ext[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	host_ext[1].descriptorCount = 1;
	host_ext[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	info.bindingCount = 2;
	info.pBindings = host_ext;
	if (!check(vkCreateDescriptorSetLayout(vk.device, &info, NULL, &vk.host_pass_ext_layout),
		"vkCreateDescriptorSetLayout"))
		return 0;
	schema = schema_hash_layout_info(schema, 5u, &info);
	host_sets[XGPU_VULKAN_HOST_SET_DRAW] = vk.draw_layout;
	host_sets[XGPU_VULKAN_HOST_SET_OCCLUSION] = vk.occlusion_layout;
	host_sets[XGPU_VULKAN_HOST_SET_EXT] = vk.host_pass_ext_layout;
	memset(&host_layout, 0, sizeof(host_layout));
	host_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	host_layout.setLayoutCount = 3;
	host_layout.pSetLayouts = host_sets;
	if (vk.capabilities.ray_queries && xgpu_vulkan_rt_hit_layout())
	{
		host_sets[XGPU_VULKAN_HOST_SET_RT_HITS] = xgpu_vulkan_rt_hit_layout();
		host_layout.setLayoutCount = 4;
	}
	if (!check(vkCreatePipelineLayout(vk.device, &host_layout, NULL, &vk.host_pass_layout), "vkCreatePipelineLayout"))
		return 0;
	schema = schema_hash_u32(schema, 6u);
	schema = schema_hash_u32(schema, layout.setLayoutCount);
	schema = schema_hash_u32(schema, 7u);
	schema = schema_hash_u32(schema, host_layout.setLayoutCount);
	vk.layout_schema_hash = schema;
	return 1;
}

/* the enhanced flashlight's shadow map (xgpu.h's XGPU_DYNAMIC_LIGHTS_FLASHLIGHT,
xgpu_vulkan_light_shadows.c draws it), which the draw set names: made once,
every texel as far as a half float goes (nothing shadowed until drawn); 1 by
1 without ray queries, where it is never drawn nor read */
static int flashlight_shadow_make(void)
{
	struct xgpu_vulkan_image_description description;
	uint32_t size = vk.capabilities.ray_queries ? XGPU_VULKAN_FLASHLIGHT_SHADOW_SIZE : 1, index;
	/* (not "far": Windows' headers define it away) */
	uint16_t *texels;

	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_RGBA16F;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | (vk.capabilities.ray_queries ? XGPU_VULKAN_USAGE_TARGET : 0);
	description.width = description.height = size;
	description.depth_or_layers = description.levels = 1;
	vk.flashlight_shadow = xgpu_vulkan_image_create(&description);
	texels = malloc((size_t)size * size * 8);
	if (!vk.flashlight_shadow || !texels)
	{
		free(texels);
		return 0;
	}
	for (index = 0; index < size * size * 4; index++)
		texels[index] = 0x7bffu;
	xgpu_vulkan_image_upload(vk.flashlight_shadow, 0, 0, 0, 0, 0, size, size, 1, texels, size * 8, size * size * 8);
	free(texels);
	return 1;
}

/* the draw set: the ring's ranges (dynamic offsets) of the constants and
uniforms, the lights' block and cells, the visibility counters */
static int draw_set_make(void)
{
	VkDescriptorPoolSize sizes[4];
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorBufferInfo buffers[4];
	VkDescriptorImageInfo cells, flashlight;
	VkWriteDescriptorSet writes[6];
	struct xgpu_vulkan_image_description description;
	int index;

	sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	sizes[0].descriptorCount = 2;
	sizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	sizes[1].descriptorCount = 1;
	sizes[2].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	sizes[2].descriptorCount = 2;
	sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	sizes[3].descriptorCount = 1;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = 1;
	pool.poolSizeCount = 4;
	pool.pPoolSizes = sizes;
	if (!check(vkCreateDescriptorPool(vk.device, &pool, NULL, &vk.draw_pool), "vkCreateDescriptorPool"))
		return 0;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = vk.draw_pool;
	allocate.descriptorSetCount = 1;
	allocate.pSetLayouts = &vk.draw_layout;
	if (!check(vkAllocateDescriptorSets(vk.device, &allocate, &vk.draw_set), "vkAllocateDescriptorSets"))
		return 0;
	vk.lights_block = xgpu_vulkan_buffer_create(6192);
	vk.samples = xgpu_vulkan_buffer_create(4 * (XGPU_VULKAN_VISIBILITY_SLOTS + 1) * QUERY_FRAMES);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_3D;
	description.format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED;
	description.width = 32;
	description.height = 32;
	/* (the cells, the clusters' masks and the world: xgpu.h) */
	description.depth_or_layers = XGPU_STREAM_DYNAMIC_LIGHTS_CELL_SLICES + XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_SLICES;
	description.levels = 1;
	vk.lights_cells = xgpu_vulkan_image_create(&description);
	vk.lights_cells_uploaded = 0;
	if (!vk.lights_block || !vk.samples || !vk.lights_cells || !flashlight_shadow_make())
		return 0;
	/* (no world yet: its header's node count 0) */
	{
		static const uint32_t none[4];

		xgpu_vulkan_image_upload(vk.lights_cells, 0, 0, 0, 0, XGPU_STREAM_DYNAMIC_LIGHTS_CELL_SLICES, 1, 1, 1, none, 16,
			16);
	}
	/* (named by the set below, made once: xgpu_vulkan_buffer_write) */
	vk.lights_block->named_by_set = vk.samples->named_by_set = 1;
	memset(buffers, 0, sizeof(buffers));
	buffers[0].buffer = vk.ring;
	/* (the 192 registers, and with display.temporal_aa's motion the previous
	frame's after them, which only its draws' shaders read: 384) */
	buffers[0].range = 384 * 16;
	buffers[1].buffer = vk.ring;
	/* (the uniforms' size: xgpu_spirv.h's struct xgpu_spirv_uniforms, at
	most) */
	buffers[1].range = 2048;
	buffers[2].buffer = vk.lights_block->buffer;
	buffers[2].range = 6192;
	buffers[3].buffer = vk.samples->buffer;
	buffers[3].range = 4 * (XGPU_VULKAN_VISIBILITY_SLOTS + 1) * QUERY_FRAMES;
	cells.sampler = vk.stand_in_sampler;
	cells.imageView = vk.lights_cells->sampled;
	cells.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	flashlight.sampler = vk.stand_in_sampler;
	flashlight.imageView = vk.flashlight_shadow->sampled;
	flashlight.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	memset(writes, 0, sizeof(writes));
	for (index = 0; index < 6; index++)
	{
		writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[index].dstSet = vk.draw_set;
		writes[index].dstBinding = (uint32_t)index;
		writes[index].descriptorCount = 1;
	}
	writes[0].descriptorType = writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	writes[0].pBufferInfo = &buffers[0];
	writes[1].pBufferInfo = &buffers[1];
	writes[2].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	writes[2].pBufferInfo = &buffers[2];
	writes[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[3].pImageInfo = &cells;
	writes[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[4].pBufferInfo = &buffers[3];
	writes[5].dstBinding = XGPU_VULKAN_BINDING_FLASHLIGHT_SHADOW;
	writes[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[5].pImageInfo = &flashlight;
	vkUpdateDescriptorSets(vk.device, 6, writes, 0, NULL);
	return 1;
}

struct xgpu_vulkan_image *xgpu_vulkan_flashlight_shadow_image(void)
{
	return vk.flashlight_shadow;
}

void xgpu_vulkan_dynamic_lights_upload(const void *block, uint32_t size, const void *cells, uint32_t first,
	uint32_t end)
{
	const uint32_t row = 32 * 16, slice = 32 * row;
	uint32_t z, z_end, y, y_end;

	if (!vk.lights_block || !vk.lights_cells)
		return;
	/* (early, before the submission's draws, unless a draw recorded in it
	read the lights: xgpu_vulkan_draw) */
	xgpu_vulkan_buffer_write(vk.lights_block, 0, block, size < vk.lights_block->size ? size : vk.lights_block->size, 0);
	if (!vk.lights_cells_uploaded)
	{
		first = 0;
		end = XGPU_STREAM_DYNAMIC_LIGHTS_CELL_SLICES * slice;
		vk.lights_cells_uploaded = 1;
	}
	if (first >= end || end > XGPU_STREAM_DYNAMIC_LIGHTS_CELL_SLICES * slice)
		return;
	/* (the rows changed, in a slice; the slices, in more than one) */
	z = first / slice;
	z_end = (end - 1) / slice + 1;
	y = z_end - z == 1 ? first % slice / row : 0;
	y_end = z_end - z == 1 ? ((end - 1) % slice) / row + 1 : 32;
	xgpu_vulkan_image_upload(vk.lights_cells, 0, 0, 0, y, z, 32, y_end - y, z_end - z,
		(const unsigned char *)cells + z * slice + y * row, row, slice);
}

void xgpu_vulkan_dynamic_lights_world(const void *texels, uint32_t count)
{
	uint32_t slices = (count + 1023) / 1024;
	unsigned char *whole;

	if (!vk.lights_cells || !count || count > XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_TEXELS)
		return;
	/* (whole slices: the last's rest zeros) */
	whole = calloc(slices, 1024 * 16);
	if (!whole)
		return;
	memcpy(whole, texels, (size_t)count * 16);
	xgpu_vulkan_image_upload(vk.lights_cells, 0, 0, 0, 0, XGPU_STREAM_DYNAMIC_LIGHTS_CELL_SLICES, 32, 32, slices, whole,
		0, 0);
	free(whole);
}

/* the stand-ins sampled by a stage with no image: 1 by 1, (0, 0, 0, 1), as
OpenGL's incomplete textures read */
static int stand_ins_make(void)
{
	static const unsigned char texel[4] = { 0, 0, 0, 255 };
	struct xgpu_vulkan_sampler_description sampler;
	int kind, layer;

	memset(&sampler, 0, sizeof(sampler));
	sampler.anisotropy = 1;
	{
		VkSamplerCreateInfo info;

		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
		info.magFilter = info.minFilter = VK_FILTER_NEAREST;
		info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		info.maxLod = 0.25f;
		if (!check(vkCreateSampler(vk.device, &info, NULL, &vk.stand_in_sampler), "vkCreateSampler"))
			return 0;
	}
	for (kind = 0; kind < 4; kind++)
	{
		struct xgpu_vulkan_image_description description;

		memset(&description, 0, sizeof(description));
		description.type = (uint8_t)kind;
		description.format = XGPU_VULKAN_FORMAT_BGRA8;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = 1;
		description.depth_or_layers = 1;
		description.levels = 1;
		vk.stand_ins[kind] = xgpu_vulkan_image_create(&description);
		if (!vk.stand_ins[kind])
			return 0;
		for (layer = 0; layer < (kind == XGPU_VULKAN_IMAGE_CUBE ? 6 : 1); layer++)
			xgpu_vulkan_image_upload(vk.stand_ins[kind], 0, (uint32_t)layer, 0, 0, 0, 1, 1, 1, texel, 4, 4);
	}
	/* (display.ambient_occlusion "world"'s far-outside field) */
	if (!xgpu_vulkan_world_ao_create())
		return 0;
	/* (display.shadows "ray_traced"'s mask of every light seen) */
	if (!light_shadows_stand_in_make())
		return 0;
	/* (display.rt_bounce's none) */
	if (!rt_bounce_stand_in_make())
		return 0;
	/* (the light-transport pass's table's none) */
	if (!lt_table_stand_in_make())
		return 0;
	/* (PT model cubemap blur/tint stand-in: 4 KB zeros) */
	if (!pt_cubes_stand_in_make())
		return 0;
	(void)sampler;
	return 1;
}


/* HALO_VULKAN_DISCARDS=1: the passes in segments, their stores chosen at
the submission ("the main command buffer in segments", above), where the
device has what each part needs: dynamic rendering's secondary command
buffers (Vulkan 1.3's, which every device the backend runs on has), the
depth's and stencil's SAMPLE_ZERO resolve in a pass (Vulkan 1.2's
VK_KHR_depth_stencil_resolve: else the depth is resolved by a pass of its
own, as without discards), and lazily allocated memory for the transient
multisampled images (else they are ordinary images: a desktop's GPU has
none). HALO_VULKAN_TRANSIENT=0: no transient images; =force: transient
images in ordinary memory, to try their path on a desktop's GPU. On by
default on a tiler (measured on the Steam Frame's Adreno, #335), off on an
immediate GPU (a desktop's, a laptop's or the Steam Deck's), which has no
tile memory for them to save and on which the segments cost the render
thread a secondary command buffer begun, ended and executed each pass and
each piece of work between passes, and the state bound again in each:
there the passes are recorded into the main command buffer as they are
drawn, the state bound in it kept from pass to pass.
HALO_VULKAN_DISCARDS=1: on, =0: off, whatever the GPU. */

/* a tiler: a GPU whose passes draw in tile memory, which their loads and
stores fill and write out (ARM's Mali, Qualcomm's Adreno, Imagination's
PowerVR, Apple's, Broadcom's VideoCore), or any with lazily allocated
memory, which only a tiler's attachments can leave uncommitted */
static int device_tiles(int lazily)
{
	switch (vk.properties.vendorID)
	{
	case 0x13b5: /* ARM */
	case 0x5143: /* Qualcomm */
	case 0x1010: /* Imagination */
	case 0x106b: /* Apple */
	case 0x14e4: /* Broadcom */
		return 1;
	default:
		return lazily;
	}
}

static void discards_choose(void)
{
	const char *chosen = getenv("HALO_VULKAN_DISCARDS"), *transient = getenv("HALO_VULKAN_TRANSIENT");
	const char *aside = getenv("HALO_VULKAN_ASIDE");
	VkPhysicalDeviceDepthStencilResolveProperties resolve;
	VkPhysicalDeviceProperties2 properties;
	uint32_t index;
	int lazily = 0;

	for (index = 0; index < vk.memory_properties.memoryTypeCount; index++)
		lazily |= (vk.memory_properties.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) != 0;
	vk.deferred = chosen && *chosen ? atoi(chosen) != 0 : device_tiles(lazily);
	vk.depth_resolve = vk.transient = vk.aside = vk.soft_passes = 0;
	if (!vk.deferred)
	{
		host_logf(HOST_LOG_INFO, "vulkan: discards off: passes recorded into the main command buffer as drawn (%s)",
			chosen && *chosen ? "HALO_VULKAN_DISCARDS=0" : "an immediate GPU; HALO_VULKAN_DISCARDS=1: on");
		return;
	}
	vk.aside = !aside || !*aside || atoi(aside) != 0;
	/* (Broadcom's v3dv tests no draw of a secondary command buffer early:
	"a pass's draws kept as a list", above. HALO_VULKAN_SOFT_PASSES=1 or 0:
	whatever the GPU) */
	{
		const char *soft = getenv("HALO_VULKAN_SOFT_PASSES");

		vk.soft_passes = soft && *soft ? atoi(soft) != 0 : vk.properties.vendorID == 0x14e4;
	}
	memset(&resolve, 0, sizeof(resolve));
	resolve.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES;
	memset(&properties, 0, sizeof(properties));
	properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	properties.pNext = &resolve;
	vkGetPhysicalDeviceProperties2(vk.physical, &properties);
	vk.depth_resolve = (resolve.supportedDepthResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT) &&
		(resolve.supportedStencilResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT);
	if (transient && !strcmp(transient, "force"))
		vk.transient = 2;
	else if (lazily && !(transient && *transient && !atoi(transient)))
		vk.transient = 1;
	host_logf(HOST_LOG_INFO, "vulkan: discards on: stores chosen at the submission; passes' draws: %s; "
		"passes put aside: %s; depth resolved in passes: %s; transient multisampled targets: %s",
		vk.soft_passes ? "lists (HALO_VULKAN_SOFT_PASSES)" : "secondary command buffers",
		vk.aside ? "yes" : "no (HALO_VULKAN_ASIDE=0)", vk.depth_resolve ? "yes" : "no (no SAMPLE_ZERO resolve)",
		vk.transient == 1 ? "lazily allocated" : vk.transient == 2 ? "forced, in ordinary memory" :
		lazily ? "no (HALO_VULKAN_TRANSIENT=0)" : "no (no lazily allocated memory)");
}

static void occ_predicates_destroy(void)
{
	int index;

	if (!vk.device)
		return;
	for (index = 0; index < SLOTS; index++)
	{
		struct slot *slot = &vk.slots[index];

		if (slot->occ_pool && vkDestroyQueryPool)
		{
			vkDestroyQueryPool(vk.device, slot->occ_pool, NULL);
			slot->occ_pool = VK_NULL_HANDLE;
		}
		if (slot->occ_buffer && vkDestroyBuffer)
		{
			vkDestroyBuffer(vk.device, slot->occ_buffer, NULL);
			slot->occ_buffer = VK_NULL_HANDLE;
		}
		if (slot->occ_memory.memory)
			memory_release(&slot->occ_memory);
		slot->occ_used = 0;
		slot->occ_reset_serial = 0;
		slot->occ_read_serial = 0;
	}
	vk.occ_query_open = 0;
	vk.occ_query_valid = 0;
	vk.occ_query_copied = 0;
	vk.occ_query_pool = VK_NULL_HANDLE;
	vk.occ_query_buffer = VK_NULL_HANDLE;
	vk.conditional_open = 0;
	vk.conditional_rendering = 0;
}

static void occ_predicates_create(void)
{
#ifdef VK_EXT_conditional_rendering
	VkQueryPoolCreateInfo queries;
	int index;

	if (!vk.conditional_rendering)
		return;
	memset(&queries, 0, sizeof(queries));
	queries.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
	queries.queryType = VK_QUERY_TYPE_OCCLUSION;
	queries.queryCount = OCC_PREDICATE_SLOTS;
	for (index = 0; index < SLOTS; index++)
	{
		struct slot *slot = &vk.slots[index];

		if (vkCreateQueryPool(vk.device, &queries, NULL, &slot->occ_pool) != VK_SUCCESS ||
			!buffer_make((VkDeviceSize)OCC_PREDICATE_SLOTS * sizeof(uint32_t),
				VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
				BUFFER_DEVICE, &slot->occ_buffer, &slot->occ_memory, NULL, NULL))
		{
			host_logf(HOST_LOG_WARN, "vulkan: hardware occlusion predication pool/buffer creation failed; disabling");
			occ_predicates_destroy();
			return;
		}
		vkResetQueryPool(vk.device, slot->occ_pool, 0, OCC_PREDICATE_SLOTS);
		slot->occ_used = 0;
		slot->occ_reset_serial = 0;
		slot->occ_read_serial = 0;
	}
#endif
}

int xgpu_vulkan_initialize(const struct xgpu_vulkan_options *options)
{
	VkSemaphoreTypeCreateInfo type;
	VkSemaphoreCreateInfo semaphore;
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo allocate;
	VkQueryPoolCreateInfo queries;
	int index;

	if (vk.device)
		return 1;
	if (!load_functions() || !instance_make(options))
		return 0;
	vk.surface_create = options->surface_create;
	vk.surface_context = options->surface_context;
	vk.display_hdr = options->display_hdr;
	vk.sharp_upscale = options->sharp_upscale;
	vk.hdr_sdr_curve = XGPU_HDR_SDR_CURVE_AUTO;
	vk.encode = options->encode;
	vk.encode_into = options->encode_into;
	vk.display_hdr_told = -1;
	vk.hdr_paper_white = 100;
	if (!vk.window_headroom)
	{
		float one = 1.0f;

		memcpy(&vk.window_sdr_white, &one, sizeof(one));
		memcpy(&vk.window_headroom, &one, sizeof(one));
	}
	vk.interval = getenv("HALO_NO_VSYNC") || options->interval < 0 ? 0 : options->interval;
	vk.present_mode_asked = options->present_mode;
	if (vk.surface_create)
	{
		vk.surface = vk.surface_create(vk.instance, vk.surface_context);
		if (!vk.surface)
		{
			host_logf(HOST_LOG_WARN, "vulkan: no surface for the window: its frames are not shown until there is one");
			vk.surface_failing = 1;
		}
	}
	if (!physical_choose(options))
		return 0;
	if (vk.surface)
	{
		VkBool32 supported = VK_FALSE;

		/* (VR's runtime's device, which may not reach the window: the
		headset's frames alone) */
		vkGetPhysicalDeviceSurfaceSupportKHR(vk.physical, vk.queue_family, vk.surface, &supported);
		if (!supported)
		{
			host_logf(HOST_LOG_WARN, "vulkan: the device's queue cannot present to the window: its frames are not shown");
			vkDestroySurfaceKHR(vk.instance, vk.surface, NULL);
			vk.surface = VK_NULL_HANDLE;
			vk.surface_create = NULL;
		}
	}
	if (!device_make(options))
		return 0;
	discards_choose();
	memset(&type, 0, sizeof(type));
	type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
	type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	type.initialValue = 0;
	memset(&semaphore, 0, sizeof(semaphore));
	semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	semaphore.pNext = &type;
	if (!check(vkCreateSemaphore(vk.device, &semaphore, NULL, &vk.timeline), "vkCreateSemaphore"))
		return 0;
	semaphore.pNext = NULL;
	vk.low_latency = (uint32_t)(options->low_latency >= 0 && options->low_latency <= 4 ? options->low_latency : 0);
#ifdef VK_NV_low_latency2
	vk.reflex_mode = -1;
	if (vk.low_latency2)
	{
		VkSemaphoreTypeCreateInfo reflex_type;
		VkSemaphoreCreateInfo reflex_sem;

		memset(&reflex_type, 0, sizeof(reflex_type));
		reflex_type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
		reflex_type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
		reflex_type.initialValue = 0;
		memset(&reflex_sem, 0, sizeof(reflex_sem));
		reflex_sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		reflex_sem.pNext = &reflex_type;
		if (vkCreateSemaphore(vk.device, &reflex_sem, NULL, &vk.reflex_semaphore) == VK_SUCCESS)
		{
			pthread_mutex_init(&vk.reflex_lock, NULL);
			pthread_cond_init(&vk.reflex_idle, NULL);
			vk.reflex_lock_init = 1;
			host_render_stream_latency_hooks(reflex_guest_sleep, reflex_guest_sim_end);
		}
		else
			vk.low_latency2 = 0;
	}
#endif
	if (vk.present_wait || vk.display_timing)
	{
		struct xgpu_vulkan_pacing_device pacing;

		memset(&pacing, 0, sizeof(pacing));
		pacing.device = vk.device;
		pacing.get_device_proc_addr = vkGetDeviceProcAddr;
		pacing.timeline = vk.timeline;
		pacing.present_wait = vk.present_wait && !getenv("HALO_VULKAN_NO_PRESENT_WAIT");
		pacing.display_timing = vk.display_timing;
		pacing.statistics = options->statistics;
		xgpu_vulkan_pacing_start(&pacing);
	}
	/* (display.frame_generation: its presenting thread, not in VR, whose
	headset paces its frames) */
#ifndef HALO_VR
	{
		struct xgpu_vulkan_framegen_device framegen;

		memset(&framegen, 0, sizeof(framegen));
		framegen.device = vk.device;
		framegen.get_device_proc_addr = vkGetDeviceProcAddr;
		framegen.timeline = vk.timeline;
		framegen.low_latency2 = vk.low_latency2;
		xgpu_vulkan_framegen_mode(options->frame_generation);
		xgpu_vulkan_framegen_start(&framegen);
	}
#endif
#ifndef HALO_VR
	/* (always: two timestamps a frame, for a report's GPU time) */
	vk.frame_timing = 1;
	draw_times_create();
	pass_times_create();
	kt_create();
#endif
	pq_create();
	vk.serial = 1;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
	pool.queueFamilyIndex = vk.queue_family;
	for (index = 0; index < SLOTS; index++)
	{
		VkCommandBuffer buffers[2];

		if (!check(vkCreateCommandPool(vk.device, &pool, NULL, &vk.slots[index].pool), "vkCreateCommandPool"))
			return 0;
		memset(&allocate, 0, sizeof(allocate));
		allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		allocate.commandPool = vk.slots[index].pool;
		allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		allocate.commandBufferCount = 2;
		if (!check(vkAllocateCommandBuffers(vk.device, &allocate, buffers), "vkAllocateCommandBuffers"))
			return 0;
		vk.slots[index].main = buffers[0];
		vk.slots[index].early = buffers[1];
		if (vk.surface_create)
			vkCreateSemaphore(vk.device, &semaphore, NULL, &vk.acquired[index]);
	}
	occ_predicates_create();
	/* (past its end, the constants' range's tail: a range of 192 registers
	at the ring's end is read through the descriptor's 384: draw_set_make) */
	if (!vk.ring_size)
		vk.ring_size = RING_SIZE_DEFAULT;
	if (!buffer_make((VkDeviceSize)vk.ring_size + RING_TAIL, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
		VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
		/* (the auto exposure's exposure, HALO_RT_AUTO_EXPOSURE=1's, copied by
		the GPU into the tone map's uniforms: xgpu_vulkan_exposure.c) */
		VK_BUFFER_USAGE_TRANSFER_DST_BIT, BUFFER_RING, &vk.ring, &vk.ring_memory,
		(void **)&vk.ring_mapped, NULL))
		return 0;
	memset(&queries, 0, sizeof(queries));
	queries.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
	queries.queryType = VK_QUERY_TYPE_OCCLUSION;
	queries.queryCount = QUERIES_A_FRAME;
	for (index = 0; index < QUERY_FRAMES; index++)
	{
		if (!check(vkCreateQueryPool(vk.device, &queries, NULL, &vk.query_frames[index].pool), "vkCreateQueryPool"))
			return 0;
		vkResetQueryPool(vk.device, vk.query_frames[index].pool, 0, QUERIES_A_FRAME);
	}
	if (!layouts_make() || !stand_ins_make() || !draw_set_make())
		return 0;
	vk.schema_hash = pipeline_cache_schema_hash();
	pipeline_cache_make(options->cache_path);
	/* (display.temporal_aa "fsr": AMD FSR 4, where AMD's DLLs and an eligible
	AMD GPU are present: xgpu_vulkan_fsr4.c) */
	vk.capabilities.temporal_fsr = 0;
	if (!getenv("HALO_VULKAN_NO_FSR") && !getenv("HALO_VULKAN_NO_FSR4"))
	{
		struct xgpu_vulkan_fsr_device device;

		memset(&device, 0, sizeof(device));
		device.device = vk.device;
		device.get_device_proc_addr = vkGetDeviceProcAddr;
		device.memory = vk.memory_properties;
		device.cache = vk.pipeline_cache;
		if (xgpu_vulkan_fsr_create(&device))
		{
			xgpu_vulkan_fsr4_device(&device, vk.physical, vk.fsr4_conversions, vk.fsr4_dot, vk.uma);
			vk.capabilities.temporal_fsr = xgpu_vulkan_fsr4_available();
		}
	}
	{
		struct xgpu_vulkan_galaxy_device device;

		memset(&device, 0, sizeof(device));
		device.device = vk.device;
		device.get_device_proc_addr = vkGetDeviceProcAddr;
		device.memory = vk.memory_properties;
		device.cache = vk.pipeline_cache;
		device.type = vk.properties.deviceType;
		device.early_commands = xgpu_vulkan_early_commands;
		device.timestamp_period = vk.properties.limits.timestampPeriod;
		xgpu_vulkan_galaxy_create(&device);
	}
	/* (display.temporal_aa "dlss": NVIDIA DLSS through NGX, where its module
	is and the GPU is NVIDIA's: xgpu_vulkan_dlss.c) */
	vk.capabilities.temporal_dlss = vk.capabilities.ray_reconstruction = 0;
#if !defined(__ANDROID__) && !defined(__APPLE__)
	/* (where the DLSS add-on could run, the game offers it: none with
	HALO_VULKAN_NO_DLSS) */
	vk.capabilities.dlss_gpu = vk.properties.vendorID == 0x10de && !getenv("HALO_VULKAN_NO_DLSS");
#endif
	if (vk.properties.vendorID == 0x10de && xgpu_vulkan_dlss_load())
	{
		struct xgpu_vulkan_dlss_device device;
		char folder[1024];
		char *slash;

		snprintf(folder, sizeof(folder), "%s", options->cache_path ? options->cache_path : ".");
		slash = strrchr(folder, '/');
		if (slash)
			*slash = 0;
		memset(&device, 0, sizeof(device));
		device.instance = vk.instance;
		device.physical = vk.physical;
		device.device = vk.device;
		device.get_instance_proc_addr = vkGetInstanceProcAddr;
		device.get_device_proc_addr = vkGetDeviceProcAddr;
		device.memory = vk.memory_properties;
		device.data_folder = folder;
		device.skip_rr = gpu_is_nvidia_turing(&vk.properties);
		vk.capabilities.temporal_dlss = xgpu_vulkan_dlss_create(&device);
		host_logf(HOST_LOG_INFO, "vulkan: display.temporal_aa \"dlss\": NVIDIA DLSS %s",
			vk.capabilities.temporal_dlss ? "available" : "not available");
	}
	/* (the frame's last pass's pipelines made now, as the loading screen's
	presentation may draw it while a map is prepared) */
	if (vk.encode && (!options->encode_prepare || !options->encode_prepare()))
	{
		vk.encode = NULL;
		vk.encode_into = NULL;
	}
	/* (and the loading screen's sharp frame's, which it then draws on the
	GPU) */
	if (vk.surface && options->loading_prepare && options->loading_prepare())
	{
		const char *check = getenv("HALO_LOADING_GPU_CHECK");

		loading_art_gpu(&vk.loading_art, 1);
		vk.loading_art.hd.check = check && *check && *check != '0';
	}
	if (vk.surface && options->rotation_prepare && options->rotate)
	{
		VkSurfaceCapabilitiesKHR capabilities;

		/* (made now, not when the phone is first turned: while a map is
		prepared, the loading screen presents, and may not ask for a
		pipeline) */
		if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.physical, vk.surface, &capabilities) == VK_SUCCESS &&
			(capabilities.supportedTransforms & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR |
			VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) &&
			options->rotation_prepare())
			vk.rotate = options->rotate;
	}
	if (options->device_ready)
		options->device_ready(vk.instance, vk.physical, vk.device, vk.queue_family, 0);
	return 1;
}

/* (xgpu_vulkan_lt2.c) */
void xgpu_vulkan_lt2_kernels_stop(void);

void xgpu_vulkan_shutdown(void)
{
	pipeline_compiler_stop();
	/* (lt2's kernels' threads too: none compiling as the device goes, those
	made saved with the cache below) */
	xgpu_vulkan_lt2_kernels_stop();
	watcher_stop();
	if (!vk.device)
		return;
	xgpu_vulkan_image_destroy(vk.loading_image);
	vk.loading_image = NULL;
	xgpu_vulkan_image_destroy(vk.sharp_image);
	vk.sharp_image = NULL;
	xgpu_vulkan_image_destroy(vk.loading_art_image);
	vk.loading_art_image = NULL;
	xgpu_vulkan_image_destroy(vk.loading_caption_image);
	vk.loading_caption_image = NULL;
	loading_gpu_images_free();
	/* (the loading screen's sharp frame and its threads) */
	loading_art_hd_free(&vk.loading_art);
	if (vk.recording)
		xgpu_vulkan_fence();
	host_render_stream_latency_hooks(NULL, NULL);
	reflex_swapchain_set(VK_NULL_HANDLE);
	xgpu_vulkan_framegen_stop();
	if (vk.async_queue && vkQueueWaitIdle)
		vkQueueWaitIdle(vk.async_queue);
	vkDeviceWaitIdle(vk.device);
	stream_ring_destroy();
	async_compute_destroy();
	/* (the pictures' threads done with what they read back; FSR 4's check
	of its picture lets go of its own: xgpu_vulkan_fsr4.c) */
	xgpu_vulkan_fsr4_stop();
	readbacks_stop();
	xgpu_vulkan_pacing_stop();
	xgpu_vulkan_pipeline_cache_save();
	pipeline_cache_save_stop();
	if (vk.has_gpl && (vk.gpl_fast_links || vk.gpl_lto_links || vk.gpl_parts_built))
	{
		host_logf(HOST_LOG_INFO, "vulkan: GPL summary: %llu fast links (%.3f ms total, %.3f ms avg), "
			"%llu LTO links, %llu parts built (vi=%llu pre=%llu fs=%llu fo=%llu)",
			(unsigned long long)vk.gpl_fast_links, vk.gpl_fast_link_seconds * 1000.0,
			vk.gpl_fast_links ? (vk.gpl_fast_link_seconds * 1000.0) / (double)vk.gpl_fast_links : 0.0,
			(unsigned long long)vk.gpl_lto_links, (unsigned long long)vk.gpl_parts_built,
			(unsigned long long)vk.gpl_part_counts[0], (unsigned long long)vk.gpl_part_counts[1],
			(unsigned long long)vk.gpl_part_counts[2], (unsigned long long)vk.gpl_part_counts[3]);
	}
	if (vk.direct_uploads || vk.direct_stats_env)
	{
		host_logf(HOST_LOG_INFO, "vulkan: direct dynamic buffers: direct uploads: %llu (%.2f MB), "
			"staging copies avoided: %llu (%.2f MB)",
			(unsigned long long)vk.direct_uploads, (double)vk.direct_upload_bytes / (1024.0 * 1024.0),
			(unsigned long long)vk.direct_staging_avoided,
			(double)vk.direct_staging_avoided_bytes / (1024.0 * 1024.0));
	}
	pq_destroy();
	gpl_destroy();
	occ_predicates_destroy();
	if (vk.pipeline_cache && vkDestroyPipelineCache)
	{
		vkDestroyPipelineCache(vk.device, vk.pipeline_cache, NULL);
		vk.pipeline_cache = VK_NULL_HANDLE;
	}
	layouts_destroy();
	free(vk.host_pass_pipelines);
	vk.host_pass_pipelines = NULL;
	vk.host_pass_pipeline_count = vk.host_pass_pipeline_capacity = 0;
	if (vk.validation)
		host_logf(HOST_LOG_INFO, "vulkan: %u validation messages", vk.validation_messages);
}

void xgpu_vulkan_initialize_undo(void)
{
	void *library = vk.library;

	/* (what a failed start makes before it fails: the instance, the
	surface, at most the device; anything made with the device goes with
	it) */
	if (vk.device)
	{
		host_render_stream_latency_hooks(NULL, NULL);
		reflex_swapchain_set(VK_NULL_HANDLE);
		xgpu_vulkan_framegen_stop();
		if (vk.async_queue && vkQueueWaitIdle)
			vkQueueWaitIdle(vk.async_queue);
		vkDeviceWaitIdle(vk.device);
		stream_ring_destroy();
		async_compute_destroy();
		if (vk.reflex_semaphore && vkDestroySemaphore)
			vkDestroySemaphore(vk.device, vk.reflex_semaphore, NULL);
		vk.reflex_semaphore = VK_NULL_HANDLE;
		if (vk.reflex_lock_init)
		{
			pthread_mutex_destroy(&vk.reflex_lock);
			pthread_cond_destroy(&vk.reflex_idle);
			vk.reflex_lock_init = 0;
		}
		xgpu_vulkan_pacing_stop();
		xgpu_vulkan_rt_destroy();
		xgpu_vulkan_fsr_destroy();
		xgpu_vulkan_galaxy_destroy();
		xgpu_vulkan_dlss_destroy();
		pipeline_compiler_stop();
		pq_destroy();
		gpl_destroy();
		occ_predicates_destroy();
		if (vk.pipeline_cache && vkDestroyPipelineCache)
		{
			vkDestroyPipelineCache(vk.device, vk.pipeline_cache, NULL);
			vk.pipeline_cache = VK_NULL_HANDLE;
		}
		layouts_destroy();
		if (vkDestroyDevice)
			vkDestroyDevice(vk.device, NULL);
	}
	free(vk.host_pass_pipelines);
	vk.host_pass_pipelines = NULL;
	vk.host_pass_pipeline_count = vk.host_pass_pipeline_capacity = 0;
	if (vk.instance)
	{
		if (vk.surface && vkDestroySurfaceKHR)
			vkDestroySurfaceKHR(vk.instance, vk.surface, NULL);
		if (vk.messenger && vkDestroyDebugUtilsMessengerEXT)
			vkDestroyDebugUtilsMessengerEXT(vk.instance, vk.messenger, NULL);
		if (vkDestroyInstance)
			vkDestroyInstance(vk.instance, NULL);
	}
	memset(&vk, 0, sizeof(vk));
	vk.library = library;
}
