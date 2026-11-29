/*
BUILD_LINE.C

Pure, bounded text for Settings' problem-report build line.  The caller
supplies the platform words and uname words; this unit does not inspect hosts.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "build_line.h"

/* the fixed text used when report_platform has no words */
#define BUILD_LINE_UNKNOWN_OS "unknown OS"

/* the fixed prefix shared by the copied build line */
#define BUILD_LINE_PREFIX "GOAT H1"

static void build_line_begin(char *out, unsigned long size)
{
	if (out != NULL && size != 0)
		out[0] = '\0';
}

static void build_line_put(char *out, unsigned long size, unsigned long *used, char const *text)
{
	if (out == NULL || size == 0 || text == NULL)
		return;
	while (*text != '\0' && *used + 1 < size)
		out[(*used)++] = *text++;
	out[*used] = '\0';
}

static int build_line_written(char const *out, unsigned long size)
{
	return out != NULL && size > 1 && out[0] != '\0';
}

static int build_line_letter(char actual, char lower)
{
	return actual == lower || actual == lower - 'a' + 'A';
}

static int build_line_windows(char const *sysname)
{
	char const *word;
	char const *p;

	if (sysname == NULL)
		return 0;
	word = "Windows";
	for (p = sysname; *p != '\0' && *word != '\0'; p++, word++)
		if (!build_line_letter(*p, *word >= 'a' && *word <= 'z' ? *word : (char)(*word - 'A' + 'a')))
			return 0;
	return *p == '\0' && *word == '\0';
}

static int build_line_clean_space(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static unsigned long build_line_clean_length(char const *text)
{
	char const *p;
	unsigned long length;
	int pending_space;

	if (text == NULL)
		return 0;
	p = text;
	length = 0;
	pending_space = 0;
	while (*p != '\0')
	{
		if (build_line_clean_space(*p))
		{
			if (length != 0)
				pending_space = 1;
		}
		else
		{
			if (pending_space)
				length++;
			length++;
			pending_space = 0;
		}
		p++;
	}
	return length;
}

static void build_line_put_clean(char *out, unsigned long size, unsigned long *used, char const *text)
{
	char const *p;
	int pending_space;
	int started;

	if (text == NULL)
		return;
	p = text;
	pending_space = 0;
	started = 0;
	while (*p != '\0')
	{
		if (build_line_clean_space(*p))
		{
			if (started)
				pending_space = 1;
		}
		else
		{
			started = 1;
			if (pending_space)
			{
				build_line_put(out, size, used, " ");
				pending_space = 0;
			}
			if (*p == '|')
				build_line_put(out, size, used, "/");
			else
			{
				char one[2];

				one[0] = *p;
				one[1] = '\0';
				build_line_put(out, size, used, one);
			}
		}
		p++;
	}
}

static unsigned long build_line_release_length(char const *release)
{
	unsigned long length;

	if (release == NULL)
		return 0;
	length = 0;
	while (release[length] != '\0' && release[length] != ' ' && release[length] != '\r' && release[length] != '\n' && length < BUILD_LINE_RELEASE_MOST)
		length++;
	return length;
}

static void build_line_put_release(char *out, unsigned long size, unsigned long *used, char const *release)
{
	unsigned long i;
	unsigned long length;

	length = build_line_release_length(release);
	for (i = 0; i < length; i++)
	{
		char one[2];

		one[0] = release[i];
		one[1] = '\0';
		build_line_put(out, size, used, one);
	}
}

/* whether a release is dotted numbers alone (to its first space), as
Windows' M.m.B is: the only Windows release shown */
static int build_line_dotted(char const *release)
{
	unsigned long length;
	unsigned long i;
	int digits;
	int dots;

	length = build_line_release_length(release);
	digits = 0;
	dots = 0;
	for (i = 0; i < length; i++)
	{
		if (release[i] >= '0' && release[i] <= '9')
			digits = 1;
		else if (release[i] == '.' && digits)
		{
			dots++;
			digits = 0;
		}
		else
			return 0;
	}
	return dots != 0 && digits;
}

static int build_line_version(char const *release, unsigned long *build)
{
	char *end;
	char const *p;
	unsigned long major;
	unsigned long minor;
	unsigned long number;

	if (release == NULL || build_line_release_length(release) == 0)
		return 0;
	major = strtoul(release, &end, 10);
	if (*end != '.')
		return 0;
	p = end + 1;
	minor = strtoul(p, &end, 10);
	if (end == p || *end != '.')
		return 0;
	p = end + 1;
	number = strtoul(p, &end, 10);
	if (end == p || (*end != '\0' && *end != ' ' && *end != '\r' && *end != '\n'))
		return 0;
	if (major != 10 || minor != 0)
		return 0;
	*build = number;
	return 1;
}

int build_line_os(char const *platform, char const *sysname, char const *release, char *out, unsigned long size)
{
	char const *shown_platform;
	unsigned long build;
	unsigned long used;
	unsigned long required;

	build_line_begin(out, size);
	if (out == NULL || size == 0)
		return 0;
	shown_platform = platform != NULL && platform[0] != '\0' ? platform : BUILD_LINE_UNKNOWN_OS;
	used = 0;
	required = 0;
	if (build_line_windows(sysname))
	{
		build_line_put(out, size, &used, "Windows");
		required = 7;
		if (build_line_version(release, &build))
		{
			build_line_put(out, size, &used, build >= 22000 ? " 11 (" : " 10 (");
			build_line_put_release(out, size, &used, release);
			build_line_put(out, size, &used, ")");
			required += 6 + build_line_release_length(release);
		}
		else if (build_line_dotted(release))
		{
			build_line_put(out, size, &used, " (");
			build_line_put_release(out, size, &used, release);
			build_line_put(out, size, &used, ")");
			required += 3 + build_line_release_length(release);
		}
	}
	else
	{
		build_line_put(out, size, &used, shown_platform);
		required = (unsigned long)strlen(shown_platform);
		if (build_line_release_length(release) != 0)
		{
			build_line_put(out, size, &used, sysname != NULL && strcmp(sysname, "Darwin") == 0 ? " (Darwin " : sysname != NULL && strcmp(sysname, "Linux") == 0 ? " (kernel " : " (");
			build_line_put_release(out, size, &used, release);
			build_line_put(out, size, &used, ")");
			required += 2 + (sysname != NULL && strcmp(sysname, "Darwin") == 0 ? 9 : sysname != NULL && strcmp(sysname, "Linux") == 0 ? 8 : 1) + build_line_release_length(release);
		}
	}
	return build_line_written(out, size) && required + 1 <= size;
}

static unsigned long build_line_part_length(char const *label, char const *part)
{
	if (part == NULL || build_line_clean_length(part) == 0)
		return 0;
	return (unsigned long)strlen(label) + build_line_clean_length(part);
}

int build_line_about(char const *build, char const *os, char const *gpu, char const *processor, char *out, unsigned long size)
{
	unsigned long build_length;
	unsigned long os_length;
	unsigned long gpu_length;
	unsigned long processor_length;
	unsigned long total;
	unsigned long used;
	int include_build;
	int include_os;
	int include_gpu;
	int include_processor;
	int cut;

	build_line_begin(out, size);
	if (out == NULL || size == 0)
		return 0;
	build_length = build_line_part_length("", build);
	os_length = build_line_part_length("", os);
	gpu_length = build_line_part_length("GPU: ", gpu);
	processor_length = build_line_part_length("CPU: ", processor);
	include_build = build_line_clean_length(build) != 0;
	include_os = build_line_clean_length(os) != 0;
	include_gpu = build_line_clean_length(gpu) != 0;
	include_processor = build_line_clean_length(processor) != 0;
	cut = 0;
	total = (unsigned long)strlen(BUILD_LINE_PREFIX);
	if (include_build) total += 1 + build_length;
	if (include_os) total += 3 + os_length;
	if (include_gpu) total += 3 + gpu_length;
	if (include_processor) total += 3 + processor_length;
	if (include_processor && total >= size) { include_processor = 0; total -= 3 + processor_length; cut = 1; }
	if (include_gpu && total >= size) { include_gpu = 0; total -= 3 + gpu_length; cut = 1; }
	if (include_os && total >= size) { include_os = 0; total -= 3 + os_length; cut = 1; }
	used = 0;
	build_line_put(out, size, &used, BUILD_LINE_PREFIX);
	if (include_build) { build_line_put(out, size, &used, " "); build_line_put_clean(out, size, &used, build); }
	if (include_os) { build_line_put(out, size, &used, " | "); build_line_put_clean(out, size, &used, os); }
	if (include_gpu) { build_line_put(out, size, &used, " | GPU: "); build_line_put_clean(out, size, &used, gpu); }
	if (include_processor) { build_line_put(out, size, &used, " | CPU: "); build_line_put_clean(out, size, &used, processor); }
	return build_line_written(out, size) && !cut && total < size;
}

int build_line_version_os(char const *build, char const *os, char *out, unsigned long size)
{
	unsigned long used;
	unsigned long total;

	build_line_begin(out, size);
	if (out == NULL || size == 0)
		return 0;
	/* (the whole text's length: "It names this build" and ".", then the parts) */
	total = 20 + build_line_clean_length(build) + build_line_clean_length(os);
	if (build_line_clean_length(build) != 0)
		total += 2;
	if (build_line_clean_length(os) != 0)
		total += build_line_clean_length(build) != 0 ? 6 : 5;
	used = 0;
	build_line_put(out, size, &used, "It names this build");
	if (build_line_clean_length(build) != 0) { build_line_put(out, size, &used, ", "); build_line_put_clean(out, size, &used, build); }
	if (build_line_clean_length(os) != 0) { build_line_put(out, size, &used, build_line_clean_length(build) != 0 ? ", and " : " and "); build_line_put_clean(out, size, &used, os); }
	build_line_put(out, size, &used, ".");
	return build_line_written(out, size) && total < size;
}
