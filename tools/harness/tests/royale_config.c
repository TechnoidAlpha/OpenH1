/*
ROYALE_CONFIG.C (test)

The real Royale map config reader (port/linux/game/royale_config.c): a good
file reads, and a value out of range refuses the whole file (an infinity or
a NaN, a box upside down, a structure BSP the scenario cannot have, a speed
or a beam stage's duration of nothing). test_royale_config.py takes the code
(royale_config.inc).
*/

#include "harness.h"

#define csmemset memset
#define NUMBEROF(array) ((long)(sizeof(array) / sizeof((array)[0])))

void platform_log(char const *format, ...);
void platform_log(char const *format, ...)
{
	(void)format;
}

/* (royale.c's: a test's file setting, none here) */
static char const *royale_test_setting(char const *variable)
{
	(void)variable;
	return NULL;
}

/* (royale.c's: the game a Glassed game) */
static boolean glassed;
static boolean royale_glassed(void)
{
	return glassed;
}

#include "royale_config.inc"

static struct royale_map_config config;

static char const good[] =
	"map = \"b30\"\n"
	"structure_bsp = 0\n"
	"bounds_min = [-95, -90, -1]\n"
	"bounds_max = [108, 80, 120]\n"
	"[[flight_path]]\n"
	"start = [0, 0, 60]\n"
	"end = [10, 10, 60]\n"
	"speed = 9.0\n"
	"[[beam_stage]]\n"
	"delay = 90\n"
	"start = 0.0\n"
	"end = 0.25\n"
	"duration = 60\n"
	"damage_per_second = 0.03\n"
	"[gulag]\n"
	"bounds_min = [-28.5, 39.5, 1]\n"
	"bounds_max = [-17.5, 47.5, 9]\n";

/* the good file with one line changed: whether it reads */
static boolean reads_with(char const *before, char const *after)
{
	static char text[sizeof(good) + 256];
	char const *at = strstr(good, before);

	CHECK(at, "no line %s", before);
	snprintf(text, sizeof(text), "%.*s%s%s", (int)(at - good), good, after, at + strlen(before));
	return royale_map_config_parse(text, &config);
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("good")
	{
		CHECK(royale_map_config_parse(good, &config), "the good file refused");
		CHECK(config.flight_path_count == 1 && config.beam_stage_count == 1 && config.flight_paths[0].speed == 9.0f,
			"read otherwise");
		/* (a flight with no speed given: the insertion's own) */
		CHECK(reads_with("speed = 9.0\n", ""), "a flight with no speed refused");
		return 0;
	}
	CASE("not-finite")
	{
		CHECK(!reads_with("delay = 90\n", "delay = inf\n"), "an infinity read");
		CHECK(!reads_with("delay = 90\n", "delay = nan\n"), "a NaN read");
		CHECK(!reads_with("bounds_max = [108, 80, 120]\n", "bounds_max = [1e300, 80, 120]\n"), "a huge number read");
		return 0;
	}
	CASE("bounds")
	{
		CHECK(!reads_with("bounds_max = [108, 80, 120]\n", "bounds_max = [-108, 80, 120]\n"), "the map's box upside down");
		CHECK(!reads_with("bounds_max = [-17.5, 47.5, 9]\n", "bounds_max = [-17.5, 47.5, 0]\n"),
			"the gulag's box upside down");
		return 0;
	}
	CASE("structure-bsp")
	{
		CHECK(!reads_with("structure_bsp = 0\n", "structure_bsp = -1\n"), "BSP -1 read");
		CHECK(!reads_with("structure_bsp = 0\n", "structure_bsp = 40\n"), "BSP 40 read");
		CHECK(!reads_with("structure_bsp = 0\n", "structure_bsp = 1.5\n"), "BSP 1.5 read");
		CHECK(reads_with("structure_bsp = 0\n", "structure_bsp = 3\n"), "BSP 3 refused");
		return 0;
	}
	CASE("speed-duration")
	{
		CHECK(!reads_with("speed = 9.0\n", "speed = 0\n"), "a speed of 0 read");
		CHECK(!reads_with("duration = 60\n", "duration = 0\n"), "a duration of 0 read");
		CHECK(!reads_with("duration = 60\n", ""), "a stage with no duration read");
		CHECK(!reads_with("end = 0.25\n", "end = 1.5\n"), "a stage past the map's length read");
		return 0;
	}
	/* Glassed's own island file (port/assets/glassed/b30.toml) parses and
	hashes, and a Glassed game is given it, a Royale game Royale's */
	CASE("glassed-file")
	{
		char const *glassed_text = NULL;
		char const *royale_text = NULL;
		unsigned long hash;
		short index;

		for (index = 0; index < (short)NUMBEROF(glassed_maps); index++)
		{
			if (glassed_maps[index].name && !strcmp(glassed_maps[index].name, "b30"))
				glassed_text = glassed_maps[index].text;
		}
		for (index = 0; index < (short)NUMBEROF(royale_maps); index++)
		{
			if (royale_maps[index].name && !strcmp(royale_maps[index].name, "b30"))
				royale_text = royale_maps[index].text;
		}
		CHECK(glassed_text && royale_text, "no built-in b30 (Glassed's %d, Royale's %d)", glassed_text != NULL,
			royale_text != NULL);
		CHECK(strstr(glassed_text, "as Glassed's map") && !strstr(royale_text, "Glassed"),
			"the files' headers do not say whose they are");
		CHECK(royale_map_config_parse(glassed_text, &config), "Glassed's b30 refused");
		CHECK(!strcmp(config.map_name, "b30") && config.flight_path_count > 0 && config.beam_stage_count > 0 &&
			config.loot_spot_count > 0 && config.gulag.bounds.maximum.x > config.gulag.bounds.minimum.x,
			"Glassed's b30 read otherwise");
		hash = royale_map_config_hash(&config);
		CHECK(hash != 0 && hash != royale_map_config_hash(&(struct royale_map_config){ 0 }), "a hash of nothing");
		glassed = TRUE;
		CHECK(royale_map_config_builtin("b30") == glassed_text, "a Glassed game given another file");
		CHECK(royale_map_config_load("b30", &config) && royale_map_config_hash(&config) == hash,
			"a Glassed game's b30 loaded otherwise");
		CHECK(royale_map_config_builtin("a10") == NULL, "a map with no file given one");
		glassed = FALSE;
		CHECK(royale_map_config_builtin("b30") == royale_text, "a Royale game given another file");
		CHECK(royale_map_config_load("b30", &config), "Royale's b30 refused");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
