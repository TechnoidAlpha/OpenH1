/* benchmark_read.c: saved benchmark reader's asset-free cases. */
#include "harness.h"
#include "under_test.c"

#define NEW_SAMPLE \
"GOAT H1 benchmark\n" \
"\n" \
"Scenario: Blood Gulch (bloodgulch), Slayer, 40 bots, seed 1, a bot player (bots.skill normal); 60 seconds measured from 5.0 s of the match (1800 game ticks, 101 kills in them)\n" \
"Frame pacing: your settings (vsync, variable refresh and the frame cap as set)\n" \
"\n" \
"## Frames\n" \
"\n" \
"Frames: 7191 in 60.0 seconds\n" \
"Average: 119.9 fps (8.34 ms a frame)\n" \
"1% low: 68.2 fps\n" \
"0.1% low: 47.6 fps\n" \
"Lows: by frame count\n" \
"Frame time (PresentMon's FrameTime): p1 7.68 ms, p50 8.33 ms, p95 8.33 ms, p99 8.57 ms\n" \
"Spread, p1 to p99: 0.89 ms\n" \
"Frames of 50 ms or more: 0\n" \
"\n" \
"## CPU and GPU\n" \
"\n" \
"GPU (as PresentMon's GPUBusy): 0.70 ms a frame\n" \
"Game thread (CPU, as PresentMon's CPUBusy): 1.38 ms a frame\n" \
"Render thread (CPU): 0.51 ms a frame\n" \
"Waiting for the renderer or the display (as PresentMon's CPUWait): 6.96 ms a frame\n" \
"GPU time: 1.46 ms a frame, 1.46 ms at the 99th percentile\n" \
"Busy: the GPU 8%\n" \
"Waiting for vsync or the frame cap: 83%\n" \
"Verdict: limited by vsync\n"

#define OLD_SAMPLE \
"GOAT H1 benchmark\n" \
"Scenario: Blood Gulch (bloodgulch), Slayer, 40 bots, seed 1, a bot player (bots.skill normal); 60 seconds measured\n" \
"Frame pacing: your settings (vsync, variable refresh and the frame cap as set)\n" \
"\n" \
"## Frames\n" \
"Frames: 7191 in 60.0 seconds\n" \
"Average: 119.9 fps (8.34 ms a frame)\n" \
"1% low: 68.2 fps\n" \
"0.1% low: 47.6 fps\n" \
"Frame time: p50 8.33 ms, p95 8.33 ms, p99 8.57 ms\n" \
"Frames of 50 ms or more: 0\n" \
"## CPU and GPU\n" \
"GPU: 0.70 ms a frame\n" \
"Game thread (CPU): 1.38 ms a frame\n" \
"Render thread (CPU): 0.51 ms a frame\n" \
"Waiting for the renderer or the display: 6.96 ms a frame\n"

static int near(double actual, double expected)
{
	return actual > expected - 0.001 && actual < expected + 0.001;
}

static void check_measure(struct report_measure const *measure, int p1)
{
	CHECK(measure->frames == 7191 && measure->hitches == 0, "counts");
	CHECK(near(measure->seconds, 60.0) && near(measure->average_fps, 119.9) && near(measure->average_ms, 8.34), "frames");
	CHECK(near(measure->low_1_fps, 68.2) && near(measure->low_01_fps, 47.6), "lows");
	CHECK(near(measure->p1_ms, p1 ? 7.68 : -1.0) && near(measure->p50_ms, 8.33) && near(measure->p95_ms, 8.33) && near(measure->p99_ms, 8.57), "percentiles");
	CHECK(near(measure->gpu_ms, 0.70) && near(measure->game_ms, 1.38) && near(measure->render_ms, 0.51) && near(measure->waited_ms, 6.96), "work");
}

int main(int argc, char **argv)
{
	char const *case_name;
	char out[256];
	char exact[128];
	struct report_measure measure;
	unsigned long exact_size;

	case_name = argc > 1 ? argv[1] : "";
	CASE("scenario_new") { CHECK(benchmark_read_scenario(NEW_SAMPLE, out, sizeof(out)) && strcmp(out, "Blood Gulch (bloodgulch), Slayer, 40 bots, seed 1, a bot player (bots.skill normal)\nyour settings (vsync, variable refresh and the frame cap as set)") == 0, "new scenario"); return 0; }
	CASE("scenario_crlf") { CHECK(benchmark_read_scenario("Scenario: a; kills\r\nFrame pacing: b\r\n## Frames\r\n", out, sizeof(out)) && strcmp(out, "a\nb") == 0 && strchr(out, '\r') == NULL, "CRLF scenario"); return 0; }
	CASE("scenario_small") { exact_size = (unsigned long)strlen("a\nb") + 1; CHECK(!benchmark_read_scenario("Scenario: a; kills\nFrame pacing: b\n", out, 0), "zero size"); CHECK(!benchmark_read_scenario("Scenario: a; kills\nFrame pacing: b\n", out, 1) && out[0] == '\0', "one byte"); CHECK(benchmark_read_scenario("Scenario: a; kills\nFrame pacing: b\n", exact, exact_size) && strcmp(exact, "a\nb") == 0, "exact fit"); CHECK(!benchmark_read_scenario("Scenario: a; kills\nFrame pacing: b\n", out, exact_size - 1) && out[0] == '\0', "one short"); return 0; }
	CASE("scenario_missing") { CHECK(!benchmark_read_scenario("Scenario: before\n## Frames\nScenario: after\nFrame pacing: after\n", out, sizeof(out)) && out[0] == '\0', "only pre-heading lines count"); return 0; }
	CASE("measure_new") { CHECK(benchmark_read_measure(NEW_SAMPLE, &measure), "new measure read"); check_measure(&measure, 1); return 0; }
	CASE("measure_old") { CHECK(benchmark_read_measure(OLD_SAMPLE, &measure), "old measure read"); check_measure(&measure, 0); return 0; }
	CASE("measure_not_measured") { CHECK(benchmark_read_measure("Frames: 1 in 1 seconds\nAverage: 1 fps\nGPU: not measured\n", &measure) && near(measure.gpu_ms, -1.0), "not measured"); return 0; }
	CASE("measure_reordered") { CHECK(benchmark_read_measure("Frames: 1 in 1 seconds\nAverage: 1 fps\nFrame time: p99 9 ms, p50 5 ms, p1 1 ms, p95 8 ms\n", &measure) && near(measure.p1_ms, 1.0) && near(measure.p50_ms, 5.0) && near(measure.p95_ms, 8.0) && near(measure.p99_ms, 9.0), "reordered percentiles"); return 0; }
	CASE("measure_gpu_time") { CHECK(benchmark_read_measure(NEW_SAMPLE, &measure) && near(measure.gpu_ms, 0.70), "GPU time detail ignored"); return 0; }
	CASE("measure_junk") { CHECK(!benchmark_read_measure("", &measure), "empty"); CHECK(!benchmark_read_measure(NULL, &measure), "NULL text"); CHECK(!benchmark_read_measure("Average: 2 fps\n", &measure), "no Frames"); CHECK(!benchmark_read_measure("Frames: nope in 1 seconds\nAverage: bad fps\n", &measure), "bad numbers"); CHECK(!benchmark_read_measure("Frames: 1 in 1 seconds\nAverage: 1 fps\n", NULL), "NULL measure"); return 0; }
	return 2;
}
