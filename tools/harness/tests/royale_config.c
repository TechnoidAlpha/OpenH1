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

/* Royale's b30 config hashed (royale_map_config_hash) on master, 7552d9e5e:
Glassed's keys must leave it so */
#define ROYALE_B30_HASH 0x95C61240UL

/* the built-in b30, Glassed's or Royale's */
static char const *b30_text(boolean of_glassed)
{
	short index;

	if (of_glassed)
	{
		for (index = 0; index < (short)NUMBEROF(glassed_maps); index++)
		{
			if (glassed_maps[index].name && !strcmp(glassed_maps[index].name, "b30"))
				return glassed_maps[index].text;
		}
		return NULL;
	}
	for (index = 0; index < (short)NUMBEROF(royale_maps); index++)
	{
		if (royale_maps[index].name && !strcmp(royale_maps[index].name, "b30"))
			return royale_maps[index].text;
	}
	return NULL;
}

/* a text with one line changed: whether it reads with Glassed's keys */
static boolean glassed_reads_with(char const *text, char const *before, char const *after)
{
	static char changed[64 * 1024];
	static struct royale_map_config read_config;
	struct royale_glassed_config keys;
	char const *at = strstr(text, before);

	CHECK(at && strlen(text) + strlen(after) < sizeof(changed), "no line %s", before);
	snprintf(changed, sizeof(changed), "%.*s%s%s", (int)(at - text), text, after, at + strlen(before));
	return royale_map_config_parse_glassed(changed, &read_config, &keys);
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
	/* Glassed's own keys (a ring from 45 beyond the bounds, its surges, the
	gulag's closing surge) read from its file beside the map config, which
	they leave as Royale's reader has it; a wrong one refuses the file */
	CASE("glassed-keys")
	{
		static struct royale_map_config royale_read;
		struct royale_glassed_config keys;
		char const *text = b30_text(TRUE);
		short index;

		CHECK(text && royale_map_config_parse_glassed(text, &config, &keys), "Glassed's b30 refused");
		CHECK(keys.beam_shape == ROYALE_BEAM_RING && keys.ring_distance == 45.0f &&
			keys.surge_stages == ((1L << 1) | (1L << 3) | (1L << 5) | (1L << 7)) && keys.gulag_closes_at_surge == 3,
			"Glassed's keys read as shape %d, distance %f, surges %lx, gulag at %d", keys.beam_shape,
			keys.ring_distance, keys.surge_stages, keys.gulag_closes_at_surge);
		CHECK(config.beam_stage_count == 8, "%d stages, not eight", config.beam_stage_count);
		for (index = 0; index < config.beam_stage_count; index++)
			CHECK(config.beam_stages[index].delay == 0.0f, "stage %d waits %f", index, config.beam_stages[index].delay);
		CHECK(config.beam_stages[5].start == 0.74f && config.beam_stages[5].end == 0.855f &&
			config.beam_stages[7].end == 1.0f, "the surges' reach read otherwise");
		/* (Royale's reader skips them: the same map config, byte for byte) */
		CHECK(royale_map_config_parse(text, &royale_read) && !memcmp(&royale_read, &config, sizeof(config)),
			"Glassed's keys changed the map config Royale's reader makes");
		CHECK(!glassed_reads_with(text, "beam_shape = \"ring\"", "beam_shape = \"square\""), "a shape of none read");
		CHECK(!glassed_reads_with(text, "beam_ring_distance = 45.0", "beam_ring_distance = 0"),
			"a ring with no distance read");
		CHECK(!glassed_reads_with(text, "surge_stages = [1, 3, 5, 7]", "surge_stages = [1, 3, 5, 9]"),
			"a surge past the stages' limit read");
		CHECK(!glassed_reads_with(text, "surge_stages = [1, 3, 5, 7]", "surge_stages = [1.5]"),
			"a surge of no whole stage read");
		CHECK(!glassed_reads_with(text, "gulag_closes_at_surge = 3", "gulag_closes_at_surge = 5"),
			"the gulag closing at a surge there is not read");
		/* (a surge on a stage the file does not have) */
		CHECK(glassed_reads_with(text, "surge_stages = [1, 3, 5, 7]", "surge_stages = [1, 3, 5, 7, 6]"),
			"a surge on a stage it has refused");
		CHECK(!glassed_reads_with(good, "map = \"b30\"", "surge_stages = [1]\nmap = \"b30\""),
			"a surge on a stage the file has not read");
		/* (the land: its box, its cut corners, and the surge's warning) */
		CHECK(keys.land_minimum[0] == -80.5f && keys.land_minimum[1] == -80.0f && keys.land_maximum[0] == 102.5f &&
			keys.land_maximum[1] == 76.5f, "the land's box read as (%f, %f) .. (%f, %f)", keys.land_minimum[0],
			keys.land_minimum[1], keys.land_maximum[0], keys.land_maximum[1]);
		CHECK(keys.land_corners[0] == 127.5f && keys.land_corners[1] == 113.5f && keys.land_corners[2] == 135.0f &&
			keys.land_corners[3] == 116.0f && keys.surge_warning_seconds == 45.0f,
			"the land's corners or the warning read otherwise");
		CHECK(!glassed_reads_with(text, "land_max = [102.5, 76.5]", "land_max = [-90.0, 76.5]"),
			"a land box upside down read");
		CHECK(!glassed_reads_with(text, "land_max = [102.5, 76.5]", "land_max = [102.5]"), "a land box of one number read");
		CHECK(!glassed_reads_with(text, "land_corners = [127.5, 113.5, 135.0, 116.0]",
			"land_corners = [127.5, 113.5, -50.0, 116.0]"), "a corner cut past the land's middle read");
		CHECK(!glassed_reads_with(good, "map = \"b30\"", "land_corners = [10, 10, 10, 10]\nmap = \"b30\""),
			"cut corners with no land box read");
		CHECK(!glassed_reads_with(text, "surge_warning_seconds = 45", "surge_warning_seconds = 0"),
			"a warning of no time read");
		return 0;
	}
	/* Royale's b30: its config and hash what master's are (Glassed's work
	changed neither: the hash is compared between host and client), and
	Glassed's keys none; a Glassed game's hash goes on through its keys */
	CASE("royale-hash")
	{
		static struct royale_map_config glassed_read;
		struct royale_glassed_config keys;
		char const *royale_text = b30_text(FALSE);
		char const *glassed_text = b30_text(TRUE);
		unsigned long hash;

		CHECK(royale_text && royale_map_config_parse(royale_text, &config), "Royale's b30 refused");
		hash = royale_map_config_hash(&config);
		CHECK(hash == ROYALE_B30_HASH, "Royale's b30 hashes to %08lx, not master's %08lx", hash,
			(unsigned long)ROYALE_B30_HASH);
		CHECK(royale_map_config_parse_glassed(royale_text, &glassed_read, &keys) &&
			!memcmp(&glassed_read, &config, sizeof(config)) && keys.beam_shape == ROYALE_BEAM_LINE &&
			keys.surge_stages == 0 && keys.gulag_closes_at_surge == 0 && keys.ring_distance == 0.0f &&
			keys.land_maximum[0] == 0.0f && keys.land_corners[0] == 0.0f && keys.surge_warning_seconds == 0.0f,
			"Royale's b30 read otherwise with Glassed's keys looked for");
		CHECK(glassed_text && royale_map_config_parse_glassed(glassed_text, &config, &keys), "Glassed's b30 refused");
		CHECK(royale_glassed_config_hash(royale_map_config_hash(&config), &keys) != royale_map_config_hash(&config),
			"Glassed's keys left out of a Glassed game's hash");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
