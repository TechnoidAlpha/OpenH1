/*
RENDER_WORKERS.C

Persistent hybrid spin+condvar fork-join worker pool for read-only render-prep
passes on the game thread (HALO_GUEST). Uses per-worker argument structs (never
TLS, keeping guest images free of %fs/%gs accesses), Dekker-safe atomic wakeup
with zero lost wakeups, brief intra-frame warm spin (disabled on mobile), and
clean condvar parking with 0% idle CPU during menus and present.
*/

#include "render_workers.h"

#if defined(HALO_GUEST) && !defined(HARNESS_H)

#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---------- external declarations */

int halo_server_mode(void);
unsigned long long platform_shared_clock_microseconds(void);

/* ---------- constants */

enum
{
	RENDER_WORKERS_MAX_TOTAL = 8,
	RENDER_WORKERS_MAX_BG = RENDER_WORKERS_MAX_TOTAL - 1,
	RENDER_WORKERS_STACK_BYTES = 512 * 1024,
	RENDER_WORKERS_SPIN_US = 250,
	RENDER_WORKERS_SPIN_CHECK_MASK = 255,
	RENDER_WORKERS_JOIN_YIELD_MASK = 2047
};

/* ---------- structures */

struct render_worker_arg
{
	int worker_index;
};

struct render_workers_pool
{
	render_worker_fn fn;
	void *context;
	long count;
	long grain;
	int desired_bg;
	int bg_count;
	int initialized;
	int atexit_registered;
	pthread_t threads[RENDER_WORKERS_MAX_BG];
	struct render_worker_arg args[RENDER_WORKERS_MAX_BG];
	pthread_mutex_t lock;
	pthread_cond_t wake_cond;

	unsigned long generation __attribute__((aligned(64)));
	long next_index __attribute__((aligned(64)));
	int completed __attribute__((aligned(64)));
	int sleeping_workers __attribute__((aligned(64)));
	int shutdown __attribute__((aligned(64)));
	int in_parallel_for __attribute__((aligned(64)));
} __attribute__((aligned(64)));

/* ---------- globals */

static struct render_workers_pool render_pool = {
	NULL, NULL, 0, 0, -1, 0, 0, 0
};

/* ---------- private code */

static inline void render_workers_cpu_pause(void)
{
#if defined(__x86_64__) || defined(__i386__)
	__builtin_ia32_pause();
#elif defined(__aarch64__)
	__asm__ __volatile__("yield" ::: "memory");
#else
	__asm__ __volatile__("" ::: "memory");
#endif
}

static int render_workers_compute_bg_count(void)
{
	const char *env;
	long cores;

	if (halo_server_mode())
		return 0;
	env = getenv("HALO_RENDER_WORKERS");
	if (env && env[0] != '\0')
	{
		char *end = NULL;
		long requested = strtol(env, &end, 10);

		if (end != env)
		{
			if (requested <= 1)
				return 0;
			if (requested > RENDER_WORKERS_MAX_TOTAL)
				requested = RENDER_WORKERS_MAX_TOTAL;
			return (int)(requested - 1);
		}
	}
#ifdef _SC_NPROCESSORS_ONLN
	cores = sysconf(_SC_NPROCESSORS_ONLN);
#else
	cores = 1;
#endif
	if (cores <= 2)
		return 0;
	if (cores <= 5)
		return (int)(cores - 2);
	if (cores <= 11)
		return 3;
	return 5;
}

static void render_workers_run_chunks(int worker_index)
{
	render_worker_fn fn = render_pool.fn;
	void *context = render_pool.context;
	long count = render_pool.count;
	long grain = render_pool.grain;

	for (;;)
	{
		long begin = __atomic_fetch_add(&render_pool.next_index, grain, __ATOMIC_RELAXED);
		long end;

		if (begin >= count)
			break;
		end = begin + grain;
		if (end > count)
			end = count;
		fn(context, begin, end, worker_index);
	}
}

static void *render_worker_main(void *arg)
{
	struct render_worker_arg const *info = (struct render_worker_arg const *)arg;
	int worker_index = info->worker_index;
	unsigned long seen_gen = 0;

	for (;;)
	{
		unsigned long cur_gen = __atomic_load_n(&render_pool.generation, __ATOMIC_ACQUIRE);

		if (cur_gen == seen_gen)
		{
			if (__atomic_load_n(&render_pool.shutdown, __ATOMIC_ACQUIRE))
				break;

#if !defined(HALO_ANDROID) && !defined(HALO_IOS)
			{
				unsigned long long spin_start = platform_shared_clock_microseconds();
				unsigned long spins = 0;

				for (;;)
				{
					cur_gen = __atomic_load_n(&render_pool.generation, __ATOMIC_ACQUIRE);
					if (cur_gen != seen_gen)
						break;
					if (__atomic_load_n(&render_pool.shutdown, __ATOMIC_ACQUIRE))
						return NULL;
					render_workers_cpu_pause();
					spins++;
					if ((spins & RENDER_WORKERS_SPIN_CHECK_MASK) == 0)
					{
						if (platform_shared_clock_microseconds() - spin_start >= RENDER_WORKERS_SPIN_US)
							break;
					}
				}
			}
			if (cur_gen != seen_gen)
				goto have_work;
#endif

			/* Dekker-safe condvar park: increment sleeping_workers (SEQ_CST),
			then re-check generation and shutdown (SEQ_CST) under lock */
			pthread_mutex_lock(&render_pool.lock);
			__atomic_fetch_add(&render_pool.sleeping_workers, 1, __ATOMIC_SEQ_CST);
			for (;;)
			{
				cur_gen = __atomic_load_n(&render_pool.generation, __ATOMIC_SEQ_CST);
				if (cur_gen != seen_gen)
					break;
				if (__atomic_load_n(&render_pool.shutdown, __ATOMIC_SEQ_CST))
					break;
				pthread_cond_wait(&render_pool.wake_cond, &render_pool.lock);
			}
			__atomic_fetch_sub(&render_pool.sleeping_workers, 1, __ATOMIC_SEQ_CST);
			pthread_mutex_unlock(&render_pool.lock);

			if (cur_gen == seen_gen)
				break;
		}

#if !defined(HALO_ANDROID) && !defined(HALO_IOS)
	have_work:
#endif
		seen_gen = cur_gen;
		render_workers_run_chunks(worker_index);
		__atomic_fetch_add(&render_pool.completed, 1, __ATOMIC_RELEASE);
	}
	return NULL;
}

static void render_workers_lazy_init(void)
{
	int target;
	int i;
	int started = 0;
	pthread_attr_t attr;
	int have_attr = 0;

	if (render_pool.initialized)
		return;
	if (render_pool.desired_bg < 0)
		render_pool.desired_bg = render_workers_compute_bg_count();
	target = render_pool.desired_bg;
	render_pool.initialized = 1;
	render_pool.bg_count = 0;
	if (target <= 0)
		return;

	if (pthread_mutex_init(&render_pool.lock, NULL) != 0)
		return;
	if (pthread_cond_init(&render_pool.wake_cond, NULL) != 0)
	{
		pthread_mutex_destroy(&render_pool.lock);
		return;
	}
	__atomic_store_n(&render_pool.generation, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&render_pool.next_index, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&render_pool.completed, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&render_pool.sleeping_workers, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&render_pool.shutdown, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&render_pool.in_parallel_for, 0, __ATOMIC_RELAXED);

	if (pthread_attr_init(&attr) == 0)
	{
		pthread_attr_setstacksize(&attr, (size_t)RENDER_WORKERS_STACK_BYTES);
		have_attr = 1;
	}
	for (i = 0; i < target && i < RENDER_WORKERS_MAX_BG; i++)
	{
		render_pool.args[started].worker_index = started + 1;
		if (pthread_create(&render_pool.threads[started], have_attr ? &attr : NULL,
				render_worker_main, &render_pool.args[started]) == 0)
		{
			started++;
		}
	}
	if (have_attr)
		pthread_attr_destroy(&attr);

	render_pool.bg_count = started;
	if (started == 0)
	{
		pthread_cond_destroy(&render_pool.wake_cond);
		pthread_mutex_destroy(&render_pool.lock);
		return;
	}
	if (!render_pool.atexit_registered)
	{
		render_pool.atexit_registered = 1;
		atexit(render_workers_shutdown);
	}
}

/* ---------- public code */

int render_workers_count(void)
{
	if (render_pool.initialized)
		return 1 + render_pool.bg_count;
	if (render_pool.desired_bg < 0)
		render_pool.desired_bg = render_workers_compute_bg_count();
	return 1 + render_pool.desired_bg;
}

void render_workers_parallel_for(long count, long grain, render_worker_fn fn, void *context)
{
	unsigned long join_spins = 0;

	if (count <= 0 || !fn)
		return;
	if (grain < 1)
		grain = 1;

	/* Re-entrancy guard: nested calls run inline on the caller thread */
	if (__atomic_load_n(&render_pool.in_parallel_for, __ATOMIC_ACQUIRE))
	{
		fn(context, 0, count, 0);
		return;
	}

	if (!render_pool.initialized)
		render_workers_lazy_init();

	if (render_pool.bg_count <= 0 || count <= grain)
	{
		fn(context, 0, count, 0);
		return;
	}

	__atomic_store_n(&render_pool.in_parallel_for, 1, __ATOMIC_RELEASE);
	render_pool.fn = fn;
	render_pool.context = context;
	render_pool.count = count;
	render_pool.grain = grain;
	__atomic_store_n(&render_pool.next_index, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&render_pool.completed, 0, __ATOMIC_RELAXED);

	/* Publish new generation (SEQ_CST) then check sleeping_workers (SEQ_CST) */
	__atomic_fetch_add(&render_pool.generation, 1, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&render_pool.sleeping_workers, __ATOMIC_SEQ_CST) > 0)
	{
		pthread_mutex_lock(&render_pool.lock);
		pthread_cond_broadcast(&render_pool.wake_cond);
		pthread_mutex_unlock(&render_pool.lock);
	}

	/* GAM participates as worker 0 */
	render_workers_run_chunks(0);

	/* Wait for all background workers to complete this generation */
	while (__atomic_load_n(&render_pool.completed, __ATOMIC_ACQUIRE) < render_pool.bg_count)
	{
		render_workers_cpu_pause();
		join_spins++;
		if ((join_spins & RENDER_WORKERS_JOIN_YIELD_MASK) == 0)
			sched_yield();
	}

	__atomic_store_n(&render_pool.in_parallel_for, 0, __ATOMIC_RELEASE);
}

void render_workers_shutdown(void)
{
	int i;

	if (!render_pool.initialized)
		return;
	if (render_pool.bg_count > 0)
	{
		__atomic_store_n(&render_pool.shutdown, 1, __ATOMIC_SEQ_CST);
		pthread_mutex_lock(&render_pool.lock);
		pthread_cond_broadcast(&render_pool.wake_cond);
		pthread_mutex_unlock(&render_pool.lock);
		for (i = 0; i < render_pool.bg_count; i++)
			pthread_join(render_pool.threads[i], NULL);
		render_pool.bg_count = 0;
		pthread_cond_destroy(&render_pool.wake_cond);
		pthread_mutex_destroy(&render_pool.lock);
	}
	render_pool.desired_bg = 0;
	render_pool.initialized = 0;
}

#else

typedef int render_workers_non_guest_translation_unit;

#endif
