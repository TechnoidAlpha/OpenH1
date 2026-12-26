/* Safe graphics recovery after a lost display device. */

#include "safe_graphics.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The number of display settings forced for one safe session. */
#define SAFE_GRAPHICS_SETTING_COUNT 11
/* The number of crash record phrases that identify a lost device. */
#define SAFE_GRAPHICS_LOST_PHRASE_COUNT 3
/* The number of crash record phrases that identify a GPU driver / shader compiler crash. */
#define SAFE_GRAPHICS_DRIVER_PHRASE_COUNT 9

static struct safe_graphics_setting const safe_graphics_settings[SAFE_GRAPHICS_SETTING_COUNT] = {

	{ "display.mode", "windowed" },
	{ "display.window_size", "" },
	{ "display.window_scale", "2" },
	{ "display.resolution", "native" },
	{ "display.resolution_scaling", "native" },
	{ "display.supersampling", "1.0" },
	{ "display.dynamic_resolution", "false" },
	{ "display.hdr", "off" },
	{ "display.temporal_aa", "off" },
	{ "display.anti_aliasing", "off" },
	{ "display.max_fps", "60" }
};

static char const *const safe_graphics_lost_phrases[SAFE_GRAPHICS_LOST_PHRASE_COUNT] = {

	"the device was lost",
	"VK_ERROR_DEVICE_LOST",
	"device removed"
};

static char const *const safe_graphics_driver_phrases[SAFE_GRAPHICS_DRIVER_PHRASE_COUNT] = {

	"nvgpucomp",
	"nvoglv",
	"libnvidia-glcore",
	"libnvidia-gpucomp",
	"amdvlk",
	"igvk64",
	"igc64",
	"libvulkan_radeon",
	"libvulkan_intel"
};

static int safe_graphics_lower(int character)
{
	if (character >= 'A' && character <= 'Z') return character + ('a' - 'A');
	return character;
}

static int safe_graphics_contains(char const *text, char const *part)
{
	char const *at;
	char const *match;
	at = text;
	while (*at) {
		match = part;
		while (*at && *match && safe_graphics_lower((unsigned char)*at) == safe_graphics_lower((unsigned char)*match)) {
			++at;
			++match;
		}
		if (!*match) return 1;
		at -= (match - part);
		++at;
	}
	return 0;
}

static char const *safe_graphics_trim(char const *value, unsigned long *length)
{
	char const *end;
	while (*value == ' ' || *value == '\t' || *value == '\r' || *value == '\n') ++value;
	end = value + strlen(value);
	while (end > value && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) --end;
	*length = (unsigned long)(end - value);
	return value;
}

static int safe_graphics_text_equal(char const *value, char const *word)
{
	unsigned long length;
	value = safe_graphics_trim(value, &length);
	return strlen(word) == length && !strncmp(value, word, length);
}

static int safe_graphics_word_equal(char const *value, char const *word)
{
	unsigned long length;
	value = safe_graphics_trim(value, &length);
	if (strlen(word) != length) return 0;
	while (*word) {
		if (safe_graphics_lower((unsigned char)*value) != safe_graphics_lower((unsigned char)*word)) return 0;
		++value;
		++word;
	}
	return 1;
}

int safe_graphics_count(void)
{
	return SAFE_GRAPHICS_SETTING_COUNT;
}

struct safe_graphics_setting const *safe_graphics_setting(int index)
{
	if (index < 0 || index >= SAFE_GRAPHICS_SETTING_COUNT) return NULL;
	return safe_graphics_settings + index;
}

int safe_graphics_device_lost(char const *record)
{
	int index;
	if (!record) return 0;
	for (index = 0; index < SAFE_GRAPHICS_LOST_PHRASE_COUNT; ++index)
		if (safe_graphics_contains(record, safe_graphics_lost_phrases[index])) return 1;
	return 0;
}

int safe_graphics_shader_driver_crash(char const *record)
{
	int index;
	if (!record) return 0;
	if (safe_graphics_device_lost(record)) return 1;
	for (index = 0; index < SAFE_GRAPHICS_DRIVER_PHRASE_COUNT; ++index)
		if (safe_graphics_contains(record, safe_graphics_driver_phrases[index])) return 1;
	return 0;
}

int safe_graphics_state_read(char const *text)
{
	if (!text) return SAFE_GRAPHICS_NONE;
	if (safe_graphics_text_equal(text, "safe graphics: session")) return SAFE_GRAPHICS_SESSION;
	if (safe_graphics_text_equal(text, "safe graphics: ask")) return SAFE_GRAPHICS_ASK;
	return SAFE_GRAPHICS_NONE;
}

int safe_graphics_state_text(int state, char *out, unsigned long size)
{
	char const *text;
	unsigned long length;
	text = "";
	if (state == SAFE_GRAPHICS_SESSION) text = "safe graphics: session\n";
	if (state == SAFE_GRAPHICS_ASK) text = "safe graphics: ask\n";
	length = (unsigned long)strlen(text);
	if (size) {
		if (length >= size) {
			memcpy(out, text, size - 1);
			out[size - 1] = 0;
		} else memcpy(out, text, length + 1);
	}
	return length && length < size;
}

int safe_graphics_offer(char const *value)
{
	if (!value) return 1;
	if (safe_graphics_word_equal(value, "off")) return 0;
	return 1;
}

void safe_graphics_decide(struct safe_graphics_start const *start, struct safe_graphics_plan *plan)
{
	int state;
	plan->apply = 0;
	plan->ask = 0;
	plan->state = SAFE_GRAPHICS_NONE;
	plan->reason = SAFE_GRAPHICS_NOTHING;
	if (!start->offer) {
		plan->reason = SAFE_GRAPHICS_OFF;
		return;
	}
	state = start->state == SAFE_GRAPHICS_SESSION || start->state == SAFE_GRAPHICS_ASK ? start->state : SAFE_GRAPHICS_NONE;
	if (start->crashed && safe_graphics_device_lost(start->record)) {
		plan->apply = 1; plan->state = SAFE_GRAPHICS_SESSION; plan->reason = SAFE_GRAPHICS_LOST;
	} else if (start->crashed && (state == SAFE_GRAPHICS_SESSION || state == SAFE_GRAPHICS_ASK)) {
		plan->apply = 1; plan->state = SAFE_GRAPHICS_SESSION; plan->reason = SAFE_GRAPHICS_AGAIN;
	} else if (!start->crashed && (state == SAFE_GRAPHICS_SESSION || state == SAFE_GRAPHICS_ASK)) {
		plan->apply = 1; plan->ask = 1; plan->state = SAFE_GRAPHICS_ASK; plan->reason = SAFE_GRAPHICS_DUE;
	}
}

char const *safe_graphics_reason_text(int reason)
{
	if (reason == SAFE_GRAPHICS_OFF) return "safe graphics off";
	if (reason == SAFE_GRAPHICS_LOST) return "lost graphics device";
	if (reason == SAFE_GRAPHICS_AGAIN) return "safe graphics crashed again";
	if (reason == SAFE_GRAPHICS_DUE) return "safe graphics answer due";
	return "safe graphics not needed";
}

int safe_graphics_answer_state(int answer)
{
	(void)answer;
	return SAFE_GRAPHICS_NONE;
}

int safe_graphics_answer_saves(int answer)
{
	return answer == SAFE_GRAPHICS_KEEP;
}

int safe_graphics_test_answer(char const *value)
{
	if (!value) return -1;
	if (safe_graphics_word_equal(value, "keep")) return SAFE_GRAPHICS_KEEP;
	if (safe_graphics_word_equal(value, "restore")) return SAFE_GRAPHICS_RESTORE;
	if (safe_graphics_word_equal(value, "ask")) return SAFE_GRAPHICS_ASK_ANYWAY;
	return -1;
}
