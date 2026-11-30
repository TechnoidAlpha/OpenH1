/*
BENCHMARK_READ.C

Pure, bounded reading of a saved GOAT H1 benchmark's scenario and measures.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "benchmark_read.h"

/* the scenario line's saved label */
#define BENCHMARK_SCENARIO "Scenario: "
/* the frame-pacing line's saved label */
#define BENCHMARK_PACING "Frame pacing: "
/* the first heading which ends the scenario preamble */
#define BENCHMARK_HEADING "## "
/* the frame-count line's saved label */
#define BENCHMARK_FRAMES "Frames: "
/* the average line's saved label */
#define BENCHMARK_AVERAGE "Average: "
/* the one-percent-low line's saved label */
#define BENCHMARK_LOW_1 "1% low: "
/* the point-one-percent-low line's saved label */
#define BENCHMARK_LOW_01 "0.1% low: "
/* the frame-time line's saved label */
#define BENCHMARK_FRAME_TIME "Frame time"
/* the hitch-count line's saved label */
#define BENCHMARK_HITCHES "Frames of "
/* the GPU line's saved label */
#define BENCHMARK_GPU "GPU"
/* the GPU-time detail line to ignore */
#define BENCHMARK_GPU_TIME "GPU time:"
/* the game-thread line's saved label */
#define BENCHMARK_GAME "Game thread"
/* the render-thread line's saved label */
#define BENCHMARK_RENDER "Render thread"
/* the renderer/display-wait line's saved label */
#define BENCHMARK_WAITED "Waiting for the renderer or the display"

static char const *benchmark_read_line_end(char const *line)
{
	char const *end;

	end = line;
	while (*end != '\0' && *end != '\n')
		end++;
	if (end > line && end[-1] == '\r')
		end--;
	return end;
}

static int benchmark_read_starts(char const *line, char const *prefix)
{
	while (*prefix != '\0')
		if (*line++ != *prefix++)
			return 0;
	return 1;
}

static char const *benchmark_read_next(char const *line)
{
	while (*line != '\0' && *line != '\n')
		line++;
	if (*line == '\n')
		line++;
	return line;
}

static int benchmark_read_double(char const *text, double *value)
{
	char *end;
	double number;

	number = strtod(text, &end);
	if (end == text)
		return 0;
	*value = number;
	return 1;
}

static int benchmark_read_ulong(char const *text, unsigned long *value)
{
	char *end;
	unsigned long number;

	number = strtoul(text, &end, 10);
	if (end == text)
		return 0;
	*value = number;
	return 1;
}

static char const *benchmark_read_colon(char const *line)
{
	while (*line != '\0' && *line != '\n' && *line != ':')
		line++;
	return *line == ':' ? line + 1 : NULL;
}

static int benchmark_read_gpu_line(char const *line)
{
	if (!benchmark_read_starts(line, BENCHMARK_GPU))
		return 0;
	if (benchmark_read_starts(line, BENCHMARK_GPU_TIME))
		return 0;
	return line[3] == ':' || (line[3] == ' ' && line[4] == '(');
}

static void benchmark_read_reset(struct report_measure *measure)
{
	measure->frames = 0;
	measure->hitches = 0;
	measure->seconds = -1.0;
	measure->average_ms = -1.0;
	measure->average_fps = -1.0;
	measure->low_1_fps = -1.0;
	measure->low_01_fps = -1.0;
	measure->p1_ms = -1.0;
	measure->p50_ms = -1.0;
	measure->p95_ms = -1.0;
	measure->p99_ms = -1.0;
	measure->gpu_ms = -1.0;
	measure->game_ms = -1.0;
	measure->render_ms = -1.0;
	measure->waited_ms = -1.0;
	measure->paced_percent = -1.0;
}

static void benchmark_read_frame_times(char const *line, struct report_measure *measure)
{
	char const *p;
	double value;

	p = benchmark_read_colon(line);
	if (p == NULL)
		return;
	while (*p != '\0' && *p != '\n')
	{
		while (*p != '\0' && *p != '\n' && *p != 'p')
			p++;
		if (benchmark_read_starts(p, "p1 ") && benchmark_read_double(p + 3, &value))
			measure->p1_ms = value;
		else if (benchmark_read_starts(p, "p50 ") && benchmark_read_double(p + 4, &value))
			measure->p50_ms = value;
		else if (benchmark_read_starts(p, "p95 ") && benchmark_read_double(p + 4, &value))
			measure->p95_ms = value;
		else if (benchmark_read_starts(p, "p99 ") && benchmark_read_double(p + 4, &value))
			measure->p99_ms = value;
		if (*p == '\0' || *p == '\n')
			break;
		p++;
	}
}

int benchmark_read_scenario(char const *text, char *out, unsigned long size)
{
	char const *line;
	char const *scenario;
	char const *scenario_end;
	char const *pacing;
	char const *pacing_end;
	unsigned long scenario_size;
	unsigned long pacing_size;
	unsigned long used;

	if (out != NULL && size != 0)
		out[0] = '\0';
	if (text == NULL || out == NULL || size == 0)
		return 0;
	line = text;
	scenario = NULL;
	pacing = NULL;
	while (*line != '\0' && !benchmark_read_starts(line, BENCHMARK_HEADING))
	{
		if (scenario == NULL && benchmark_read_starts(line, BENCHMARK_SCENARIO))
			scenario = line + strlen(BENCHMARK_SCENARIO);
		else if (pacing == NULL && benchmark_read_starts(line, BENCHMARK_PACING))
			pacing = line + strlen(BENCHMARK_PACING);
		line = benchmark_read_next(line);
	}
	if (scenario == NULL || pacing == NULL)
		return 0;
	scenario_end = benchmark_read_line_end(scenario);
	{
		char const *cut;

		for (cut = scenario; cut < scenario_end && *cut != ';'; cut++)
			;
		scenario_end = cut;
	}
	pacing_end = benchmark_read_line_end(pacing);
	scenario_size = (unsigned long)(scenario_end - scenario);
	pacing_size = (unsigned long)(pacing_end - pacing);
	if (scenario_size + pacing_size + 2 > size)
		return 0;
	used = 0;
	while (scenario < scenario_end)
		out[used++] = *scenario++;
	out[used++] = '\n';
	while (pacing < pacing_end)
		out[used++] = *pacing++;
	out[used] = '\0';
	return 1;
}

int benchmark_read_measure(char const *text, struct report_measure *measure)
{
	char const *line;
	char const *value;
	char const *after;
	unsigned long number;
	int hitches_read;

	if (text == NULL || measure == NULL)
		return 0;
	benchmark_read_reset(measure);
	hitches_read = 0;
	for (line = text; *line != '\0'; line = benchmark_read_next(line))
	{
		if (benchmark_read_starts(line, BENCHMARK_FRAMES))
		{
			if (benchmark_read_ulong(line + strlen(BENCHMARK_FRAMES), &number))
			{
				after = line + strlen(BENCHMARK_FRAMES);
				while (*after >= '0' && *after <= '9') after++;
				if (strncmp(after, " in ", 4) == 0)
					benchmark_read_double(after + 4, &measure->seconds);
				measure->frames = number;
			}
		}
		else if (benchmark_read_starts(line, BENCHMARK_AVERAGE))
		{
			value = line + strlen(BENCHMARK_AVERAGE);
			benchmark_read_double(value, &measure->average_fps);
			while (*value != '\0' && *value != '\n' && *value != '(')
				value++;
			if (*value == '(')
				benchmark_read_double(value + 1, &measure->average_ms);
		}
		else if (benchmark_read_starts(line, BENCHMARK_LOW_1))
			benchmark_read_double(line + strlen(BENCHMARK_LOW_1), &measure->low_1_fps);
		else if (benchmark_read_starts(line, BENCHMARK_LOW_01))
			benchmark_read_double(line + strlen(BENCHMARK_LOW_01), &measure->low_01_fps);
		else if (benchmark_read_starts(line, BENCHMARK_FRAME_TIME))
			benchmark_read_frame_times(line, measure);
		else if (!hitches_read && benchmark_read_starts(line, BENCHMARK_HITCHES))
		{
			value = benchmark_read_colon(line);
			hitches_read = 1;
			if (value != NULL)
				benchmark_read_ulong(value, &measure->hitches);
		}
		else if (benchmark_read_gpu_line(line))
		{
			value = benchmark_read_colon(line);
			if (value != NULL)
				benchmark_read_double(value, &measure->gpu_ms);
		}
		else if (benchmark_read_starts(line, BENCHMARK_GAME))
		{
			value = benchmark_read_colon(line);
			if (value != NULL)
				benchmark_read_double(value, &measure->game_ms);
		}
		else if (benchmark_read_starts(line, BENCHMARK_RENDER))
		{
			value = benchmark_read_colon(line);
			if (value != NULL)
				benchmark_read_double(value, &measure->render_ms);
		}
		else if (benchmark_read_starts(line, BENCHMARK_WAITED))
		{
			value = benchmark_read_colon(line);
			if (value != NULL)
				benchmark_read_double(value, &measure->waited_ms);
		}
	}
	return measure->frames > 0 && measure->average_fps >= 0.0;
}
