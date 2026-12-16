/*
BENCHMARK.H

The built-in benchmark (benchmark.c): a fixed minute of a multiplayer map
(Blood Gulch by default) with bots, measured and written to benchmarks/,
its results shown.
*/

#ifndef __BENCHMARK_H
#define __BENCHMARK_H

struct menu_table_source;

/* what a match's guard looks at (benchmark_live_problem): the real seconds
since the match began, the game's ticks since then, the players in it, the
bots of them, and the kills (since the measure began, at its end) */
struct benchmark_live
{
	double real_seconds;
	long ticks;
	long players;
	long bots;
	long kills;
};

/* why the match is not one to measure, NULL if it is: frozen (its game
time standing still, or nearly), always; with measure, also a match with
no player, no bots or no kills */
char const *benchmark_live_problem(struct benchmark_live const *live, int measure);

/* Settings' RUN BENCHMARK (menu_functions.c): begun at the next frame of
the main menu; pacing "uncapped" or "settings", the map's name, the bots
and the player, "bot" or "scripted", as the page shows them (each NULL:
display.benchmark_pacing's, _map's, _bots' and _player's) */
void benchmark_request(char const *pacing, char const *map, char const *bots, char const *player);
/* Settings' STRESS TEST (menu_functions.c), halo --stress-test or
debug.stress_test: a30's second half in network co-op, its enemies
multiplied (debug.stress_test_multiplier), measured as the benchmark is;
pacing as benchmark_request's */
void benchmark_request_stress(char const *pacing);
/* Settings' BENCHMARK MAP's choices (menu_tags.c's spinner_expand): the
stock multiplayer maps in the maps folder but Blood Gulch (the row's own),
added at count, MOST at most, each its name (values) or the name the game
shows, in capitals; the new count */
long benchmark_map_choices(int values, char const **pieces, long count, long most);
/* each frame (main.c): begun when asked (or by halo --benchmark), measured,
and its results written and shown */
void benchmark_frame(int main_menu_loaded);
/* nonzero while a benchmark or stress test is queued, running or awaiting results */
int benchmark_active(void);
/* the results screen's (port/assets/menus/screens/benchmark.xml, the new
menus'): its table's rows, the source "benchmark.results" (menu_table.h),
and its bindings' values ("benchmark.<name>", UTF-8: nonzero if it has one) */
extern struct menu_table_source const benchmark_results_source;
int benchmark_value(char const *name, char *value, unsigned long size);

#endif
