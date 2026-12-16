/*
XGPU_VULKAN_DEV.C

debug.agent_link's commands to the renderer (port/linux/src/agent_link.c,
tools/rig/agent-link): a developer tuning the ray-traced lighting while the
game is played. They come in the render stream (xgpu_stream.h's
DEV_COMMAND, sent by the guest only with the link on), kept as they come and
played on the render thread at the frame's end (xgpu_vulkan_dev_frame_end),
so that no frame is drawn half with the settings before and half with the
new ones:
  set NAME=value -NAME ...  the light passes' settings (names HALO_LT_* and
                            HALO_LT2_*; others refused) set or unset in this
                            process's environment, and read again from the
                            next frame (xgpu_vulkan_lt_settings_set): nothing
                            else is let go of or made again (the game's light
                            lists, the old pass's pipelines), so a step costs
                            about a frame
  reload [folder]           the kernels made again from <folder>/<source>.spv
                            (tools/vulkan_lt_shaders.py --spv <folder>,
                            xgpu_vulkan_lt_kernels_reload): lt2's and the
                            compose's, each only where its words changed (the
                            compose's before kept where the new one's pipeline
                            cannot be made); the old pass's only where it is
                            the one drawn; no folder, the build's own. One
                            line says which came from files and which failed
                            (their built-in kernels kept)
Nothing here runs unless a command comes, which only the link sends.
*/

#include "xgpu_vulkan_dev.h"
#include "xgpu_vulkan_lt.h"
#include "host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the longest command taken (xgpu_stream.h's XGPU_STREAM_DEV_COMMAND_MOST) */
#define DEV_COMMAND_MOST 4096

/* a setting's name the commands may change: the light passes' own */
static int dev_name_allowed(const char *name)
{
	const char *at;

	if (strncmp(name, "HALO_LT_", 8) && strncmp(name, "HALO_LT2_", 9) &&
		strncmp(name, "HALO_PT_", 8) && strncmp(name, "HALO_GLASS_", 11))
		return 0;
	for (at = name; *at; at++)
		if (!((*at >= 'A' && *at <= 'Z') || (*at >= '0' && *at <= '9') || *at == '_'))
			return 0;
	return 1;
}

static int dev_setenv(const char *name, const char *value)
{
#ifdef _WIN32
	/* (an empty value unsets it on Windows) */
	return _putenv_s(name, value ? value : "") == 0;
#else
	return value ? setenv(name, value, 1) == 0 : unsetenv(name) == 0;
#endif
}

/* one word of "set": NAME=value set, -NAME unset; FALSE where refused */
static int dev_set_word(char *word, char *said, size_t size)
{
	char *equals = strchr(word, '=');
	const char *name = word[0] == '-' ? word + 1 : word;

	if (equals)
		*equals = 0;
	if ((word[0] == '-') == (equals != NULL) || !dev_name_allowed(name))
	{
		host_logf(HOST_LOG_WARN, "vulkan: agent link: set: %s%s%s left out (NAME=value or -NAME, a HALO_LT_*, "
			"HALO_LT2_*, HALO_PT_* or HALO_GLASS_* setting)", word, equals ? "=" : "", equals ? equals + 1 : "");
		return 0;
	}
	if (!dev_setenv(name, equals ? equals + 1 : NULL))
	{
		host_logf(HOST_LOG_WARN, "vulkan: agent link: set: %s not set", name);
		return 0;
	}
	snprintf(said + strlen(said), size - strlen(said), "%s%s%s%s%s", said[0] ? " " : "", equals ? "" : "-", name,
		equals ? "=" : "", equals ? equals + 1 : "");
	return 1;
}

/* "set" (words: what follows it): each NAME=value set, each -NAME unset */
static void dev_set(char *words)
{
	char said[1024];
	char *word = words;
	int changed = 0;

	said[0] = 0;
	for (;;)
	{
		char *end;

		while (*word == ' ' || *word == '\t')
			word++;
		if (!*word)
			break;
		end = word;
		while (*end && *end != ' ' && *end != '\t')
			end++;
		if (*end)
			*end++ = 0;
		changed |= dev_set_word(word, said, sizeof(said));
		word = end;
	}
	if (!changed)
		return;
	/* (read again from the next frame: the settings' generation raised) */
	xgpu_vulkan_lt_settings_set();
	host_logf(HOST_LOG_INFO, "vulkan: agent link: set %s", said);
}

/* the commands come, kept for the frame's end (the link sends one at a
time, a person's; more past these are left out, said) */
#define DEV_COMMANDS_KEPT 8
static char dev_kept[DEV_COMMANDS_KEPT][DEV_COMMAND_MOST + 1];
static int dev_kept_count;

void xgpu_vulkan_dev_command(const char *text, uint32_t bytes)
{
	if (!text || !bytes || bytes > DEV_COMMAND_MOST)
		return;
	if (dev_kept_count >= DEV_COMMANDS_KEPT)
	{
		host_logf(HOST_LOG_WARN, "vulkan: agent link: a command left out (%d waiting for the frame's end)",
			dev_kept_count);
		return;
	}
	memcpy(dev_kept[dev_kept_count], text, bytes);
	dev_kept[dev_kept_count][bytes] = 0;
	dev_kept_count++;
}

static void dev_play(char *command)
{
	char *rest;
	size_t bytes = strlen(command);

	rest = strchr(command, ' ');
	if (rest)
		*rest++ = 0;
	while (rest && (*rest == ' ' || *rest == '\t'))
		rest++;
	if (!strcmp(command, "set"))
		dev_set(rest ? rest : command + bytes);
	else if (!strcmp(command, "reload"))
	{
		char *end = rest ? rest + strlen(rest) : NULL;

		while (end && end > rest && (end[-1] == ' ' || end[-1] == '\t'))
			*--end = 0;
		/* (no folder: the build's own kernels again) */
		xgpu_vulkan_lt_kernels_reload(rest && *rest ? rest : "");
		xgpu_vulkan_lt_shaders_report();
	}
	else
		host_logf(HOST_LOG_WARN, "vulkan: agent link: %s: not a command (set, reload)", command);
}

void xgpu_vulkan_dev_frame_end(void)
{
	int k;

	for (k = 0; k < dev_kept_count; k++)
		dev_play(dev_kept[k]);
	dev_kept_count = 0;
}
