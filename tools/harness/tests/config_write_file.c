/*
CONFIG_WRITE_FILE.C (test)

config_write_file (port/linux/src/port_config.c): config.toml written whole
to config.toml.new and renamed over the old one, so a write that fails or a
game stopped in the middle of one leaves the last good file, with no
config.toml.new left behind. test_config_write_file.py takes the code from
the sources; the files are the test's, in a folder of its own.
*/

#include "harness.h"

#include <stdarg.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define HALO_GUEST 1

/* ---------- the writes: failed, or the game stopped in the middle */

static long test_write_fail_after = -1; /* bytes written before the disk is full (-1: never) */
static long test_write_stop_after = -1; /* bytes written before the game stops (-1: never) */

static size_t test_fwrite(const void *buffer, size_t size, size_t count, FILE *file)
{
	size_t bytes = size * count;

	if (test_write_stop_after >= 0 && (long)bytes > test_write_stop_after)
	{
		fwrite(buffer, 1, (size_t)test_write_stop_after, file);
		fflush(file);
		_exit(0);
	}
	if (test_write_fail_after >= 0 && (long)bytes > test_write_fail_after)
		return fwrite(buffer, 1, (size_t)test_write_fail_after, file) / (size ? size : 1);
	return fwrite(buffer, size, count, file);
}
#define fwrite test_fwrite

/* ---------- the platform */

#include <errno.h>
/* (why the last write failed: #1468's, which GOAT Settings names) */
static int config_write_errno;
static int config_server_mode;
static int private_files;

static void posix_server_private_file(const char *path)
{
	(void)path;
	private_files++;
}

#include "under_test.inc"

/* ---------- the files */

static char folder[] = "/tmp/config_write_file_XXXXXX";
static char path[256];
static char temporary[256];

static char *file_text(const char *name)
{
	static char text[4096];
	FILE *file = fopen(name, "rb");
	size_t size;

	if (!file)
		return NULL;
	size = fread(text, 1, sizeof(text) - 1, file);
	text[size] = 0;
	fclose(file);
	return text;
}

static void file_put(const char *name, const char *text)
{
	FILE *file = fopen(name, "wb");

	CHECK(file != NULL, "could not make %s", name);
	fputs(text, file);
	fclose(file);
}

static void clean_up(void)
{
	unlink(temporary);
	unlink(path);
	rmdir(folder);
}

static const char old_text[] = "[display]\nvsync = true\n";
static const char new_text[] = "[display]\nvsync = false\nfield_of_view = 90\n";

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	const char *text;

	CHECK(mkdtemp(folder) != NULL, "could not make a folder for the test");
	atexit(clean_up);
	snprintf(path, sizeof(path), "%s/config.toml", folder);
	snprintf(temporary, sizeof(temporary), "%s.new", path);
	file_put(path, old_text);

	/* a write that goes well: the new file in its place, nothing else left */
	CASE("whole")
	{
		CHECK(config_write_file(path, new_text), "the write was reported as failed");
		text = file_text(path);
		CHECK(text && !strcmp(text, new_text), "config.toml is not the text written: %s", text ? text : "(none)");
		CHECK(access(temporary, F_OK) != 0, "config.toml.new was left behind");
		return 0;
	}
	/* the disk full part of the way: the old file kept whole, the failure
	reported, and its part file taken away */
	CASE("failed")
	{
		test_write_fail_after = 10;
		CHECK(!config_write_file(path, new_text), "a write that failed was reported as done");
		text = file_text(path);
		CHECK(text && !strcmp(text, old_text), "config.toml is not the last good file: %s", text ? text : "(none)");
		CHECK(access(temporary, F_OK) != 0, "config.toml.new was left behind");
		return 0;
	}
	/* the game stopped in the middle of the write: config.toml is still the
	last good file (the part file may stay; the next write replaces it) */
	CASE("stopped")
	{
		pid_t child = fork();
		int status;

		CHECK(child >= 0, "could not start the write");
		if (child == 0)
		{
			test_write_stop_after = 10;
			config_write_file(path, new_text);
			_exit(4);
		}
		CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
			"the write was not stopped in the middle");
		text = file_text(path);
		CHECK(text && !strcmp(text, old_text), "config.toml is not the last good file: %s", text ? text : "(none)");
		CHECK(config_write_file(path, new_text), "the next write failed");
		text = file_text(path);
		CHECK(text && !strcmp(text, new_text), "the next write did not replace config.toml");
		CHECK(access(temporary, F_OK) != 0, "config.toml.new was left behind");
		return 0;
	}
	/* a dedicated server's file is made private before it takes the name */
	CASE("server")
	{
		config_server_mode = 1;
		CHECK(config_write_file(path, new_text), "the write was reported as failed");
		CHECK(private_files == 1, "the server's file was made private %d times", private_files);
		return 0;
	}
	CHECK(0, "unknown case: %s", case_name);
	return 1;
}
