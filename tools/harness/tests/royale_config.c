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

/* Glassed's b30 hashed (royale_glassed_config_hash on from its map config's)
on glassed/dome-gulag, 9625022f4, before beacons were read: a file with none
must hash so still */
#define GLASSED_B30_HASH 0x958B1852UL

/* Glassed's shipped b30 with its beacons taken out (from the first
[[beacon]] to the vehicles' spots after them): the file as it was before
it placed any */
static char const *b30_without_beacons(void)
{
	static char text[64 * 1024];
	char const *base = b30_text(TRUE);
	char const *beacons = base ? strstr(base, "\n[[beacon]]") : NULL;
	char const *spots = beacons ? strstr(beacons, "\n[[vehicle]]") : NULL;

	CHECK(base && strlen(base) < sizeof(text), "no Glassed b30");
	if (!beacons)
		return base;
	CHECK(spots, "no vehicles' spots after Glassed b30's beacons");
	snprintf(text, sizeof(text), "%.*s%s", (int)(beacons - base + 1), base, spots + 1);
	return text;
}

/* Glassed's shipped b30 up to its vehicles' spots (test_royale_vehicles.py
reads them), its beacons taken out, with extra appended: whether it reads
with Glassed's keys (into beacon_config and beacon_keys) */
static struct royale_map_config beacon_config;
static struct royale_glassed_config beacon_keys;
static boolean glassed_reads_beacons(char const *extra)
{
	static char text[64 * 1024];
	char const *base = b30_without_beacons();
	char const *spots = base ? strstr(base, "\n[[vehicle]]") : NULL;
	int length = spots ? (int)(spots - base + 1) : 0;

	CHECK(spots && (size_t)length + strlen(extra) < sizeof(text), "no Glassed b30, or no spots in it");
	snprintf(text, sizeof(text), "%.*s%s", length, base, extra);
	return royale_map_config_parse_glassed(text, &beacon_config, &beacon_keys);
}

/* Glassed's b30 as it shipped with its vehicles' spots and before its
Covenant's squads, e61e0c24d's: hashed so; a file with no squad must hash so
still */
#define GLASSED_B30_VEHICLES_HASH 0x9DA160B8UL

/* the encounter and loot lines of one squad guarding a rare loot spot of the
shipped b30 */
#define SQUAD_LOOT "loot = [52.50, 47.50, 6.03]\n"

/* Glassed's shipped b30 up to its Covenant's squads, its beacons taken
out, with extra appended: the text (b30_before_squads), and whether it reads
with Glassed's keys (into beacon_config and beacon_keys) */
static char const *b30_before_squads(char const *extra)
{
	static char text[64 * 1024];
	char const *base = b30_without_beacons();
	char const *squads = base ? strstr(base, "\n[[covenant]]") : NULL;
	int length = squads ? (int)(squads - base + 1) : 0;

	CHECK(squads && (size_t)length + strlen(extra) < sizeof(text), "no Glassed b30, or no squads in it");
	snprintf(text, sizeof(text), "%.*s%s", length, base, extra);
	return text;
}

static boolean glassed_reads_covenant(char const *extra)
{
	return royale_map_config_parse_glassed(b30_before_squads(extra), &beacon_config, &beacon_keys);
}

/* one squad's table: whether the file reads with it after the shipped
file's vehicles */
static boolean squad_reads(char const *lines)
{
	static char extra[1024];

	snprintf(extra, sizeof(extra), "\n[[covenant]]\n%s", lines);
	return glassed_reads_covenant(extra);
}

/* Glassed's b30 as it shipped with its Covenant's squads and before its
Marines, 2898e9989's: hashed so; a file with no Marines must hash so still */
#define GLASSED_B30_SQUADS_HASH 0x203703CFUL

/* the Marines' four keys, as the shipped file has them, and each alone */
#define MARINES_ENCOUNTER "encounter = \"downed_marine\"\n"
#define MARINES_COVENANT "covenant = \"downed\"\n"
#define MARINES_RADIUS "start_radius = 30.0\n"
#define MARINES_DAMAGE "ai_damage = 0.25\n"
#define MARINES_KEYS MARINES_ENCOUNTER MARINES_COVENANT MARINES_RADIUS MARINES_DAMAGE

/* Glassed's shipped b30 up to its Marines, its beacons taken out (the
squads' hash was pinned on the file before it placed any), with extra
appended */
static char const *b30_before_marines(char const *extra)
{
	static char text[64 * 1024];
	char const *base = b30_without_beacons();
	char const *marines = base ? strstr(base, "\n[[marines]]") : NULL;
	int length = marines ? (int)(marines - base + 1) : 0;

	CHECK(marines && (size_t)length + strlen(extra) < sizeof(text), "no Glassed b30, or no Marines in it");
	snprintf(text, sizeof(text), "%.*s%s", length, base, extra);
	return text;
}

static boolean glassed_reads_marines(char const *extra)
{
	return royale_map_config_parse_glassed(b30_before_marines(extra), &beacon_config, &beacon_keys);
}

/* one Marines' table: whether the file reads with it after the shipped
file's squads */
static boolean marines_read(char const *lines)
{
	static char extra[1024];

	snprintf(extra, sizeof(extra), "\n[[marines]]\n%s", lines);
	return glassed_reads_marines(extra);
}

/* Glassed's b30 as it shipped with its Marines, before its boss: a file
with no boss must hash so still */
#define GLASSED_B30_MARINES_HASH 0x4e7c7322UL

/* the boss's two keys, as the shipped file has them */
#define BOSS_ENCOUNTER "encounter = \"valley_lid\"\n"
#define BOSS_PRIZE "prize = \"legendary\"\n"

/* Glassed's shipped b30 up to its boss (beacons and all, as it shipped
before it), with extra appended */
static char const *b30_before_boss(char const *extra)
{
	static char text[64 * 1024];
	char const *base = b30_text(TRUE);
	char const *boss = base ? strstr(base, "\n[[boss]]") : NULL;
	int length = boss ? (int)(boss - base + 1) : 0;

	CHECK(boss && (size_t)length + strlen(extra) < sizeof(text), "no Glassed b30, or no boss in it");
	snprintf(text, sizeof(text), "%.*s%s", length, base, extra);
	return text;
}

static boolean glassed_reads_boss(char const *extra)
{
	return royale_map_config_parse_glassed(b30_before_boss(extra), &beacon_config, &beacon_keys);
}

/* one boss table: whether the file reads with it after the shipped file's
Marines */
static boolean boss_read(char const *lines)
{
	static char extra[1024];

	snprintf(extra, sizeof(extra), "\n[[boss]]\n%s", lines);
	return glassed_reads_boss(extra);
}

/* Glassed's b30 hashed with its boss, before its sealed doors were read
(glassed/boss, 0239f81ee): the doors are each machine's own, left out of
the hash, so it must hash so still with them */
#define GLASSED_B30_BOSS_HASH 0x69fa5c51UL

/* Glassed's b30 hashed with its [fire] table: the shipped file's */
#define GLASSED_B30_FIRE_HASH 0xee491833UL

/* the fire's eight keys, as the shipped file has them, and each alone */
#define FIRE_START "start_share = 0.5\n"
#define FIRE_FULL "full_seconds = 4.0\n"
#define FIRE_RISE "rise_seconds = 10.0\n"
#define FIRE_TOP "top_seconds = 20.0\n"
#define FIRE_SHARE "top_share = 2.0\n"
#define FIRE_COOL "cool_seconds = 6.0\n"
#define FIRE_BACK "back_seconds = 10.0\n"
#define FIRE_BACK_SHARE "back_share = 0.5\n"
#define FIRE_KEYS FIRE_START FIRE_FULL FIRE_RISE FIRE_TOP FIRE_SHARE FIRE_COOL FIRE_BACK FIRE_BACK_SHARE

/* Glassed's shipped b30 up to its fire, with extra appended */
static char const *b30_before_fire(char const *extra)
{
	static char text[64 * 1024];
	char const *base = b30_text(TRUE);
	char const *fire = base ? strstr(base, "\n[fire]") : NULL;
	int length = fire ? (int)(fire - base + 1) : 0;

	CHECK(fire && (size_t)length + strlen(extra) < sizeof(text), "no Glassed b30, or no fire in it");
	snprintf(text, sizeof(text), "%.*s%s", length, base, extra);
	return text;
}

static boolean glassed_reads_before_fire(char const *extra)
{
	return royale_map_config_parse_glassed(b30_before_fire(extra), &beacon_config, &beacon_keys);
}

/* one fire table: whether the file reads with it after the shipped file's
boss */
static boolean fire_reads(char const *lines)
{
	static char extra[1024];

	snprintf(extra, sizeof(extra), "\n[fire]\n%s", lines);
	return glassed_reads_before_fire(extra);
}

/* the shipped keys with the line of one of them another: whether the file
reads */
static boolean fire_reads_with(char const *line, char const *other)
{
	static char lines[1024];
	char const *at = strstr(FIRE_KEYS, line);

	CHECK(at, "no line %s", line);
	snprintf(lines, sizeof(lines), "%.*s%s%s", (int)(at - (char const *)FIRE_KEYS), FIRE_KEYS, other, at + strlen(line));
	return fire_reads(lines);
}

/* the north tower box's sides, as Glassed's b30 draws them: the west and
east ends of the passage and its open strip to the north; not the south,
which faces the ramp down to the tunnels, where no player on the island
comes */
#define DOOR_SIDES (FLAG(ROYALE_SIDE_WEST) | FLAG(ROYALE_SIDE_NORTH) | FLAG(ROYALE_SIDE_EAST))
#define DOOR_BOX_END "bounds_max = [-1.50, 30.50, 17.50]\n"

/* Glassed's shipped b30 with its sealed doors' keys taken out (each line
from "glow =" or "sealed_line =" on), and lines put after the north tower
box's last key: whether it reads with Glassed's keys */
static boolean glassed_reads_doors(char const *lines)
{
	static char text[64 * 1024];
	char const *base = b30_text(TRUE);
	char const *at = base;
	size_t length = 0;

	CHECK(base && strlen(base) + strlen(lines) < sizeof(text), "%s", "no Glassed b30");
	while (*at)
	{
		char const *end = strchr(at, '\n');
		size_t size = end ? (size_t)(end - at + 1) : strlen(at);

		if (strncmp(at, "glow =", 6) && strncmp(at, "sealed_line =", 13))
		{
			memcpy(text + length, at, size);
			length += size;
			if (size == strlen(DOOR_BOX_END) && !strncmp(at, DOOR_BOX_END, size))
			{
				memcpy(text + length, lines, strlen(lines));
				length += strlen(lines);
			}
		}
		at += size;
	}
	text[length] = 0;
	CHECK(!*lines || strstr(text, lines), "%s", "no north tower box in Glassed b30");
	return royale_map_config_parse_glassed(text, &beacon_config, &beacon_keys);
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
	/* Glassed's fire never goes back: a stage that ends nearer than it starts,
	or starts nearer than the last one ended, refused; a hold or a jump ahead
	read; Royale's file is read either way, as it was */
	CASE("stage-order")
	{
		CHECK(!glassed_reads_with(good, "start = 0.0\nend = 0.25\n", "start = 0.5\nend = 0.25\n"), "a stage going back read");
		CHECK(reads_with("start = 0.0\nend = 0.25\n", "start = 0.5\nend = 0.25\n"), "Royale's stage going back refused");
		CHECK(glassed_reads_with(good, "start = 0.0\nend = 0.25\n", "start = 0.25\nend = 0.25\n"), "a stage that holds refused");
		CHECK(!glassed_reads_with(good, "damage_per_second = 0.03\n", "damage_per_second = 0.03\n[[beam_stage]]\nstart = 0.1\n"
			"end = 0.5\nduration = 10\n"), "a stage starting behind the last one's end read");
		CHECK(glassed_reads_with(good, "damage_per_second = 0.03\n", "damage_per_second = 0.03\n[[beam_stage]]\nstart = 0.25\n"
			"end = 0.5\nduration = 10\n"), "a stage going on from the last one refused");
		CHECK(glassed_reads_with(good, "damage_per_second = 0.03\n", "damage_per_second = 0.03\n[[beam_stage]]\nstart = 0.3\n"
			"end = 0.5\nduration = 10\n"), "a stage jumping ahead refused");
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
		/* (its keys alone: the vehicles' spots, hashed after them, would
		move the hash with the keys left out) */
		static char keys_text[64 * 1024];
		char const *spots = glassed_text ? strstr(glassed_text, "\n[[vehicle]]") : NULL;
		unsigned long hash;

		CHECK(spots && spots - glassed_text + 1 < (long)sizeof(keys_text), "no Glassed b30, or no spots in it");
		snprintf(keys_text, sizeof(keys_text), "%.*s", (int)(spots - glassed_text + 1), glassed_text);
		CHECK(royale_text && royale_map_config_parse(royale_text, &config), "Royale's b30 refused");
		hash = royale_map_config_hash(&config);
		CHECK(hash == ROYALE_B30_HASH, "Royale's b30 hashes to %08lx, not master's %08lx", hash,
			(unsigned long)ROYALE_B30_HASH);
		CHECK(royale_map_config_parse_glassed(royale_text, &glassed_read, &keys) &&
			!memcmp(&glassed_read, &config, sizeof(config)) && keys.beam_shape == ROYALE_BEAM_LINE &&
			keys.surge_stages == 0 && keys.gulag_closes_at_surge == 0 && keys.ring_distance == 0.0f &&
			keys.land_maximum[0] == 0.0f && keys.land_corners[0] == 0.0f && keys.surge_warning_seconds == 0.0f,
			"Royale's b30 read otherwise with Glassed's keys looked for");
		CHECK(royale_map_config_parse_glassed(keys_text, &config, &keys), "Glassed's b30 refused");
		CHECK(royale_glassed_config_hash(royale_map_config_hash(&config), &keys) != royale_map_config_hash(&config),
			"Glassed's keys left out of a Glassed game's hash");
		return 0;
	}
	/* Glassed's beacons: up to eight, each with a place inside the play
	bounds, read beside its keys; a ninth, one outside, one with no place or
	a place of the wrong kind refuses the file; Royale's reader skips them;
	the shipped file has three, on corner beaches */
	CASE("beacons")
	{
		static struct royale_map_config royale_read;
		static struct royale_map_config royale_plain;
		static char eight[2048];
		static char nine[2048];
		char const *text = b30_text(TRUE);
		short index;

		CHECK(text && royale_map_config_parse_glassed(text, &beacon_config, &beacon_keys) &&
			beacon_keys.beacon_count == 3, "the shipped Glassed b30 read with %d beacons, not 3", beacon_keys.beacon_count);
		CHECK(beacon_keys.beacons[0].x == -53.5f && beacon_keys.beacons[0].y == 42.9f &&
			beacon_keys.beacons[0].z == 1.36f && beacon_keys.beacons[1].x == 65.7f &&
			beacon_keys.beacons[2].y == -64.3f, "the shipped beacons' places read otherwise");
		CHECK(glassed_reads_beacons("") && beacon_keys.beacon_count == 0, "the file without them read with %d beacons",
			beacon_keys.beacon_count);
		CHECK(glassed_reads_beacons("\n[[beacon]]\nposition = [-56.5, 42.5, 1.0]\n"
			"[[beacon]]\nposition = [68.0, 47.0, 0.7]\nlook = \"uplink\"\n") && beacon_keys.beacon_count == 2,
			"two beacons read as %d", beacon_keys.beacon_count);
		CHECK(beacon_keys.beacons[0].x == -56.5f && beacon_keys.beacons[0].y == 42.5f &&
			beacon_keys.beacons[0].z == 1.0f && beacon_keys.beacons[1].x == 68.0f && beacon_keys.beacons[1].y == 47.0f &&
			beacon_keys.beacons[1].z == 0.7f, "the beacons' places read otherwise");
		/* (Royale's reader skips them: the map config as with none) */
		CHECK(royale_map_config_parse(text, &royale_plain), "Glassed's b30 refused by Royale's reader");
		{
			static char both[64 * 1024];

			snprintf(both, sizeof(both), "%s\n[[beacon]]\nposition = [-56.5, 42.5, 1.0]\n", text);
			CHECK(royale_map_config_parse(both, &royale_read) && !memcmp(&royale_read, &royale_plain,
				sizeof(royale_plain)), "a beacon changed the map config Royale's reader makes");
		}
		eight[0] = 0;
		for (index = 0; index < 8; index++)
			snprintf(eight + strlen(eight), sizeof(eight) - strlen(eight), "\n[[beacon]]\nposition = [%d.0, 1.0, 2.0]\n",
				index);
		snprintf(nine, sizeof(nine), "%s\n[[beacon]]\nposition = [9.0, 1.0, 2.0]\n", eight);
		CHECK(glassed_reads_beacons(eight) && beacon_keys.beacon_count == 8 && beacon_keys.beacons[7].x == 7.0f,
			"eight beacons refused or read otherwise");
		CHECK(!glassed_reads_beacons(nine), "a ninth beacon read");
		CHECK(!glassed_reads_beacons("\n[[beacon]]\nposition = [200.0, 0.0, 1.0]\n"), "a beacon east of the bounds read");
		CHECK(!glassed_reads_beacons("\n[[beacon]]\nposition = [-96.0, 0.0, 1.0]\n"), "a beacon west of the bounds read");
		CHECK(!glassed_reads_beacons("\n[[beacon]]\nposition = [0.0, -95.0, 1.0]\n"), "a beacon south of the bounds read");
		CHECK(!glassed_reads_beacons("\n[[beacon]]\nposition = [0.0, 81.0, 1.0]\n"), "a beacon north of the bounds read");
		CHECK(!glassed_reads_beacons("\n[[beacon]]\nposition = [0.0, 0.0, 130.0]\n"), "a beacon above the bounds read");
		CHECK(!glassed_reads_beacons("\n[[beacon]]\nposition = [0.0, 0.0, -5.0]\n"), "a beacon below the bounds read");
		CHECK(!glassed_reads_beacons("\n[[beacon]]\n"), "a beacon with no place read");
		CHECK(!glassed_reads_beacons("\n[[beacon]]\nposition = [1.0, 2.0, 3.0]\n[[beacon]]\nlook = \"uplink\"\n"),
			"a second beacon with no place read");
		CHECK(!glassed_reads_beacons("\n[[beacon]]\nposition = [1.0, 2.0]\n"), "a beacon's place of two numbers read");
		CHECK(!glassed_reads_beacons("\n[[beacon]]\nposition = \"north\"\n"), "a beacon's place of a string read");
		CHECK(!glassed_reads_beacons("\n[[beacon]]\nposition = [1.0, 2.0, inf]\n"), "a beacon's place of an infinity read");
		return 0;
	}
	/* Glassed's shipped b30 before its vehicles' spots, with no beacon,
	hashes as before beacons were read; a file's beacons, and where they
	stand, move its hash */
	CASE("glassed-hash")
	{
		unsigned long plain;
		unsigned long one;

		CHECK(glassed_reads_beacons(""), "Glassed's b30 refused");
		plain = royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys);
		CHECK(plain == GLASSED_B30_HASH, "Glassed's b30 hashes to %08lx, not %08lx as before beacons", plain,
			(unsigned long)GLASSED_B30_HASH);
		CHECK(glassed_reads_beacons("\n[[beacon]]\nposition = [-56.5, 42.5, 1.0]\n"), "a beacon refused");
		one = royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys);
		CHECK(one != plain, "a beacon left out of the hash");
		CHECK(glassed_reads_beacons("\n[[beacon]]\nposition = [-56.5, 43.5, 1.0]\n"), "a beacon moved refused");
		CHECK(royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys) != one,
			"a beacon moved hashes the same");
		return 0;
	}
	/* the Covenant's squads: up to sixteen, each an encounter by name (up
	to 31 letters, digits and _, no other squad's) and the loot spot it guards,
	one of the file's; exactly these two keys, each once. Any other refuses
	the file */
	CASE("covenant")
	{
		static char sixteen[8192];
		static char seventeen[8192];
		short index;

		CHECK(royale_map_config_parse_glassed(b30_text(TRUE), &beacon_config, &beacon_keys),
			"the shipped b30 refused");
		CHECK(beacon_keys.covenant_count == 5, "the shipped squads read as %d", beacon_keys.covenant_count);
		CHECK(!strcmp(beacon_keys.covenant[0].encounter, "beach_crack") && beacon_keys.covenant[0].loot.x == 52.5f &&
			beacon_keys.covenant[0].loot.y == 47.5f && beacon_keys.covenant[0].loot.z == 6.03f &&
			!strcmp(beacon_keys.covenant[4].encounter, "beach_slab"), "the shipped squads read otherwise");
		CHECK(glassed_reads_covenant("") && beacon_keys.covenant_count == 0, "the file before its squads read with %d",
			beacon_keys.covenant_count);
		CHECK(squad_reads("encounter = \"a_Squad_2\"\n" SQUAD_LOOT) && beacon_keys.covenant_count == 1 &&
			!strcmp(beacon_keys.covenant[0].encounter, "a_Squad_2"), "a good squad refused or read otherwise");
		CHECK(squad_reads("encounter = \"abcdefghijklmnopqrstuvwxyz01234\"\n" SQUAD_LOOT),
			"a 31-letter name refused");
		sixteen[0] = 0;
		for (index = 0; index < 16; index++)
		{
			snprintf(sixteen + strlen(sixteen), sizeof(sixteen) - strlen(sixteen),
				"\n[[covenant]]\nencounter = \"squad_%d\"\n" SQUAD_LOOT, index);
		}
		snprintf(seventeen, sizeof(seventeen), "%s\n[[covenant]]\nencounter = \"squad_16\"\n" SQUAD_LOOT, sixteen);
		CHECK(glassed_reads_covenant(sixteen) && beacon_keys.covenant_count == 16 &&
			!strcmp(beacon_keys.covenant[15].encounter, "squad_15"), "sixteen squads refused or read otherwise");
		CHECK(!glassed_reads_covenant(seventeen), "a seventeenth squad read");
		CHECK(!squad_reads(SQUAD_LOOT), "a squad with no encounter read");
		CHECK(!squad_reads("encounter = \"a\"\n"), "a squad with no loot read");
		CHECK(!squad_reads("encounter = \"a\"\nencounter = \"b\"\n" SQUAD_LOOT), "an encounter given twice read");
		CHECK(!squad_reads("encounter = \"a\"\n" SQUAD_LOOT SQUAD_LOOT), "a loot given twice read");
		CHECK(!squad_reads("encounter = \"a\"\n" SQUAD_LOOT "count = 3\n"), "a squad's unknown key read");
		CHECK(!squad_reads("encounter = \"\"\n" SQUAD_LOOT), "an empty name read");
		CHECK(!squad_reads("encounter = \"beach-crack\"\n" SQUAD_LOOT), "a name with a dash read");
		CHECK(!squad_reads("encounter = \"beach crack\"\n" SQUAD_LOOT), "a name with a space read");
		CHECK(squad_reads("encounter = \"abcdefghijklmnopqrstuvwxyz012345\"\n" SQUAD_LOOT) &&
			!strcmp(beacon_keys.covenant[0].encounter, "abcdefghijklmnopqrstuvwxyz01234"),
			"a 32-letter name refused, or read other than cut to 31 as every string");
		CHECK(!squad_reads("encounter = 3\n" SQUAD_LOOT), "a name of a number read");
		CHECK(!squad_reads("encounter = [\"a\", \"b\"]\n" SQUAD_LOOT), "a name of two strings read");
		CHECK(!squad_reads("encounter = \"a\"\nloot = [52.50, 47.50]\n"), "a loot of two numbers read");
		CHECK(!glassed_reads_covenant("\n[[covenant]]\nencounter = \"a\"\n" SQUAD_LOOT
			"\n[[covenant]]\nencounter = \"a\"\nloot = [32.00, 31.00, 18.44]\n"), "an encounter listed twice read");
		CHECK(!squad_reads("encounter = \"a\"\nloot = [52.60, 47.50, 6.03]\n"), "a squad's loot moved east read");
		CHECK(!squad_reads("encounter = \"a\"\nloot = [52.50, 47.60, 6.03]\n"), "a squad's loot moved north read");
		CHECK(!squad_reads("encounter = \"a\"\nloot = [52.50, 47.50, 6.13]\n"), "a squad's loot moved up read");
		{
			static struct royale_map_config with;

			CHECK(royale_map_config_parse(b30_text(TRUE), &with) &&
				royale_map_config_parse(b30_before_squads(""), &config) && !memcmp(&with, &config, sizeof(config)),
				"the shipped squads changed the map config Royale's reader makes");
		}
		return 0;
	}
	/* Glassed's b30 before its squads hashes as it shipped with its vehicles;
	a file's squads, their names and the loot they guard, move its hash */
	CASE("covenant-hash")
	{
		unsigned long plain;
		unsigned long one;

		CHECK(glassed_reads_covenant(""), "Glassed's b30 before its squads refused");
		plain = royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys);
		CHECK(plain == GLASSED_B30_VEHICLES_HASH, "Glassed's b30 before its squads hashes to %08lx, not %08lx", plain,
			(unsigned long)GLASSED_B30_VEHICLES_HASH);
		CHECK(squad_reads("encounter = \"beach_crack\"\n" SQUAD_LOOT), "a squad refused");
		one = royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys);
		CHECK(one != plain, "a squad left out of the hash");
		CHECK(squad_reads("encounter = \"beach_cracks\"\n" SQUAD_LOOT), "a squad renamed refused");
		CHECK(royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys) != one,
			"a squad renamed hashes the same");
		CHECK(squad_reads("encounter = \"beach_crack\"\nloot = [32.00, 31.00, 18.44]\n"), "a squad's other loot refused");
		CHECK(royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys) != one,
			"a squad guarding other loot hashes the same");
		return 0;
	}
	/* the Marines: one table at most, an encounter by name (as a squad's,
	no squad's), the squad of the file's it fights, the fight's start radius
	(over 0, up to 200) and the AI's share of damage (0 to 1); exactly these
	four keys, each once. Any other refuses the file */
	CASE("marines")
	{
		CHECK(royale_map_config_parse_glassed(b30_text(TRUE), &beacon_config, &beacon_keys),
			"the shipped b30 refused");
		CHECK(beacon_keys.marines_count == 1, "the shipped Marines read as %d", beacon_keys.marines_count);
		CHECK(!strcmp(beacon_keys.marines[0].encounter, "downed_marine") &&
			!strcmp(beacon_keys.marines[0].covenant, "downed") && beacon_keys.marines[0].start_radius == 40.0f &&
			beacon_keys.marines[0].ai_damage == 0.25f, "the shipped Marines read otherwise");
		CHECK(beacon_keys.covenant_count == 5, "the shipped squads read as %d beside the Marines",
			beacon_keys.covenant_count);
		CHECK(glassed_reads_marines("") && beacon_keys.marines_count == 0, "the file before its Marines read with %d",
			beacon_keys.marines_count);
		CHECK(marines_read("encounter = \"some_Marines_2\"\ncovenant = \"valley_crack\"\nstart_radius = 200\n"
			"ai_damage = 1\n") && beacon_keys.marines_count == 1 &&
			!strcmp(beacon_keys.marines[0].encounter, "some_Marines_2") &&
			!strcmp(beacon_keys.marines[0].covenant, "valley_crack") && beacon_keys.marines[0].start_radius == 200.0f &&
			beacon_keys.marines[0].ai_damage == 1.0f, "a good table refused or read otherwise");
		CHECK(marines_read(MARINES_ENCOUNTER MARINES_COVENANT "start_radius = 0.5\nai_damage = 0\n"),
			"a radius of 0.5 and no damage refused");
		CHECK(!glassed_reads_marines("\n[[marines]]\n" MARINES_KEYS "\n[[marines]]\n"
			"encounter = \"beach_lz_marine\"\n" MARINES_COVENANT MARINES_RADIUS MARINES_DAMAGE), "a second table read");
		CHECK(!marines_read(MARINES_COVENANT MARINES_RADIUS MARINES_DAMAGE), "Marines with no encounter read");
		CHECK(!marines_read(MARINES_ENCOUNTER MARINES_RADIUS MARINES_DAMAGE), "Marines with no squad to fight read");
		CHECK(!marines_read(MARINES_ENCOUNTER MARINES_COVENANT MARINES_DAMAGE), "Marines with no radius read");
		CHECK(!marines_read(MARINES_ENCOUNTER MARINES_COVENANT MARINES_RADIUS), "Marines with no damage read");
		CHECK(!marines_read(MARINES_KEYS MARINES_RADIUS), "a radius given twice read");
		CHECK(!marines_read(MARINES_KEYS "count = 4\n"), "the Marines' unknown key read");
		CHECK(!marines_read(MARINES_ENCOUNTER "covenant = \"beach_lz\"\n" MARINES_RADIUS MARINES_DAMAGE),
			"a squad the file does not list read");
		CHECK(!marines_read("encounter = \"downed\"\n" MARINES_COVENANT MARINES_RADIUS MARINES_DAMAGE),
			"Marines on a squad's encounter read");
		CHECK(!marines_read("encounter = \"beach_crack\"\n" MARINES_COVENANT MARINES_RADIUS MARINES_DAMAGE),
			"Marines on another squad's encounter read");
		CHECK(!marines_read("encounter = \"downed-marine\"\n" MARINES_COVENANT MARINES_RADIUS MARINES_DAMAGE),
			"a name with a dash read");
		CHECK(!marines_read("encounter = \"\"\n" MARINES_COVENANT MARINES_RADIUS MARINES_DAMAGE), "an empty name read");
		CHECK(!marines_read(MARINES_ENCOUNTER "covenant = 3\n" MARINES_RADIUS MARINES_DAMAGE),
			"a squad of a number read");
		CHECK(!marines_read(MARINES_ENCOUNTER MARINES_COVENANT "start_radius = 0\n" MARINES_DAMAGE),
			"a radius of 0 read");
		CHECK(!marines_read(MARINES_ENCOUNTER MARINES_COVENANT "start_radius = -5\n" MARINES_DAMAGE),
			"a radius below 0 read");
		CHECK(!marines_read(MARINES_ENCOUNTER MARINES_COVENANT "start_radius = 200.5\n" MARINES_DAMAGE),
			"a radius past 200 read");
		CHECK(!marines_read(MARINES_ENCOUNTER MARINES_COVENANT "start_radius = \"near\"\n" MARINES_DAMAGE),
			"a radius of a word read");
		CHECK(!marines_read(MARINES_ENCOUNTER MARINES_COVENANT MARINES_RADIUS "ai_damage = 1.01\n"),
			"a damage past the whole read");
		CHECK(!marines_read(MARINES_ENCOUNTER MARINES_COVENANT MARINES_RADIUS "ai_damage = -0.25\n"),
			"a damage below none read");
		{
			static struct royale_map_config with;

			CHECK(royale_map_config_parse(b30_text(TRUE), &with) &&
				royale_map_config_parse(b30_before_marines(""), &config) && !memcmp(&with, &config, sizeof(config)),
				"the shipped Marines changed the map config Royale's reader makes");
		}
		return 0;
	}
	/* Glassed's b30 before its Marines hashes as it shipped with its squads;
	the Marines, and each of their keys, move its hash */
	CASE("marines-hash")
	{
		unsigned long plain;
		unsigned long one;

		CHECK(glassed_reads_marines(""), "Glassed's b30 before its Marines refused");
		plain = royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys);
		CHECK(plain == GLASSED_B30_SQUADS_HASH, "Glassed's b30 before its Marines hashes to %08lx, not %08lx", plain,
			(unsigned long)GLASSED_B30_SQUADS_HASH);
		CHECK(marines_read(MARINES_KEYS), "the Marines refused");
		one = royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys);
		CHECK(one != plain, "the Marines left out of the hash");
		CHECK(marines_read(MARINES_ENCOUNTER MARINES_COVENANT "start_radius = 31.0\n" MARINES_DAMAGE),
			"another radius refused");
		CHECK(royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys) != one,
			"another radius hashes the same");
		CHECK(marines_read(MARINES_ENCOUNTER MARINES_COVENANT MARINES_RADIUS "ai_damage = 0.5\n"),
			"another damage refused");
		CHECK(royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys) != one,
			"another damage hashes the same");
		CHECK(marines_read(MARINES_ENCOUNTER "covenant = \"beach_crack\"\n" MARINES_RADIUS MARINES_DAMAGE),
			"another squad refused");
		CHECK(royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys) != one,
			"another squad fought hashes the same");
		return 0;
	}
	/* the boss: one table at most, an encounter by name (as a squad's, no
	squad's and not the Marines'), and the prize's tier (as a loot spot's);
	exactly these two keys, each once. Any other refuses the file */
	CASE("boss")
	{
		CHECK(royale_map_config_parse_glassed(b30_text(TRUE), &beacon_config, &beacon_keys),
			"the shipped b30 refused");
		CHECK(beacon_keys.boss_count == 1 && !strcmp(beacon_keys.boss[0].encounter, "valley_lid") &&
			beacon_keys.boss[0].prize_tier == ROYALE_LOOT_LEGENDARY, "the shipped boss read as %d %s %d",
			beacon_keys.boss_count, beacon_keys.boss[0].encounter, beacon_keys.boss[0].prize_tier);
		CHECK(beacon_keys.covenant_count == 5 && beacon_keys.marines_count == 1,
			"the shipped squads and Marines read otherwise beside the boss");
		CHECK(glassed_reads_boss("") && beacon_keys.boss_count == 0, "the file before its boss read with %d",
			beacon_keys.boss_count);
		CHECK(boss_read("encounter = \"some_Boss_2\"\nprize = 1\n") && beacon_keys.boss_count == 1 &&
			!strcmp(beacon_keys.boss[0].encounter, "some_Boss_2") && beacon_keys.boss[0].prize_tier == ROYALE_LOOT_RARE,
			"a good table refused or read otherwise");
		CHECK(boss_read(BOSS_ENCOUNTER "prize = \"common\"\n") && beacon_keys.boss[0].prize_tier == ROYALE_LOOT_COMMON,
			"a common prize refused");
		CHECK(!glassed_reads_boss("\n[[boss]]\n" BOSS_ENCOUNTER BOSS_PRIZE "\n[[boss]]\n"
			"encounter = \"shaftB_wide\"\n" BOSS_PRIZE), "a second boss read");
		CHECK(!boss_read(BOSS_PRIZE), "a boss with no encounter read");
		CHECK(!boss_read(BOSS_ENCOUNTER), "a boss with no prize read");
		CHECK(!boss_read(BOSS_ENCOUNTER BOSS_PRIZE BOSS_PRIZE), "a prize given twice read");
		CHECK(!boss_read(BOSS_ENCOUNTER BOSS_PRIZE "count = 2\n"), "the boss's unknown key read");
		CHECK(!boss_read(BOSS_ENCOUNTER "prize = \"mythic\"\n"), "a prize of no tier read");
		CHECK(!boss_read(BOSS_ENCOUNTER "prize = 4\n"), "a prize past the tiers read");
		CHECK(!boss_read("encounter = \"downed\"\n" BOSS_PRIZE), "a boss on a squad's encounter read");
		CHECK(!boss_read("encounter = \"downed_marine\"\n" BOSS_PRIZE), "a boss on the Marines' encounter read");
		CHECK(!boss_read("encounter = \"valley-lid\"\n" BOSS_PRIZE), "a name with a dash read");
		CHECK(!boss_read("encounter = \"\"\n" BOSS_PRIZE), "an empty name read");
		CHECK(!boss_read("encounter = 14\n" BOSS_PRIZE), "an encounter of a number read");
		{
			static struct royale_map_config with;

			CHECK(royale_map_config_parse(b30_text(TRUE), &with) &&
				royale_map_config_parse(b30_before_boss(""), &config) && !memcmp(&with, &config, sizeof(config)),
				"the shipped boss changed the map config Royale's reader makes");
		}
		return 0;
	}
	/* Glassed's b30 before its boss hashes as it shipped with its Marines;
	the boss, and each of its keys, move its hash */
	CASE("boss-hash")
	{
		unsigned long plain;
		unsigned long one;

		CHECK(glassed_reads_boss(""), "Glassed's b30 before its boss refused");
		plain = royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys);
		CHECK(plain == GLASSED_B30_MARINES_HASH, "Glassed's b30 before its boss hashes to %08lx, not %08lx", plain,
			(unsigned long)GLASSED_B30_MARINES_HASH);
		CHECK(boss_read(BOSS_ENCOUNTER BOSS_PRIZE), "the boss refused");
		one = royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys);
		CHECK(one != plain, "the boss left out of the hash");
		CHECK(boss_read(BOSS_ENCOUNTER "prize = \"epic\"\n"), "another prize refused");
		CHECK(royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys) != one,
			"another prize hashes the same");
		CHECK(boss_read("encounter = \"shaftB_wide\"\n" BOSS_PRIZE), "another encounter refused");
		CHECK(royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys) != one,
			"another encounter hashes the same");
		return 0;
	}
	/* the sealed doors: on a blocked box, a glow on the sides by name (each
	once, at least one) and a line (1 to 23 printable letters, only with a
	glow), each key once, up to four boxes. Any other refuses the file; the
	shipped b30 draws the north tower box on the three sides a player reaches
	and no other box; Royale's reader skips them */
	CASE("doors")
	{
		CHECK(royale_map_config_parse_glassed(b30_text(TRUE), &beacon_config, &beacon_keys),
			"%s", "the shipped b30 refused");
		CHECK(beacon_keys.door_count == 1 && beacon_keys.doors[0].box == 0 &&
			!strcmp(beacon_keys.doors[0].line, "GULAG SEALED"), "the shipped door read as %d box %d \"%s\"",
			(int)beacon_keys.door_count, beacon_keys.doors[0].box, beacon_keys.doors[0].line);
		CHECK(beacon_keys.doors[0].sides == DOOR_SIDES, "the shipped door's sides read as %lx, not %lx (a side no "
			"player reaches drawn, or one a player reaches left dark)", (unsigned long)beacon_keys.doors[0].sides,
			(unsigned long)DOOR_SIDES);
		CHECK(beacon_keys.boss_count == 1 && beacon_keys.covenant_count == 5 && beacon_keys.marines_count == 1,
			"%s", "the shipped boss, squads and Marines read otherwise beside the door");
		CHECK(glassed_reads_doors("") && beacon_keys.door_count == 0, "the file without its door read with %d",
			(int)beacon_keys.door_count);
		CHECK(glassed_reads_doors("glow = [\"south\"]\n") && beacon_keys.door_count == 1 &&
			beacon_keys.doors[0].sides == FLAG(ROYALE_SIDE_SOUTH) && !beacon_keys.doors[0].line[0],
			"%s", "a glow alone refused or read otherwise");
		CHECK(glassed_reads_doors("sealed_line = \"A-Z 0-9 !?~\"\nglow = [\"east\", \"west\"]\n") &&
			!strcmp(beacon_keys.doors[0].line, "A-Z 0-9 !?~") &&
			beacon_keys.doors[0].sides == (FLAG(ROYALE_SIDE_EAST) | FLAG(ROYALE_SIDE_WEST)),
			"%s", "a line before its glow refused or read otherwise");
		CHECK(glassed_reads_doors("glow = [\"north\"]\nsealed_line = \"12345678901234567890123\"\n"),
			"%s", "a line of 23 refused");
		CHECK(!glassed_reads_doors("glow = [\"north\"]\nsealed_line = \"123456789012345678901234\"\n"),
			"%s", "a line of 24 read");
		CHECK(!glassed_reads_doors("glow = [\"north\"]\nsealed_line = \"GULAG SEALED, GO BACK, THE TUNNELS ARE SHUT\"\n"),
			"%s", "an over-long line read");
		CHECK(!glassed_reads_doors("glow = [\"north\"]\nsealed_line = \"\"\n"), "%s", "an empty line read");
		CHECK(!glassed_reads_doors("glow = [\"north\"]\nsealed_line = 7\n"), "%s", "a line of a number read");
		CHECK(!glassed_reads_doors("glow = [\"north\"]\nsealed_line = [\"GULAG\", \"SEALED\"]\n"), "%s",
			"a line of two strings read");
		CHECK(!glassed_reads_doors("glow = 1\n"), "%s", "a glow of a number read");
		CHECK(!glassed_reads_doors("glow = [1, 2]\n"), "%s", "a glow of numbers read");
		CHECK(!glassed_reads_doors("glow = [\"north\", 3]\n"), "%s", "a glow with a number among its sides read");
		CHECK(!glassed_reads_doors("glow = \"\"\n"), "%s", "a glow of no side read");
		CHECK(!glassed_reads_doors("glow = []\n"), "%s", "a glow of nothing read");
		CHECK(!glassed_reads_doors("glow = [\"up\"]\n"), "%s", "a glow on no side read");
		CHECK(!glassed_reads_doors("glow = [\"north\", \"north\"]\n"), "%s", "a side given twice read");
		CHECK(!glassed_reads_doors("glow = [\"north\"]\nglow = [\"east\"]\n"), "%s", "a glow given twice read");
		CHECK(!glassed_reads_doors("glow = [\"north\"]\nsealed_line = \"A\"\nsealed_line = \"B\"\n"), "%s",
			"a line given twice read");
		CHECK(!glassed_reads_doors("sealed_line = \"GULAG SEALED\"\n"), "%s", "a line with no glow read");
		CHECK(!glassed_reads_doors("glow = [\"north\"]\n\n[[blocked]]\nbounds_min = [0, 0, 0]\n"
			"bounds_max = [1, 1, 1]\nglow = [\"north\"]\n\n[[blocked]]\nbounds_min = [0, 0, 0]\n"
			"bounds_max = [1, 1, 1]\nglow = [\"north\"]\n\n[[blocked]]\nbounds_min = [0, 0, 0]\n"
			"bounds_max = [1, 1, 1]\nglow = [\"north\"]\n\n[[blocked]]\nbounds_min = [0, 0, 0]\n"
			"bounds_max = [1, 1, 1]\nglow = [\"north\"]\n"), "%s", "a fifth door read");
		CHECK(glassed_reads_doors("glow = [\"north\"]\n\n[[blocked]]\nbounds_min = [0, 0, 0]\n"
			"bounds_max = [1, 1, 1]\nglow = [\"west\"]\nsealed_line = \"SHUT\"\n") && beacon_keys.door_count == 2 &&
			beacon_keys.doors[1].box == 1 && beacon_keys.doors[1].sides == FLAG(ROYALE_SIDE_WEST) &&
			!strcmp(beacon_keys.doors[1].line, "SHUT"), "%s", "a second door refused or read otherwise");
		{
			static struct royale_map_config with;

			CHECK(royale_map_config_parse(b30_text(TRUE), &with) && glassed_reads_doors("") &&
				!memcmp(&with, &beacon_config, sizeof(with)), "%s",
				"the shipped door changed the map config Royale's reader makes");
		}
		return 0;
	}
	/* the sealed doors are each machine's own: Glassed's b30 hashes as it
	shipped with its boss, with its door or without, and another door's keys
	hash the same */
	/* the fire: one table at most, its eight keys each once and no other,
	each a number within its limits; Royale's reader skips it */
	CASE("fire")
	{
		static char const *const names[] = { "start_share", "full_seconds", "rise_seconds", "top_seconds", "top_share",
			"cool_seconds", "back_seconds", "back_share" };
		static char const *const lines[] = { FIRE_START, FIRE_FULL, FIRE_RISE, FIRE_TOP, FIRE_SHARE, FIRE_COOL, FIRE_BACK,
			FIRE_BACK_SHARE };
		static char const *const refused[][2] = {
			{ FIRE_START, "start_share = 0\n" }, { FIRE_START, "start_share = 1.01\n" },
			{ FIRE_FULL, "full_seconds = 0\n" }, { FIRE_RISE, "rise_seconds = 3.9\n" },
			{ FIRE_TOP, "top_seconds = 120.5\n" }, { FIRE_SHARE, "top_share = 0.9\n" },
			{ FIRE_SHARE, "top_share = 4.1\n" }, { FIRE_COOL, "cool_seconds = -1\n" },
			{ FIRE_COOL, "cool_seconds = 61\n" }, { FIRE_BACK, "back_seconds = -1\n" },
			{ FIRE_BACK, "back_seconds = 61\n" }, { FIRE_BACK_SHARE, "back_share = 0\n" },
			{ FIRE_BACK_SHARE, "back_share = 1.01\n" }, { FIRE_SHARE, "top_share = \"two\"\n" },
			{ FIRE_SHARE, "top_share = [2, 3]\n" } };
		struct royale_glassed_fire const *fire = &beacon_keys.fire;
		short index;

		CHECK(royale_map_config_parse_glassed(b30_text(TRUE), &beacon_config, &beacon_keys),
			"%s", "the shipped b30 refused");
		CHECK(beacon_keys.fire_count == 1 && fire->start_share == 0.5f && fire->full_seconds == 4.0f &&
			fire->rise_seconds == 10.0f && fire->top_seconds == 20.0f && fire->top_share == 2.0f &&
			fire->cool_seconds == 6.0f && fire->back_seconds == 10.0f && fire->back_share == 0.5f,
			"the shipped fire read as %d: %f %f %f %f %f %f %f %f", (int)beacon_keys.fire_count, fire->start_share,
			fire->full_seconds, fire->rise_seconds, fire->top_seconds, fire->top_share, fire->cool_seconds,
			fire->back_seconds, fire->back_share);
		CHECK(glassed_reads_before_fire("") && beacon_keys.fire_count == 0, "the file before its fire read with %d",
			(int)beacon_keys.fire_count);
		CHECK(fire_reads(FIRE_KEYS), "%s", "the shipped keys refused");
		CHECK(!fire_reads_with(FIRE_TOP, "top_seconds = 9\n"), "%s", "a top before the rise read");
		CHECK(fire_reads("start_share = 1\nfull_seconds = 120\nrise_seconds = 120\ntop_seconds = 120\n"
			"top_share = 1\ncool_seconds = 0\nback_seconds = 0\nback_share = 1\n") == FALSE,
			"%s", "a top no later than the rise read");
		CHECK(fire_reads("start_share = 1\nfull_seconds = 119\nrise_seconds = 119\ntop_seconds = 120\n"
			"top_share = 4\ncool_seconds = 60\nback_seconds = 60\nback_share = 1\n"), "%s", "the limits refused");
		for (index = 0; index < (short)NUMBEROF(lines); index++)
		{
			CHECK(!fire_reads_with(lines[index], ""), "a fire with no %s read", names[index]);
		}
		for (index = 0; index < (short)NUMBEROF(refused); index++)
		{
			CHECK(!fire_reads_with(refused[index][0], refused[index][1]), "read with %s", refused[index][1]);
		}
		CHECK(!fire_reads(FIRE_KEYS FIRE_COOL), "%s", "a key given twice read");
		CHECK(!fire_reads(FIRE_KEYS "heat = 1\n"), "%s", "the fire's unknown key read");
		CHECK(!glassed_reads_before_fire("\n[fire]\n" FIRE_KEYS "\n[fire]\n"), "%s", "a second table read");
		{
			static struct royale_map_config with;

			CHECK(royale_map_config_parse(b30_text(TRUE), &with) &&
				royale_map_config_parse(b30_before_fire(""), &config) && !memcmp(&with, &config, sizeof(config)),
				"%s", "the shipped fire changed the map config Royale's reader makes");
		}
		return 0;
	}
	/* Glassed's b30 before its fire hashes as it shipped with its boss; the
	shipped file has its own number, and any one of its numbers moves it */
	CASE("fire-hash")
	{
		unsigned long plain;
		unsigned long shipped;

		CHECK(glassed_reads_before_fire(""), "%s", "Glassed's b30 before its fire refused");
		plain = royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys);
		CHECK(plain == GLASSED_B30_BOSS_HASH, "Glassed's b30 before its fire hashes to %08lx, not %08lx", plain,
			(unsigned long)GLASSED_B30_BOSS_HASH);
		CHECK(royale_map_config_parse_glassed(b30_text(TRUE), &beacon_config, &beacon_keys),
			"%s", "the shipped b30 refused");
		shipped = royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys);
		CHECK(shipped != plain, "%s", "the fire left out of the hash");
		CHECK(shipped == GLASSED_B30_FIRE_HASH, "Glassed's b30 hashes to %08lx, not %08lx", shipped,
			(unsigned long)GLASSED_B30_FIRE_HASH);
		CHECK(fire_reads_with(FIRE_BACK_SHARE, "back_share = 0.75\n"), "%s", "another share refused");
		CHECK(royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys) != shipped,
			"%s", "another share hashes the same");
		return 0;
	}
	/* the shipped fire never makes a creep or surge before the last harder than
	the last: the stage before the last, the fire at its most, does no more
	than the last */
	CASE("fire-shipped-order")
	{
		struct royale_beam_stage const *last;

		CHECK(royale_map_config_parse_glassed(b30_text(TRUE), &beacon_config, &beacon_keys) &&
			beacon_config.beam_stage_count > 1, "%s", "the shipped b30 refused");
		last = &beacon_config.beam_stages[beacon_config.beam_stage_count - 1];
		CHECK(last[-1].damage_per_second * beacon_keys.fire.top_share <= last->damage_per_second,
			"the fire rises to %f a second before the last surge's %f",
			last[-1].damage_per_second * beacon_keys.fire.top_share, last->damage_per_second);
		return 0;
	}
	/* the gulag's waits: two lists of 1 to 8 numbers over 0, none larger than
	the one before, and a number over 0; a file with none reads still; no hash
	moves with them */
	CASE("gulag-waits")
	{
		static char const *const refused[][2] = {
			{ "gulag_wait_seconds = [45, 46]", "a rising list read" },
			{ "gulag_alone_seconds = [10, 10, 11]", "a rising list read" },
			{ "gulag_wait_seconds = [45, 0]", "a wait of 0 read" },
			{ "gulag_alone_seconds = [-1]", "a wait below 0 read" },
			{ "gulag_closed_wait_seconds = 0", "a closed wait of 0 read" },
			{ "gulag_wait_seconds = [9, 8, 7, 6, 5, 4, 3, 2, 1]", "nine numbers read" },
			{ "gulag_wait_seconds = []", "a list of nothing read" },
			{ "gulag_wait_seconds = \"long\"", "a word read" },
			{ "gulag_closed_wait_seconds = [5, 5]", "a closed wait of two numbers read" } };
		static char line[256];
		short index;

		CHECK(royale_map_config_parse_glassed(b30_text(TRUE), &beacon_config, &beacon_keys),
			"%s", "the shipped b30 refused");
		CHECK(beacon_keys.gulag_wait_count == 3 && beacon_keys.gulag_wait_seconds[0] == 45.0f &&
			beacon_keys.gulag_wait_seconds[1] == 35.0f && beacon_keys.gulag_wait_seconds[2] == 25.0f,
			"%s", "the shipped longest waits read otherwise");
		CHECK(beacon_keys.gulag_alone_count == 3 && beacon_keys.gulag_alone_seconds[0] == 20.0f &&
			beacon_keys.gulag_alone_seconds[1] == 15.0f && beacon_keys.gulag_alone_seconds[2] == 10.0f &&
			beacon_keys.gulag_closed_wait_seconds == 5.0f, "%s", "the shipped empty room's waits read otherwise");
		CHECK(royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys) == GLASSED_B30_FIRE_HASH,
			"%s", "the gulag's waits hashed");
		CHECK(royale_map_config_parse_glassed(good, &beacon_config, &beacon_keys) && beacon_keys.gulag_wait_count == 0 &&
			beacon_keys.gulag_alone_count == 0 && beacon_keys.gulag_closed_wait_seconds == 0.0f,
			"%s", "a file with no waits refused or read otherwise");
		CHECK(glassed_reads_with(good, "map = \"b30\"", "gulag_wait_seconds = [8, 8, 7, 6, 5, 4, 3, 2]\nmap = \"b30\""),
			"%s", "eight numbers refused");
		for (index = 0; index < (short)NUMBEROF(refused); index++)
		{
			snprintf(line, sizeof(line), "%s\nmap = \"b30\"", refused[index][0]);
			CHECK(!glassed_reads_with(good, "map = \"b30\"", line), "%s", refused[index][1]);
		}
		return 0;
	}
	CASE("doors-hash")
	{
		unsigned long shipped;

		CHECK(royale_map_config_parse_glassed(b30_text(TRUE), &beacon_config, &beacon_keys) &&
			beacon_keys.door_count == 1, "%s", "the shipped b30 refused, or read with no door");
		shipped = royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys);
		CHECK(shipped == GLASSED_B30_FIRE_HASH, "Glassed's b30 with its door hashes to %08lx, not %08lx", shipped,
			(unsigned long)GLASSED_B30_FIRE_HASH);
		CHECK(glassed_reads_doors("") && royale_glassed_config_hash(royale_map_config_hash(&beacon_config),
			&beacon_keys) == shipped, "%s", "Glassed's b30 without its door hashes otherwise");
		CHECK(glassed_reads_doors("glow = [\"south\"]\nsealed_line = \"GULAG SHUT\"\n") &&
			royale_glassed_config_hash(royale_map_config_hash(&beacon_config), &beacon_keys) == shipped,
			"%s", "another door hashes otherwise");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
