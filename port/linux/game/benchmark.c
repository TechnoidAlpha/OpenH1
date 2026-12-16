/*
BENCHMARK.C

The built-in benchmark: tools/bench.py's scenario, run by the game itself
for a player, with no Python and no source tree. Settings > Video > Frame
Rate & Sync > Performance Tools' RUN BENCHMARK (menu_functions.c's
benchmark_request), below its pacing, map, bots and player, or halo
--benchmark starts it from the main menu.

The scenario is bench.py's: a local game of Slayer on a stock multiplayer
map (display.benchmark_map, Blood Gulch by default: debug.network_test
"local:<map>:slayer", network_test.c) with display.benchmark_bots bots (40
by default, at most the map's most: benchmark_maps), the network game's
seed fixed (debug.random_seed) and the measured player
display.benchmark_player's: "bot", a bot of the player's own that plays as
the others do at their skill (bots.c's debug.bot_player, with
debug.bot_player_skill), or "scripted", the scripted walker of the results
before it (debug.test_input "bot:<seed>": it strafes and turns in circles
and fires every few seconds), each set for this run alone
(config_set_for_run) and given back at its end. The results name all three,
so that two runs are compared only on the same scenario.

It runs in real time, so the frames are those a player sees. With the bot
player the game's ticks are the same each run at any frame rate: the bots
decide at the tick from the game state and their own random numbers, seeded
by the bot and the game's fixed seed (bots.c), and the player's bot turns
the view at the tick (bots_player_set_facing). The scripted player's are
not: its turns are the stick's rate over each frame's time (xinput_sdl.c's
debug.test_input), so its path, and the fights it meets, follow the frame
rate. That is why the bot player is the default.
display.benchmark_pacing chooses what is measured: "uncapped" turns vsync,
variable refresh and the frame cap off for the run (a cap of
BENCHMARK_UNCAPPED_FPS, not none: a GPU never left to rest can hang,
sdl_platform.c's display.max_fps), what the computer can draw; "settings" keeps them as they
are set, what the player sees as they play. The results say which, and how
much of the time the frames waited for the display all the same (a Mac's
display link, or a system's forced vsync).

The match is guarded before it is measured (benchmark_live_problem): its
game time must advance (a frozen match, or a paused one, is refused at
once), a player and bots must be in it, and someone must have been killed;
the minute begins at the first scenario second from BENCHMARK_WARMUP on
that passes, and the run fails if none has by BENCHMARK_WARMUP_MOST, or if
nobody is killed in the measured minute. The frames are the Save Report's
ring's (report.c's report_frames_mark): from the measure's first to its
last, summed as the report and the performance overlay sum theirs, and
written to benchmarks/<date>_<time>-<map>.txt beside reports/
(report_benchmark_write). The game goes back to the main menu, whose
results screen (menu_functions.c's pc_menu_benchmark_results_open) shows
the average, the 1% low, the 95th and 99th percentile frame times, the
GPU's and the CPU's time a frame, the settings and the computer.

The stress test (Performance Tools' STRESS TEST, halo --stress-test or
debug.stress_test) measures the same way a campaign scene that drops the
frame rate: the second half of Halo (levels\a30\a30, structure BSP 1, after
the Warthog drive), its open ground with dropships unloading Covenant. It
hosts a network co-op game of the level alone (debug.network_test
"host:levels\a30\a30:coop"), so that co-op's extra enemies' STATIC
MULTIPLIER (coop_enemies.c, debug.stress_test_multiplier times, 4 by
default) grows every squad, and skips the first part with console cues
(stress_cues): the level's startup script put to sleep, BSP 1 loaded, the
player stood at the river site's flag, deathless, and the level's own
scripts for that part woken on a fixed timeline: the river's waves (its
dropship among them), the middle's hovering dropships and Banshees, then
the rubble site's dropship waves, so enemies keep arriving. The player is
the campaign bot (bots.c's debug.campaign_bot, as a network co-op host's
first player), which holds a few looks across the ground (stress_route)
and then fights where it stands, the same each run. The measure is
STRESS_SECONDS from STRESS_WARMUP; the enemies alive are logged every
STRESS_LOG_SECONDS.

With debug.stress_test_partner, another machine is the host's co-op partner
(a second instance with debug.network_test "join": tools/rig/README.md's
recipe), so the host pays a real player's costs of a teammate: keeping them
updated over the network, and their Spartan link feed (the teammate's view,
a second scene, display.spartan_link_shown) drawn. The game starts
STRESS_PARTNER_START seconds into the lobby, the timeline once both players
have units (debug.network_test_cue_players 2), and the host brings the
partner beside its player (Host Controls' BRING TO ME) from
STRESS_PARTNER_BRING seconds on, once its input is given back; the partner
plays nothing. The run fails if the partner has not joined within
STRESS_PARTNER_WAIT_MS of the game's start, or leaves before the end. The
feeds drawn are logged with the enemies.
*/

#include "cseries.h"
#include "memory/data.h"
#include "game/game.h"
#include "game/players.h"
#include "game/game_allegiance.h"
#include "ai/actors.h"
#include "main/main.h"

#include "benchmark.h"
#include "bots.h"
#include "menu_table.h"
#include "network_host_controls.h"
#include "spartan_link.h"

#include "../src/port_config.h" /* port: port/linux/src/port_config.c */
#include "../src/report.h" /* port: port/linux/src/report.c */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void platform_log(char const *format, ...);
unsigned long system_milliseconds(void);
/* network_test.c's */
void network_test_restart(void);
long network_test_cues_start_tick(void);
/* xinput_sdl.c's */
void halo_test_input_reread(void);
/* menu_functions.c's: the results screen opened over the main menu, 1 when
it was (or cannot be) */
int pc_menu_benchmark_results_open(void);
/* sdl_platform.c's */
void platform_video_drawable_size(int *width, int *height);
/* port_config.c's: the value after a command line argument (halo --benchmark <pacing>) */
int config_command_line_value(char const *name, char *value, unsigned long size);
/* xgpu_backend.c's: the GPU's name (its header is the host's, not the game's) */
char const *xgpu_backend_device(void);

/* server_rotation.c's: each multiplayer map in the maps folder (kind
"xbox") and custom_maps, by its name */
int server_maps_each(void (*each)(void *context, const char *name, const char *level, const char *kind),
	void *context);

#define BENCHMARK_MAP "bloodgulch"
#define BENCHMARK_BOTS 40
#define BENCHMARK_SEED "1"
#define BENCHMARK_UNCAPPED_FPS "1000"
/* the scenario's seconds before the measure may begin, the most it may
wait for a live match, and the seconds measured */
#define BENCHMARK_WARMUP 5.0
#define BENCHMARK_WARMUP_MOST 40.0
#define BENCHMARK_SECONDS 60.0
/* real seconds a match may take to start (its map loaded), and to be found
frozen: its game time under a quarter of the real time's */
#define BENCHMARK_START_MOST_MS 180000UL
#define BENCHMARK_FROZEN_SECONDS 15.0
/* the share of the time (percent) waiting for vsync or the frame cap the
results call held back (report.c's REPORT_PACED_PERCENT) */
#define BENCHMARK_PACED_PERCENT 20.0
/* the fewest frames a 0.1% low is the mean of for the results not to call
it rough (CapFrameX's warning: a short capture's 0.1% low is a few frames') */
#define BENCHMARK_LOW_FRAMES 10

/* the stress test's level, results' name, measure and log (its seconds
from the player's first unit, as the cues') */
#define STRESS_LEVEL "levels\\a30\\a30"
#define STRESS_NAME "a30-stress"
#define STRESS_WARMUP 15.0
#define STRESS_WARMUP_MOST 60.0
#define STRESS_SECONDS 90.0
#define STRESS_LOG_SECONDS 5.0
#define STRESS_MULTIPLIER_MOST 8
/* the partner's (debug.stress_test_partner): the lobby's seconds before the
game starts (time for them to join), the real time from the game's start
they may take to have a unit, and the scenario second from which they are
brought beside the host (after stress_cues give the input back) */
#define STRESS_PARTNER_START "20"
#define STRESS_PARTNER_WAIT_MS 120000UL
#define STRESS_PARTNER_BRING 2.0
/* the player is stood at the river site's hiding place (a30's cutscene
flag river_hide_flag, -535.3 183.2 66.4: under cover, the ground out of
sight), and the campaign bot walks out of it to the open ground in front,
where the frame rate fell in play, and holds its looks there: toward the
middle's dropships, the river's dropship, the rubble site, the middle */
#define STRESS_SPOT "-532.9 171.1 66.7"
static char const stress_route[] =
	"# the stress test's (benchmark.c): looks across BSP 1 from the river site\n"
	"place out " STRESS_SPOT "\n"
	"hold middle " STRESS_SPOT " -39 -4 12\n"
	"hold river_dropship " STRESS_SPOT " -150 0 10\n"
	"hold rubble " STRESS_SPOT " 0 -2 10\n"
	"hold middle_again " STRESS_SPOT " -39 -4 10\n";
/* the timeline (debug.network_test_cues: "<second> <console line>|...", each
line as the console takes it, without its outer brackets): the
startup script (mission_a30) put to sleep before it wakes the first part's
encounters, BSP 1, the player stood there, the cinematic's hold on the view
and input let go, then a30's own scripts for that part, as its mission_obj,
mission_river and mission_rubble wake them */
static char const stress_cues[] =
	"0.5 begin (sleep -1 mission_a30) (set cheat_deathless_player true) (set cheat_infinite_ammo true) (switch_bsp 1)|"
	"1 object_teleport (player0) river_hide_flag|"
	"1.5 begin (cinematic_stop) (camera_control false) (cinematic_show_letterbox false) "
		"(player_camera_control true) (player_enable_input true) (show_hud true) "
		"(hud_show_motion_sensor true) (fade_in 0 0 0 0)|"
	"2 begin (ai_allegiance player human) (wake mission_river_marine) (wake mission_river_wave_1)|"
	"4 wake mission_river_wave_2|"
	"8 wake mission_river_wave_3|"
	"12 begin (wake mission_mid_river_1) (wake mission_mid_cliff_2)|"
	"20 begin (ai_place rubble_wave/wave_1_toon) (wake mission_rubble_wave_2)|"
	"30 begin (wake mission_mid_rubble_1) (ai_place mid_rubble_2) (wake mission_mid_banshee)|"
	"40 wake mission_rubble_wave_3|"
	"55 wake mission_rubble_wave_5|"
	"70 wake mission_mid_cliff_1|"
	"85 wake mission_rubble_wave_4";

char const *benchmark_live_problem(
	struct benchmark_live const *live,
	int measure)
{
	if (live->real_seconds >= BENCHMARK_FROZEN_SECONDS &&
		(double)live->ticks < live->real_seconds * (double)TICKS_PER_SECOND / 4.0)
	{
		return "the match is frozen: its game time does not advance";
	}
	if (!measure)
		return NULL;
	if (live->players < 1)
		return "no player is in the match";
	if (live->bots < 1)
		return "no bots joined the match";
	if (live->kills < 1)
		return "nobody was killed: the match is not being played";
	return NULL;
}

enum
{
	_benchmark_idle,
	/* asked for, waiting for the main menu */
	_benchmark_asked,
	/* the match being set up and loaded */
	_benchmark_starting,
	/* in it, waiting for the minute's start */
	_benchmark_warming,
	_benchmark_measuring,
	/* over: the main menu's results screen waiting */
	_benchmark_done
};

/* the maps the benchmark plays: the stock multiplayer maps, by their
file's name, as the game shows them (server_status.c's), and the most bots
each takes: the big maps 40, as the benchmark always had, a small one fewer
so that its fight stays a match and not a crowd. Settings' BENCHMARK MAP
lists those in the maps folder (benchmark_map_choices); another name plays
Blood Gulch */
static struct
{
	char const *name;
	char const *title;
	short most_bots;
} const benchmark_maps[] =
{
	{ "bloodgulch", "Blood Gulch", 40 },
	{ "sidewinder", "Sidewinder", 40 },
	{ "deathisland", "Death Island", 40 },
	{ "infinity", "Infinity", 40 },
	{ "timberland", "Timberland", 40 },
	{ "dangercanyon", "Danger Canyon", 40 },
	{ "icefields", "Ice Fields", 32 },
	{ "gephyrophobia", "Gephyrophobia", 32 },
	{ "boardingaction", "Boarding Action", 24 },
	{ "hangemhigh", "Hang 'Em High", 16 },
	{ "damnation", "Damnation", 16 },
	{ "carousel", "Derelict", 16 },
	{ "putput", "Chiron TL-34", 16 },
	{ "beavercreek", "Battle Creek", 12 },
	{ "chillout", "Chill Out", 12 },
	{ "prisoner", "Prisoner", 12 },
	{ "ratrace", "Rat Race", 12 },
	{ "wizard", "Wizard", 8 },
	{ "longest", "Longest", 8 },
};

static short benchmark_map_find(
	char const *name)
{
	short index;

	for (index = 0; name && index < (short)NUMBEROF(benchmark_maps); index++)
	{
		if (!strcmp(name, benchmark_maps[index].name))
			return index;
	}
	return NONE;
}

/* the settings set for the run, and what they were */
#define BENCHMARK_SETTINGS 32
static struct
{
	int state;
	int command_line_checked;
	char pacing[16];
	/* the stress test's (a30, co-op, its multiplier) rather than a match's;
	its enemies' log's next second and the most alive at once */
	int stress;
	long multiplier;
	double stress_log_second;
	long enemies_most;
	char route[256];
	/* the partner's: wanted, brought beside the host, and the feeds drawn
	before the measure */
	int partner;
	int partner_brought;
	unsigned long feeds_before;
	unsigned long long feeds_microseconds_before;
	/* the scenario: its map (benchmark_maps'), its bots (and those asked
	for, where the map takes fewer) and its player, TRUE the bot's */
	short map;
	long bots, bots_asked;
	int bot_player;
	struct
	{
		char const *name;
		char previous[256];
	} settings[BENCHMARK_SETTINGS];
	short setting_count;
	/* when it was begun (system_milliseconds), when the match began (and
	its tick), and the measure's: its scenario second, its first frame and
	the kills before it */
	unsigned long started_ms, playing_ms;
	long playing_tick;
	int playing;
	double measure_second;
	unsigned long first_frame;
	long kills_before;
	/* the results, or why it failed */
	char failure[160];
	struct report_measure measure;
	char verdict[96];
	char file[160];
	char window[32];
	char processor[160];
	/* the last run of the same scenario and pacing (report_benchmark_last),
	the results' LAST RUN column */
	int has_last;
	struct report_measure last;
	char last_file[160];
} benchmark;

static void benchmark_set(
	char const *name,
	char const *value)
{
	if (benchmark.setting_count < BENCHMARK_SETTINGS &&
		config_text(name, benchmark.settings[benchmark.setting_count].previous,
			sizeof(benchmark.settings[benchmark.setting_count].previous)))
	{
		benchmark.settings[benchmark.setting_count++].name = name;
	}
	config_set_for_run(name, value);
}

static void benchmark_restore(
	void)
{
	short index;

	for (index = benchmark.setting_count; index-- > 0;)
		config_set_for_run(benchmark.settings[index].name, benchmark.settings[index].previous);
	benchmark.setting_count = 0;
	network_test_restart();
	halo_test_input_reread();
}

/* the stress test's settings: a30 hosted for network co-op, its enemies
multiplied, the campaign bot its player */
static void benchmark_begin_stress(
	void)
{
	char text[64];
	FILE *file;

	/* (in the data folder, the game's own folder: the campaign bot reads
	its route from there) */
	snprintf(benchmark.route, sizeof(benchmark.route), "stress_test_route.txt");
	file = fopen(benchmark.route, "w");
	if (file)
	{
		fputs(stress_route, file);
		fclose(file);
	}
	else
		platform_log("stress test: cannot write %s: the campaign bot fights where it is", benchmark.route);
	benchmark_set("debug.network_test", "host:" STRESS_LEVEL ":coop");
	benchmark_set("debug.network_test_start", benchmark.partner ? STRESS_PARTNER_START : "3");
	benchmark_set("debug.network_test_players", "1");
	benchmark_set("debug.network_test_cues", stress_cues);
	benchmark_set("debug.network_test_cue_players", benchmark.partner ? "2" : "1");
	benchmark_set("network.coop_enemies_mode", "multiplier");
	snprintf(text, sizeof(text), "%ld", benchmark.multiplier);
	benchmark_set("network.coop_enemies_multiplier", text);
	benchmark_set("bots.count", "0");
	benchmark_set("bots.fill_to", "0");
	benchmark_set("debug.bot_player", "false");
	benchmark_set("debug.test_input", "");
	benchmark_set("debug.campaign_bot", "true");
	benchmark_set("debug.campaign_bot_route", file ? benchmark.route : "");
	benchmark_set("debug.campaign_bot_seconds", "0");
	benchmark_set("display.spartan_link_shown", "true");
}

/* the benchmark's match's: Slayer on its map with its bots and player */
static void benchmark_begin_match(
	void)
{
	char text[64];

	snprintf(text, sizeof(text), "local:%s:slayer", benchmark_maps[benchmark.map].name);
	benchmark_set("debug.network_test", text);
	benchmark_set("debug.network_test_start", "3");
	benchmark_set("debug.network_test_score", "1000");
	benchmark_set("debug.network_test_players", "1");
	snprintf(text, sizeof(text), "%ld", benchmark.bots);
	benchmark_set("bots.count", text);
	benchmark_set("bots.make_room", "false");
	benchmark_set("bots.fill_to", "0");
	benchmark_set("bots.skill", "normal");
	/* (the player: a bot of its own at the others' skill, with no weapon of
	its own to go for and no scripted input; or the scripted player alone) */
	benchmark_set("debug.bot_player", benchmark.bot_player ? "true" : "false");
	benchmark_set("debug.bot_player_skill", benchmark.bot_player ? "true" : "false");
	benchmark_set("debug.bot_player_weapon", "");
	benchmark_set("debug.test_input", benchmark.bot_player ? "" : "bot:" BENCHMARK_SEED);
}

static void benchmark_begin(
	void)
{
	benchmark.setting_count = 0;
	if (benchmark.stress)
		benchmark_begin_stress();
	else
		benchmark_begin_match();
	benchmark_set("debug.random_seed", BENCHMARK_SEED);
	benchmark_set("debug.skip_cinematics", "true");
	if (!strcmp(benchmark.pacing, "uncapped"))
	{
		benchmark_set("display.vsync", "false");
		benchmark_set("display.vrr", "off");
		benchmark_set("display.max_fps", BENCHMARK_UNCAPPED_FPS);
	}
	network_test_restart();
	halo_test_input_reread();
	benchmark.state = _benchmark_starting;
	benchmark.started_ms = system_milliseconds();
	benchmark.playing = FALSE;
	benchmark.failure[0] = 0;
	memset(&benchmark.measure, 0, sizeof(benchmark.measure));
	benchmark.file[0] = benchmark.verdict[0] = benchmark.last_file[0] = 0;
	benchmark.has_last = 0;
	benchmark.stress_log_second = 0.0;
	benchmark.enemies_most = 0;
	benchmark.partner_brought = FALSE;
	benchmark.feeds_before = 0;
	if (benchmark.stress)
		platform_log("stress test: begun (%s co-op, enemies %ld times, the campaign bot, %s, pacing %s)", STRESS_LEVEL,
			benchmark.multiplier, benchmark.partner ? "waiting for a partner" : "alone", benchmark.pacing);
	else
	{
		platform_log("benchmark: begun (%s, %ld bots, the %s player, pacing %s)", benchmark_maps[benchmark.map].name,
			benchmark.bots, benchmark.bot_player ? "bot" : "scripted", benchmark.pacing);
	}
}

/* the run over: its settings given back and the main menu asked for, its
results (or failure) shown there */
static void benchmark_end(
	char const *failure)
{
	if (failure)
	{
		snprintf(benchmark.failure, sizeof(benchmark.failure), "%s", failure);
		platform_log("benchmark: failed: %s", failure);
	}
	benchmark_restore();
	benchmark.state = _benchmark_done;
	if (!main_menu_is_loaded())
		main_goto_main_menu();
}

static void benchmark_count(
	long *players,
	long *bots,
	long *kills)
{
	struct data_iterator iterator;
	struct player_datum *player;

	*players = *bots = *kills = 0;
	if (!player_data)
		return;
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		if (bots_player_is_bot(iterator.datum_index))
			(*bots)++;
		else
			(*players)++;
		*kills += player->statistics.kills[0];
	}
}

/* the stress test's: the players' enemies alive (an actor with a unit, or a
swarm's units) and every actor */
static void benchmark_count_enemies(
	long *enemies,
	long *actors)
{
	struct data_iterator iterator;
	struct actor_datum *actor;

	*enemies = *actors = 0;
	if (!actor_data)
		return;
	data_iterator_new(&iterator, actor_data);
	while ((actor = (struct actor_datum *)data_iterator_next(&iterator)) != NULL)
	{
		(*actors)++;
		if (!game_team_is_enemy(_game_team_player, actor->meta.team_index))
			continue;
		if (actor->meta.swarm)
			*enemies += actor->meta.swarm_unit_count;
		else if (actor->meta.unit_index != NONE)
			(*enemies)++;
	}
}

/* the results' lines above the frames' (report_benchmark_write's about) */
static void benchmark_about(
	char *text,
	unsigned long size,
	long kills,
	long ticks)
{
	char bots[64] = "";

	if (benchmark.stress)
	{
		snprintf(text, size,
			"Scenario: Halo (%s), the second half (BSP 1) from the river site, network co-op hosted %s, "
			"enemies %ld times (co-op's static multiplier), the campaign bot deathless, seed %s; %.0f seconds "
			"measured from %.1f s (%ld game ticks, at most %ld enemies alive, %lu Spartan link feeds drawn)\n"
			"Frame pacing: %s\n",
			STRESS_LEVEL, benchmark.partner ? "with a partner (another machine)" : "alone", benchmark.multiplier,
			BENCHMARK_SEED, STRESS_SECONDS, benchmark.measure_second, ticks, benchmark.enemies_most,
			spartan_link_feeds_drawn() - benchmark.feeds_before,
			!strcmp(benchmark.pacing, "uncapped") ? "uncapped (vsync, variable refresh and the frame cap off)" :
				"your settings (vsync, variable refresh and the frame cap as set)");
		(void)kills;
		return;
	}
	if (benchmark.bots_asked > benchmark.bots)
		snprintf(bots, sizeof(bots), " (%ld asked for: the most this map takes)", benchmark.bots_asked);
	snprintf(text, size,
		"Scenario: %s (%s), Slayer, %ld bots%s, seed %s, %s; %.0f seconds measured from %.1f s of "
		"the match (%ld game ticks, %ld kills in them)\n"
		"Frame pacing: %s\n",
		benchmark_maps[benchmark.map].title, benchmark_maps[benchmark.map].name, benchmark.bots, bots,
		BENCHMARK_SEED, benchmark.bot_player ? "a bot player (bots.skill normal)" : "the scripted player",
		BENCHMARK_SECONDS, benchmark.measure_second, ticks, kills,
		!strcmp(benchmark.pacing, "uncapped") ?
			"uncapped (vsync, variable refresh and the frame cap off for the run; a cap of " BENCHMARK_UNCAPPED_FPS
			" fps)" :
			"your settings (vsync, variable refresh and the frame cap as set)");
}

static void benchmark_finish(
	long kills,
	long ticks)
{
	char about[640];
	int width = 0, height = 0;

	benchmark_about(about, sizeof(about), kills, ticks);
	platform_video_drawable_size(&width, &height);
	snprintf(benchmark.window, sizeof(benchmark.window), "%dx%d", width, height);
	report_processor_text(benchmark.processor, sizeof(benchmark.processor));
	if (!report_benchmark_write(benchmark.first_frame, report_frames_mark(),
		benchmark.stress ? STRESS_NAME : benchmark_maps[benchmark.map].name, about, &benchmark.measure,
		benchmark.verdict, sizeof(benchmark.verdict), benchmark.file, sizeof(benchmark.file)))
	{
		if (!benchmark.measure.frames)
		{
			benchmark_end("no frames were measured");
			return;
		}
		snprintf(benchmark.file, sizeof(benchmark.file), "(the results could not be saved)");
	}
	/* (the newest earlier file of this scenario and pacing; with none saved
	this time, the newest of them) */
	benchmark.has_last = report_benchmark_last(about, strncmp(benchmark.file, "benchmarks/", 11) ? NULL :
		benchmark.file, &benchmark.last, benchmark.last_file, sizeof(benchmark.last_file));
	if (benchmark.has_last)
		platform_log("benchmark: the last run of this scenario: %s", benchmark.last_file);
	if (benchmark.stress)
	{
		unsigned long feeds = spartan_link_feeds_drawn() - benchmark.feeds_before;
		double feeds_ms = (double)(spartan_link_feeds_microseconds() - benchmark.feeds_microseconds_before) / 1000.0;

		platform_log("stress test: at most %ld enemies alive in the measure, %lu Spartan link feeds drawn "
			"(%.2f a frame; the game's thread %.3f ms a feed, %.3f ms a frame)", benchmark.enemies_most, feeds,
			benchmark.measure.frames ? (double)feeds / (double)benchmark.measure.frames : 0.0,
			feeds ? feeds_ms / (double)feeds : 0.0,
			benchmark.measure.frames ? feeds_ms / (double)benchmark.measure.frames : 0.0);
	}
	platform_log("benchmark: %lu frames, %.1f fps average, %.1f fps 1%% low, p95 %.2f ms, p99 %.2f ms, GPU %.2f ms, "
		"game %.2f ms, %s", benchmark.measure.frames, benchmark.measure.average_fps, benchmark.measure.low_1_fps,
		benchmark.measure.p95_ms, benchmark.measure.p99_ms, benchmark.measure.gpu_ms, benchmark.measure.game_ms,
		benchmark.verdict);
	benchmark_end(NULL);
}

void benchmark_request(
	char const *pacing,
	char const *map,
	char const *bots,
	char const *player)
{
	if (benchmark.state != _benchmark_idle && benchmark.state != _benchmark_done)
		return;
	if (!pacing || (strcmp(pacing, "uncapped") && strcmp(pacing, "settings")))
		pacing = config_string("display.benchmark_pacing");
	snprintf(benchmark.pacing, sizeof(benchmark.pacing), "%s", strcmp(pacing, "settings") ? "uncapped" : "settings");
	/* (the scenario: a map not of benchmark_maps Blood Gulch; 1 bot at
	least, and the map's most at most) */
	if (!map)
		map = config_string("display.benchmark_map");
	benchmark.map = benchmark_map_find(map);
	if (benchmark.map == NONE)
	{
		platform_log("benchmark: \"%s\" is not a map it plays: %s instead", map, BENCHMARK_MAP);
		benchmark.map = benchmark_map_find(BENCHMARK_MAP);
	}
	benchmark.bots_asked = bots ? atol(bots) : config_integer("display.benchmark_bots");
	if (benchmark.bots_asked < 1)
		benchmark.bots_asked = 1;
	benchmark.bots = benchmark.bots_asked < benchmark_maps[benchmark.map].most_bots ? benchmark.bots_asked :
		benchmark_maps[benchmark.map].most_bots;
	benchmark.bot_player = strcmp(player ? player : config_string("display.benchmark_player"), "scripted") != 0;
	benchmark.stress = FALSE;
	benchmark.state = _benchmark_asked;
}

void benchmark_request_stress(
	char const *pacing)
{
	if (benchmark.state != _benchmark_idle && benchmark.state != _benchmark_done)
		return;
	if (!pacing || (strcmp(pacing, "uncapped") && strcmp(pacing, "settings")))
		pacing = config_string("display.benchmark_pacing");
	snprintf(benchmark.pacing, sizeof(benchmark.pacing), "%s", strcmp(pacing, "settings") ? "uncapped" : "settings");
	benchmark.multiplier = config_integer("debug.stress_test_multiplier");
	benchmark.partner = config_boolean("debug.stress_test_partner");
	if (benchmark.multiplier < 2)
		benchmark.multiplier = 2;
	if (benchmark.multiplier > STRESS_MULTIPLIER_MOST)
		benchmark.multiplier = STRESS_MULTIPLIER_MOST;
	benchmark.stress = TRUE;
	benchmark.state = _benchmark_asked;
}

static void benchmark_map_present(
	void *context,
	char const *name,
	char const *level,
	char const *kind)
{
	int *present = context;
	short index = benchmark_map_find(name);

	(void)level;
	if (index != NONE && !strcmp(kind, "xbox"))
		present[index] = TRUE;
}

long benchmark_map_choices(
	int values,
	char const **pieces,
	long count,
	long most)
{
	static char shown[NUMBEROF(benchmark_maps)][32];
	int present[NUMBEROF(benchmark_maps)] = { 0 };
	short index, at;

	server_maps_each(benchmark_map_present, present);
	for (index = 0; index < (short)NUMBEROF(benchmark_maps) && count < most; index++)
	{
		/* (Blood Gulch is the row's own choice, first) */
		if (!present[index] || !strcmp(benchmark_maps[index].name, BENCHMARK_MAP))
			continue;
		for (at = 0; benchmark_maps[index].title[at] && at < (short)sizeof(shown[0]) - 1; at++)
		{
			char letter = benchmark_maps[index].title[at];

			shown[index][at] = letter >= 'a' && letter <= 'z' ? (char)(letter - 'a' + 'A') : letter;
		}
		shown[index][at] = 0;
		pieces[count++] = values ? benchmark_maps[index].name : shown[index];
	}
	return count;
}

int benchmark_active(void)
{
	return benchmark.state != _benchmark_idle;
}

void benchmark_frame(
	int main_menu_loaded)
{
	long players, bots, kills, cues_start;
	double scenario;
	struct benchmark_live live;
	char const *problem;

	/* (halo --benchmark [uncapped|settings], or debug.benchmark (a test
	run's, which takes no arguments): as RUN BENCHMARK, at once) */
	if (!benchmark.command_line_checked)
	{
		char value[32];

		benchmark.command_line_checked = TRUE;
		if (config_command_line_value("--benchmark", value, sizeof(value)) &&
			(!strcmp(value, "uncapped") || !strcmp(value, "settings")))
		{
			benchmark_request(value, NULL, NULL, NULL);
		}
		else if (config_command_line_flag("--benchmark"))
			benchmark_request(NULL, NULL, NULL, NULL);
		else if (config_string("debug.benchmark")[0])
			benchmark_request(config_string("debug.benchmark"), NULL, NULL, NULL);
		/* (halo --stress-test [uncapped|settings], or debug.stress_test) */
		else if (config_command_line_value("--stress-test", value, sizeof(value)) &&
			(!strcmp(value, "uncapped") || !strcmp(value, "settings")))
		{
			benchmark_request_stress(value);
		}
		else if (config_command_line_flag("--stress-test"))
			benchmark_request_stress(NULL);
		else if (config_string("debug.stress_test")[0] && strcmp(config_string("debug.stress_test"), "0") &&
			strcmp(config_string("debug.stress_test"), "false"))
		{
			benchmark_request_stress(config_string("debug.stress_test"));
		}
	}
	switch (benchmark.state)
	{
	case _benchmark_asked:
		if (main_menu_loaded)
			benchmark_begin();
		return;
	case _benchmark_done:
		if (main_menu_loaded && pc_menu_benchmark_results_open())
			benchmark.state = _benchmark_idle;
		return;
	case _benchmark_idle:
		return;
	default:
		break;
	}

	/* (the match left by the player, or never begun) */
	if (benchmark.playing && main_menu_loaded)
	{
		benchmark_end("the match ended before the minute was measured");
		return;
	}
	if (!benchmark.playing)
	{
		if (main_menu_loaded || !game_time_initialized() || !game_in_progress())
		{
			if (system_milliseconds() - benchmark.started_ms > BENCHMARK_START_MOST_MS)
			{
				char failure[96];

				snprintf(failure, sizeof(failure), "the match did not start (is %s.map in the maps folder?)",
					benchmark.stress ? "a30" : benchmark_maps[benchmark.map].name);
				benchmark_end(failure);
			}
			return;
		}
		benchmark.playing = TRUE;
		benchmark.playing_ms = system_milliseconds();
		benchmark.playing_tick = game_time_get();
		platform_log("benchmark: the match began");
	}

	benchmark_count(&players, &bots, &kills);
	/* (the stress test's: its enemies stand for the bots, and need not be
	killed) */
	if (benchmark.stress)
	{
		long actors;

		benchmark_count_enemies(&bots, &actors);
		kills = 1;
		if (bots > benchmark.enemies_most && benchmark.state == _benchmark_measuring)
			benchmark.enemies_most = bots;
		cues_start = network_test_cues_start_tick();
		if (cues_start != NONE && cues_start > 0)
		{
			scenario = (double)(game_time_get() - cues_start) / TICKS_PER_SECOND;
			if (scenario >= benchmark.stress_log_second)
			{
				platform_log("stress test: %.0f s, %ld enemies alive, %ld actors, %ld players, %lu feeds drawn",
					scenario, bots, actors, players, spartan_link_feeds_drawn());
				benchmark.stress_log_second = scenario + STRESS_LOG_SECONDS;
			}
		}
	}
	live.real_seconds = (double)(system_milliseconds() - benchmark.playing_ms) / 1000.0;
	live.ticks = game_time_get() - benchmark.playing_tick;
	live.players = players;
	live.bots = bots;
	live.kills = kills;
	problem = benchmark_live_problem(&live, FALSE);
	if (problem)
	{
		benchmark_end(problem);
		return;
	}
	/* (the scenario's clock: from the tick its player had a unit, and the
	partner's, debug.stress_test_partner) */
	cues_start = network_test_cues_start_tick();
	if (cues_start == NONE)
	{
		if (benchmark.stress && benchmark.partner && system_milliseconds() - benchmark.playing_ms > STRESS_PARTNER_WAIT_MS)
			benchmark_end("the co-op partner did not join (debug.stress_test_partner)");
		return;
	}
	scenario = (double)(game_time_get() - cues_start) / TICKS_PER_SECOND;
	if (benchmark.stress && benchmark.partner)
	{
		if (players < 2)
		{
			benchmark_end("the co-op partner left");
			return;
		}
		/* (beside the host, as BRING TO ME does, once its input is back:
		the first tick it may, the same each run) */
		if (!benchmark.partner_brought && scenario >= STRESS_PARTNER_BRING)
		{
			struct data_iterator iterator;
			struct player_datum *player;

			data_iterator_new(&iterator, player_data);
			while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
			{
				if (player->local_player_index == NONE && network_host_controls_teleport(iterator.datum_index, FALSE))
				{
					benchmark.partner_brought = TRUE;
					platform_log("stress test: tick %ld, the partner brought beside the host", game_time_get());
				}
			}
		}
	}

	if (benchmark.state == _benchmark_warming || benchmark.state == _benchmark_starting)
	{
		benchmark.state = _benchmark_warming;
		if (scenario < (benchmark.stress ? STRESS_WARMUP : BENCHMARK_WARMUP))
			return;
		problem = benchmark_live_problem(&live, TRUE);
		if (problem)
		{
			if (scenario >= (benchmark.stress ? STRESS_WARMUP_MOST : BENCHMARK_WARMUP_MOST))
				benchmark_end(problem);
			return;
		}
		benchmark.state = _benchmark_measuring;
		benchmark.measure_second = scenario;
		benchmark.first_frame = report_frames_mark();
		benchmark.kills_before = kills;
		benchmark.playing_tick = game_time_get();
		benchmark.playing_ms = system_milliseconds();
		benchmark.feeds_before = spartan_link_feeds_drawn();
		benchmark.feeds_microseconds_before = spartan_link_feeds_microseconds();
		platform_log("benchmark: measuring from %.1f s of the match (%ld players, %ld bots, %ld kills)", scenario,
			players, bots, kills);
		return;
	}
	/* _benchmark_measuring */
	if (scenario < benchmark.measure_second + (benchmark.stress ? STRESS_SECONDS : BENCHMARK_SECONDS))
		return;
	live.kills = benchmark.stress ? 1 : kills - benchmark.kills_before;
	problem = benchmark_live_problem(&live, TRUE);
	if (problem)
	{
		benchmark_end(problem);
		return;
	}
	benchmark_finish(live.kills, live.ticks);
}

/* ---------- the results screen (port/assets/menus/screens/benchmark.xml):
its table's rows (the source "benchmark.results") and its bindings */

enum
{
	_benchmark_row_average,
	_benchmark_row_low_1,
	_benchmark_row_low_01,
	_benchmark_row_p50,
	_benchmark_row_p95,
	_benchmark_row_p99,
	_benchmark_row_spread,
	_benchmark_row_gpu,
	_benchmark_row_game,
	_benchmark_row_render,
	_benchmark_row_frames,
	NUMBER_OF_BENCHMARK_ROWS
};

/* row index's label and its value in measure (a last run's from an older
file may lack one: -1, a dash) */
static void benchmark_row(
	short index,
	struct report_measure const *measure,
	char *label,
	char *value,
	unsigned long size)
{

	label[0] = value[0] = 0;
	switch (index)
	{
	case _benchmark_row_average:
		snprintf(label, size, "Average");
		snprintf(value, size, "%.1f fps", measure->average_fps);
		break;
	case _benchmark_row_low_1:
		snprintf(label, size, "1%% low (by frames)");
		snprintf(value, size, "%.1f fps", measure->low_1_fps);
		break;
	case _benchmark_row_low_01:
		snprintf(label, size, "0.1%% low (by frames)");
		/* (rough when it is the mean of fewer than BENCHMARK_LOW_FRAMES frames:
		a short or slow run's) */
		if (measure->frames / 1000 < BENCHMARK_LOW_FRAMES)
			snprintf(value, size, "%.1f fps (rough)", measure->low_01_fps);
		else
			snprintf(value, size, "%.1f fps", measure->low_01_fps);
		break;
	case _benchmark_row_p50:
		snprintf(label, size, "Frame time, median");
		snprintf(value, size, "%.2f ms", measure->p50_ms);
		break;
	case _benchmark_row_p95:
		snprintf(label, size, "Frame time, p95");
		snprintf(value, size, "%.2f ms", measure->p95_ms);
		break;
	case _benchmark_row_p99:
		snprintf(label, size, "Frame time, p99");
		snprintf(value, size, "%.2f ms", measure->p99_ms);
		break;
	case _benchmark_row_spread:
		snprintf(label, size, "Spread, p1 to p99");
		if (measure->p1_ms < 0.0)
			snprintf(value, size, "-");
		else
			snprintf(value, size, "%.2f ms", measure->p99_ms - measure->p1_ms);
		break;
	case _benchmark_row_gpu:
		snprintf(label, size, "GPU, a frame");
		if (measure->gpu_ms >= 0.0)
			snprintf(value, size, "%.2f ms", measure->gpu_ms);
		else
			snprintf(value, size, "not measured");
		break;
	case _benchmark_row_game:
		snprintf(label, size, "CPU, game thread");
		snprintf(value, size, "%.2f ms", measure->game_ms);
		break;
	case _benchmark_row_render:
		snprintf(label, size, "CPU, render thread");
		snprintf(value, size, "%.2f ms", measure->render_ms);
		break;
	case _benchmark_row_frames:
		snprintf(label, size, "Frames measured");
		snprintf(value, size, "%lu in %.1f s", measure->frames, measure->seconds);
		break;
	}
}

static void benchmark_widen(
	char const *text,
	unsigned short *wide,
	short size)
{
	short index;

	for (index = 0; index < size - 1 && text[index]; index++)
		wide[index] = (unsigned char)text[index];
	wide[index] = 0;
}

static void benchmark_source_update(
	struct menu_table_view *view)
{
	view->count = benchmark.failure[0] || !benchmark.measure.frames ? 0 : NUMBER_OF_BENCHMARK_ROWS;
	view->first = 0;
	view->chosen = NONE;
	view->focus = NONE;
	view->focus_titles = FALSE;
}

static int benchmark_source_heading(
	short index,
	unsigned short *words,
	short size)
{
	(void)index;
	(void)words;
	(void)size;
	return FALSE;
}

static void benchmark_source_cell(
	short index,
	char const *column,
	int focused,
	struct menu_table_cell *cell)
{
	char label[64], value[64];

	(void)focused;
	if (!strcmp(column, "last"))
	{
		/* (no earlier run of this scenario: a dash) */
		if (benchmark.has_last)
			benchmark_row(index, &benchmark.last, label, value, sizeof(label));
		else
			snprintf(value, sizeof(value), "-");
		benchmark_widen(value, cell->text, MENU_TABLE_TEXT_LENGTH);
		return;
	}
	benchmark_row(index, &benchmark.measure, label, value, sizeof(label));
	benchmark_widen(strcmp(column, "value") ? label : value, cell->text, MENU_TABLE_TEXT_LENGTH);
}

struct menu_table_source const benchmark_results_source =
{
	benchmark_source_update,
	benchmark_source_heading,
	benchmark_source_cell,
	NULL,
	NULL
};

int benchmark_value(
	char const *name,
	char *value,
	unsigned long size)
{
	struct report_measure const *measure = &benchmark.measure;
	int failed = benchmark.failure[0] || !measure->frames;

	value[0] = 0;
	if (!strcmp(name, "benchmark.failure") && failed)
		snprintf(value, size, "The benchmark stopped: %s. Nothing was measured.",
			benchmark.failure[0] ? benchmark.failure : "it has not run");
	else if (!strcmp(name, "benchmark.verdict") && !failed)
		snprintf(value, size, "%s", benchmark.verdict[0] ? benchmark.verdict : "No verdict");
	else if (!strcmp(name, "benchmark.held") && !failed && measure->paced_percent >= BENCHMARK_PACED_PERCENT)
		snprintf(value, size, "The frames waited for vsync or the frame cap %.0f%% of the time.",
			measure->paced_percent);
	else if (!strcmp(name, "benchmark.pacing"))
		snprintf(value, size, "%s", strcmp(benchmark.pacing, "uncapped") ?
			"your settings (vsync and frame cap as set)" : "uncapped (vsync, VRR and frame cap off)");
	else if (!strcmp(name, "benchmark.settings") && !failed)
		snprintf(value, size, "%s, %s graphics", benchmark.window, config_string("display.graphics"));
	else if (!strcmp(name, "benchmark.gpu") && !failed)
		snprintf(value, size, "%s", xgpu_backend_device()[0] ? xgpu_backend_device() : "unknown");
	else if (!strcmp(name, "benchmark.cpu") && !failed)
		snprintf(value, size, "%s", benchmark.processor);
	else if (!strcmp(name, "benchmark.file") && !failed)
		snprintf(value, size, "%s", benchmark.file);
	/* (the results' columns: LAST RUN's with the GOAT menus, the stock two
	without) */
	else if (!strcmp(name, "benchmark.goat") && config_boolean("display.goat_menus"))
		snprintf(value, size, "1");
	else if (!strcmp(name, "benchmark.stock") && !config_boolean("display.goat_menus"))
		snprintf(value, size, "1");
	else if (!strcmp(name, "benchmark.scenario") && benchmark.stress)
		snprintf(value, size, "Stress test: Halo, second half, enemies %ldx (up to %ld at once), %.0f seconds",
			benchmark.multiplier, benchmark.enemies_most, STRESS_SECONDS);
	else if (!strcmp(name, "benchmark.scenario"))
		snprintf(value, size, "%s, %ld bots, %.0f seconds", benchmark_maps[benchmark.map].title, benchmark.bots,
			BENCHMARK_SECONDS);
	else if (!strcmp(name, "benchmark.player") && benchmark.stress)
		snprintf(value, size, "%s", benchmark.partner ? "the campaign bot, which can't die, with a co-op partner" :
			"the campaign bot, which can't die");
	else if (!strcmp(name, "benchmark.player"))
		snprintf(value, size, "%s", benchmark.bot_player ? "a bot, at the bots' Normal skill" :
			"scripted (as before, not the same each run)");
	return value[0] != 0;
}
