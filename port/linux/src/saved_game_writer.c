/*
SAVED_GAME_WRITER.C

A checkpoint's file (z:\savegame.bin, saved games/game_state_xbox.c) written
on a thread of its own. A checkpoint wrote the whole game state to it on the
game's thread, in the middle of a frame; now the game's thread copies the
part of the game state in use and goes on, and this thread writes the copy.

The copy is written beside the file (<file>.new), put on the disk and
renamed over the file, so that the file is always a whole image, the last
one or the one before it, even if the game stops in the middle of a write.
One write at a time, in the order handed over: a checkpoint taken while the
one before is being written is queued behind it (one at most), so the
game's thread does not wait for the write before; the game takes each
image into one of two buffers (game_state_xbox.c), and waits only for the
buffer it takes into to be let go (saved_game_writer_release), which is the
image of the checkpoint two before. Whatever reads the file (a revert)
waits for every write handed over (saved_game_writer_wait). If the thread
cannot be started, the write is made at once on the caller's.

A network co-op host's checkpoint is also its co-op saved game, and a
campaign's checkpoint is kept in the profile's checkpoints folder too
(checkpoint_history.c): the same image is written to those files after the
first (saved_game_writer_copy: SAVED_GAME_WRITER_COPIES at most), in the same
way, and a copy's failure is only logged (the checkpoint stands). A copy
may be packed first (saved_game_writer_copy_packed: a kept checkpoint's
image deflated), on the writer's thread too.
*/

#include "port_config.h"
#include "load_trace.h"
#include "saved_game_writer.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void platform_translate_path(const char *xbox_path, char *host_path, unsigned long host_path_size);

/* the files an image is also written to (the co-op saved game, the kept
checkpoint) */
#define SAVED_GAME_WRITER_COPIES 2

enum
{
	_saved_game_writer_not_started,
	_saved_game_writer_running,
	_saved_game_writer_unavailable
};

static struct
{
	pthread_mutex_t lock;
	/* a write handed to the thread, or finished */
	pthread_cond_t changed;
	int thread_state;
	/* the write handed to the thread, not finished yet */
	int pending;
	/* the last write's errno (0: it succeeded) */
	int error;
	int tracing;
	char path[1024];
	/* the files the image is also written to, after path, in order
	(copy_count of them) */
	char copy[SAVED_GAME_WRITER_COPIES][1024];
	/* each copy's packing (NULL: the image as it is) */
	saved_game_pack_proc copy_pack[SAVED_GAME_WRITER_COPIES];
	int copy_count;
	void const *image;
	unsigned long size;
	/* a write handed over while the one before was pending, written next
	(its image stays as it is until then), and its copies */
	int queued;
	int queued_tracing;
	char queued_path[1024];
	char queued_copy[SAVED_GAME_WRITER_COPIES][1024];
	saved_game_pack_proc queued_copy_pack[SAVED_GAME_WRITER_COPIES];
	int queued_copy_count;
	void const *queued_image;
	unsigned long queued_size;
} saved_game_writer = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER };

static double saved_game_writer_now(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return -1.0;
	return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}

/* the image written to the file whole, or the file left as it was: 0, or
the errno that stopped it */
static int saved_game_write_whole(char const *path, void const *image, unsigned long size)
{
	char temporary[sizeof(saved_game_writer.path) + 8];
	unsigned long written = 0;
	int descriptor;
	int error = 0;

	if (snprintf(temporary, sizeof(temporary), "%s.new", path) >= (int)sizeof(temporary))
		return ENAMETOOLONG;
	descriptor = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (descriptor < 0)
		return errno;
	while (!error && written < size)
	{
		ssize_t result = write(descriptor, (char const *)image + written, size - written);

		if (result > 0)
			written += (unsigned long)result;
		else if (result == 0)
			error = EIO;
		else if (errno != EINTR)
			error = errno;
	}
	/* (on the disk before it is renamed: the file is never one whose
	rename reached the disk and whose contents did not) */
	if (!error && fsync(descriptor) != 0)
		error = errno;
	if (close(descriptor) != 0 && !error)
		error = errno;
	if (!error && rename(temporary, path) != 0)
		error = errno;
	if (error)
		unlink(temporary);
	return error;
}

static int saved_game_write_traced(char const *path, void const *image, unsigned long size, int tracing)
{
	double started = tracing ? saved_game_writer_now() : 0.0;
	int error = saved_game_write_whole(path, image, size);

	if (tracing)
		load_trace_log("SAVED_GAME_WRITE elapsed=%.6f size=%lu error=%d path=%s",
			saved_game_writer_now() - started, size, error, path);
	return error;
}

/* a copy's write (saved_game_writer_copy), packed first if it is to be,
logged if it failed */
static void saved_game_copy_write(char const *path, saved_game_pack_proc pack, void const *image,
	unsigned long size, int tracing)
{
	int error;

	if (pack)
	{
		unsigned long packed_size = 0;
		void *packed = pack(image, size, &packed_size);

		error = packed ? saved_game_write_traced(path, packed, packed_size, tracing) : ENOMEM;
		free(packed);
	}
	else
	{
		error = saved_game_write_traced(path, image, size, tracing);
	}
	if (error)
		load_trace_log("SAVED_GAME_COPY failed error=%d path=%s", error, path);
}

static void *saved_game_writer_thread(void *unused)
{
	(void)unused;
	pthread_mutex_lock(&saved_game_writer.lock);
	for (;;)
	{
		int error;

		while (!saved_game_writer.pending)
			pthread_cond_wait(&saved_game_writer.changed, &saved_game_writer.lock);
		/* (what was handed over stays as it is while the write is pending) */
		pthread_mutex_unlock(&saved_game_writer.lock);
		error = saved_game_writer.path[0] ? saved_game_write_traced(saved_game_writer.path, saved_game_writer.image,
			saved_game_writer.size, saved_game_writer.tracing) : saved_game_writer.error;
		pthread_mutex_lock(&saved_game_writer.lock);
		/* (the copies asked for while the image was written: written now,
		in the order asked) */
		while (saved_game_writer.copy_count)
		{
			char copy[sizeof(saved_game_writer.copy[0])];
			saved_game_pack_proc pack = saved_game_writer.copy_pack[0];
			int index;

			snprintf(copy, sizeof(copy), "%s", saved_game_writer.copy[0]);
			for (index = 1; index < saved_game_writer.copy_count; index++)
			{
				memcpy(saved_game_writer.copy[index - 1], saved_game_writer.copy[index], sizeof(copy));
				saved_game_writer.copy_pack[index - 1] = saved_game_writer.copy_pack[index];
			}
			saved_game_writer.copy_count--;
			pthread_mutex_unlock(&saved_game_writer.lock);
			saved_game_copy_write(copy, pack, saved_game_writer.image, saved_game_writer.size,
				saved_game_writer.tracing);
			pthread_mutex_lock(&saved_game_writer.lock);
		}
		saved_game_writer.error = error;
		/* (the write queued behind it, next: its image now the one written,
		and its copy's) */
		if (saved_game_writer.queued)
		{
			if (error)
				load_trace_log("SAVED_GAME_WRITE failed error=%d, a later checkpoint follows", error);
			snprintf(saved_game_writer.path, sizeof(saved_game_writer.path), "%s", saved_game_writer.queued_path);
			memcpy(saved_game_writer.copy, saved_game_writer.queued_copy, sizeof(saved_game_writer.copy));
			memcpy(saved_game_writer.copy_pack, saved_game_writer.queued_copy_pack,
				sizeof(saved_game_writer.copy_pack));
			saved_game_writer.copy_count = saved_game_writer.queued_copy_count;
			saved_game_writer.image = saved_game_writer.queued_image;
			saved_game_writer.size = saved_game_writer.queued_size;
			saved_game_writer.tracing = saved_game_writer.queued_tracing;
			saved_game_writer.queued = 0;
			saved_game_writer.queued_copy_count = 0;
		}
		else
		{
			saved_game_writer.pending = 0;
		}
		pthread_cond_broadcast(&saved_game_writer.changed);
	}
	return NULL;
}

void saved_game_writer_begin(char const *xbox_path, void const *image, unsigned long size)
{
	char path[sizeof(saved_game_writer.path)];
	int tracing = config_boolean("debug.load_trace") != 0;

	platform_translate_path(xbox_path, path, sizeof(path));
	pthread_mutex_lock(&saved_game_writer.lock);
	/* (one queued at most: a third waits for the first's write) */
	while (saved_game_writer.queued)
		pthread_cond_wait(&saved_game_writer.changed, &saved_game_writer.lock);
	/* (behind the write in progress, its image now the last's, for a
	copy: saved_game_writer_copy) */
	if (saved_game_writer.pending)
	{
		snprintf(saved_game_writer.queued_path, sizeof(saved_game_writer.queued_path), "%s", path);
		saved_game_writer.queued_copy_count = 0;
		saved_game_writer.queued_image = image;
		saved_game_writer.queued_size = size;
		saved_game_writer.queued_tracing = tracing;
		saved_game_writer.queued = 1;
		pthread_mutex_unlock(&saved_game_writer.lock);
		return;
	}
	if (saved_game_writer.thread_state == _saved_game_writer_not_started)
	{
		pthread_t thread;

		saved_game_writer.thread_state = pthread_create(&thread, NULL, saved_game_writer_thread, NULL) == 0 ?
			_saved_game_writer_running : _saved_game_writer_unavailable;
		if (saved_game_writer.thread_state == _saved_game_writer_running)
			pthread_detach(thread);
	}
	/* (kept for a copy: saved_game_writer_copy) */
	saved_game_writer.image = image;
	saved_game_writer.size = size;
	saved_game_writer.tracing = tracing;
	if (saved_game_writer.thread_state != _saved_game_writer_running)
	{
		saved_game_writer.error = saved_game_write_traced(path, image, size, tracing);
		pthread_mutex_unlock(&saved_game_writer.lock);
		return;
	}
	snprintf(saved_game_writer.path, sizeof(saved_game_writer.path), "%s", path);
	saved_game_writer.copy_count = 0;
	saved_game_writer.error = 0;
	saved_game_writer.pending = 1;
	pthread_cond_broadcast(&saved_game_writer.changed);
	pthread_mutex_unlock(&saved_game_writer.lock);
}

/* a copy's file added to the list (copies, count of them): none past the
most, nor one already there */
static void saved_game_copy_add(char (*copies)[1024], saved_game_pack_proc *packs, int *count, char const *path,
	saved_game_pack_proc pack)
{
	int index;

	for (index = 0; index < *count; index++)
	{
		if (!strcmp(copies[index], path))
			return;
	}
	if (*count >= SAVED_GAME_WRITER_COPIES)
	{
		load_trace_log("SAVED_GAME_COPY not written: more than %d copies path=%s", SAVED_GAME_WRITER_COPIES, path);
		return;
	}
	snprintf(copies[*count], sizeof(copies[0]), "%s", path);
	packs[*count] = pack;
	(*count)++;
}

void saved_game_writer_copy_packed(char const *xbox_path, saved_game_pack_proc pack)
{
	char path[sizeof(saved_game_writer.copy[0])];

	platform_translate_path(xbox_path, path, sizeof(path));
	pthread_mutex_lock(&saved_game_writer.lock);
	/* (the last write's image: the queued one's, written after it) */
	if (saved_game_writer.queued)
	{
		saved_game_copy_add(saved_game_writer.queued_copy, saved_game_writer.queued_copy_pack,
			&saved_game_writer.queued_copy_count, path, pack);
		pthread_mutex_unlock(&saved_game_writer.lock);
		return;
	}
	if (!saved_game_writer.image)
	{
		pthread_mutex_unlock(&saved_game_writer.lock);
		return;
	}
	if (saved_game_writer.thread_state != _saved_game_writer_running)
	{
		saved_game_copy_write(path, pack, saved_game_writer.image, saved_game_writer.size, saved_game_writer.tracing);
		pthread_mutex_unlock(&saved_game_writer.lock);
		return;
	}
	saved_game_copy_add(saved_game_writer.copy, saved_game_writer.copy_pack, &saved_game_writer.copy_count, path,
		pack);
	/* (the image's own write already over: the copies alone, the last
	write's result kept) */
	if (!saved_game_writer.pending)
	{
		saved_game_writer.path[0] = 0;
		saved_game_writer.pending = 1;
		pthread_cond_broadcast(&saved_game_writer.changed);
	}
	pthread_mutex_unlock(&saved_game_writer.lock);
}

void saved_game_writer_copy(char const *xbox_path)
{
	saved_game_writer_copy_packed(xbox_path, NULL);
}

void saved_game_writer_release(void const *image)
{
	pthread_mutex_lock(&saved_game_writer.lock);
	while (image && saved_game_writer.pending &&
		(saved_game_writer.image == image || (saved_game_writer.queued && saved_game_writer.queued_image == image)))
		pthread_cond_wait(&saved_game_writer.changed, &saved_game_writer.lock);
	pthread_mutex_unlock(&saved_game_writer.lock);
}

int saved_game_writer_wait(void)
{
	int error;

	pthread_mutex_lock(&saved_game_writer.lock);
	while (saved_game_writer.pending)
		pthread_cond_wait(&saved_game_writer.changed, &saved_game_writer.lock);
	error = saved_game_writer.error;
	pthread_mutex_unlock(&saved_game_writer.lock);
	return error;
}
