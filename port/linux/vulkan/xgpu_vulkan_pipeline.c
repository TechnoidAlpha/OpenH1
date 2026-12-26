/*
XGPU_VULKAN_PIPELINE.C

Shader module cache, graphics/compute pipeline cache, asynchronous pipeline
compiler worker pool, and disk pipeline cache persistence.
*/

#include "xgpu_vulkan_internal.h"

/* ---------- shaders */

VkShaderModule xgpu_vulkan_shader(const uint32_t *words, size_t count)
{
	uint64_t hash = bytes_hash64(words, count * 4);
	struct shader_entry *entry, **bucket;
	VkShaderModuleCreateInfo info;

	bucket = &vk.shaders[hash % SHADER_BUCKETS];
	for (entry = *bucket; entry; entry = entry->next)
	{
		if (entry->hash == hash && entry->count == count && !memcmp(entry->words, words, count * 4))
			return entry->module;
	}
	entry = calloc(1, sizeof(*entry));
	if (!entry)
		return VK_NULL_HANDLE;
	entry->words = malloc(count * 4);
	if (!entry->words)
	{
		free(entry);
		return VK_NULL_HANDLE;
	}
	memcpy(entry->words, words, count * 4);
	entry->count = count;
	entry->hash = hash;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	info.codeSize = count * 4;
	info.pCode = words;
	check(vkCreateShaderModule(vk.device, &info, NULL, &entry->module), "vkCreateShaderModule");
	entry->next = *bucket;
	*bucket = entry;
	return entry->module;
}

VkShaderModule xgpu_vulkan_shader_constant(const uint32_t *words, size_t count)
{
	VkShaderModule module;
	uint32_t index;

	for (index = 0; index < vk.constant_shader_count; index++)
	{
		if (vk.constant_shaders[index].words == words && vk.constant_shaders[index].count == count)
			return vk.constant_shaders[index].module;
	}
	module = xgpu_vulkan_shader(words, count);
	/* (more than the table holds are hashed each time, as before) */
	if (module && vk.constant_shader_count < CONSTANT_SHADERS)
	{
		vk.constant_shaders[vk.constant_shader_count].words = words;
		vk.constant_shaders[vk.constant_shader_count].count = count;
		vk.constant_shaders[vk.constant_shader_count].module = module;
		vk.constant_shader_count++;
	}
	return module;
}

/* ---------- pipelines */

static VkCompareOp compare_op(uint8_t function)
{
	static const VkCompareOp operations[8] =
	{
		VK_COMPARE_OP_NEVER, VK_COMPARE_OP_LESS, VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL,
		VK_COMPARE_OP_GREATER, VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_ALWAYS,
	};

	return operations[function & 7];
}

static VkBlendFactor blend_factor(uint8_t factor)
{
	static const VkBlendFactor factors[] =
	{
		VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
		VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA,
		VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
		VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
		VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
	};

	return factor < sizeof(factors) / sizeof(factors[0]) ? factors[factor] : VK_BLEND_FACTOR_ONE;
}

static VkBlendOp blend_op(uint8_t operation)
{
	switch (operation)
	{
	case 1: return VK_BLEND_OP_SUBTRACT;
	case 2: return VK_BLEND_OP_REVERSE_SUBTRACT;
	case 3: return VK_BLEND_OP_MIN;
	case 4: return VK_BLEND_OP_MAX;
	default: return VK_BLEND_OP_ADD;
	}
}

static VkStencilOp stencil_op(uint8_t operation)
{
	static const VkStencilOp operations[8] =
	{
		VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INCREMENT_AND_CLAMP,
		VK_STENCIL_OP_DECREMENT_AND_CLAMP, VK_STENCIL_OP_INVERT, VK_STENCIL_OP_INCREMENT_AND_WRAP,
		VK_STENCIL_OP_DECREMENT_AND_WRAP,
	};

	return operations[operation & 7];
}

static uint32_t description_hash(const struct xgpu_vulkan_pipeline_description *description)
{
	return (uint32_t)bytes_hash64(description, sizeof(*description));
}

/* the calling thread (a pipeline compiler) behind the game's and the render
thread: a pipeline asked for in play draws its stand-in, or nothing, until
made, so on a few cores the frame comes first; a load or a draw that waits
for one leaves them the cores. xgpu_astc_cache.c's workers the same */
static void pipeline_compiler_thread_lower(void)
{
#if defined(_WIN32)
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__APPLE__)
	pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#else
	setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
#endif
}

/* Preparation queues owned native descriptions. Shader modules, the device
and pipeline layout live until shutdown; no job borrows guest/map memory.
Only the render owner publishes handles and statistics. A full queue, a
requested handle and PREPARED wait with loading presentation still serviced. */
/* Enough lookahead for a map's usual variants without blocking the producer
behind each short burst. Jobs contain descriptions, never vertex/texture data. */
#define PIPELINE_JOBS 512
/* Compilers, each the driver's on one processor: one left the Steam Frame's
eight cores idle while it made a map's 442 pipelines in 2 s, the game
waiting 0.9 s of them. The game's and the render thread, and the VR
runtime's, keep theirs; the rest compile. They work only while pipelines
are asked for, and the game waits for those at a preparation's end (a
load, or a setting that makes other pipelines in play: four of a Ryzen
5900X's 24 made HDR's 575 in play in 0.4 s, no frame made). The most
bounds the driver's memory of the compiles at once. (A pipeline cache
needs no lock of ours: Vulkan synchronizes one not made externally
synchronized.) */
#define PIPELINE_WORKERS_MOST 24
/* HALO_VK_PIPELINE_STATS=1 (a diagnostic): the driver's own statistics of
each light-transport kernel's pipeline as it is made (registers, spills,
instruction counts: VK_KHR_pipeline_executable_properties), one log line an
executable. How a kernel's code shape changes what the compiler builds
(~/dev/rt2-nsight-findings.md, "the compiler cliff") */
const char *xgpu_vulkan_lt_kernel_name(VkShaderModule module);
static struct
{
	int on;
	PFN_vkGetPipelineExecutablePropertiesKHR properties;
	PFN_vkGetPipelineExecutableStatisticsKHR statistics;
} pipeline_stats;

XGPU_VK_HIDDEN void pipeline_stats_enable(void)
{
	pipeline_stats.on = 1;
}

XGPU_VK_HIDDEN void pipeline_stats_load(void)
{
	if (pipeline_stats.on)
	{
		pipeline_stats.properties = (PFN_vkGetPipelineExecutablePropertiesKHR)vkGetDeviceProcAddr(vk.device,
			"vkGetPipelineExecutablePropertiesKHR");
		pipeline_stats.statistics = (PFN_vkGetPipelineExecutableStatisticsKHR)vkGetDeviceProcAddr(vk.device,
			"vkGetPipelineExecutableStatisticsKHR");
		pipeline_stats.on = pipeline_stats.properties && pipeline_stats.statistics;
	}
}

static void pipeline_stats_log(VkPipeline pipeline, const char *name)
{
	VkPipelineExecutablePropertiesKHR executables[16];
	VkPipelineInfoKHR info;
	uint32_t count = 16, index;

	if (!pipeline_stats.on || !pipeline || !name)
		return;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR;
	info.pipeline = pipeline;
	for (index = 0; index < count; index++)
	{
		memset(&executables[index], 0, sizeof(executables[index]));
		executables[index].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR;
	}
	if (pipeline_stats.properties(vk.device, &info, &count, executables) < 0 || !count)
	{
		host_logf(HOST_LOG_WARN, "pipeline stats: %s: the driver gives none", name);
		return;
	}
	for (index = 0; index < count; index++)
	{
		VkPipelineExecutableStatisticKHR statistics[32];
		VkPipelineExecutableInfoKHR executable;
		uint32_t many = 32, at;
		char line[2048];
		size_t used;

		memset(&executable, 0, sizeof(executable));
		executable.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR;
		executable.pipeline = pipeline;
		executable.executableIndex = index;
		for (at = 0; at < many; at++)
		{
			memset(&statistics[at], 0, sizeof(statistics[at]));
			statistics[at].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR;
		}
		if (pipeline_stats.statistics(vk.device, &executable, &many, statistics) < 0)
			continue;
		used = (size_t)snprintf(line, sizeof(line), "pipeline stats: %s [%s, subgroup %u]", name,
			executables[index].name, executables[index].subgroupSize);
		for (at = 0; at < many && used < sizeof(line); at++)
		{
			const VkPipelineExecutableStatisticKHR *statistic = &statistics[at];

			if (statistic->format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR)
				used += (size_t)snprintf(line + used, sizeof(line) - used, "; %s=%u", statistic->name,
					statistic->value.b32);
			else if (statistic->format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR)
				used += (size_t)snprintf(line + used, sizeof(line) - used, "; %s=%lld", statistic->name,
					(long long)statistic->value.i64);
			else if (statistic->format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR)
				used += (size_t)snprintf(line + used, sizeof(line) - used, "; %s=%llu", statistic->name,
					(unsigned long long)statistic->value.u64);
			else
				used += (size_t)snprintf(line + used, sizeof(line) - used, "; %s=%g", statistic->name,
					statistic->value.f64);
		}
		host_logf(HOST_LOG_WARN, "%s", line);
	}
}

static VkPipeline pipeline_build(const struct xgpu_vulkan_pipeline_description *description,
	VkResult *result, double *elapsed);
static VkPipeline pipeline_build_cached(const struct xgpu_vulkan_pipeline_description *description,
	VkPipelineCache cache, int probe_shared, VkResult *result, double *elapsed, int *used_cache);
static struct
{
	pthread_t threads[PIPELINE_WORKERS_MOST];
	VkPipelineCache worker_caches[PIPELINE_WORKERS_MOST];
	int worker_dirty[PIPELINE_WORKERS_MOST];
	pthread_mutex_t mutex;
	pthread_cond_t changed;
	int started, stop, active;
	uint64_t submitted, claimed, published;
	/* the jobs the compilers have finished (written under the mutex, read
	without it), and their count at the render owner's last publish from
	xgpu_vulkan_pipeline_ready */
	uint64_t finished, finished_seen;
	struct
	{
		struct xgpu_vulkan_pipeline_description description;
		struct pipeline_entry *entry;
		VkPipeline pipeline;
		VkResult result;
		double elapsed;
		/* (made: the workers finish out of order, published in order) */
		int done;
	} jobs[PIPELINE_JOBS];
	void (*service)(void);
} pipeline_compiler = { .mutex = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER };

static VkPipelineCache pipeline_worker_cache_make(void)
{
	VkPipelineCacheCreateInfo info;
	VkPipelineCache cache = VK_NULL_HANDLE;

	if (!vk.device || !vkCreatePipelineCache)
		return VK_NULL_HANDLE;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
	info.flags = vk.pipeline_cache_control ? VK_PIPELINE_CACHE_CREATE_EXTERNALLY_SYNCHRONIZED_BIT : 0;
	if (vkCreatePipelineCache(vk.device, &info, NULL, &cache) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return cache;
}

VkPipelineCache xgpu_vulkan_worker_cache_make(void)
{
	if (!vk.pipeline_cache_control && __atomic_load_n(&vk.pipeline_cache_has_data, __ATOMIC_ACQUIRE))
		return VK_NULL_HANDLE;
	return pipeline_worker_cache_make();
}

void xgpu_vulkan_worker_cache_destroy(VkPipelineCache cache)
{
	if (cache && vk.device && vkDestroyPipelineCache)
		vkDestroyPipelineCache(vk.device, cache, NULL);
}

/* External synchronization for vk.pipeline_cache: concurrent vkCreate*Pipelines
calls hold a shared read lock (zero contention across worker threads);
vkMergePipelineCaches and vkGetPipelineCacheData hold an exclusive write lock
(satisfies VUID-vkMergePipelineCaches-dstCache-parameter). */
#ifdef _WIN32
static SRWLOCK pipeline_cache_lock = SRWLOCK_INIT;
#ifdef __HALO_LINUX_XGPU_VULKAN_H
XGPU_VK_HIDDEN void pipeline_cache_rdlock(void) { AcquireSRWLockShared(&pipeline_cache_lock); }
XGPU_VK_HIDDEN void pipeline_cache_rdunlock(void) { ReleaseSRWLockShared(&pipeline_cache_lock); }
#endif
static void pipeline_cache_wrlock(void) { AcquireSRWLockExclusive(&pipeline_cache_lock); }
static void pipeline_cache_wrunlock(void) { ReleaseSRWLockExclusive(&pipeline_cache_lock); }
#else
static pthread_rwlock_t pipeline_cache_rwlock = PTHREAD_RWLOCK_INITIALIZER;
#ifdef __HALO_LINUX_XGPU_VULKAN_H
XGPU_VK_HIDDEN void pipeline_cache_rdlock(void) { pthread_rwlock_rdlock(&pipeline_cache_rwlock); }
XGPU_VK_HIDDEN void pipeline_cache_rdunlock(void) { pthread_rwlock_unlock(&pipeline_cache_rwlock); }
#endif
static void pipeline_cache_wrlock(void) { pthread_rwlock_wrlock(&pipeline_cache_rwlock); }
static void pipeline_cache_wrunlock(void) { pthread_rwlock_unlock(&pipeline_cache_rwlock); }
#endif

void xgpu_vulkan_pipeline_cache_rdlock(void)
{
#ifdef _WIN32
	AcquireSRWLockShared(&pipeline_cache_lock);
#else
	pthread_rwlock_rdlock(&pipeline_cache_rwlock);
#endif
}

void xgpu_vulkan_pipeline_cache_rdunlock(void)
{
#ifdef _WIN32
	ReleaseSRWLockShared(&pipeline_cache_lock);
#else
	pthread_rwlock_unlock(&pipeline_cache_rwlock);
#endif
}

void xgpu_vulkan_lt2_prepare_progress(uint32_t *done, uint32_t *total);

void xgpu_vulkan_worker_caches_merge(const VkPipelineCache *caches, uint32_t count)
{
	VkResult result;

	if (!caches || !count || !vk.device || !vk.pipeline_cache || !vkMergePipelineCaches)
		return;
	pipeline_cache_wrlock();
	result = vkMergePipelineCaches(vk.device, vk.pipeline_cache, count, caches);
	pipeline_cache_wrunlock();
	if (result == VK_SUCCESS)
		__atomic_store_n(&vk.pipeline_cache_has_data, 1, __ATOMIC_RELEASE);
}

int xgpu_vulkan_pipeline_cache_probe_ok(void)
{
	return vk.pipeline_cache && vk.pipeline_cache_control &&
		__atomic_load_n(&vk.pipeline_cache_has_data, __ATOMIC_ACQUIRE);
}

/* Merge dirty per-worker pipeline caches into vk.pipeline_cache when every
worker is idle (active == 0 && claimed == submitted). Render thread alone. */
static void pipeline_worker_caches_merge(int reset_caches)
{
	VkPipelineCache sources[PIPELINE_WORKERS_MOST];
	int indices[PIPELINE_WORKERS_MOST];
	uint32_t count = 0;
	int index, merged;

	/* Defer merge while LT2 prepare workers are actively probing vk.pipeline_cache;
	lt2_prepare_batch_finish() triggers a cache save (and merge) once its workers join. */
	if (reset_caches)
	{
		uint32_t lt2_done = 0, lt2_total = 0;

		xgpu_vulkan_lt2_prepare_progress(&lt2_done, &lt2_total);
		if (lt2_total > 0)
			return;
	}
	pthread_mutex_lock(&pipeline_compiler.mutex);
	if (pipeline_compiler.active != 0 || pipeline_compiler.claimed != pipeline_compiler.submitted)
	{
		pthread_mutex_unlock(&pipeline_compiler.mutex);
		return;
	}
	for (index = 0; index < PIPELINE_WORKERS_MOST; index++)
	{
		if (pipeline_compiler.worker_dirty[index] && pipeline_compiler.worker_caches[index])
		{
			sources[count] = pipeline_compiler.worker_caches[index];
			indices[count] = index;
			count++;
			pipeline_compiler.worker_dirty[index] = 0;
		}
	}
	pthread_mutex_unlock(&pipeline_compiler.mutex);
	if (!count || !vk.device || !vk.pipeline_cache || !vkMergePipelineCaches)
		return;
	pipeline_cache_wrlock();
	merged = vkMergePipelineCaches(vk.device, vk.pipeline_cache, count, sources) == VK_SUCCESS;
	pipeline_cache_wrunlock();
	if (merged)
	{
		__atomic_store_n(&vk.pipeline_cache_has_data, 1, __ATOMIC_RELEASE);
		if (reset_caches && vkDestroyPipelineCache && vkCreatePipelineCache)
		{
			uint32_t i;

			for (i = 0; i < count; i++)
			{
				VkPipelineCache fresh;

				vkDestroyPipelineCache(vk.device, sources[i], NULL);
				fresh = pipeline_worker_cache_make();
				pthread_mutex_lock(&pipeline_compiler.mutex);
				pipeline_compiler.worker_caches[indices[i]] = fresh;
				pthread_mutex_unlock(&pipeline_compiler.mutex);
			}
		}
	}
}

static void *pipeline_compile_worker(void *argument)
{
	int worker = (int)(intptr_t)argument;

	pipeline_compiler_thread_lower();
	pthread_mutex_lock(&pipeline_compiler.mutex);
	for (;;)
	{
		uint32_t index;
		VkPipelineCache cache;
		int used_cache = 0;

		while (pipeline_compiler.claimed == pipeline_compiler.submitted && !pipeline_compiler.stop)
			pthread_cond_wait(&pipeline_compiler.changed, &pipeline_compiler.mutex);
		if (pipeline_compiler.stop)
			break;
		index = (uint32_t)(pipeline_compiler.claimed++ % PIPELINE_JOBS);
		cache = pipeline_compiler.worker_caches[worker];
		pipeline_compiler.active++;
		pthread_mutex_unlock(&pipeline_compiler.mutex);
		pipeline_compiler.jobs[index].pipeline = pipeline_build_cached(
			&pipeline_compiler.jobs[index].description, cache, 1,
			&pipeline_compiler.jobs[index].result, &pipeline_compiler.jobs[index].elapsed,
			&used_cache);
		pthread_mutex_lock(&pipeline_compiler.mutex);
		if (used_cache)
			pipeline_compiler.worker_dirty[worker] = 1;
		pipeline_compiler.active--;
		pipeline_compiler.jobs[index].done = 1;
		__atomic_store_n(&pipeline_compiler.finished, pipeline_compiler.finished + 1, __ATOMIC_RELEASE);
		pthread_cond_broadcast(&pipeline_compiler.changed);
	}
	pthread_mutex_unlock(&pipeline_compiler.mutex);
	return NULL;
}

#ifdef __HALO_LINUX_XGPU_VULKAN_H
static void host_pass_pipeline_register(VkPipeline pipeline);
#endif

static void pipeline_publish(struct pipeline_entry *entry, VkPipeline pipeline, VkResult result, double elapsed)
{
	entry->pipeline = check(result, "vkCreateGraphicsPipelines") ? pipeline : VK_NULL_HANDLE;
#ifdef __HALO_LINUX_XGPU_VULKAN_H
	if (entry->pipeline != VK_NULL_HANDLE && entry->description.layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS)
		host_pass_pipeline_register(entry->pipeline);
#endif
	entry->pending = 0;
	vk.pipelines_made++;
	vk.statistics.pipelines_made++;
	/* Aggregate driver call wall time, not preparation latency: compilation
	overlaps enumeration, so adding it to enumeration time double counts. */
	vk.statistics.pipeline_seconds += elapsed;
	host_load_trace("vulkan.pipeline.published", "hash=%08x driver_seconds=%.6f", entry->hash, elapsed);
}

/* Called with the mutex held, only by the render owner. */
static void pipeline_publish_completed(void)
{
	while (pipeline_compiler.published < pipeline_compiler.submitted &&
		pipeline_compiler.jobs[pipeline_compiler.published % PIPELINE_JOBS].done)
	{
		uint32_t index = (uint32_t)(pipeline_compiler.published++ % PIPELINE_JOBS);

		pipeline_compiler.jobs[index].done = 0;
		pipeline_publish(pipeline_compiler.jobs[index].entry, pipeline_compiler.jobs[index].pipeline,
			pipeline_compiler.jobs[index].result, pipeline_compiler.jobs[index].elapsed);
	}
}

static void pipeline_wait(struct pipeline_entry *entry, int room)
{
	pthread_mutex_lock(&pipeline_compiler.mutex);
	for (;;)
	{
		struct timespec deadline;

		pipeline_publish_completed();
		if (entry ? !entry->pending : room ?
			pipeline_compiler.submitted - pipeline_compiler.published < PIPELINE_JOBS :
			pipeline_compiler.submitted == pipeline_compiler.published)
			break;
		if (clock_gettime(CLOCK_REALTIME, &deadline) != 0)
		{
			pthread_cond_wait(&pipeline_compiler.changed, &pipeline_compiler.mutex);
			continue;
		}
		deadline.tv_nsec += 1000000;
		if (deadline.tv_nsec >= 1000000000)
		{
			deadline.tv_sec++;
			deadline.tv_nsec -= 1000000000;
		}
		pthread_cond_timedwait(&pipeline_compiler.changed, &pipeline_compiler.mutex, &deadline);
		pipeline_publish_completed();
		if (pipeline_compiler.service && (entry ? entry->pending : room ?
			pipeline_compiler.submitted - pipeline_compiler.published >= PIPELINE_JOBS :
			pipeline_compiler.submitted != pipeline_compiler.published))
		{
			pthread_mutex_unlock(&pipeline_compiler.mutex);
			pipeline_compiler.service();
			pthread_mutex_lock(&pipeline_compiler.mutex);
		}
	}
	pthread_mutex_unlock(&pipeline_compiler.mutex);
	if (!entry && !room)
		pipeline_worker_caches_merge(1);
}

/* the preparation's service (the loading screen's frames) called now, where
one is set: for a wait of the preparation's own that is no pipeline
compiler's (lt2's kernels made on threads: xgpu_vulkan_lt2.c) */
void xgpu_vulkan_preparation_serve(void)
{
	if (pipeline_compiler.service)
		pipeline_compiler.service();
}

/* the stream in play: a map prepared, none being prepared
(xgpu_vulkan_pipelines_in_play) */
static int pipelines_in_play;

/* a map's preparation's pipelines (xgpu_vulkan_preparation_service sets
it going and ends it): the compilers' jobs at its start and when it began */
static struct
{
	int active;
	uint64_t submitted, finished;
	struct timespec began;
} preparation_counts;

void xgpu_vulkan_preparation_service(void (*service)(void))
{
	if (!service)
		pipeline_wait(NULL, 0);
	/* (a map's preparation begun: out of play until the stream says it is
	prepared, xgpu_vulkan_pipelines_in_play; the map before's play left it
	set, and a preparation's pipelines are made as before, waited for) */
	else
		pipelines_in_play = 0;
	pipeline_compiler.service = service;
	pthread_mutex_lock(&pipeline_compiler.mutex);
	preparation_counts.active = service != NULL;
	preparation_counts.submitted = pipeline_compiler.submitted;
	preparation_counts.finished = pipeline_compiler.finished;
	pthread_mutex_unlock(&pipeline_compiler.mutex);
	clock_gettime(CLOCK_MONOTONIC, &preparation_counts.began);
}

/* The preparation's pipelines made of those asked for so far, while it has
made them for PREPARATION_PROGRESS_AFTER seconds or more (so slowly, the
caches holding none of them: a first start, or the first after an update
changed them; a preparation the caches serve ends sooner, and shows no
line); 0 otherwise. The loading screen's line (host_render_stream.c's
preparation caption) */
#define PREPARATION_PROGRESS_AFTER 0.5

int xgpu_vulkan_preparation_progress(void *context, uint32_t *done, uint32_t *total)
{
	struct timespec now;
	uint64_t submitted, finished;
	uint32_t lt2_done = 0, lt2_total = 0;

	(void)context;
	*done = *total = 0;
	if (!preparation_counts.active)
		return 0;
	clock_gettime(CLOCK_MONOTONIC, &now);
	if ((double)(now.tv_sec - preparation_counts.began.tv_sec) +
		(double)(now.tv_nsec - preparation_counts.began.tv_nsec) / 1.0e9 < PREPARATION_PROGRESS_AFTER)
	{
		return 0;
	}
	pthread_mutex_lock(&pipeline_compiler.mutex);
	submitted = pipeline_compiler.submitted - preparation_counts.submitted;
	finished = pipeline_compiler.finished - preparation_counts.finished;
	pthread_mutex_unlock(&pipeline_compiler.mutex);
	xgpu_vulkan_lt2_prepare_progress(&lt2_done, &lt2_total);
	submitted += lt2_total;
	finished += lt2_done;
	if (!submitted)
		return 0;
	*done = (uint32_t)(finished < submitted ? finished : submitted);
	*total = (uint32_t)submitted;
	return 1;
}

/* the compilers started (where they are not yet) */
static void pipeline_compilers_start(void)
{
	if (!pipeline_compiler.started)
	{
		long processors = sysconf(_SC_NPROCESSORS_ONLN);
		const char *env = getenv("HALO_VULKAN_COMPILE_THREADS");
		/* Reserve half of logical cores for concurrent LT2 compute/RT preparation
		 * so graphics GPL and compute compilers never oversubscribe the CPU (2*nproc). */
		int workers = processors > 1 ? (int)(processors / 2) : 1;
		pthread_attr_t attr;
		int attr_ok;

		if (env && *env)
		{
			int override = atoi(env);

			if (override > 0)
				workers = override;
		}
		if (workers < 1)
			workers = 1;
		if (workers > PIPELINE_WORKERS_MOST)
			workers = PIPELINE_WORKERS_MOST;
		attr_ok = pthread_attr_init(&attr) == 0;
		if (attr_ok)
		{
#ifdef HALO_ANDROID
			(void)pthread_attr_setstacksize(&attr, 2u << 20);
#else
			(void)pthread_attr_setstacksize(&attr, 4u << 20);
#endif
		}
		pipeline_compiler.stop = 0;
		while (pipeline_compiler.started < workers)
		{
			int slot = pipeline_compiler.started;

			pipeline_compiler.worker_caches[slot] = pipeline_worker_cache_make();
			pipeline_compiler.worker_dirty[slot] = 0;
			if (pthread_create(&pipeline_compiler.threads[slot], attr_ok ? &attr : NULL, pipeline_compile_worker,
				(void *)(intptr_t)slot) != 0)
			{
				if (pipeline_compiler.worker_caches[slot] && vk.device && vkDestroyPipelineCache)
					vkDestroyPipelineCache(vk.device, pipeline_compiler.worker_caches[slot], NULL);
				pipeline_compiler.worker_caches[slot] = VK_NULL_HANDLE;
				break;
			}
			pipeline_compiler.started++;
		}
		if (attr_ok)
			pthread_attr_destroy(&attr);
		host_logf(HOST_LOG_INFO, "vulkan: %d pipeline compilers", pipeline_compiler.started);
	}
}

static void pipeline_request(struct pipeline_entry *entry)
{
	VkResult result;
	VkPipeline pipeline;
	double elapsed;
	uint32_t index;

	vk.pipeline_count++;
	host_load_trace("vulkan.pipeline.request", "count=%llu hash=%08x",
		(unsigned long long)vk.pipeline_count, entry->hash);
	if (pipeline_compiler.service)
		pipeline_compilers_start();
	if (!pipeline_compiler.service || !pipeline_compiler.started)
	{
		pipeline = pipeline_build(&entry->description, &result, &elapsed);
		pipeline_publish(entry, pipeline, result, elapsed);
		return;
	}
	pipeline_wait(NULL, 1);
	pthread_mutex_lock(&pipeline_compiler.mutex);
	index = (uint32_t)(pipeline_compiler.submitted % PIPELINE_JOBS);
	pipeline_compiler.jobs[index].description = entry->description;
	pipeline_compiler.jobs[index].entry = entry;
	entry->pending = 1;
	pipeline_compiler.submitted++;
	pthread_cond_broadcast(&pipeline_compiler.changed);
	pthread_mutex_unlock(&pipeline_compiler.mutex);
}

/* a pipeline handed to the compilers without waiting, where there is room
(else it waits for the next look); FALSE if there are none */
static int pipeline_request_apart(struct pipeline_entry *entry)
{
	uint32_t index;

	pipeline_compilers_start();
	if (!pipeline_compiler.started)
		return 0;
	pthread_mutex_lock(&pipeline_compiler.mutex);
	pipeline_publish_completed();
	entry->waiting = pipeline_compiler.submitted - pipeline_compiler.published >= PIPELINE_JOBS;
	if (!entry->waiting)
	{
		index = (uint32_t)(pipeline_compiler.submitted % PIPELINE_JOBS);
		pipeline_compiler.jobs[index].description = entry->description;
		pipeline_compiler.jobs[index].entry = entry;
		entry->pending = 1;
		pipeline_compiler.submitted++;
		pthread_cond_broadcast(&pipeline_compiler.changed);
	}
	pthread_mutex_unlock(&pipeline_compiler.mutex);
	return 1;
}

XGPU_VK_HIDDEN void pipeline_compiler_stop(void)
{
	int index;

	if (!pipeline_compiler.started)
		return;
	pipeline_wait(NULL, 0);
	pthread_mutex_lock(&pipeline_compiler.mutex);
	pipeline_compiler.stop = 1;
	pthread_cond_broadcast(&pipeline_compiler.changed);
	pthread_mutex_unlock(&pipeline_compiler.mutex);
	while (pipeline_compiler.started)
		pthread_join(pipeline_compiler.threads[--pipeline_compiler.started], NULL);
	pipeline_worker_caches_merge(0);
	for (index = 0; index < PIPELINE_WORKERS_MOST; index++)
	{
		if (pipeline_compiler.worker_caches[index] && vk.device && vkDestroyPipelineCache)
			vkDestroyPipelineCache(vk.device, pipeline_compiler.worker_caches[index], NULL);
		pipeline_compiler.worker_caches[index] = VK_NULL_HANDLE;
		pipeline_compiler.worker_dirty[index] = 0;
	}
}

static void host_pass_pipeline_register(VkPipeline pipeline)
{
	uint32_t i;

	if (pipeline == VK_NULL_HANDLE)
		return;
	for (i = 0; i < vk.host_pass_pipeline_count; i++)
		if (vk.host_pass_pipelines[i] == pipeline)
			return;
	if (vk.host_pass_pipeline_count == vk.host_pass_pipeline_capacity)
	{
		uint32_t next_cap = vk.host_pass_pipeline_capacity ? vk.host_pass_pipeline_capacity * 2u : 8u;
		VkPipeline *grown = realloc(vk.host_pass_pipelines, (size_t)next_cap * sizeof(*grown));

		if (!grown)
			return;
		vk.host_pass_pipelines = grown;
		vk.host_pass_pipeline_capacity = next_cap;
	}
	vk.host_pass_pipelines[vk.host_pass_pipeline_count++] = pipeline;
}

XGPU_VK_HIDDEN uint8_t pipeline_layout_kind_of(VkPipeline pipeline)
{
	uint32_t i;

	for (i = 0; i < vk.host_pass_pipeline_count; i++)
		if (vk.host_pass_pipelines[i] == pipeline)
			return XGPU_VULKAN_LAYOUT_HOST_PASS;
	return XGPU_VULKAN_LAYOUT_GAME;
}

int xgpu_vulkan_pipeline_stats_on(void)
{
	return pipeline_stats.on;
}

void xgpu_vulkan_pipeline_stats_log(VkPipeline pipeline, const char *name)
{
	pipeline_stats_log(pipeline, name);
}

/* The stream has 16 vertex sources plus constant attributes, but at most
16 attributes use them. Pack active sources into Vulkan's 16 guaranteed
bindings; the logical constant source (16) is not a valid device binding
on GPUs exposing that minimum. Pipelines and draws use the same mapping. */
static uint32_t vertex_binding(uint32_t used, uint32_t source)
{
	uint32_t binding = 0;

	used &= (1u << source) - 1;
	while (used)
	{
		used &= used - 1;
		binding++;
	}
	return binding;
}

/* ---------- VK_EXT_graphics_pipeline_library (4-part GPL fast-link cache) */

#if defined(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) && defined(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)

#define GPL_BUCKETS 512

struct gpl_vi_key
{
	uint32_t binding_count;
	uint32_t attribute_count;
	VkPrimitiveTopology topology;
	VkVertexInputBindingDescription bindings[XGPU_VULKAN_BINDINGS];
	VkVertexInputAttributeDescription attributes[16];
};

struct gpl_pre_rast_key
{
	VkShaderModule vertex_shader;
	VkPipelineLayout layout;
	VkPolygonMode polygon_mode;
	VkCullModeFlags cull_mode;
	VkFrontFace front_face;
	uint32_t view_mask;
	uint8_t depth_clamp;
	uint8_t depth_bias;
};

struct gpl_frag_shader_key
{
	VkShaderModule pixel_shader;
	VkPipelineLayout layout;
	VkFormat depth_format;
	VkFormat stencil_format;
	VkSampleCountFlagBits samples;
	uint32_t view_mask;
	VkCompareOp depth_compare;
	VkStencilOp stencil_fail;
	VkStencilOp stencil_pass;
	VkStencilOp stencil_depth_fail;
	VkCompareOp stencil_compare;
	uint32_t stencil_read_mask;
	uint32_t stencil_write_mask;
	uint8_t depth_test;
	uint8_t depth_write;
	uint8_t stencil_test;
};

struct gpl_frag_out_key
{
	VkFormat color_formats[1 + XGPU_VULKAN_EXTRA_TARGETS];
	VkFormat depth_format;
	VkFormat stencil_format;
	VkPipelineColorBlendAttachmentState blend_attachments[1 + XGPU_VULKAN_EXTRA_TARGETS];
	VkPipelineColorBlendStateCreateFlags blend_flags;
	VkSampleCountFlagBits samples;
	uint32_t color_attachment_count;
	uint32_t view_mask;
};

struct gpl_vi_entry
{
	struct gpl_vi_entry *next;
	uint64_t hash;
	struct gpl_vi_key key;
	VkPipeline pipeline;
	int ready;
};

struct gpl_pre_rast_entry
{
	struct gpl_pre_rast_entry *next;
	uint64_t hash;
	struct gpl_pre_rast_key key;
	VkPipeline pipeline;
	int ready;
};

struct gpl_frag_shader_entry
{
	struct gpl_frag_shader_entry *next;
	uint64_t hash;
	struct gpl_frag_shader_key key;
	VkPipeline pipeline;
	int ready;
};

struct gpl_frag_out_entry
{
	struct gpl_frag_out_entry *next;
	uint64_t hash;
	struct gpl_frag_out_key key;
	VkPipeline pipeline;
	int ready;
};

static struct
{
	pthread_mutex_t vi_mutex, pre_mutex, fs_mutex, fo_mutex;
	pthread_cond_t vi_cond, pre_cond, fs_cond, fo_cond;
	struct gpl_vi_entry *vi[GPL_BUCKETS];
	struct gpl_pre_rast_entry *pre[GPL_BUCKETS];
	struct gpl_frag_shader_entry *fs[GPL_BUCKETS];
	struct gpl_frag_out_entry *fo[GPL_BUCKETS];
} gpl_cache =
{
	.vi_mutex = PTHREAD_MUTEX_INITIALIZER,
	.pre_mutex = PTHREAD_MUTEX_INITIALIZER,
	.fs_mutex = PTHREAD_MUTEX_INITIALIZER,
	.fo_mutex = PTHREAD_MUTEX_INITIALIZER,
	.vi_cond = PTHREAD_COND_INITIALIZER,
	.pre_cond = PTHREAD_COND_INITIALIZER,
	.fs_cond = PTHREAD_COND_INITIALIZER,
	.fo_cond = PTHREAD_COND_INITIALIZER,
};

static int gpl_can_use(const struct xgpu_vulkan_pipeline_description *description)
{
	if (!vk.has_gpl || !description->vertex_shader || !description->pixel_shader)
		return 0;
	/* Keep VR multiview and diagnostic pipeline-stats capture on monolithic. */
	if (description->view_mask != 0)
		return 0;
	if (pipeline_stats.on && xgpu_vulkan_lt_kernel_name(description->pixel_shader) != NULL)
		return 0;
	return 1;
}

static void gpl_vi_key_fill(const struct xgpu_vulkan_pipeline_description *description, struct gpl_vi_key *key)
{
	uint32_t index, used = 0, attr_count = 0, bind_count = 0;

	memset(key, 0, sizeof(*key));
	for (index = 0; index < 16; index++)
	{
		const struct xgpu_vulkan_attribute *attribute = &description->attributes[index];

		if (attribute->format == VK_FORMAT_UNDEFINED)
			continue;
		key->attributes[attr_count].location = index;
		key->attributes[attr_count].binding = attribute->binding;
		key->attributes[attr_count].format = (VkFormat)attribute->format;
		key->attributes[attr_count].offset = attribute->offset;
		attr_count++;
		used |= 1u << attribute->binding;
	}
	for (index = 0; index < XGPU_VULKAN_BINDINGS; index++)
	{
		if (!(used & (1u << index)))
			continue;
		key->bindings[bind_count].binding = vertex_binding(used, index);
		key->bindings[bind_count].stride = description->strides[index];
		key->bindings[bind_count].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
		bind_count++;
	}
	for (index = 0; index < attr_count; index++)
		key->attributes[index].binding = vertex_binding(used, key->attributes[index].binding);
	key->binding_count = bind_count;
	key->attribute_count = attr_count;
	key->topology = description->primitive_class == XGPU_VULKAN_CLASS_POINTS ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST :
		description->primitive_class == XGPU_VULKAN_CLASS_LINES ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST :
		VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

static void gpl_pre_rast_key_fill(const struct xgpu_vulkan_pipeline_description *description,
	struct gpl_pre_rast_key *key)
{
	memset(key, 0, sizeof(*key));
	key->vertex_shader = description->vertex_shader;
	key->layout = description->layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS ?
		vk.host_pass_layout : vk.pipeline_layout;
	key->polygon_mode = description->fill == 1 ? VK_POLYGON_MODE_LINE :
		description->fill == 2 ? VK_POLYGON_MODE_POINT : VK_POLYGON_MODE_FILL;
	key->cull_mode = !description->cull ? VK_CULL_MODE_NONE :
		description->cull_front ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT;
	key->front_face = description->front_counter_clockwise ?
		VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
	key->view_mask = description->view_mask;
	key->depth_clamp = (description->depth_clamp && vk.capabilities.depth_clamp) ? 1 : 0;
	key->depth_bias = description->depth_bias ? 1 : 0;
}

static void gpl_frag_shader_key_fill(const struct xgpu_vulkan_pipeline_description *description,
	struct gpl_frag_shader_key *key)
{
	VkFormat raw_depth = description->depth_format ? vulkan_format(description->depth_format) : VK_FORMAT_UNDEFINED;

	memset(key, 0, sizeof(*key));
	key->pixel_shader = description->pixel_shader;
	key->layout = description->layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS ?
		vk.host_pass_layout : vk.pipeline_layout;
	key->depth_format = raw_depth == VK_FORMAT_S8_UINT ? VK_FORMAT_UNDEFINED : raw_depth;
	key->stencil_format = raw_depth;
	key->samples = description->samples > 1 ? (VkSampleCountFlagBits)description->samples : VK_SAMPLE_COUNT_1_BIT;
	key->view_mask = description->view_mask;
	if (raw_depth != VK_FORMAT_UNDEFINED)
	{
		key->depth_test = description->depth_test ? 1 : 0;
		if (key->depth_test)
		{
			key->depth_write = description->depth_write ? 1 : 0;
			key->depth_compare = compare_op(XGPU_VULKAN_REVERSED_DEPTH ?
				xgpu_reversed_depth_function(description->depth_function) : description->depth_function);
		}
		key->stencil_test = description->stencil_test ? 1 : 0;
		if (key->stencil_test)
		{
			key->stencil_fail = stencil_op(description->stencil_fail);
			key->stencil_pass = stencil_op(description->stencil_pass);
			key->stencil_depth_fail = stencil_op(description->stencil_depth_fail);
			key->stencil_compare = compare_op(description->stencil_function);
			key->stencil_read_mask = description->stencil_read_mask;
			key->stencil_write_mask = description->stencil_write_mask;
		}
	}
}

static void gpl_blend_canonicalize(VkPipelineColorBlendAttachmentState *att)
{
	if (!att->blendEnable)
	{
		att->srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
		att->dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
		att->colorBlendOp = VK_BLEND_OP_ADD;
		att->srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
		att->dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
		att->alphaBlendOp = VK_BLEND_OP_ADD;
	}
}

static void gpl_frag_out_key_fill(const struct xgpu_vulkan_pipeline_description *description,
	struct gpl_frag_out_key *key)
{
	VkFormat color0 = vulkan_format(description->color_format);
	VkFormat raw_depth = description->depth_format ? vulkan_format(description->depth_format) : VK_FORMAT_UNDEFINED;
	VkPipelineColorBlendAttachmentState att0;
	uint32_t count = 0, i;

	memset(key, 0, sizeof(*key));
	key->depth_format = raw_depth == VK_FORMAT_S8_UINT ? VK_FORMAT_UNDEFINED : raw_depth;
	key->stencil_format = raw_depth;
	key->samples = description->samples > 1 ? (VkSampleCountFlagBits)description->samples : VK_SAMPLE_COUNT_1_BIT;
	key->view_mask = description->view_mask;

	memset(&att0, 0, sizeof(att0));
	if (description->sky_layer_alpha && !description->color_read)
	{
		att0.blendEnable = VK_TRUE;
		if (description->blend)
		{
			att0.srcColorBlendFactor = blend_factor(description->blend_source);
			att0.dstColorBlendFactor = blend_factor(description->blend_destination);
			att0.colorBlendOp = blend_op(description->blend_operation);
			att0.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
			att0.dstAlphaBlendFactor = blend_factor(description->blend_destination);
			att0.alphaBlendOp = VK_BLEND_OP_ADD;
		}
		else
		{
			att0.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
			att0.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
			att0.colorBlendOp = VK_BLEND_OP_ADD;
			att0.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
			att0.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
			att0.alphaBlendOp = VK_BLEND_OP_ADD;
		}
		att0.colorWriteMask = description->color_store ? 0 : 15;
	}
	else
	{
		att0.blendEnable = description->blend && !description->color_read ? VK_TRUE : VK_FALSE;
		att0.srcColorBlendFactor = att0.srcAlphaBlendFactor = blend_factor(description->blend_source);
		att0.dstColorBlendFactor = att0.dstAlphaBlendFactor = blend_factor(description->blend_destination);
		att0.colorBlendOp = att0.alphaBlendOp = blend_op(description->blend_operation);
		att0.colorWriteMask = description->color_store ? 0 : description->color_mask & 15;
	}
	if (color0 != VK_FORMAT_UNDEFINED)
	{
		key->color_formats[0] = color0;
		key->blend_attachments[0] = att0;
		count = 1;
		if (description->motion_format)
		{
			uint32_t extra;

			key->color_formats[1] = vulkan_format(description->motion_format);
			if (description->motion_blended)
				key->blend_attachments[1] = att0;
			key->blend_attachments[1].colorWriteMask = description->motion_mask & 15;
			count = 2;
			for (extra = 0; extra + 1 < XGPU_VULKAN_EXTRA_TARGETS && description->extra_formats[extra]; extra++)
			{
				key->color_formats[2 + extra] = vulkan_format(description->extra_formats[extra]);
				if (description->extra_blended & (1u << extra))
					key->blend_attachments[2 + extra] = att0;
				else if (description->extra_added & (1u << extra))
				{
					key->blend_attachments[2 + extra].blendEnable = VK_TRUE;
					key->blend_attachments[2 + extra].srcColorBlendFactor =
						key->blend_attachments[2 + extra].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
					key->blend_attachments[2 + extra].dstColorBlendFactor =
						key->blend_attachments[2 + extra].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
					key->blend_attachments[2 + extra].colorBlendOp =
						key->blend_attachments[2 + extra].alphaBlendOp = VK_BLEND_OP_ADD;
				}
				key->blend_attachments[2 + extra].colorWriteMask = (description->extra_unwritten & (1u << extra)) ? 0 : 15;
				count = 3 + extra;
			}
		}
	}
	for (i = 0; i < count; i++)
		gpl_blend_canonicalize(&key->blend_attachments[i]);
	key->color_attachment_count = count;
	if (description->color_read && vk.capabilities.raster_order)
		key->blend_flags = VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT;
}

static VkPipeline gpl_create_pipeline_cached(const VkGraphicsPipelineCreateInfo *info,
	VkPipelineCache cache, int probe_shared, VkResult *result, int *used_cache)
{
	VkPipeline pipeline = VK_NULL_HANDLE;
	VkPipelineCache compile_cache;
	int shared_has_data = __atomic_load_n(&vk.pipeline_cache_has_data, __ATOMIC_ACQUIRE);

	if (probe_shared && cache && vk.pipeline_cache && vk.pipeline_cache_control && shared_has_data)
	{
		VkGraphicsPipelineCreateInfo probe = *info;
		VkResult probe_result;

		probe.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
		pipeline_cache_rdlock();
		probe_result = vkCreateGraphicsPipelines(vk.device, vk.pipeline_cache, 1, &probe, NULL, &pipeline);
		pipeline_cache_rdunlock();
		if (probe_result == VK_SUCCESS && pipeline != VK_NULL_HANDLE)
		{
			*result = VK_SUCCESS;
			return pipeline;
		}
		pipeline = VK_NULL_HANDLE;
	}
	compile_cache = cache && (vk.pipeline_cache_control || !shared_has_data) ? cache : vk.pipeline_cache;
	if (compile_cache == vk.pipeline_cache && vk.pipeline_cache)
	{
		pipeline_cache_rdlock();
		*result = vkCreateGraphicsPipelines(vk.device, compile_cache, 1, info, NULL, &pipeline);
		pipeline_cache_rdunlock();
	}
	else
		*result = vkCreateGraphicsPipelines(vk.device, compile_cache, 1, info, NULL, &pipeline);
	if (*result == VK_SUCCESS)
	{
		if (compile_cache == cache && cache && used_cache)
			*used_cache = 1;
		else if (compile_cache == vk.pipeline_cache && vk.pipeline_cache)
			__atomic_store_n(&vk.pipeline_cache_has_data, 1, __ATOMIC_RELEASE);
	}
	return pipeline;
}

static VkPipeline gpl_get_vi(const struct gpl_vi_key *key, VkPipelineCache cache, int probe_shared, int *used_cache)
{
	uint64_t hash = bytes_hash64(key, sizeof(*key));
	uint32_t bucket = (uint32_t)(hash % GPL_BUCKETS);
	struct gpl_vi_entry *entry;
	VkPipeline pipeline = VK_NULL_HANDLE;
	VkResult res = VK_ERROR_UNKNOWN;

	pthread_mutex_lock(&gpl_cache.vi_mutex);
	for (entry = gpl_cache.vi[bucket]; entry; entry = entry->next)
	{
		if (entry->hash == hash && !memcmp(&entry->key, key, sizeof(*key)))
		{
			while (!entry->ready)
				pthread_cond_wait(&gpl_cache.vi_cond, &gpl_cache.vi_mutex);
			pipeline = entry->pipeline;
			pthread_mutex_unlock(&gpl_cache.vi_mutex);
			return pipeline;
		}
	}
	entry = calloc(1, sizeof(*entry));
	if (!entry)
	{
		pthread_mutex_unlock(&gpl_cache.vi_mutex);
		return VK_NULL_HANDLE;
	}
	entry->hash = hash;
	entry->key = *key;
	entry->next = gpl_cache.vi[bucket];
	gpl_cache.vi[bucket] = entry;
	pthread_mutex_unlock(&gpl_cache.vi_mutex);

	{
		static const VkDynamicState vi_dynamic_states[] = { VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY };
		VkPipelineVertexInputStateCreateInfo vertex_input;
		VkPipelineInputAssemblyStateCreateInfo assembly;
		VkPipelineDynamicStateCreateInfo dynamic;
		VkGraphicsPipelineLibraryCreateInfoEXT lib_info;
		VkGraphicsPipelineCreateInfo info;

		memset(&vertex_input, 0, sizeof(vertex_input));
		vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
		vertex_input.vertexBindingDescriptionCount = key->binding_count;
		vertex_input.pVertexBindingDescriptions = key->binding_count ? key->bindings : NULL;
		vertex_input.vertexAttributeDescriptionCount = key->attribute_count;
		vertex_input.pVertexAttributeDescriptions = key->attribute_count ? key->attributes : NULL;

		memset(&assembly, 0, sizeof(assembly));
		assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
		assembly.topology = key->topology;

		memset(&dynamic, 0, sizeof(dynamic));
		dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
		dynamic.dynamicStateCount = 1;
		dynamic.pDynamicStates = vi_dynamic_states;

		memset(&lib_info, 0, sizeof(lib_info));
		lib_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT;
		lib_info.flags = VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT;

		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
		info.pNext = &lib_info;
		info.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT;
		info.pVertexInputState = &vertex_input;
		info.pInputAssemblyState = &assembly;
		info.pDynamicState = &dynamic;

		pipeline = gpl_create_pipeline_cached(&info, cache, probe_shared, &res, used_cache);
		if (res != VK_SUCCESS)
			pipeline = VK_NULL_HANDLE;
	}

	pthread_mutex_lock(&gpl_cache.vi_mutex);
	entry->pipeline = pipeline;
	entry->ready = 1;
	pthread_cond_broadcast(&gpl_cache.vi_cond);
	pthread_mutex_unlock(&gpl_cache.vi_mutex);
	if (pipeline != VK_NULL_HANDLE)
	{
		__atomic_add_fetch(&vk.gpl_parts_built, 1, __ATOMIC_RELAXED);
		__atomic_add_fetch(&vk.gpl_part_counts[0], 1, __ATOMIC_RELAXED);
	}
	return pipeline;
}

static VkPipeline gpl_get_pre_rast(const struct gpl_pre_rast_key *key, VkPipelineCache cache, int probe_shared,
	int *used_cache)
{
	uint64_t hash = bytes_hash64(key, sizeof(*key));
	uint32_t bucket = (uint32_t)(hash % GPL_BUCKETS);
	struct gpl_pre_rast_entry *entry;
	VkPipeline pipeline = VK_NULL_HANDLE;
	VkResult res = VK_ERROR_UNKNOWN;

	pthread_mutex_lock(&gpl_cache.pre_mutex);
	for (entry = gpl_cache.pre[bucket]; entry; entry = entry->next)
	{
		if (entry->hash == hash && !memcmp(&entry->key, key, sizeof(*key)))
		{
			while (!entry->ready)
				pthread_cond_wait(&gpl_cache.pre_cond, &gpl_cache.pre_mutex);
			pipeline = entry->pipeline;
			pthread_mutex_unlock(&gpl_cache.pre_mutex);
			return pipeline;
		}
	}
	entry = calloc(1, sizeof(*entry));
	if (!entry)
	{
		pthread_mutex_unlock(&gpl_cache.pre_mutex);
		return VK_NULL_HANDLE;
	}
	entry->hash = hash;
	entry->key = *key;
	entry->next = gpl_cache.pre[bucket];
	gpl_cache.pre[bucket] = entry;
	pthread_mutex_unlock(&gpl_cache.pre_mutex);

	{
		static const VkDynamicState pre_dynamic_states[] =
		{
			VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS,
		};
		VkPipelineShaderStageCreateInfo stage;
		VkPipelineViewportStateCreateInfo viewport;
		VkPipelineRasterizationStateCreateInfo raster;
		VkPipelineDynamicStateCreateInfo dynamic;
		VkPipelineRenderingCreateInfo rendering;
		VkGraphicsPipelineLibraryCreateInfoEXT lib_info;
		VkGraphicsPipelineCreateInfo info;

		memset(&stage, 0, sizeof(stage));
		stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stage.stage = VK_SHADER_STAGE_VERTEX_BIT;
		stage.module = key->vertex_shader;
		stage.pName = "main";

		memset(&viewport, 0, sizeof(viewport));
		viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
		viewport.viewportCount = 1;
		viewport.scissorCount = 1;

		memset(&raster, 0, sizeof(raster));
		raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
		raster.depthClampEnable = key->depth_clamp ? VK_TRUE : VK_FALSE;
		raster.polygonMode = key->polygon_mode;
		raster.cullMode = key->cull_mode;
		raster.frontFace = key->front_face;
		raster.depthBiasEnable = key->depth_bias ? VK_TRUE : VK_FALSE;
		raster.lineWidth = 1.0f;

		memset(&dynamic, 0, sizeof(dynamic));
		dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
		dynamic.dynamicStateCount = sizeof(pre_dynamic_states) / sizeof(pre_dynamic_states[0]);
		dynamic.pDynamicStates = pre_dynamic_states;

		memset(&rendering, 0, sizeof(rendering));
		rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
		rendering.viewMask = key->view_mask;

		memset(&lib_info, 0, sizeof(lib_info));
		lib_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT;
		lib_info.pNext = &rendering;
		lib_info.flags = VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT;

		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
		info.pNext = &lib_info;
		info.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT;
		info.stageCount = 1;
		info.pStages = &stage;
		info.pViewportState = &viewport;
		info.pRasterizationState = &raster;
		info.pDynamicState = &dynamic;
		info.layout = key->layout;

		pipeline = gpl_create_pipeline_cached(&info, cache, probe_shared, &res, used_cache);
		if (res != VK_SUCCESS)
			pipeline = VK_NULL_HANDLE;
	}

	pthread_mutex_lock(&gpl_cache.pre_mutex);
	entry->pipeline = pipeline;
	entry->ready = 1;
	pthread_cond_broadcast(&gpl_cache.pre_cond);
	pthread_mutex_unlock(&gpl_cache.pre_mutex);
	if (pipeline != VK_NULL_HANDLE)
	{
		__atomic_add_fetch(&vk.gpl_parts_built, 1, __ATOMIC_RELAXED);
		__atomic_add_fetch(&vk.gpl_part_counts[1], 1, __ATOMIC_RELAXED);
	}
	return pipeline;
}

static VkPipeline gpl_get_frag_shader(const struct gpl_frag_shader_key *key, VkPipelineCache cache, int probe_shared,
	int *used_cache)
{
	uint64_t hash = bytes_hash64(key, sizeof(*key));
	uint32_t bucket = (uint32_t)(hash % GPL_BUCKETS);
	struct gpl_frag_shader_entry *entry;
	VkPipeline pipeline = VK_NULL_HANDLE;
	VkResult res = VK_ERROR_UNKNOWN;

	pthread_mutex_lock(&gpl_cache.fs_mutex);
	for (entry = gpl_cache.fs[bucket]; entry; entry = entry->next)
	{
		if (entry->hash == hash && !memcmp(&entry->key, key, sizeof(*key)))
		{
			while (!entry->ready)
				pthread_cond_wait(&gpl_cache.fs_cond, &gpl_cache.fs_mutex);
			pipeline = entry->pipeline;
			pthread_mutex_unlock(&gpl_cache.fs_mutex);
			return pipeline;
		}
	}
	entry = calloc(1, sizeof(*entry));
	if (!entry)
	{
		pthread_mutex_unlock(&gpl_cache.fs_mutex);
		return VK_NULL_HANDLE;
	}
	entry->hash = hash;
	entry->key = *key;
	entry->next = gpl_cache.fs[bucket];
	gpl_cache.fs[bucket] = entry;
	pthread_mutex_unlock(&gpl_cache.fs_mutex);

	{
		static const VkDynamicState fs_dynamic_states[] = { VK_DYNAMIC_STATE_STENCIL_REFERENCE };
		VkPipelineShaderStageCreateInfo stage;
		VkPipelineMultisampleStateCreateInfo multisample;
		VkPipelineDepthStencilStateCreateInfo depth_stencil;
		VkPipelineDynamicStateCreateInfo dynamic;
		VkPipelineRenderingCreateInfo rendering;
		VkGraphicsPipelineLibraryCreateInfoEXT lib_info;
		VkGraphicsPipelineCreateInfo info;

		memset(&stage, 0, sizeof(stage));
		stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stage.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
		stage.module = key->pixel_shader;
		stage.pName = "main";

		memset(&multisample, 0, sizeof(multisample));
		multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
		multisample.rasterizationSamples = key->samples;

		memset(&depth_stencil, 0, sizeof(depth_stencil));
		depth_stencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
		depth_stencil.depthTestEnable = key->depth_test ? VK_TRUE : VK_FALSE;
		depth_stencil.depthWriteEnable = key->depth_write ? VK_TRUE : VK_FALSE;
		depth_stencil.depthCompareOp = key->depth_compare;
		depth_stencil.stencilTestEnable = key->stencil_test ? VK_TRUE : VK_FALSE;
		depth_stencil.front.failOp = key->stencil_fail;
		depth_stencil.front.passOp = key->stencil_pass;
		depth_stencil.front.depthFailOp = key->stencil_depth_fail;
		depth_stencil.front.compareOp = key->stencil_compare;
		depth_stencil.front.compareMask = key->stencil_read_mask;
		depth_stencil.front.writeMask = key->stencil_write_mask;
		depth_stencil.back = depth_stencil.front;
		depth_stencil.minDepthBounds = 0.0f;
		depth_stencil.maxDepthBounds = 1.0f;

		memset(&dynamic, 0, sizeof(dynamic));
		dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
		dynamic.dynamicStateCount = 1;
		dynamic.pDynamicStates = fs_dynamic_states;

		memset(&rendering, 0, sizeof(rendering));
		rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
		rendering.viewMask = key->view_mask;
		rendering.depthAttachmentFormat = key->depth_format;
		rendering.stencilAttachmentFormat = key->stencil_format;

		memset(&lib_info, 0, sizeof(lib_info));
		lib_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT;
		lib_info.pNext = &rendering;
		lib_info.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;

		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
		info.pNext = &lib_info;
		info.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT;
		info.stageCount = 1;
		info.pStages = &stage;
		info.pMultisampleState = &multisample;
		info.pDepthStencilState = &depth_stencil;
		info.pDynamicState = &dynamic;
		info.layout = key->layout;

		pipeline = gpl_create_pipeline_cached(&info, cache, probe_shared, &res, used_cache);
		if (res != VK_SUCCESS)
			pipeline = VK_NULL_HANDLE;
	}

	pthread_mutex_lock(&gpl_cache.fs_mutex);
	entry->pipeline = pipeline;
	entry->ready = 1;
	pthread_cond_broadcast(&gpl_cache.fs_cond);
	pthread_mutex_unlock(&gpl_cache.fs_mutex);
	if (pipeline != VK_NULL_HANDLE)
	{
		__atomic_add_fetch(&vk.gpl_parts_built, 1, __ATOMIC_RELAXED);
		__atomic_add_fetch(&vk.gpl_part_counts[2], 1, __ATOMIC_RELAXED);
	}
	return pipeline;
}

static VkPipeline gpl_get_frag_out(const struct gpl_frag_out_key *key, VkPipelineCache cache, int probe_shared,
	int *used_cache)
{
	uint64_t hash = bytes_hash64(key, sizeof(*key));
	uint32_t bucket = (uint32_t)(hash % GPL_BUCKETS);
	struct gpl_frag_out_entry *entry;
	VkPipeline pipeline = VK_NULL_HANDLE;
	VkResult res = VK_ERROR_UNKNOWN;

	pthread_mutex_lock(&gpl_cache.fo_mutex);
	for (entry = gpl_cache.fo[bucket]; entry; entry = entry->next)
	{
		if (entry->hash == hash && !memcmp(&entry->key, key, sizeof(*key)))
		{
			while (!entry->ready)
				pthread_cond_wait(&gpl_cache.fo_cond, &gpl_cache.fo_mutex);
			pipeline = entry->pipeline;
			pthread_mutex_unlock(&gpl_cache.fo_mutex);
			return pipeline;
		}
	}
	entry = calloc(1, sizeof(*entry));
	if (!entry)
	{
		pthread_mutex_unlock(&gpl_cache.fo_mutex);
		return VK_NULL_HANDLE;
	}
	entry->hash = hash;
	entry->key = *key;
	entry->next = gpl_cache.fo[bucket];
	gpl_cache.fo[bucket] = entry;
	pthread_mutex_unlock(&gpl_cache.fo_mutex);

	{
		static const VkDynamicState fo_dynamic_states[] = { VK_DYNAMIC_STATE_BLEND_CONSTANTS };
		VkPipelineMultisampleStateCreateInfo multisample;
		VkPipelineColorBlendStateCreateInfo blend;
		VkPipelineDynamicStateCreateInfo dynamic;
		VkPipelineRenderingCreateInfo rendering;
		VkGraphicsPipelineLibraryCreateInfoEXT lib_info;
		VkGraphicsPipelineCreateInfo info;

		memset(&multisample, 0, sizeof(multisample));
		multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
		multisample.rasterizationSamples = key->samples;

		memset(&blend, 0, sizeof(blend));
		blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
		blend.flags = key->blend_flags;
		blend.attachmentCount = key->color_attachment_count;
		blend.pAttachments = key->color_attachment_count ? key->blend_attachments : NULL;

		memset(&dynamic, 0, sizeof(dynamic));
		dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
		dynamic.dynamicStateCount = 1;
		dynamic.pDynamicStates = fo_dynamic_states;

		memset(&rendering, 0, sizeof(rendering));
		rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
		rendering.viewMask = key->view_mask;
		rendering.colorAttachmentCount = key->color_attachment_count;
		rendering.pColorAttachmentFormats = key->color_attachment_count ? key->color_formats : NULL;
		rendering.depthAttachmentFormat = key->depth_format;
		rendering.stencilAttachmentFormat = key->stencil_format;

		memset(&lib_info, 0, sizeof(lib_info));
		lib_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT;
		lib_info.pNext = &rendering;
		lib_info.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT;

		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
		info.pNext = &lib_info;
		info.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT;
		info.pMultisampleState = &multisample;
		info.pColorBlendState = &blend;
		info.pDynamicState = &dynamic;

		pipeline = gpl_create_pipeline_cached(&info, cache, probe_shared, &res, used_cache);
		if (res != VK_SUCCESS)
			pipeline = VK_NULL_HANDLE;
	}

	pthread_mutex_lock(&gpl_cache.fo_mutex);
	entry->pipeline = pipeline;
	entry->ready = 1;
	pthread_cond_broadcast(&gpl_cache.fo_cond);
	pthread_mutex_unlock(&gpl_cache.fo_mutex);
	if (pipeline != VK_NULL_HANDLE)
	{
		__atomic_add_fetch(&vk.gpl_parts_built, 1, __ATOMIC_RELAXED);
		__atomic_add_fetch(&vk.gpl_part_counts[3], 1, __ATOMIC_RELAXED);
	}
	return pipeline;
}

/* True when both shader library parts (pre-rasterization and fragment shader)
are already compiled and cached, so the render thread can fast-link in <0.05 ms
without stalling on SPIR-V compilation or skipping the draw. */
static int gpl_can_fast_link_now(const struct xgpu_vulkan_pipeline_description *description)
{
	struct gpl_pre_rast_key pre_key;
	struct gpl_frag_shader_key fs_key;
	uint64_t pre_hash, fs_hash;
	struct gpl_pre_rast_entry *pre;
	struct gpl_frag_shader_entry *fs;
	int pre_ready = 0, fs_ready = 0;

	if (!gpl_can_use(description))
		return 0;
	gpl_pre_rast_key_fill(description, &pre_key);
	pre_hash = bytes_hash64(&pre_key, sizeof(pre_key));
	pthread_mutex_lock(&gpl_cache.pre_mutex);
	for (pre = gpl_cache.pre[pre_hash % GPL_BUCKETS]; pre; pre = pre->next)
	{
		if (pre->hash == pre_hash && !memcmp(&pre->key, &pre_key, sizeof(pre_key)))
		{
			pre_ready = pre->ready && pre->pipeline != VK_NULL_HANDLE;
			break;
		}
	}
	pthread_mutex_unlock(&gpl_cache.pre_mutex);
	if (!pre_ready)
		return 0;
	gpl_frag_shader_key_fill(description, &fs_key);
	fs_hash = bytes_hash64(&fs_key, sizeof(fs_key));
	pthread_mutex_lock(&gpl_cache.fs_mutex);
	for (fs = gpl_cache.fs[fs_hash % GPL_BUCKETS]; fs; fs = fs->next)
	{
		if (fs->hash == fs_hash && !memcmp(&fs->key, &fs_key, sizeof(fs_key)))
		{
			fs_ready = fs->ready && fs->pipeline != VK_NULL_HANDLE;
			break;
		}
	}
	pthread_mutex_unlock(&gpl_cache.fs_mutex);
	return fs_ready;
}

static VkPipeline pipeline_build_gpl(const struct xgpu_vulkan_pipeline_description *description,
	VkPipelineCache cache, int probe_shared, int lto, VkResult *result, double *elapsed, int *used_cache)
{
	struct gpl_vi_key vi_key;
	struct gpl_pre_rast_key pre_key;
	struct gpl_frag_shader_key fs_key;
	struct gpl_frag_out_key fo_key;
	VkPipeline libs[4];
	VkPipelineLibraryCreateInfoKHR link_libs;
	VkGraphicsPipelineCreateInfo link_info;
	VkPipeline pipeline = VK_NULL_HANDLE;
	double started;

	started = seconds_now();
	gpl_vi_key_fill(description, &vi_key);
	gpl_pre_rast_key_fill(description, &pre_key);
	gpl_frag_shader_key_fill(description, &fs_key);
	gpl_frag_out_key_fill(description, &fo_key);

	libs[0] = gpl_get_vi(&vi_key, cache, probe_shared, used_cache);
	libs[1] = gpl_get_pre_rast(&pre_key, cache, probe_shared, used_cache);
	libs[2] = gpl_get_frag_shader(&fs_key, cache, probe_shared, used_cache);
	libs[3] = gpl_get_frag_out(&fo_key, cache, probe_shared, used_cache);
	if (!libs[0] || !libs[1] || !libs[2] || !libs[3])
	{
		*result = VK_ERROR_INITIALIZATION_FAILED;
		*elapsed = seconds_now() - started;
		return VK_NULL_HANDLE;
	}

	memset(&link_libs, 0, sizeof(link_libs));
	link_libs.sType = VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR;
	link_libs.libraryCount = 4;
	link_libs.pLibraries = libs;

	memset(&link_info, 0, sizeof(link_info));
	link_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	link_info.pNext = &link_libs;
	link_info.flags = lto ? VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT : 0;
	link_info.layout = pre_key.layout;

	pipeline = gpl_create_pipeline_cached(&link_info, cache, probe_shared, result, used_cache);
	*elapsed = seconds_now() - started;
	if (*result == VK_SUCCESS && pipeline != VK_NULL_HANDLE)
	{
		if (lto)
			__atomic_add_fetch(&vk.gpl_lto_links, 1, __ATOMIC_RELAXED);
		else
		{
			__atomic_add_fetch(&vk.gpl_fast_links, 1, __ATOMIC_RELAXED);
			vk.gpl_fast_link_seconds += *elapsed;
			vk.gpl_last_fast_linked = 1;
			vk.gpl_last_fast_link_ms = *elapsed * 1000.0;
		}
	}
	return pipeline;
}

XGPU_VK_HIDDEN void gpl_destroy(void)
{
	uint32_t i;

	pthread_mutex_lock(&gpl_cache.vi_mutex);
	for (i = 0; i < GPL_BUCKETS; i++)
	{
		struct gpl_vi_entry *e = gpl_cache.vi[i];

		while (e)
		{
			struct gpl_vi_entry *next = e->next;

			if (e->pipeline && vk.device && vkDestroyPipeline)
				vkDestroyPipeline(vk.device, e->pipeline, NULL);
			free(e);
			e = next;
		}
		gpl_cache.vi[i] = NULL;
	}
	pthread_mutex_unlock(&gpl_cache.vi_mutex);

	pthread_mutex_lock(&gpl_cache.pre_mutex);
	for (i = 0; i < GPL_BUCKETS; i++)
	{
		struct gpl_pre_rast_entry *e = gpl_cache.pre[i];

		while (e)
		{
			struct gpl_pre_rast_entry *next = e->next;

			if (e->pipeline && vk.device && vkDestroyPipeline)
				vkDestroyPipeline(vk.device, e->pipeline, NULL);
			free(e);
			e = next;
		}
		gpl_cache.pre[i] = NULL;
	}
	pthread_mutex_unlock(&gpl_cache.pre_mutex);

	pthread_mutex_lock(&gpl_cache.fs_mutex);
	for (i = 0; i < GPL_BUCKETS; i++)
	{
		struct gpl_frag_shader_entry *e = gpl_cache.fs[i];

		while (e)
		{
			struct gpl_frag_shader_entry *next = e->next;

			if (e->pipeline && vk.device && vkDestroyPipeline)
				vkDestroyPipeline(vk.device, e->pipeline, NULL);
			free(e);
			e = next;
		}
		gpl_cache.fs[i] = NULL;
	}
	pthread_mutex_unlock(&gpl_cache.fs_mutex);

	pthread_mutex_lock(&gpl_cache.fo_mutex);
	for (i = 0; i < GPL_BUCKETS; i++)
	{
		struct gpl_frag_out_entry *e = gpl_cache.fo[i];

		while (e)
		{
			struct gpl_frag_out_entry *next = e->next;

			if (e->pipeline && vk.device && vkDestroyPipeline)
				vkDestroyPipeline(vk.device, e->pipeline, NULL);
			free(e);
			e = next;
		}
		gpl_cache.fo[i] = NULL;
	}
	pthread_mutex_unlock(&gpl_cache.fo_mutex);
}

#else

XGPU_VK_HIDDEN void gpl_destroy(void)
{
}

#endif

int xgpu_vulkan_gpl_active(void)
{
	return vk.has_gpl;
}

void xgpu_vulkan_gpl_stats(uint64_t *fast_links, uint64_t *parts_built, double *fast_link_ms)
{
	if (fast_links)
		*fast_links = __atomic_load_n(&vk.gpl_fast_links, __ATOMIC_RELAXED);
	if (parts_built)
		*parts_built = __atomic_load_n(&vk.gpl_parts_built, __ATOMIC_RELAXED);
	if (fast_link_ms)
		*fast_link_ms = vk.gpl_fast_link_seconds * 1000.0;
}

int xgpu_vulkan_gpl_last_fast_linked(double *elapsed_ms)
{
	if (elapsed_ms)
		*elapsed_ms = vk.gpl_last_fast_link_ms;
	return vk.gpl_last_fast_linked;
}

static VkPipeline pipeline_build_cached(const struct xgpu_vulkan_pipeline_description *description,
	VkPipelineCache cache, int probe_shared, VkResult *result, double *elapsed, int *used_cache)
{
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription bindings[XGPU_VULKAN_BINDINGS];
	VkVertexInputAttributeDescription attributes[16];
	VkPipelineVertexInputStateCreateInfo vertex_input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkPipelineViewportStateCreateInfo viewport;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo multisample;
	VkPipelineDepthStencilStateCreateInfo depth_stencil;
	VkPipelineColorBlendAttachmentState blend_attachments[1 + XGPU_VULKAN_EXTRA_TARGETS];
	VkPipelineColorBlendStateCreateInfo blend;
	VkPipelineDynamicStateCreateInfo dynamic;
	VkPipelineRenderingCreateInfo rendering;
	VkGraphicsPipelineCreateInfo info;
	VkFormat color_formats[1 + XGPU_VULKAN_EXTRA_TARGETS] = { vulkan_format(description->color_format),
		vulkan_format(description->motion_format) };
	VkFormat depth_format = description->depth_format ? vulkan_format(description->depth_format) : VK_FORMAT_UNDEFINED;
	static const VkDynamicState dynamic_states[] =
	{
		VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
		VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
	};
	uint32_t binding_count = 0, attribute_count = 0, index, used = 0;
	VkPipeline pipeline = VK_NULL_HANDLE;
	double started;

	if (used_cache)
		*used_cache = 0;
#if defined(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) && defined(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)
	if (gpl_can_use(description))
	{
		host_load_trace("vulkan.pipeline.driver.begin", "hash=%08x", description_hash(description));
		pipeline = pipeline_build_gpl(description, cache, probe_shared, probe_shared != 0,
			result, elapsed, used_cache);
		host_load_trace("vulkan.pipeline.driver.end", "hash=%08x result=%d", description_hash(description), *result);
		if (*result == VK_SUCCESS && pipeline != VK_NULL_HANDLE)
			return pipeline;
		pipeline = VK_NULL_HANDLE;
	}
#endif

	memset(stages, 0, sizeof(stages));
	stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = description->vertex_shader;
	stages[0].pName = "main";
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = description->pixel_shader;
	stages[1].pName = "main";

	for (index = 0; index < 16; index++)
	{
		const struct xgpu_vulkan_attribute *attribute = &description->attributes[index];

		if (attribute->format == VK_FORMAT_UNDEFINED)
			continue;
		attributes[attribute_count].location = index;
		attributes[attribute_count].binding = attribute->binding;
		attributes[attribute_count].format = (VkFormat)attribute->format;
		attributes[attribute_count].offset = attribute->offset;
		attribute_count++;
		used |= 1u << attribute->binding;
	}
	for (index = 0; index < XGPU_VULKAN_BINDINGS; index++)
	{
		if (!(used & (1u << index)))
			continue;
		bindings[binding_count].binding = vertex_binding(used, index);
		bindings[binding_count].stride = description->strides[index];
		bindings[binding_count].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
		binding_count++;
	}
	for (index = 0; index < attribute_count; index++)
		attributes[index].binding = vertex_binding(used, attributes[index].binding);
	memset(&vertex_input, 0, sizeof(vertex_input));
	vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	vertex_input.vertexBindingDescriptionCount = binding_count;
	vertex_input.pVertexBindingDescriptions = bindings;
	vertex_input.vertexAttributeDescriptionCount = attribute_count;
	vertex_input.pVertexAttributeDescriptions = attributes;

	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = description->primitive_class == XGPU_VULKAN_CLASS_POINTS ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST :
		description->primitive_class == XGPU_VULKAN_CLASS_LINES ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST :
		VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	memset(&viewport, 0, sizeof(viewport));
	viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport.viewportCount = 1;
	viewport.scissorCount = 1;

	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.depthClampEnable = description->depth_clamp && vk.capabilities.depth_clamp;
	raster.polygonMode = description->fill == 1 ? VK_POLYGON_MODE_LINE : description->fill == 2 ? VK_POLYGON_MODE_POINT :
		VK_POLYGON_MODE_FILL;
	raster.cullMode = !description->cull ? VK_CULL_MODE_NONE : description->cull_front ? VK_CULL_MODE_FRONT_BIT :
		VK_CULL_MODE_BACK_BIT;
	raster.frontFace = description->front_counter_clockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
	raster.depthBiasEnable = description->depth_bias ? VK_TRUE : VK_FALSE;
	raster.lineWidth = 1.0f;

	memset(&multisample, 0, sizeof(multisample));
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = description->samples > 1 ? (VkSampleCountFlagBits)description->samples :
		VK_SAMPLE_COUNT_1_BIT;

	memset(&depth_stencil, 0, sizeof(depth_stencil));
	depth_stencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	if (depth_format != VK_FORMAT_UNDEFINED)
	{
		/* (depth is written only where it is tested, as OpenGL has it) */
		depth_stencil.depthTestEnable = description->depth_test ? VK_TRUE : VK_FALSE;
		depth_stencil.depthWriteEnable = description->depth_test && description->depth_write ? VK_TRUE : VK_FALSE;
		depth_stencil.depthCompareOp = compare_op(XGPU_VULKAN_REVERSED_DEPTH ?
			xgpu_reversed_depth_function(description->depth_function) : description->depth_function);
		depth_stencil.stencilTestEnable = description->stencil_test ? VK_TRUE : VK_FALSE;
		depth_stencil.front.failOp = stencil_op(description->stencil_fail);
		depth_stencil.front.passOp = stencil_op(description->stencil_pass);
		depth_stencil.front.depthFailOp = stencil_op(description->stencil_depth_fail);
		depth_stencil.front.compareOp = compare_op(description->stencil_function);
		depth_stencil.front.compareMask = description->stencil_read_mask;
		depth_stencil.front.writeMask = description->stencil_write_mask;
		depth_stencil.back = depth_stencil.front;
	}
	depth_stencil.minDepthBounds = 0.0f;
	depth_stencil.maxDepthBounds = 1.0f;

	memset(&blend_attachments[0], 0, sizeof(blend_attachments[0]));
	/* (display.hdr: a pixel shader that reads the pixel it draws over
	blends with it itself) */
	if (description->sky_layer_alpha && !description->color_read)
	{
		/* Track exact background transmittance T_bg (initial dst.a = 1.0) in alpha:
		   opaque -> dst.a = 0; alpha-blend -> dst.a *= (1 - src.a); additive -> dst.a *= 1. */
		blend_attachments[0].blendEnable = VK_TRUE;
		if (description->blend)
		{
			blend_attachments[0].srcColorBlendFactor = blend_factor(description->blend_source);
			blend_attachments[0].dstColorBlendFactor = blend_factor(description->blend_destination);
			blend_attachments[0].colorBlendOp = blend_op(description->blend_operation);
			blend_attachments[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
			blend_attachments[0].dstAlphaBlendFactor = blend_factor(description->blend_destination);
			blend_attachments[0].alphaBlendOp = VK_BLEND_OP_ADD;
		}
		else
		{
			blend_attachments[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
			blend_attachments[0].dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
			blend_attachments[0].colorBlendOp = VK_BLEND_OP_ADD;
			blend_attachments[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
			blend_attachments[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
			blend_attachments[0].alphaBlendOp = VK_BLEND_OP_ADD;
		}
		blend_attachments[0].colorWriteMask = description->color_store ? 0 : 15;
	}
	else
	{
		blend_attachments[0].blendEnable = description->blend && !description->color_read ? VK_TRUE : VK_FALSE;
		blend_attachments[0].srcColorBlendFactor = blend_attachments[0].srcAlphaBlendFactor =
			blend_factor(description->blend_source);
		blend_attachments[0].dstColorBlendFactor = blend_attachments[0].dstAlphaBlendFactor =
			blend_factor(description->blend_destination);
		blend_attachments[0].colorBlendOp = blend_attachments[0].alphaBlendOp = blend_op(description->blend_operation);
		blend_attachments[0].colorWriteMask = description->color_store ? 0 : description->color_mask & 15;
	}
	memset(&blend, 0, sizeof(blend));
	blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = color_formats[0] != VK_FORMAT_UNDEFINED ? 1 : 0;
	blend.pAttachments = blend_attachments;
	/* (display.temporal_aa: the motion, written through its own mask, never
	blended) */
	if (color_formats[0] != VK_FORMAT_UNDEFINED && description->motion_format)
	{
		uint32_t extra;

		memset(&blend_attachments[1], 0, sizeof(blend_attachments[1]));
		/* (a decal into the material pass's targets: blended as the first) */
		if (description->motion_blended)
			blend_attachments[1] = blend_attachments[0];
		blend_attachments[1].colorWriteMask = description->motion_mask & 15;
		blend.attachmentCount = 2;
		/* (the extra attachments past it: written whole, never blended; or,
		a decal's, blended as the first or added to) */
		for (extra = 0; extra + 1 < XGPU_VULKAN_EXTRA_TARGETS && description->extra_formats[extra]; extra++)
		{
			color_formats[2 + extra] = vulkan_format(description->extra_formats[extra]);
			memset(&blend_attachments[2 + extra], 0, sizeof(blend_attachments[2 + extra]));
			if (description->extra_blended & (1u << extra))
				blend_attachments[2 + extra] = blend_attachments[0];
			else if (description->extra_added & (1u << extra))
			{
				blend_attachments[2 + extra].blendEnable = VK_TRUE;
				blend_attachments[2 + extra].srcColorBlendFactor = blend_attachments[2 + extra].srcAlphaBlendFactor =
					VK_BLEND_FACTOR_ONE;
				blend_attachments[2 + extra].dstColorBlendFactor = blend_attachments[2 + extra].dstAlphaBlendFactor =
					VK_BLEND_FACTOR_ONE;
				blend_attachments[2 + extra].colorBlendOp = blend_attachments[2 + extra].alphaBlendOp =
					VK_BLEND_OP_ADD;
			}
			blend_attachments[2 + extra].colorWriteMask = (description->extra_unwritten & (1u << extra)) ? 0 : 15;
			blend.attachmentCount = 3 + extra;
		}
	}
	if (description->color_read && vk.capabilities.raster_order)
		blend.flags = VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT;

	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic.dynamicStateCount = sizeof(dynamic_states) / sizeof(dynamic_states[0]);
	dynamic.pDynamicStates = dynamic_states;

	memset(&rendering, 0, sizeof(rendering));
	rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
	rendering.viewMask = description->view_mask;
	rendering.colorAttachmentCount = blend.attachmentCount;
	rendering.pColorAttachmentFormats = color_formats;
	/* (a stencil alone: XGPU_VULKAN_FORMAT_S8) */
	rendering.depthAttachmentFormat = depth_format == VK_FORMAT_S8_UINT ? VK_FORMAT_UNDEFINED : depth_format;
	rendering.stencilAttachmentFormat = depth_format;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	info.pNext = &rendering;
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &vertex_input;
	info.pInputAssemblyState = &assembly;
	info.pViewportState = &viewport;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &multisample;
	info.pDepthStencilState = &depth_stencil;
	info.pColorBlendState = &blend;
	info.pDynamicState = &dynamic;
	info.layout = description->layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS ?
		vk.host_pass_layout : vk.pipeline_layout;
	if (description->vertex_shader && description->pixel_shader)
	{
		VkPipelineCache compile_cache;
		int capture_stats = pipeline_stats.on && xgpu_vulkan_lt_kernel_name(description->pixel_shader) != NULL;
		int shared_has_data = __atomic_load_n(&vk.pipeline_cache_has_data, __ATOMIC_ACQUIRE);

		host_load_trace("vulkan.pipeline.driver.begin", "hash=%08x", description_hash(description));
		started = seconds_now();
		if (capture_stats)
			info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
		if (probe_shared && cache && vk.pipeline_cache && vk.pipeline_cache_control &&
			shared_has_data && !capture_stats)
		{
			VkGraphicsPipelineCreateInfo probe = info;
			VkResult probe_result;

			probe.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
			pipeline_cache_rdlock();
			probe_result = vkCreateGraphicsPipelines(vk.device, vk.pipeline_cache, 1, &probe, NULL, &pipeline);
			pipeline_cache_rdunlock();
			if (probe_result == VK_SUCCESS && pipeline != VK_NULL_HANDLE)
			{
				*result = VK_SUCCESS;
				*elapsed = seconds_now() - started;
				host_load_trace("vulkan.pipeline.driver.end", "hash=%08x result=%d",
					description_hash(description), *result);
				return pipeline;
			}
			pipeline = VK_NULL_HANDLE;
		}
		/* Without pipelineCreationCacheControl, a warm shared cache must be
		used directly so disk-cached pipelines are not recompiled. */
		compile_cache = cache && (vk.pipeline_cache_control || !shared_has_data) ? cache : vk.pipeline_cache;
		if (compile_cache == vk.pipeline_cache && vk.pipeline_cache)
		{
			pipeline_cache_rdlock();
			*result = vkCreateGraphicsPipelines(vk.device, compile_cache, 1, &info, NULL, &pipeline);
			pipeline_cache_rdunlock();
		}
		else
			*result = vkCreateGraphicsPipelines(vk.device, compile_cache, 1, &info, NULL, &pipeline);
		*elapsed = seconds_now() - started;
		if (*result == VK_SUCCESS)
		{
			if (compile_cache == cache && cache && used_cache)
				*used_cache = 1;
			else if (compile_cache == vk.pipeline_cache && vk.pipeline_cache)
				__atomic_store_n(&vk.pipeline_cache_has_data, 1, __ATOMIC_RELEASE);
			pipeline_stats_log(pipeline, xgpu_vulkan_lt_kernel_name(description->pixel_shader));
		}
		host_load_trace("vulkan.pipeline.driver.end", "hash=%08x result=%d", description_hash(description), *result);
	}
	else
	{
		*result = VK_ERROR_INITIALIZATION_FAILED;
		*elapsed = 0.0;
	}
	return pipeline;
}

static VkPipeline pipeline_build(const struct xgpu_vulkan_pipeline_description *description,
	VkResult *result, double *elapsed)
{
	VkPipeline pipeline = pipeline_build_cached(description, VK_NULL_HANDLE, 0, result, elapsed, NULL);

	if (pipeline != VK_NULL_HANDLE && description->layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS)
		host_pass_pipeline_register(pipeline);
	return pipeline;
}

static struct pipeline_entry *pipeline_find_apart(const struct xgpu_vulkan_pipeline_description *description,
	int apart)
{
	uint32_t hash, index;
	struct pipeline_entry **bucket, *entry;

	for (index = 0; index < PIPELINES_RECENT; index++)
	{
		entry = vk.pipelines_recent[index];
		if (entry && !memcmp(&entry->description, description, sizeof(*description)))
			return entry;
	}
	hash = description_hash(description);
	bucket = &vk.pipelines[hash % PIPELINE_BUCKETS];
	for (entry = *bucket; entry; entry = entry->next)
	{
		if (entry->hash == hash && !memcmp(&entry->description, description, sizeof(*description)))
		{
			vk.pipelines_recent[vk.pipelines_recent_next++ % PIPELINES_RECENT] = entry;
			return entry;
		}
	}
	entry = calloc(1, sizeof(*entry));
	if (!entry)
		return NULL;
	entry->hash = hash;
	entry->description = *description;
	entry->next = *bucket;
	*bucket = entry;
	vk.pipelines_recent[vk.pipelines_recent_next++ % PIPELINES_RECENT] = entry;
#if defined(__HALO_LINUX_XGPU_VULKAN_H) && defined(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) && defined(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)
	vk.gpl_last_fast_linked = 0;
	vk.gpl_last_fast_link_ms = 0.0;
	if (apart && !pipeline_compiler.service && gpl_can_fast_link_now(description))
		apart = 0;
#endif
	if (!apart || !pipeline_request_apart(entry))
		pipeline_request(entry);
	else
		/* (counted as pipeline_request counts it: a miss in play, the
		stream's pipeline_missed) */
		vk.pipeline_count++;
	if (vk.pipeline_watch)
		vk.pipeline_watch(description);
	return entry;
}

void xgpu_vulkan_pipeline_watch(void (*watch)(const struct xgpu_vulkan_pipeline_description *description))
{
	vk.pipeline_watch = watch;
}

static struct pipeline_entry *pipeline_find(const struct xgpu_vulkan_pipeline_description *description)
{
	return pipeline_find_apart(description, 0);
}

/* (in play, out of a map's preparation, a pipeline asked for ahead of its
draws, the flashlight's shadow's as one is first lit: made on the
compilers, not on the render thread, which made it there and then, a frame
stopped while the driver compiled it) */
int xgpu_vulkan_pipeline_prepare(const struct xgpu_vulkan_pipeline_description *description)
{
	struct pipeline_entry *entry = pipeline_find_apart(description, pipelines_in_play && !pipeline_compiler.service);

	if (entry && entry->waiting && !pipeline_request_apart(entry))
		pipeline_request(entry);
	return entry && (entry->pending || entry->waiting || entry->pipeline != VK_NULL_HANDLE);
}

/* (the time a pipeline made or waited for on the render thread in play is
said from, in seconds: a small one's few milliseconds are not) */
#define PIPELINE_IN_PLAY_SAID 0.010

void xgpu_vulkan_pipelines_in_play(int in_play)
{
	pipelines_in_play = in_play;
}

/* A pipeline made on the render thread in play (asked for by
xgpu_vulkan_pipeline: one the map's preparation did not make) stops the
frame for as long as the driver takes: a large shader's took 4 s once on
an NVIDIA GPU, the game frozen. Each such pipeline is said, with its time
and where it was asked for from, so that the next one is found from the
log, not guessed at. */
static void pipeline_made_in_play(const struct xgpu_vulkan_pipeline_description *description, double seconds,
	const void *caller)
{
	/* (the caller as its distance from xgpu_vulkan_pipeline, which the
	build's symbols place: nm's address of that function plus it) */
	host_logf(HOST_LOG_WARN, "vulkan: a pipeline made (or waited for) on the render thread in play, not in the map's "
		"preparation: %.1f ms, the frame stopped meanwhile (hash %08x, asked for from xgpu_vulkan_pipeline%+lld)",
		seconds * 1000.0, description_hash(description),
		(long long)((uintptr_t)caller - (uintptr_t)&xgpu_vulkan_pipeline));
}

VkPipeline xgpu_vulkan_pipeline(const struct xgpu_vulkan_pipeline_description *description)
{
	double started = pipelines_in_play ? seconds_now() : 0.0;
	struct pipeline_entry *entry = pipeline_find(description);

	if (!entry)
		return VK_NULL_HANDLE;
	if (entry->pending)
		pipeline_wait(entry, 0);
	if (pipelines_in_play && !pipeline_compiler.service && seconds_now() - started > PIPELINE_IN_PLAY_SAID)
		pipeline_made_in_play(description, seconds_now() - started, __builtin_return_address(0));
	return entry->pipeline;
}

/* debug.frame_time (HALO_FRAME_TIME: each frame a fixed game time, for runs
that must draw the same pictures every time: the determinism check,
tools/rt2_clips.py): a pipeline asked for is made and waited for, never
skipped for as many frames as its compiler takes */
static int pipeline_frames_fixed(void)
{
	static int fixed = -1;

	if (fixed < 0)
	{
		const char *seconds = getenv("HALO_FRAME_TIME");

		fixed = seconds && atof(seconds) > 0.0;
	}
	return fixed;
}

static int pipelines_waited;

void xgpu_vulkan_pipelines_waited(int waited)
{
	pipelines_waited = waited;
}

int xgpu_vulkan_pipelines_must_wait(void)
{
	return pipelines_waited || pipeline_frames_fixed();
}

VkPipeline xgpu_vulkan_pipeline_ready(const struct xgpu_vulkan_pipeline_description *description)
{
	struct pipeline_entry *entry;

	if (xgpu_vulkan_pipelines_must_wait())
		return xgpu_vulkan_pipeline(description);
	entry = pipeline_find_apart(description, 1);

	if (!entry)
		return VK_NULL_HANDLE;
	if (entry->waiting && !pipeline_request_apart(entry))
		pipeline_request(entry);
	/* (the lock taken only once a compiler has finished one since the last
	look: a pipeline still compiling is asked for by each of its draws) */
	if (entry->pending &&
		__atomic_load_n(&pipeline_compiler.finished, __ATOMIC_ACQUIRE) != pipeline_compiler.finished_seen)
	{
		pthread_mutex_lock(&pipeline_compiler.mutex);
		pipeline_compiler.finished_seen = pipeline_compiler.finished;
		pipeline_publish_completed();
		pthread_mutex_unlock(&pipeline_compiler.mutex);
	}
	return entry->pending || entry->waiting ? VK_NULL_HANDLE : entry->pipeline;
}

uint64_t xgpu_vulkan_pipeline_count(void)
{
	return vk.pipeline_count;
}


/* Deterministic 32-bit FNV-1a schema hash covering explicit schema version,
ray-tracing layout capabilities, and the exact descriptor/pipeline layout
metadata recorded during layouts_make(). Any layout change produces a distinct
cache filename so stale driver blobs never collide with new layouts. */
XGPU_VK_HIDDEN uint32_t pipeline_cache_schema_hash(void)
{
	uint32_t h = 2166136261u;

	h = schema_hash_u32(h, (uint32_t)XGPU_VULKAN_PIPELINE_CACHE_SCHEMA_VERSION);
	h = schema_hash_u32(h, vk.capabilities.ray_queries ? 1u : 0u);
	h = schema_hash_u32(h, vk.capabilities.ray_tracing_ser ? 1u : 0u);
	h = schema_hash_u32(h, vk.capabilities.ray_tracing_position_fetch ? 1u : 0u);
	h = schema_hash_u32(h, xgpu_vulkan_rt_hit_layout() != VK_NULL_HANDLE ? 1u : 0u);
	h = schema_hash_u32(h, vk.has_gpl ? 1u : 0u);
	h = schema_hash_u32(h, vk.layout_schema_hash);
	return h;
}

static int pipeline_cache_name_matches(const char *name)
{
	size_t len = strlen(name);
	const size_t prefix = sizeof("vulkan_pipelines") - 1;
	const size_t suffix = sizeof(".bin") - 1;

	return len >= prefix + suffix &&
		!strncmp(name, "vulkan_pipelines", prefix) &&
		!strcmp(name + len - suffix, ".bin");
}

/* Remove superseded default vulkan_pipelines*.bin cache blobs in the same
directory as active_path (old unversioned caches and previous schema hashes).
Only invoked when pipeline_cache_keyed_path() rewrote the default filename. */
static void pipeline_cache_prune_old(const char *active_path)
{
	const char *slash, *bslash, *sep, *active_name;
	char dir[1024], candidate[1400];
	unsigned pruned = 0;
	uint64_t pruned_bytes = 0;

	if (!active_path || !*active_path)
		return;
	slash = strrchr(active_path, '/');
	bslash = strrchr(active_path, '\\');
	sep = (!slash || (bslash && bslash > slash)) ? bslash : slash;
	if (sep)
	{
		size_t dir_len = (size_t)(sep - active_path);

		if (dir_len == 0)
			snprintf(dir, sizeof(dir), "%c", *sep);
		else if (dir_len < sizeof(dir))
			snprintf(dir, sizeof(dir), "%.*s", (int)dir_len, active_path);
		else
			return;
		active_name = sep + 1;
	}
	else
	{
		snprintf(dir, sizeof(dir), ".");
		active_name = active_path;
	}
	if (!*active_name)
		return;
#ifdef _WIN32
	{
		WIN32_FIND_DATAA found;
		HANDLE search;
		char pattern[1100];

		if (snprintf(pattern, sizeof(pattern), "%s\\vulkan_pipelines*.bin", dir) >= (int)sizeof(pattern))
			return;
		search = FindFirstFileA(pattern, &found);
		if (search != INVALID_HANDLE_VALUE)
		{
			do
			{
				int n;

				if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
					!pipeline_cache_name_matches(found.cFileName) ||
					!_stricmp(found.cFileName, active_name))
					continue;
				n = snprintf(candidate, sizeof(candidate), "%s\\%s", dir, found.cFileName);
				if (n > 0 && (size_t)n < sizeof(candidate) && remove(candidate) == 0)
				{
					pruned++;
					pruned_bytes += ((uint64_t)found.nFileSizeHigh << 32) | (uint64_t)found.nFileSizeLow;
				}
			} while (FindNextFileA(search, &found));
			FindClose(search);
		}
	}
#else
	{
		DIR *directory = opendir(dir);

		if (directory)
		{
			struct dirent *entry;

			while ((entry = readdir(directory)))
			{
				struct stat status;
				int n;

				if (!pipeline_cache_name_matches(entry->d_name) ||
					!strcmp(entry->d_name, active_name))
					continue;
				if (!sep)
					n = snprintf(candidate, sizeof(candidate), "%s", entry->d_name);
				else if (dir[0] == '/' && dir[1] == '\0')
					n = snprintf(candidate, sizeof(candidate), "/%s", entry->d_name);
				else
					n = snprintf(candidate, sizeof(candidate), "%s/%s", dir, entry->d_name);
				if (n > 0 && (size_t)n < sizeof(candidate) &&
					!stat(candidate, &status) && S_ISREG(status.st_mode) &&
					remove(candidate) == 0)
				{
					pruned++;
					pruned_bytes += (uint64_t)status.st_size;
				}
			}
			closedir(directory);
		}
	}
#endif
	if (pruned)
		host_logf(HOST_LOG_INFO, "vulkan: pruned %u stale pipeline cache file%s (%.1f MB)",
			pruned, pruned == 1u ? "" : "s", (double)pruned_bytes / (1024.0 * 1024.0));
}

/* Key the default vulkan_pipelines.bin path by vendorID, deviceID,
driverVersion, pipelineCacheUUID, and layout schema hash so multi-GPU systems,
driver updates, and descriptor/pipeline layout changes never clobber or load
incompatible cache blobs. Explicit overrides are kept untouched. Returns 1 when
the default filename was rewritten, 0 when an explicit path was kept. */
static int pipeline_cache_keyed_path(const char *path, char *out, size_t out_size)
{
	const char *default_name = "vulkan_pipelines.bin";
	size_t path_len = strlen(path), name_len = strlen(default_name);

	if (path_len >= name_len && !strcmp(path + path_len - name_len, default_name) &&
		(path_len == name_len || path[path_len - name_len - 1] == '/' || path[path_len - name_len - 1] == '\\'))
	{
		char uuid_hex[VK_UUID_SIZE * 2 + 1];
		size_t prefix_len = path_len - name_len;
		unsigned i;

		for (i = 0; i < VK_UUID_SIZE; i++)
			snprintf(uuid_hex + i * 2, 3, "%02x", (unsigned)vk.properties.pipelineCacheUUID[i]);
		uuid_hex[VK_UUID_SIZE * 2] = 0;
		snprintf(out, out_size, "%.*svulkan_pipelines_%04x_%04x_%08x_%s_s%08x.bin",
			(int)prefix_len, path,
			(unsigned)vk.properties.vendorID,
			(unsigned)vk.properties.deviceID,
			(unsigned)vk.properties.driverVersion,
			uuid_hex,
			(unsigned)vk.schema_hash);
		return 1;
	}
	snprintf(out, out_size, "%s", path);
	return 0;
}

static int pipeline_cache_header_valid(const void *data, size_t size)
{
	VkPipelineCacheHeaderVersionOne header;

	if (!data || size < sizeof(header))
		return 0;
	memcpy(&header, data, sizeof(header));
	if (header.headerSize < sizeof(header) || header.headerSize > size)
		return 0;
	if (header.headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE)
		return 0;
	if (header.vendorID != vk.properties.vendorID || header.deviceID != vk.properties.deviceID)
		return 0;
	if (memcmp(header.pipelineCacheUUID, vk.properties.pipelineCacheUUID, VK_UUID_SIZE) != 0)
		return 0;
	return 1;
}

XGPU_VK_HIDDEN void pipeline_cache_make(const char *path)
{
	VkPipelineCacheCreateInfo info;
	void *data = NULL;
	size_t size = 0;
	FILE *file;

	vk.schema_hash = pipeline_cache_schema_hash();
	if (path && *path)
	{
		if (pipeline_cache_keyed_path(path, vk.cache_path, sizeof(vk.cache_path)))
			pipeline_cache_prune_old(vk.cache_path);
		file = fopen(vk.cache_path, "rb");
		if (file)
		{
			if (!fseek(file, 0, SEEK_END))
			{
				long length = ftell(file);

				if (length > 0 && length < 256L * 1024 * 1024 && !fseek(file, 0, SEEK_SET) && (data = malloc((size_t)length)))
				{
					if (fread(data, 1, (size_t)length, file) == (size_t)length)
						size = (size_t)length;
				}
			}
			fclose(file);
		}
		if (size && !pipeline_cache_header_valid(data, size))
		{
			host_logf(HOST_LOG_INFO, "vulkan: discarding stale or corrupt pipeline cache %s (%lu bytes)",
				vk.cache_path, (unsigned long)size);
			free(data);
			data = NULL;
			size = 0;
		}
	}
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
	info.initialDataSize = size;
	info.pInitialData = size ? data : NULL;
	/* (one the driver does not take, another device's: an empty one) */
	if (vkCreatePipelineCache(vk.device, &info, NULL, &vk.pipeline_cache) != VK_SUCCESS)
	{
		info.initialDataSize = 0;
		info.pInitialData = NULL;
		vkCreatePipelineCache(vk.device, &info, NULL, &vk.pipeline_cache);
	}
	else if (size)
	{
		__atomic_store_n(&vk.pipeline_cache_has_data, 1, __ATOMIC_RELEASE);
		host_logf(HOST_LOG_INFO, "vulkan: the pipeline cache's %lu bytes read from %s",
			(unsigned long)size, vk.cache_path);
	}
	free(data);
}

VkPipelineCache xgpu_vulkan_pipeline_cache(void)
{
	return vk.pipeline_cache;
}

void xgpu_vulkan_pipeline_cache_grew(unsigned made)
{
	vk.pipelines_other += made;
	if (made && vk.pipeline_cache)
		__atomic_store_n(&vk.pipeline_cache_has_data, 1, __ATOMIC_RELEASE);
}

static struct
{
	pthread_mutex_t lock;
	pthread_cond_t changed;
	pthread_t thread;
	int started, stop, writing;
	void *data;
	size_t size;
	char path[1024];
	uint64_t pending_made, pending_other;
	uint64_t saved_made, saved_other;
} cache_saver = { .lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER };

static int pipeline_cache_write_file(const char *path, const void *data, size_t size)
{
	char temporary[1100];
	FILE *file;
	int saved = 0;

	/* (written whole under another name, then renamed over the old
	one: a process killed while it writes leaves the old file) */
	snprintf(temporary, sizeof(temporary), "%s.tmp", path);
	file = fopen(temporary, "wb");
	if (file)
	{
		int written = fwrite(data, 1, size, file) == size;

		if (!fclose(file) && written)
		{
#ifdef _WIN32
			remove(path);
#endif
			if (!rename(temporary, path))
				saved = 1;
		}
		if (!saved)
			remove(temporary);
	}
	if (saved)
		host_logf(HOST_LOG_INFO, "vulkan: the pipeline cache's %lu bytes written to %s", (unsigned long)size, path);
	return saved;
}

static void *pipeline_cache_writer_main(void *unused)
{
	(void)unused;
	for (;;)
	{
		void *data;
		size_t size;
		char path[1024];
		uint64_t made, other;
		int ok;

		pthread_mutex_lock(&cache_saver.lock);
		while (!cache_saver.data && !cache_saver.stop)
			pthread_cond_wait(&cache_saver.changed, &cache_saver.lock);
		if (!cache_saver.data && cache_saver.stop)
		{
			pthread_mutex_unlock(&cache_saver.lock);
			return NULL;
		}
		data = cache_saver.data;
		size = cache_saver.size;
		memcpy(path, cache_saver.path, sizeof(path));
		made = cache_saver.pending_made;
		other = cache_saver.pending_other;
		cache_saver.data = NULL;
		cache_saver.size = 0;
		cache_saver.writing = 1;
		pthread_mutex_unlock(&cache_saver.lock);

		ok = pipeline_cache_write_file(path, data, size);
		free(data);

		pthread_mutex_lock(&cache_saver.lock);
		cache_saver.writing = 0;
		if (ok)
		{
			if (made > cache_saver.saved_made)
				cache_saver.saved_made = made;
			if (other > cache_saver.saved_other)
				cache_saver.saved_other = other;
		}
		pthread_cond_broadcast(&cache_saver.changed);
		pthread_mutex_unlock(&cache_saver.lock);
	}
}

static void pipeline_cache_save_flush(void)
{
	pthread_mutex_lock(&cache_saver.lock);
	while (cache_saver.data || cache_saver.writing)
		pthread_cond_wait(&cache_saver.changed, &cache_saver.lock);
	if (cache_saver.saved_made > vk.pipelines_saved)
		vk.pipelines_saved = cache_saver.saved_made;
	if (cache_saver.saved_other > vk.pipelines_other_saved)
		vk.pipelines_other_saved = cache_saver.saved_other;
	pthread_mutex_unlock(&cache_saver.lock);
}

XGPU_VK_HIDDEN void pipeline_cache_save_stop(void)
{
	int started;

	pthread_mutex_lock(&cache_saver.lock);
	started = cache_saver.started;
	if (started)
	{
		cache_saver.stop = 1;
		pthread_cond_broadcast(&cache_saver.changed);
	}
	pthread_mutex_unlock(&cache_saver.lock);
	if (started)
	{
		pthread_join(cache_saver.thread, NULL);
		pthread_mutex_lock(&cache_saver.lock);
		cache_saver.started = 0;
		cache_saver.stop = 0;
		cache_saver.saved_made = 0;
		cache_saver.saved_other = 0;
		cache_saver.pending_made = 0;
		cache_saver.pending_other = 0;
		pthread_mutex_unlock(&cache_saver.lock);
	}
}

void xgpu_vulkan_pipeline_cache_save_async(void)
{
	size_t size = 0;
	void *data;
	uint64_t known_made, known_other;
	int queued = 0;

	if (!vk.pipeline_cache || !vk.cache_path[0])
		return;
	pipeline_worker_caches_merge(1);
	pthread_mutex_lock(&cache_saver.lock);
	if (cache_saver.saved_made > vk.pipelines_saved)
		vk.pipelines_saved = cache_saver.saved_made;
	if (cache_saver.saved_other > vk.pipelines_other_saved)
		vk.pipelines_other_saved = cache_saver.saved_other;
	known_made = cache_saver.pending_made > vk.pipelines_saved ? cache_saver.pending_made : vk.pipelines_saved;
	known_other = cache_saver.pending_other > vk.pipelines_other_saved ? cache_saver.pending_other : vk.pipelines_other_saved;
	pthread_mutex_unlock(&cache_saver.lock);
	if (vk.pipelines_made <= known_made && vk.pipelines_other <= known_other)
		return;
	pipeline_cache_wrlock();
	if (vkGetPipelineCacheData(vk.device, vk.pipeline_cache, &size, NULL) != VK_SUCCESS || !size)
	{
		pipeline_cache_wrunlock();
		return;
	}
	data = malloc(size);
	if (!data)
	{
		pipeline_cache_wrunlock();
		return;
	}
	if (vkGetPipelineCacheData(vk.device, vk.pipeline_cache, &size, data) != VK_SUCCESS)
	{
		pipeline_cache_wrunlock();
		free(data);
		return;
	}
	pipeline_cache_wrunlock();
	pthread_mutex_lock(&cache_saver.lock);
	if (!cache_saver.started)
	{
		cache_saver.stop = 0;
		if (pthread_create(&cache_saver.thread, NULL, pipeline_cache_writer_main, NULL) == 0)
			cache_saver.started = 1;
	}
	if (cache_saver.started)
	{
		free(cache_saver.data);
		cache_saver.data = data;
		cache_saver.size = size;
		snprintf(cache_saver.path, sizeof(cache_saver.path), "%s", vk.cache_path);
		cache_saver.pending_made = vk.pipelines_made;
		cache_saver.pending_other = vk.pipelines_other;
		pthread_cond_signal(&cache_saver.changed);
		queued = 1;
	}
	pthread_mutex_unlock(&cache_saver.lock);
	if (!queued)
	{
		if (pipeline_cache_write_file(vk.cache_path, data, size))
		{
			vk.pipelines_saved = vk.pipelines_made;
			vk.pipelines_other_saved = vk.pipelines_other;
		}
		free(data);
	}
}

void xgpu_vulkan_pipeline_cache_save(void)
{
	size_t size = 0;
	void *data;
	int got_data, saved = 0;

	if (!vk.pipeline_cache || !vk.cache_path[0])
		return;
	pipeline_cache_save_flush();
	/* (with the compilers' pipelines in it: those a draw in play asked for) */
	pipeline_wait(NULL, 0);
	if (vk.pipelines_saved == vk.pipelines_made && vk.pipelines_other_saved == vk.pipelines_other)
		return;
	pipeline_cache_wrlock();
	if (vkGetPipelineCacheData(vk.device, vk.pipeline_cache, &size, NULL) != VK_SUCCESS || !size)
	{
		pipeline_cache_wrunlock();
		return;
	}
	data = malloc(size);
	if (!data)
	{
		pipeline_cache_wrunlock();
		return;
	}
	got_data = vkGetPipelineCacheData(vk.device, vk.pipeline_cache, &size, data) == VK_SUCCESS;
	pipeline_cache_wrunlock();
	if (got_data)
		saved = pipeline_cache_write_file(vk.cache_path, data, size);
	free(data);
	if (saved)
	{
		vk.pipelines_saved = vk.pipelines_made;
		vk.pipelines_other_saved = vk.pipelines_other;
	}
}

