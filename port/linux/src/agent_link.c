/*
AGENT_LINK.C

The agent link: a developer's tool through which a script on this machine
(an agent watching a play-test: tools/rig/agent-link) messages the player
and reads the answers. Off by default (debug.agent_link, HALO_AGENT_LINK=1),
never in a player's menus. Files only, on this machine: no socket, no port.

In the data root's agent/ folder:
  inbox.jsonl   the script appends a line for each message:
                {"id": "q1", "text": "Did the flicker come back?",
                 "choices": ["yes", "no"]}
                (id any string or number, echoed in the answer; choices
                optional, at most AGENT_LINK_CHOICES of them). The game
                reads the new lines once a second (the file's size checked;
                the lines there when the link starts are left alone), and
                shows each in the text chat's place as a line of "Claude"
                (network_chat_agent_message, in any game, network or not;
                in the menus on the console's lines too)
                A command to the renderer, a developer's (applied between two
                frames, in the host: port/linux/vulkan/xgpu_vulkan_dev.c),
                is a line with "cmd" in place of "text":
                {"cmd": "set", "env": "HALO_LT2_VIEW=vis -HALO_LT2_SCALE"}
                (the HALO_LT_* and HALO_LT2_* settings set or unset, read
                again from the next frame), {"cmd": "reload", "dir": <folder>}
                (the light passes' kernels made again from <folder>/<source>
                .spv, tools/vulkan_lt_shaders.py --spv; no "dir": the build's
                own). An A/B message carries a set of settings for each choice,
                "sets": ["HALO_X=1", "HALO_X=0"]: F5, F6 or F7 applies that
                choice's set and the message stays, so the player flips between
                them (each flip a line in the outbox, "applied": true); T's reply
                ends it
  outbox.jsonl  the game appends a line for each answer and event:
                {"id": "q1", "reply": "yes", "via": "key", "choice": 0,
                 "time": "2026-11-30T14:05:09"}
                (via "key": F5, F6 or F7 picked the first, second or third
                choice; "chat": typed, after T, or in a network game's chat
                as "@claude ..."; id null for a line with no message
                waiting), {"event": "f8", "report": <the zip's path>,
                "demo": <the demo being recorded, or null>, "map": ...,
                "note": ..., "time": ...} as F8's report is saved, and
                {"event": "start", "pid": ..., "inbox": ..., "time": ...}
                as the link starts
The newest message waits for its answer until one is given or a newer one
comes. So that the script finds the folder of whichever game is running
(an installed one, or a test run's with its own HALO_DATA_ROOT), the link
writes the folder's whole path to /tmp/openh1-agent-link-<user>/<pid>,
removed as the game exits (not on Windows, Android or iOS).

Its cost when off: a setting read when the settings change. On: a file's
size checked once a second, on the game's thread.
*/

#include "agent_link.h"
#include "demo_files.h"
#include "platform.h"
#include "port_config.h"
#include "posix.h"
#include "report.h"
#include "server_json.h"
#include "xgpu_backend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* the game's side (port/linux/game/network_chat.c): a message shown, its
choices' keys with it; an answer given, shown and the message let go */
void network_chat_agent_message(const char *text, const char *const *choices, int choice_count);
void network_chat_agent_answered(const char *text);
void network_chat_agent_note(const char *text);
/* demo.h's (port/linux/game/demo.c): told as a recording starts and stops */
typedef void (*demo_recording_listener)(int started, const char *name, long tick);
void demo_set_recording_listener(demo_recording_listener listener);

enum
{
	AGENT_LINK_CHOICES = 3,
	AGENT_LINK_CHOICE_SIZE = 32,
	AGENT_LINK_TEXT_SIZE = 1024,
	AGENT_LINK_ID_SIZE = 160,
	AGENT_LINK_PATH_SIZE = 1024,
	/* the most of the inbox read at a poll (the rest at the next) */
	AGENT_LINK_READ_MOST = 64 * 1024,
	AGENT_LINK_POLL_MILLISECONDS = 1000,
	/* an A/B message's set of settings for a choice, and a command's text */
	AGENT_LINK_SET_SIZE = 1024,
	AGENT_LINK_COMMAND_SIZE = 2048,
};

static struct
{
	unsigned long read_at;
	int on;
	/* (started: the folder made, the inbox's end found) */
	int started;
	char folder[AGENT_LINK_PATH_SIZE];
	char inbox[AGENT_LINK_PATH_SIZE];
	char outbox[AGENT_LINK_PATH_SIZE];
	char beacon[AGENT_LINK_PATH_SIZE];
	unsigned long long offset;
	long long next_poll_ms;
	/* the message waiting: its id as JSON ("" none), its choices */
	int waiting;
	char id[AGENT_LINK_ID_SIZE];
	int choice_count;
	char choices[AGENT_LINK_CHOICES][AGENT_LINK_CHOICE_SIZE];
	/* an A/B message's: each choice's set of settings ("": none), and
	whether it has them (its choices then flip, not answer) */
	char sets[AGENT_LINK_CHOICES][AGENT_LINK_SET_SIZE];
	int flips;
	/* the demo being recorded, or the last one (its file's name) */
	char demo[128];
	int demo_recording;
	/* the map played ("": the menus) and its game's ticks, as last seen */
	char map[128];
	long ticks;
} agent_link = { (unsigned long)-1 };

static long long agent_link_now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

int agent_link_on(void)
{
	if (agent_link.read_at != config_changes())
	{
		agent_link.read_at = config_changes();
		agent_link.on = config_boolean("debug.agent_link");
	}
	return agent_link.on;
}

/* a path made whole: relative ones under the current folder */
static void agent_link_whole(const char *path, char *out, size_t size)
{
	char current[AGENT_LINK_PATH_SIZE];

	if (path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':') || !getcwd(current, sizeof(current)))
	{
		snprintf(out, size, "%s", path);
		return;
	}
	while (path[0] == '.' && (path[1] == '/' || path[1] == '\\'))
		path += 2;
	if (!strcmp(path, "."))
		path = "";
	snprintf(out, size, "%s%s%s", current, path[0] ? "/" : "", path);
}

static void agent_link_time(char *text, size_t size)
{
	time_t now = time(NULL);
	struct tm local;

	localtime_r(&now, &local);
	strftime(text, size, "%Y-%m-%dT%H:%M:%S", &local);
}

/* a line appended to the outbox: the object begun by the caller, ended here */
static void agent_link_write(struct server_json *json)
{
	char time_text[32];
	FILE *file;

	agent_link_time(time_text, sizeof(time_text));
	server_json_string(json, "time", time_text);
	server_json_object_end(json);
	file = fopen(agent_link.outbox, "ab");
	if (!file || json->failed)
		platform_log("agent link: cannot write %s", agent_link.outbox);
	else
		fprintf(file, "%s\n", server_json_text(json));
	if (file)
		fclose(file);
	server_json_free(json);
}

#if !defined(_WIN32) && !defined(HALO_WINDOWS) && !defined(HALO_ANDROID) && !defined(HALO_IOS)
static void agent_link_beacon_remove(void)
{
	if (agent_link.beacon[0])
		remove(agent_link.beacon);
}

/* where the script finds this game's folder: /tmp/openh1-agent-link-<user>/<pid> */
static void agent_link_beacon(void)
{
	const char *user = getenv("USER");
	char folder[256];
	FILE *file;

	snprintf(folder, sizeof(folder), "/tmp/openh1-agent-link-%s", user && user[0] && !strchr(user, '/') ? user :
		"user");
	posix_make_directory(folder);
	snprintf(agent_link.beacon, sizeof(agent_link.beacon), "%s/%lu", folder, (unsigned long)posix_process_id());
	file = fopen(agent_link.beacon, "w");
	if (!file)
	{
		agent_link.beacon[0] = 0;
		return;
	}
	fprintf(file, "%s\n", agent_link.folder);
	fclose(file);
	atexit(agent_link_beacon_remove);
}
#endif

/* the map played and its ticks, kept */
static void agent_link_where(void)
{
	struct report_where where;

	report_game_where(&where);
	snprintf(agent_link.map, sizeof(agent_link.map), "%s", where.playing ? where.map : "");
	agent_link.ticks = where.playing ? where.ticks : 0;
}

/* the demos' listener: the one being recorded kept */
static void agent_link_demo_listener(int started, const char *name, long tick)
{
	(void)tick;
	agent_link.demo_recording = started && name;
	if (started && name)
		snprintf(agent_link.demo, sizeof(agent_link.demo), "%s", name);
}

static void agent_link_start(void)
{
	char relative[AGENT_LINK_PATH_SIZE];
	struct posix_file_information information;
	struct server_json json;

	agent_link.started = 1;
	snprintf(relative, sizeof(relative), "%s/agent", platform_data_root());
	agent_link_whole(relative, agent_link.folder, sizeof(agent_link.folder));
	posix_make_directory(agent_link.folder);
	snprintf(agent_link.inbox, sizeof(agent_link.inbox), "%s/inbox.jsonl", agent_link.folder);
	snprintf(agent_link.outbox, sizeof(agent_link.outbox), "%s/outbox.jsonl", agent_link.folder);
	/* (the lines there already were for an earlier run) */
	agent_link.offset = posix_stat(agent_link.inbox, &information) == 0 ?
		(unsigned long long)information.size_low | (unsigned long long)information.size_high << 32 : 0;
#if !defined(_WIN32) && !defined(HALO_WINDOWS) && !defined(HALO_ANDROID) && !defined(HALO_IOS)
	agent_link_beacon();
#endif
	demo_set_recording_listener(agent_link_demo_listener);
	platform_log("agent link: on, reading %s, answers in %s", agent_link.inbox, agent_link.outbox);
	server_json_begin(&json);
	server_json_object_begin(&json, NULL);
	server_json_string(&json, "event", "start");
	server_json_integer(&json, "pid", (long long)posix_process_id());
	server_json_string(&json, "inbox", agent_link.inbox);
	agent_link_write(&json);
}

/* a command line ("cmd": "set" with "env", "reload" with "dir"): sent to
the host's renderer in the render stream, said in the outbox */
static void agent_link_command(const struct server_json_document *document, int token)
{
	char name[32], value[AGENT_LINK_COMMAND_SIZE - 64], command[AGENT_LINK_COMMAND_SIZE];
	struct server_json json;
	int argument;

	value[0] = 0;
	if (!server_json_get_string(document, token, name, sizeof(name)) ||
		(strcmp(name, "set") && strcmp(name, "reload")))
	{
		platform_log("agent link: a command not known (set, reload): left out");
		return;
	}
	argument = server_json_member(document, 0, !strcmp(name, "set") ? "env" : "dir");
	if (argument >= 0 && !server_json_get_string(document, argument, value, sizeof(value)))
		value[0] = 0;
	if (!strcmp(name, "set") && !value[0])
	{
		platform_log("agent link: set with no \"env\": left out");
		return;
	}
	snprintf(command, sizeof(command), "%s%s%s", name, value[0] ? " " : "", value);
	xgpu_backend_dev_command(command);
	platform_log("agent link: to the renderer: %s", command);
	snprintf(command, sizeof(command), "%s%s%s", !strcmp(name, "set") ? "Set: " : "Kernels reloaded",
		!strcmp(name, "set") ? "" : value[0] ? " from " : " (built in)", value);
	network_chat_agent_note(command);
	server_json_begin(&json);
	server_json_object_begin(&json, NULL);
	server_json_string(&json, "event", "cmd");
	server_json_string(&json, "cmd", name);
	server_json_string(&json, !strcmp(name, "set") ? "env" : "dir", value);
	agent_link_write(&json);
}

/* a line of the inbox: its message shown, and waiting */
static void agent_link_message(const char *line, int length)
{
	struct server_json_document document;
	char text[AGENT_LINK_TEXT_SIZE];
	const char *choices[AGENT_LINK_CHOICES];
	int token, index;

	while (length > 0 && (line[length - 1] == '\r' || line[length - 1] == ' '))
		length--;
	if (length <= 0)
		return;
	if (!server_json_parse(&document, line, length, 4))
	{
		platform_log("agent link: an inbox line that is not JSON: left out");
		return;
	}
	/* (a command to the renderer: sent, not shown as a message) */
	token = document.count > 0 && document.tokens[0].type == _server_json_object ?
		server_json_member(&document, 0, "cmd") : -1;
	if (token >= 0)
	{
		agent_link_command(&document, token);
		server_json_document_free(&document);
		return;
	}
	token = document.count > 0 && document.tokens[0].type == _server_json_object ?
		server_json_member(&document, 0, "text") : -1;
	if (token < 0 || !server_json_get_string(&document, token, text, sizeof(text)))
	{
		platform_log("agent link: an inbox line with no \"text\": left out");
		server_json_document_free(&document);
		return;
	}
	/* (its id, as JSON: a string's escaped again, a number as it is) */
	agent_link.id[0] = 0;
	token = server_json_member(&document, 0, "id");
	if (token >= 0)
	{
		const struct server_json_token *id = &document.tokens[token];
		char value[AGENT_LINK_ID_SIZE - 8];

		if (id->type == _server_json_string_token && server_json_get_string(&document, token, value, sizeof(value)))
		{
			struct server_json json;

			server_json_begin(&json);
			server_json_string(&json, NULL, value);
			if (!json.failed && strlen(server_json_text(&json)) < sizeof(agent_link.id))
				snprintf(agent_link.id, sizeof(agent_link.id), "%s", server_json_text(&json));
			server_json_free(&json);
		}
		else if (id->type == _server_json_primitive && id->end - id->start < (int)sizeof(agent_link.id) &&
			(line[id->start] == '-' || (line[id->start] >= '0' && line[id->start] <= '9')))
		{
			snprintf(agent_link.id, sizeof(agent_link.id), "%.*s", id->end - id->start, line + id->start);
		}
	}
	agent_link.choice_count = 0;
	agent_link.flips = 0;
	memset(agent_link.sets, 0, sizeof(agent_link.sets));
	token = server_json_member(&document, 0, "sets");
	if (token >= 0 && document.tokens[token].type == _server_json_array)
	{
		for (index = 0; index < AGENT_LINK_CHOICES; index++)
		{
			int element = server_json_element(&document, token, index);

			if (element < 0 || !server_json_get_string(&document, element, agent_link.sets[index],
				AGENT_LINK_SET_SIZE))
				break;
			agent_link.flips = 1;
		}
	}
	token = server_json_member(&document, 0, "choices");
	if (token >= 0 && document.tokens[token].type == _server_json_array)
	{
		for (index = 0; index < AGENT_LINK_CHOICES; index++)
		{
			int element = server_json_element(&document, token, index);

			if (element < 0 || !server_json_get_string(&document, element,
				agent_link.choices[agent_link.choice_count], AGENT_LINK_CHOICE_SIZE))
			{
				break;
			}
			choices[agent_link.choice_count] = agent_link.choices[agent_link.choice_count];
			agent_link.choice_count++;
		}
		if (server_json_element(&document, token, AGENT_LINK_CHOICES) >= 0)
			platform_log("agent link: only the first %d choices have keys", AGENT_LINK_CHOICES);
	}
	server_json_document_free(&document);
	agent_link.waiting = 1;
	platform_log("agent link: message %s: %s", agent_link.id[0] ? agent_link.id : "(no id)", text);
	network_chat_agent_message(text, choices, agent_link.choice_count);
}

/* the inbox's new whole lines read */
static void agent_link_poll(void)
{
	struct posix_file_information information;
	unsigned long long size;
	char *buffer;
	size_t count, start, index;
	FILE *file;

	if (posix_stat(agent_link.inbox, &information) != 0)
		return;
	size = (unsigned long long)information.size_low | (unsigned long long)information.size_high << 32;
	/* (made again, or cut: read from its start) */
	if (size < agent_link.offset)
		agent_link.offset = 0;
	if (size == agent_link.offset)
		return;
	file = fopen(agent_link.inbox, "rb");
	if (!file)
		return;
	buffer = malloc(AGENT_LINK_READ_MOST);
	if (!buffer || fseek(file, (long)agent_link.offset, SEEK_SET) != 0)
	{
		free(buffer);
		fclose(file);
		return;
	}
	count = fread(buffer, 1, AGENT_LINK_READ_MOST, file);
	fclose(file);
	for (start = 0, index = 0; index < count; index++)
	{
		if (buffer[index] != '\n')
			continue;
		agent_link_message(buffer + start, (int)(index - start));
		start = index + 1;
	}
	/* (a line longer than a read can hold: let go) */
	if (start == 0 && count == AGENT_LINK_READ_MOST)
	{
		platform_log("agent link: an inbox line over %d bytes: left out", AGENT_LINK_READ_MOST);
		start = count;
	}
	agent_link.offset += start;
	free(buffer);
}

void agent_link_update(void)
{
	long long now;

	if (!agent_link_on())
		return;
	if (!agent_link.started)
		agent_link_start();
	now = agent_link_now_ms();
	if (now < agent_link.next_poll_ms)
		return;
	agent_link.next_poll_ms = now + AGENT_LINK_POLL_MILLISECONDS;
	agent_link_where();
	agent_link_poll();
}

int agent_link_waiting(void)
{
	return agent_link_on() && agent_link.started && agent_link.waiting;
}

int agent_link_choice_count(void)
{
	return agent_link_waiting() ? agent_link.choice_count : 0;
}

const char *agent_link_choice(int index)
{
	return index >= 0 && index < agent_link_choice_count() ? agent_link.choices[index] : NULL;
}

void agent_link_reply(const char *text, const char *how, int choice)
{
	struct server_json json;

	if (!agent_link_on() || !agent_link.started || !text)
		return;
	/* (an A/B message's key: its choice's settings applied, the message kept
	for the next flip) */
	if (agent_link.waiting && agent_link.flips && choice >= 0 && choice < AGENT_LINK_CHOICES &&
		!strcmp(how, "key"))
	{
		char command[AGENT_LINK_SET_SIZE + 8], note[AGENT_LINK_CHOICE_SIZE + 16];

		if (agent_link.sets[choice][0])
		{
			snprintf(command, sizeof(command), "set %s", agent_link.sets[choice]);
			xgpu_backend_dev_command(command);
		}
		server_json_begin(&json);
		server_json_object_begin(&json, NULL);
		if (agent_link.id[0])
			server_json_raw(&json, "id", agent_link.id);
		else
			server_json_null(&json, "id");
		server_json_string(&json, "reply", text);
		server_json_string(&json, "via", how);
		server_json_integer(&json, "choice", choice);
		server_json_boolean(&json, "applied", 1);
		agent_link_write(&json);
		platform_log("agent link: %s applied (%s)", text, agent_link.sets[choice]);
		snprintf(note, sizeof(note), "Showing %s", text);
		network_chat_agent_note(note);
		return;
	}
	server_json_begin(&json);
	server_json_object_begin(&json, NULL);
	if (agent_link.waiting && agent_link.id[0])
		server_json_raw(&json, "id", agent_link.id);
	else
		server_json_null(&json, "id");
	server_json_string(&json, "reply", text);
	server_json_string(&json, "via", how);
	if (choice >= 0)
		server_json_integer(&json, "choice", choice);
	agent_link_write(&json);
	platform_log("agent link: answered %s (%s): %s", agent_link.waiting && agent_link.id[0] ? agent_link.id : "null",
		how, text);
	agent_link.waiting = 0;
	agent_link.choice_count = 0;
	agent_link.flips = 0;
	network_chat_agent_answered(text);
}

void agent_link_report_saved(const char *path, const char *note, int exiting)
{
	struct server_json json;
	char demo[AGENT_LINK_PATH_SIZE], whole[AGENT_LINK_PATH_SIZE];

	if (!agent_link_on() || !agent_link.started || !path)
		return;
	if (!exiting)
		agent_link_where();
	server_json_begin(&json);
	server_json_object_begin(&json, NULL);
	server_json_string(&json, "event", "f8");
	agent_link_whole(path, whole, sizeof(whole));
	server_json_string(&json, "report", whole);
	if (agent_link.demo[0] && demo_files_path(agent_link.demo, demo, sizeof(demo)))
	{
		agent_link_whole(demo, whole, sizeof(whole));
		server_json_string(&json, "demo", whole);
		server_json_boolean(&json, "demo_recording", agent_link.demo_recording);
	}
	else
		server_json_null(&json, "demo");
	server_json_string(&json, "map", agent_link.map);
	if (agent_link.map[0])
		server_json_integer(&json, "ticks", agent_link.ticks);
	server_json_string(&json, "note", note && note[0] ? note : NULL);
	agent_link_write(&json);
	platform_log("agent link: the report told: %s", path);
}
