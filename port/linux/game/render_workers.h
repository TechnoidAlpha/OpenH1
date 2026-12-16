/*
RENDER_WORKERS.H

Persistent hybrid spin+condvar fork-join worker pool for read-only render-prep
passes on the game thread (HALO_GUEST). Compiles to serial inline helpers in
harness and non-guest builds.
*/

#ifndef RENDER_WORKERS_H
#define RENDER_WORKERS_H

typedef void (*render_worker_fn)(void *context, long begin, long end, int worker_index);

#if defined(HARNESS_H) || !defined(HALO_GUEST)

static inline int render_workers_count(void)
{
	return 1;
}

static inline void render_workers_parallel_for(
	long count,
	long grain,
	render_worker_fn fn,
	void *context)
{
	(void)grain;
	if (count > 0 && fn)
		fn(context, 0, count, 0);
}

static inline void render_workers_shutdown(void)
{
}

#else

int render_workers_count(void);
void render_workers_parallel_for(long count, long grain, render_worker_fn fn, void *context);
void render_workers_shutdown(void);

#endif

#endif
