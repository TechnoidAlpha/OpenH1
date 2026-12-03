/*
radv_stats.c: one compute kernel's pipeline made by the Vulkan driver the
loader finds, and its compiler's statistics printed (tools/radv_stats.py,
which builds the kernels and their layouts, runs this and reads it).

    radv_stats <kernel.spv> <layout.txt>

layout.txt: a line a binding, "<set> <binding> <type> <count>" (type a
VkDescriptorType's number); the push constants are 256 bytes. Every device
extension and feature the kernels may ask for is turned on where the
device has it. Each statistic of each executable (VK_KHR_pipeline_
executable_properties) is printed as "stat <executable> <name> = <value>";
a failure as "error <what>", exit 1.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define MOST_SETS 8
#define MOST_BINDINGS 64

static void fail(const char *what, VkResult result)
{
	printf("error %s (%d)\n", what, (int)result);
	exit(1);
}

static void *read_file(const char *path, size_t *size)
{
	FILE *file = fopen(path, "rb");
	void *data;
	long length;

	if (!file || fseek(file, 0, SEEK_END) || (length = ftell(file)) <= 0 || fseek(file, 0, SEEK_SET))
		fail("cannot read the SPIR-V", VK_ERROR_UNKNOWN);
	data = malloc((size_t)length);
	if (!data || fread(data, 1, (size_t)length, file) != (size_t)length)
		fail("cannot read the SPIR-V", VK_ERROR_UNKNOWN);
	fclose(file);
	*size = (size_t)length;
	return data;
}

/* the extensions turned on where the device has them */
static const char *const wanted[] = {
	"VK_KHR_acceleration_structure", "VK_KHR_ray_query", "VK_KHR_deferred_host_operations",
	"VK_KHR_ray_tracing_pipeline", "VK_KHR_pipeline_executable_properties", "VK_EXT_shader_atomic_float",
	"VK_EXT_shader_atomic_float2", "VK_EXT_shader_image_atomic_int64", "VK_KHR_shader_clock",
	"VK_KHR_compute_shader_derivatives", "VK_EXT_fragment_shader_interlock", "VK_KHR_shader_maximal_reconvergence",
	"VK_KHR_shader_quad_control", "VK_EXT_mesh_shader", "VK_KHR_shader_relaxed_extended_instruction",
	"VK_KHR_ray_tracing_position_fetch", "VK_KHR_shader_subgroup_uniform_control_flow",
};

int main(int argc, char **argv)
{
	VkApplicationInfo application = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
	VkInstanceCreateInfo instance_info = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
	VkPhysicalDeviceFeatures2 features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
	VkPhysicalDeviceVulkan11Features features11 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
	VkPhysicalDeviceVulkan12Features features12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
	VkPhysicalDeviceVulkan13Features features13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
	VkPhysicalDeviceAccelerationStructureFeaturesKHR structures =
		{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
	VkPhysicalDeviceRayQueryFeaturesKHR queries = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
	VkPhysicalDeviceShaderAtomicFloatFeaturesEXT atomics =
		{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT };
	VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR executables =
		{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR };
	VkDeviceQueueCreateInfo queue_info = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
	VkDeviceCreateInfo device_info = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
	VkDescriptorSetLayoutBinding bindings[MOST_SETS][MOST_BINDINGS];
	VkDescriptorBindingFlags flags[MOST_SETS][MOST_BINDINGS];
	uint32_t binding_count[MOST_SETS] = { 0 }, sets = 0, count, index, set, binding, type, executable_count = 0;
	VkDescriptorSetLayout layouts[MOST_SETS];
	VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 256 };
	VkPipelineLayoutCreateInfo pipeline_layout_info = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	VkShaderModuleCreateInfo module_info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	VkComputePipelineCreateInfo pipeline_info = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
	VkPipelineInfoKHR executable_pipeline = { VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR };
	VkPipelineExecutablePropertiesKHR properties[8];
	VkExtensionProperties *available;
	const char *enabled[sizeof(wanted) / sizeof(wanted[0])];
	uint32_t enabled_count = 0, available_count = 0, devices = 1;
	VkPhysicalDeviceProperties device_properties;
	PFN_vkGetPipelineExecutablePropertiesKHR get_properties;
	PFN_vkGetPipelineExecutableStatisticsKHR get_statistics;
	VkPhysicalDevice physical;
	VkPipelineLayout pipeline_layout;
	VkShaderModule module;
	VkPipeline pipeline;
	VkInstance instance;
	VkDevice device;
	VkResult result;
	float priority = 1.0f;
	FILE *layout_file;
	void *code;
	size_t size;

	if (argc != 3)
	{
		fprintf(stderr, "usage: radv_stats <kernel.spv> <layout.txt>\n");
		return 2;
	}
	application.apiVersion = VK_API_VERSION_1_3;
	instance_info.pApplicationInfo = &application;
	if ((result = vkCreateInstance(&instance_info, NULL, &instance)) != VK_SUCCESS)
		fail("vkCreateInstance", result);
	if ((result = vkEnumeratePhysicalDevices(instance, &devices, &physical)) < 0 || !devices)
		fail("no device", result);
	vkGetPhysicalDeviceProperties(physical, &device_properties);
	printf("device %s\n", device_properties.deviceName);
	vkEnumerateDeviceExtensionProperties(physical, NULL, &available_count, NULL);
	available = calloc(available_count, sizeof(*available));
	vkEnumerateDeviceExtensionProperties(physical, NULL, &available_count, available);
	for (index = 0; index < sizeof(wanted) / sizeof(wanted[0]); index++)
		for (count = 0; count < available_count; count++)
			if (!strcmp(available[count].extensionName, wanted[index]))
				enabled[enabled_count++] = wanted[index];
	/* (every feature the device has: the kernels' capabilities) */
	features.pNext = &features11;
	features11.pNext = &features12;
	features12.pNext = &features13;
	features13.pNext = &structures;
	structures.pNext = &queries;
	queries.pNext = &atomics;
	atomics.pNext = &executables;
	vkGetPhysicalDeviceFeatures2(physical, &features);
	if (!executables.pipelineExecutableInfo)
		fail("no VK_KHR_pipeline_executable_properties", VK_ERROR_FEATURE_NOT_PRESENT);
	queue_info.queueCount = 1;
	queue_info.pQueuePriorities = &priority;
	device_info.pNext = &features;
	device_info.queueCreateInfoCount = 1;
	device_info.pQueueCreateInfos = &queue_info;
	device_info.enabledExtensionCount = enabled_count;
	device_info.ppEnabledExtensionNames = enabled;
	if ((result = vkCreateDevice(physical, &device_info, NULL, &device)) != VK_SUCCESS)
		fail("vkCreateDevice", result);
	/* the layout */
	layout_file = fopen(argv[2], "r");
	if (!layout_file)
		fail("cannot read the layout", VK_ERROR_UNKNOWN);
	while (fscanf(layout_file, "%u %u %u %u", &set, &binding, &type, &count) == 4)
	{
		VkDescriptorSetLayoutBinding *entry;

		if (set >= MOST_SETS || binding_count[set] >= MOST_BINDINGS)
			fail("the layout is too large", VK_ERROR_UNKNOWN);
		entry = &bindings[set][binding_count[set]];
		memset(entry, 0, sizeof(*entry));
		entry->binding = binding;
		entry->descriptorType = (VkDescriptorType)type;
		entry->descriptorCount = count;
		entry->stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		flags[set][binding_count[set]] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
		binding_count[set]++;
		if (set + 1 > sets)
			sets = set + 1;
	}
	fclose(layout_file);
	for (set = 0; set < sets; set++)
	{
		VkDescriptorSetLayoutBindingFlagsCreateInfo flags_info =
			{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO };
		VkDescriptorSetLayoutCreateInfo set_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };

		flags_info.bindingCount = binding_count[set];
		flags_info.pBindingFlags = flags[set];
		set_info.pNext = &flags_info;
		set_info.bindingCount = binding_count[set];
		set_info.pBindings = bindings[set];
		if ((result = vkCreateDescriptorSetLayout(device, &set_info, NULL, &layouts[set])) != VK_SUCCESS)
			fail("vkCreateDescriptorSetLayout", result);
	}
	pipeline_layout_info.setLayoutCount = sets;
	pipeline_layout_info.pSetLayouts = layouts;
	pipeline_layout_info.pushConstantRangeCount = 1;
	pipeline_layout_info.pPushConstantRanges = &push;
	if ((result = vkCreatePipelineLayout(device, &pipeline_layout_info, NULL, &pipeline_layout)) != VK_SUCCESS)
		fail("vkCreatePipelineLayout", result);
	code = read_file(argv[1], &size);
	module_info.codeSize = size;
	module_info.pCode = code;
	if ((result = vkCreateShaderModule(device, &module_info, NULL, &module)) != VK_SUCCESS)
		fail("vkCreateShaderModule", result);
	pipeline_info.flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
	pipeline_info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline_info.stage.module = module;
	pipeline_info.stage.pName = "main";
	pipeline_info.layout = pipeline_layout;
	if ((result = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline)) != VK_SUCCESS)
		fail("vkCreateComputePipelines", result);
	get_properties = (PFN_vkGetPipelineExecutablePropertiesKHR)vkGetDeviceProcAddr(device,
		"vkGetPipelineExecutablePropertiesKHR");
	get_statistics = (PFN_vkGetPipelineExecutableStatisticsKHR)vkGetDeviceProcAddr(device,
		"vkGetPipelineExecutableStatisticsKHR");
	executable_pipeline.pipeline = pipeline;
	executable_count = 8;
	for (index = 0; index < 8; index++)
	{
		memset(&properties[index], 0, sizeof(properties[index]));
		properties[index].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR;
	}
	if ((result = get_properties(device, &executable_pipeline, &executable_count, properties)) < 0)
		fail("vkGetPipelineExecutablePropertiesKHR", result);
	for (index = 0; index < executable_count; index++)
	{
		VkPipelineExecutableInfoKHR which = { VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR };
		VkPipelineExecutableStatisticKHR statistics[64];
		uint32_t statistic_count = 64, statistic;

		which.pipeline = pipeline;
		which.executableIndex = index;
		for (statistic = 0; statistic < 64; statistic++)
		{
			memset(&statistics[statistic], 0, sizeof(statistics[statistic]));
			statistics[statistic].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR;
		}
		if ((result = get_statistics(device, &which, &statistic_count, statistics)) < 0)
			fail("vkGetPipelineExecutableStatisticsKHR", result);
		printf("executable %u %s subgroup %u\n", index, properties[index].name, properties[index].subgroupSize);
		for (statistic = 0; statistic < statistic_count; statistic++)
		{
			const VkPipelineExecutableStatisticKHR *s = &statistics[statistic];

			printf("stat %u %s = ", index, s->name);
			switch (s->format)
			{
			case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:
				printf("%u\n", s->value.b32);
				break;
			case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:
				printf("%lld\n", (long long)s->value.i64);
				break;
			case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
				printf("%llu\n", (unsigned long long)s->value.u64);
				break;
			default:
				printf("%g\n", s->value.f64);
				break;
			}
		}
	}
	return 0;
}
