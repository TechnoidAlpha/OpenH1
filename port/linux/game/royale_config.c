/*
ROYALE_CONFIG.C

A Royale map's config (royale.h's struct royale_map_config), from
port/assets/royale/<map>.toml (a Glassed game's from its own,
port/assets/glassed/<map>.toml): built into the game (royale_maps.inc,
written by tools/royale_maps.py from those files), or for fast iteration (a
network test's run alone) read from the file HALO_ROYALE_MAP_CONFIG names.

The files are a small part of TOML: comments (#), key = value lines, [table]
and [[array of tables]] headers; a value is a number, a "string", or an
array of numbers or strings ([1.5, 2, -3], ["north", "east"]). A point is
[x, y, z] in world units.

	map = "b30"
	structure_bsp = 0
	drop_height = 40.0
	bounds_min = [-50, -60, -10]
	bounds_max = [80, 70, 40]
	beam_sides = ["north", "east", "south", "west"]

	[[flight_path]]
	start = [x, y, z]
	end = [x, y, z]
	speed = 6.0

	[[beam_stage]]
	delay = 60          # seconds' wait before it moves
	start = 0.0         # fractions of the map's length from the beam's side
	end = 0.25
	duration = 45       # seconds
	damage_per_second = 0.1

	[[loot]]
	position = [x, y, z]
	tier = "common"     # common, rare, epic, legendary (or 0-3)

	[[pod]]
	position = [x, y, z]

	[gulag]
	bounds_min = [x, y, z]
	bounds_max = [x, y, z]
	spawn_a = [x, y, z]
	spawn_b = [x, y, z]
	facing_a = 0.0      # radians
	facing_b = 3.14

	[[blocked]]
	bounds_min = [x, y, z]
	bounds_max = [x, y, z]

An unknown key or table is skipped (a newer file read by an older build); a
line that does not parse fails the whole file.

Glassed's file has keys of its own at its root (royale.h's struct
royale_glassed_config, read beside the map config only for a Glassed game:
Royale's reader skips them, so Royale's config and its hash stay as they
are):

	beam_shape = "ring"           # "line" (Royale's) or "ring"
	beam_ring_distance = 45.0     # the beam's point this far beyond the bounds
	surge_stages = [1, 3, 5, 7]   # the beam stages (from 0) that are surges
	gulag_closes_at_surge = 3     # the gulag takes no one once this surge starts
	land_min = [-80.5, -80.0]     # the land's box (x, y): the ring's reach runs from
	land_max = [102.5, 76.5]      #   its nearest edge to its farthest corner
	land_corners = [127.5, 113.5, 135.0, 116.0]  # its corners cut: the most x + y,
	                              #   -x + y, -x - y and x - y on the land
	surge_warning_seconds = 45    # the MOVE warning this long before a surge
	gulag_wait_seconds = [45, 35, 25]   # the gulag's longest wait for one with
	gulag_alone_seconds = [20, 15, 10]  #   nobody to fight, and in an empty one,
	gulag_closed_wait_seconds = 5       #   by surges started, and once closed:
	                              #   1 to 8 numbers over 0, none larger than
	                              #   the one before (not in the hash)

	[[beacon]]                    # up to eight, each inside the play bounds
	position = [x, y, z]          #   (Royale's reader skips them too)

	[[vehicle]]                   # a vehicle's spot: up to sixteen, each inside
	kind = "warthog"              #   the play bounds and outside the gulag's and
	position = [x, y, z]          #   every blocked box; the kinds it may hold,
	yaw = 2.50                    #   "warthog", "ghost" or ["warthog", "ghost"];
	                              #   exactly these three keys, each once (the
	                              #   yaw in radians, -pi to pi)

	[[covenant]]                  # a squad of the Covenant: up to sixteen, each
	encounter = "beach_crack"     #   one of the level's encounters by name (up to
	loot = [x, y, z]              #   31 letters, digits and _, each listed once)
	                              #   and the loot spot it guards, one of the
	                              #   file's [[loot]] spots; exactly these two
	                              #   keys, each once

	[[marines]]                   # a group of Marines: one at most, one of the
	encounter = "downed_marine"   #   level's encounters by name (as a squad's,
	covenant = "downed"           #   and none of them), the squad of the file's
	start_radius = 40.0           #   [[covenant]] it fights, how near (world
	ai_damage = 0.25              #   units, over 0 and up to 200) a player on
	                              #   the ground counts as near that fight, and
	                              #   the share (0 to 1) of its damage an AI's
	                              #   hit on the other side does then; exactly
	                              #   these four keys, each once

	[[boss]]                      # the boss: one at most, one of the level's
	encounter = "valley_lid"      #   encounters by name (as a squad's, and no
	prize = "legendary"           #   squad's or the Marines'), and the tier of
	                              #   the loot item placed at its body when all
	                              #   its units are dead (as a loot spot's);
	                              #   exactly these two keys, each once

	[fire]                        # the fire on a player: one table at most,
	start_share = 0.5             #   the share of the stage's damage at the
	full_seconds = 4.0            #   first moment inside (over 0, up to 1),
	rise_seconds = 10.0           #   when it is all of it (over 0), when it
	top_seconds = 20.0            #   rises again (not before that), when it
	top_share = 2.0               #   is the most (after that, up to 120) and
	cool_seconds = 6.0            #   what the most is (1 to 4), how long
	back_seconds = 10.0           #   outside before it cools (0 to 60), and
	back_share = 0.5              #   after a return how long (0 to 60) at
	                              #   what share (over 0, up to 1); exactly
	                              #   these eight keys, each once

	[[blocked]]                   # (Glassed's keys on a blocked box: Royale's
	glow = ["west", "north"]      #   reader skips them) the box drawn as a
	sealed_line = "GULAG SEALED"  #   sealed door: a glow on these sides
	                              #   ("north" +y, "east" +x, "south" -y, "west"
	                              #   -x; each once, at least one), and the line
	                              #   a player standing at one sees (1 to 23
	                              #   printable letters; only with a glow); each
	                              #   key once, up to four boxes. Each
	                              #   machine's own: not in the hash
*/

#include "cseries.h"
#include "royale.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void platform_log(char const *format, ...);

/* the built-in configs: { map name, text }, Royale's and Glassed's */
#include "royale_maps.inc"

#define ROYALE_CONFIG_MAXIMUM_VALUES 8
/* the largest number a config takes (world units, seconds): a bigger one,
or an infinity or a NaN, is a broken file */
#define ROYALE_CONFIG_MAXIMUM_MAGNITUDE 1.0e6
/* a scenario's structure BSPs (scenario.h's 32) */
#define ROYALE_CONFIG_MAXIMUM_STRUCTURE_BSPS 32
/* (Glassed's vehicles) a yaw's reach either way: pi (radians, not degrees) */
#define ROYALE_CONFIG_VEHICLE_YAW_LIMIT 3.14159265f

enum
{
	_section_root = 0,
	_section_flight_path,
	_section_beam_stage,
	_section_loot,
	_section_pod,
	_section_gulag,
	_section_blocked,
	_section_unknown,
	/* (Glassed's, read only with its keys) */
	_section_beacon,
	_section_vehicle,
	_section_covenant,
	_section_marines,
	_section_boss,
	_section_fire
};

/* (Glassed's) a vehicle's keys, a flag each: each once, and no other */
enum
{
	_vehicle_key_kind = 0,
	_vehicle_key_position,
	_vehicle_key_yaw
};

/* (Glassed's) a Covenant squad's keys, a flag each: each once, and no other */
enum
{
	_covenant_key_encounter = 0,
	_covenant_key_loot
};

/* (Glassed's) the Marines' keys, a flag each: each once, and no other */
enum
{
	_marines_key_encounter = 0,
	_marines_key_covenant,
	_marines_key_start_radius,
	_marines_key_ai_damage,
	NUMBER_OF_MARINES_KEYS
};

/* (Glassed's) the boss's keys, a flag each: each once, and no other */
enum
{
	_boss_key_encounter = 0,
	_boss_key_prize,
	NUMBER_OF_BOSS_KEYS
};

/* (Glassed's) the fire's keys, a flag each: each once, and no other (struct
royale_glassed_fire's order) */
enum
{
	_fire_key_start_share = 0,
	_fire_key_full_seconds,
	_fire_key_rise_seconds,
	_fire_key_top_seconds,
	_fire_key_top_share,
	_fire_key_cool_seconds,
	_fire_key_back_seconds,
	_fire_key_back_share,
	NUMBER_OF_FIRE_KEYS
};

/* (Glassed's) a sealed door's keys, a flag each: each once */
enum
{
	_door_key_glow = 0,
	_door_key_line
};

/* (Glassed's) the boss's count sits straight after the Marines', with no
gap, so a file with no boss hashes over the bytes it did before */
typedef char royale_config_boss_after_marines[offsetof(struct royale_glassed_config, boss_count) ==
	offsetof(struct royale_glassed_config, marines) + sizeof(((struct royale_glassed_config *)0)->marines) ? 1 : -1];
/* (Glassed's) the fire's count starts where the boss's padding ends, so a
file with no [fire] table hashes over the bytes it did before */
typedef char royale_config_fire_after_boss[offsetof(struct royale_glassed_config, fire_count) ==
	((offsetof(struct royale_glassed_config, boss) + sizeof(((struct royale_glassed_config *)0)->boss) +
		sizeof(long) - 1) & ~(sizeof(long) - 1)) ? 1 : -1];

/* (Glassed's) the longest the fire may take to reach the most, and to cool or
to let a returned player off, seconds; and the most it may rise to */
#define ROYALE_CONFIG_FIRE_TOP_LIMIT 120.0f
#define ROYALE_CONFIG_FIRE_WAIT_LIMIT 60.0f
#define ROYALE_CONFIG_FIRE_SHARE_LIMIT 4.0f

/* (Glassed's) the farthest a fight's start may reach, world units */
#define ROYALE_CONFIG_MARINES_RADIUS_LIMIT 200.0f

struct royale_config_value
{
	short count;
	boolean is_string;
	real numbers[ROYALE_CONFIG_MAXIMUM_VALUES];
	char strings[ROYALE_CONFIG_MAXIMUM_VALUES][32];
};

static char const *royale_config_skip_space(
	char const *text)
{
	while (*text == ' ' || *text == '\t' || *text == '\r')
		text++;
	return text;
}

/* one scalar: a number or a "string" */
static char const *royale_config_scalar(
	char const *text,
	struct royale_config_value *value)
{
	text = royale_config_skip_space(text);
	if (value->count >= ROYALE_CONFIG_MAXIMUM_VALUES)
		return NULL;
	if (*text == '"')
	{
		short length = 0;

		text++;
		while (*text && *text != '"' && *text != '\n')
		{
			if (length < (short)sizeof(value->strings[0]) - 1)
				value->strings[value->count][length++] = *text;
			text++;
		}
		if (*text != '"')
			return NULL;
		value->strings[value->count][length] = 0;
		value->is_string = TRUE;
		value->count++;
		return text + 1;
	}
	else
	{
		char *end;
		double number = strtod(text, &end);

		/* (not number - number == 0: an infinity or a NaN; nor one too large
		for a real) */
		if (end == text || number - number != 0.0 || number > ROYALE_CONFIG_MAXIMUM_MAGNITUDE ||
			number < -ROYALE_CONFIG_MAXIMUM_MAGNITUDE)
		{
			return NULL;
		}
		value->numbers[value->count++] = (real)number;
		return end;
	}
}

static char const *royale_config_value_parse(
	char const *text,
	struct royale_config_value *value)
{
	csmemset(value, 0, sizeof(*value));
	text = royale_config_skip_space(text);
	if (*text != '[')
		return royale_config_scalar(text, value);
	text++;
	for (;;)
	{
		text = royale_config_skip_space(text);
		if (*text == ']')
			return text + 1;
		text = royale_config_scalar(text, value);
		if (!text)
			return NULL;
		text = royale_config_skip_space(text);
		if (*text == ',')
			text++;
		else if (*text != ']')
			return NULL;
	}
}

static boolean royale_config_point(
	struct royale_config_value const *value,
	real_point3d *point)
{
	if (value->is_string || value->count != 3)
		return FALSE;
	point->x = value->numbers[0];
	point->y = value->numbers[1];
	point->z = value->numbers[2];
	return TRUE;
}

static boolean royale_config_number(
	struct royale_config_value const *value,
	real *number)
{
	if (value->is_string || value->count != 1)
		return FALSE;
	*number = value->numbers[0];
	return TRUE;
}

static short royale_config_side(
	char const *name)
{
	static char const *const names[NUMBER_OF_ROYALE_SIDES] = { "north", "east", "south", "west" };
	short side;

	for (side = 0; side < NUMBER_OF_ROYALE_SIDES; side++)
	{
		if (!strcmp(name, names[side]))
			return side;
	}
	return NONE;
}

static short royale_config_tier(
	struct royale_config_value const *value)
{
	static char const *const names[NUMBER_OF_ROYALE_LOOT_TIERS] = { "common", "rare", "epic", "legendary" };
	short tier;

	if (value->count != 1)
		return NONE;
	if (!value->is_string)
	{
		tier = (short)value->numbers[0];
		return tier >= 0 && tier < NUMBER_OF_ROYALE_LOOT_TIERS ? tier : NONE;
	}
	for (tier = 0; tier < NUMBER_OF_ROYALE_LOOT_TIERS; tier++)
	{
		if (!strcmp(value->strings[0], names[tier]))
			return tier;
	}
	return NONE;
}

/* a key's value into the config: FALSE if it is the wrong kind */
static boolean royale_config_set(
	struct royale_map_config *config,
	short section,
	char const *key,
	struct royale_config_value const *value)
{
	real number;

	switch (section)
	{
	case _section_root:
		if (!strcmp(key, "map"))
		{
			if (!value->is_string || value->count != 1)
				return FALSE;
			strncpy(config->map_name, value->strings[0], sizeof(config->map_name) - 1);
			return TRUE;
		}
		if (!strcmp(key, "structure_bsp"))
		{
			/* (a whole BSP index the scenario can have) */
			if (!royale_config_number(value, &number) || number != (real)(short)number || number < 0.0f ||
				number >= ROYALE_CONFIG_MAXIMUM_STRUCTURE_BSPS)
			{
				return FALSE;
			}
			config->structure_bsp = (short)number;
			return TRUE;
		}
		if (!strcmp(key, "drop_height"))
			return royale_config_number(value, &config->drop_height);
		if (!strcmp(key, "bounds_min"))
			return royale_config_point(value, &config->bounds.minimum);
		if (!strcmp(key, "bounds_max"))
			return royale_config_point(value, &config->bounds.maximum);
		if (!strcmp(key, "beam_sides"))
		{
			short index;

			if (!value->is_string)
				return FALSE;
			config->beam_sides = 0;
			for (index = 0; index < value->count; index++)
			{
				short side = royale_config_side(value->strings[index]);

				if (side == NONE)
					return FALSE;
				config->beam_sides |= FLAG(side);
			}
			return TRUE;
		}
		return TRUE;
	case _section_flight_path:
	{
		struct royale_flight_path *path = &config->flight_paths[config->flight_path_count - 1];

		if (!strcmp(key, "start"))
			return royale_config_point(value, &path->start);
		if (!strcmp(key, "end"))
			return royale_config_point(value, &path->end);
		/* (a speed given is one: none, and the insertion picks its own) */
		if (!strcmp(key, "speed"))
			return royale_config_number(value, &path->speed) && path->speed > 0.0f;
		return TRUE;
	}
	case _section_beam_stage:
	{
		struct royale_beam_stage *stage = &config->beam_stages[config->beam_stage_count - 1];

		if (!strcmp(key, "delay"))
			return royale_config_number(value, &stage->delay);
		if (!strcmp(key, "start"))
			return royale_config_number(value, &stage->start);
		if (!strcmp(key, "end"))
			return royale_config_number(value, &stage->end);
		if (!strcmp(key, "duration"))
			return royale_config_number(value, &stage->duration);
		if (!strcmp(key, "damage_per_second"))
			return royale_config_number(value, &stage->damage_per_second);
		return TRUE;
	}
	case _section_loot:
	{
		struct royale_loot_spot *spot = &config->loot_spots[config->loot_spot_count - 1];

		if (!strcmp(key, "position"))
			return royale_config_point(value, &spot->position);
		if (!strcmp(key, "tier"))
		{
			spot->tier = royale_config_tier(value);
			return spot->tier != NONE;
		}
		return TRUE;
	}
	case _section_pod:
		if (!strcmp(key, "position"))
			return royale_config_point(value, &config->pod_spots[config->pod_spot_count - 1]);
		return TRUE;
	case _section_gulag:
		if (!strcmp(key, "bounds_min"))
			return royale_config_point(value, &config->gulag.bounds.minimum);
		if (!strcmp(key, "bounds_max"))
			return royale_config_point(value, &config->gulag.bounds.maximum);
		if (!strcmp(key, "spawn_a"))
			return royale_config_point(value, &config->gulag.spawn[0]);
		if (!strcmp(key, "spawn_b"))
			return royale_config_point(value, &config->gulag.spawn[1]);
		if (!strcmp(key, "facing_a"))
			return royale_config_number(value, &config->gulag.spawn_facing[0]);
		if (!strcmp(key, "facing_b"))
			return royale_config_number(value, &config->gulag.spawn_facing[1]);
		return TRUE;
	case _section_blocked:
	{
		struct royale_blocked_entrance *blocked = &config->blocked_entrances[config->blocked_entrance_count - 1];

		if (!strcmp(key, "bounds_min"))
			return royale_config_point(value, &blocked->bounds.minimum);
		if (!strcmp(key, "bounds_max"))
			return royale_config_point(value, &blocked->bounds.maximum);
		return TRUE;
	}
	}
	return TRUE;
}

/* Glassed's keys (the root's): Royale's reader skips them */
static boolean royale_config_glassed_key(
	char const *key)
{
	return !strcmp(key, "beam_shape") || !strcmp(key, "beam_ring_distance") || !strcmp(key, "surge_stages") ||
		!strcmp(key, "gulag_closes_at_surge") || !strcmp(key, "land_min") || !strcmp(key, "land_max") ||
		!strcmp(key, "land_corners") || !strcmp(key, "surge_warning_seconds") || !strcmp(key, "gulag_wait_seconds") ||
		!strcmp(key, "gulag_alone_seconds") || !strcmp(key, "gulag_closed_wait_seconds");
}

/* count numbers into values: FALSE if it is not that many */
static boolean royale_config_numbers(
	struct royale_config_value const *value,
	short count,
	real *values)
{
	short index;

	if (value->is_string || value->count != count)
		return FALSE;
	for (index = 0; index < count; index++)
		values[index] = value->numbers[index];
	return TRUE;
}

/* (Glassed's) a list of the gulag's waits: at least one number, each over 0
and no larger than the one before */
static boolean royale_config_waits(
	struct royale_config_value const *value,
	real *seconds,
	short *count)
{
	short index;

	if (value->is_string || value->count < 1 || value->count > ROYALE_GLASSED_MAXIMUM_GULAG_WAITS)
		return FALSE;
	for (index = 0; index < value->count; index++)
	{
		if (!(value->numbers[index] > 0.0f))
			return FALSE;
		if (index > 0 && value->numbers[index] > value->numbers[index - 1])
			return FALSE;
		seconds[index] = value->numbers[index];
	}
	*count = value->count;
	return TRUE;
}

/* a Glassed key's value: FALSE if it is the wrong kind */
static boolean royale_config_set_glassed(
	struct royale_glassed_config *glassed,
	char const *key,
	struct royale_config_value const *value)
{
	real number;
	short index;

	if (!strcmp(key, "beam_shape"))
	{
		if (!value->is_string || value->count != 1)
			return FALSE;
		if (!strcmp(value->strings[0], "line"))
			glassed->beam_shape = ROYALE_BEAM_LINE;
		else if (!strcmp(value->strings[0], "ring"))
			glassed->beam_shape = ROYALE_BEAM_RING;
		else
			return FALSE;
		return TRUE;
	}
	if (!strcmp(key, "beam_ring_distance"))
		return royale_config_number(value, &glassed->ring_distance) && glassed->ring_distance > 0.0f;
	if (!strcmp(key, "surge_stages"))
	{
		/* (whole stage numbers the stages can have) */
		if (value->is_string)
			return FALSE;
		glassed->surge_stages = 0;
		for (index = 0; index < value->count; index++)
		{
			number = value->numbers[index];
			if (number < 0.0f || number >= ROYALE_MAXIMUM_BEAM_STAGES || number != (real)(short)number)
				return FALSE;
			glassed->surge_stages |= FLAG((short)number);
		}
		return TRUE;
	}
	if (!strcmp(key, "gulag_closes_at_surge"))
	{
		/* (a whole surge number, 0 for never) */
		if (!royale_config_number(value, &number) || number < 0.0f || number > ROYALE_MAXIMUM_BEAM_STAGES ||
			number != (real)(short)number)
		{
			return FALSE;
		}
		glassed->gulag_closes_at_surge = (short)number;
		return TRUE;
	}
	if (!strcmp(key, "land_min"))
		return royale_config_numbers(value, 2, glassed->land_minimum);
	if (!strcmp(key, "land_max"))
		return royale_config_numbers(value, 2, glassed->land_maximum);
	if (!strcmp(key, "land_corners"))
		return royale_config_numbers(value, 4, glassed->land_corners);
	if (!strcmp(key, "surge_warning_seconds"))
		return royale_config_number(value, &glassed->surge_warning_seconds) && glassed->surge_warning_seconds > 0.0f;
	if (!strcmp(key, "gulag_wait_seconds"))
		return royale_config_waits(value, glassed->gulag_wait_seconds, &glassed->gulag_wait_count);
	if (!strcmp(key, "gulag_alone_seconds"))
		return royale_config_waits(value, glassed->gulag_alone_seconds, &glassed->gulag_alone_count);
	if (!strcmp(key, "gulag_closed_wait_seconds"))
		return royale_config_number(value, &glassed->gulag_closed_wait_seconds) && glassed->gulag_closed_wait_seconds > 0.0f;
	return TRUE;
}

/* (Glassed's) a vehicle's key: its flag, NONE for a key it has not */
static short royale_config_vehicle_key(
	char const *key)
{
	if (!strcmp(key, "kind"))
		return _vehicle_key_kind;
	if (!strcmp(key, "position"))
		return _vehicle_key_position;
	if (!strcmp(key, "yaw"))
		return _vehicle_key_yaw;
	return NONE;
}

/* (Glassed's) a spot's kinds by name, a flag each (enum
royale_glassed_vehicle_kind's order): a name it knows, or a list of them,
each once; never a number */
static boolean royale_config_vehicle_kinds(
	struct royale_config_value const *value,
	short *kinds)
{
	static char const *const names[] = { "warthog", "ghost" };
	short flags = 0;
	short index;

	if (!value->is_string)
		return FALSE;
	for (index = 0; index < value->count; index++)
	{
		short kind;

		for (kind = 0; kind < (short)NUMBEROF(names); kind++)
		{
			if (!strcmp(value->strings[index], names[kind]))
				break;
		}
		if (kind == (short)NUMBEROF(names))
			return FALSE;
		if (TEST_FLAG(flags, kind))
			return FALSE;
		flags |= FLAG(kind);
	}
	*kinds = flags;
	return TRUE;
}

/* (Glassed's) a vehicle's key's value: FALSE if it is the wrong kind */
static boolean royale_config_set_vehicle(
	struct royale_glassed_vehicle *vehicle,
	short key,
	struct royale_config_value const *value)
{
	switch (key)
	{
	case _vehicle_key_kind:
		return royale_config_vehicle_kinds(value, &vehicle->kinds);
	case _vehicle_key_position:
		return royale_config_point(value, &vehicle->position);
	case _vehicle_key_yaw:
		return royale_config_number(value, &vehicle->yaw) && vehicle->yaw >= -ROYALE_CONFIG_VEHICLE_YAW_LIMIT &&
			vehicle->yaw <= ROYALE_CONFIG_VEHICLE_YAW_LIMIT;
	}
	return FALSE;
}

/* (Glassed's) a Covenant squad's key and its value: FALSE for a key it has
not, a key given twice, or a value of the wrong kind (the encounter's name
letters, digits and _, at least one; a longer one than 31 is cut to 31 as
every string of the file) */
static boolean royale_config_set_covenant(
	struct royale_glassed_covenant *covenant,
	char const *key,
	short *keys,
	struct royale_config_value const *value)
{
	short bit = !strcmp(key, "encounter") ? _covenant_key_encounter : !strcmp(key, "loot") ? _covenant_key_loot : NONE;

	if (bit == NONE || TEST_FLAG(*keys, bit))
		return FALSE;
	*keys |= FLAG(bit);
	if (bit == _covenant_key_loot)
		return royale_config_point(value, &covenant->loot);
	{
		char const *name = value->strings[0];
		short length;

		if (!value->is_string || value->count != 1 || !name[0])
			return FALSE;
		for (length = 0; name[length]; length++)
		{
			char character = name[length];

			if (!((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
				(character >= '0' && character <= '9') || character == '_'))
			{
				return FALSE;
			}
			covenant->encounter[length] = character;
		}
		covenant->encounter[length] = 0;
		return TRUE;
	}
}

/* (Glassed's) the Marines' key and its value: FALSE for a key they have
not, a key given twice, or a value of the wrong kind (a name as a Covenant
squad's; the radius over 0 and up to 200, the damage's share 0 to 1) */
static boolean royale_config_set_marines(
	struct royale_glassed_marines *marines,
	char const *key,
	short *keys,
	struct royale_config_value const *value)
{
	short bit = !strcmp(key, "encounter") ? _marines_key_encounter : !strcmp(key, "covenant") ? _marines_key_covenant :
		!strcmp(key, "start_radius") ? _marines_key_start_radius : !strcmp(key, "ai_damage") ? _marines_key_ai_damage :
		NONE;
	char *name;
	short length;

	if (bit == NONE || (*keys & FLAG(bit)) != 0)
		return FALSE;
	*keys |= FLAG(bit);
	if (bit == _marines_key_start_radius)
	{
		return royale_config_number(value, &marines->start_radius) && marines->start_radius > 0.0f &&
			marines->start_radius <= ROYALE_CONFIG_MARINES_RADIUS_LIMIT;
	}
	if (bit == _marines_key_ai_damage)
		return royale_config_number(value, &marines->ai_damage) && marines->ai_damage >= 0.0f && marines->ai_damage <= 1.0f;
	name = bit == _marines_key_encounter ? marines->encounter : marines->covenant;
	if (!value->is_string || value->count != 1 || !value->strings[0][0])
		return FALSE;
	for (length = 0; value->strings[0][length]; length++)
	{
		char character = value->strings[0][length];

		if (character != '_' && !(character >= 'a' && character <= 'z') && !(character >= 'A' && character <= 'Z') &&
			!(character >= '0' && character <= '9'))
		{
			return FALSE;
		}
		name[length] = character;
	}
	name[length] = 0;
	return TRUE;
}

/* (Glassed's) the boss's key and its value: FALSE for a key it has not, a
key given twice, or a value of the wrong kind (a name as a Covenant squad's,
a tier as a loot spot's) */
static boolean royale_config_set_boss(
	struct royale_glassed_boss *boss,
	char const *key,
	short *keys,
	struct royale_config_value const *value)
{
	short bit = !strcmp(key, "encounter") ? _boss_key_encounter : !strcmp(key, "prize") ? _boss_key_prize : NONE;
	short length;

	if (bit == NONE || (*keys & FLAG(bit)) != 0)
		return FALSE;
	*keys |= FLAG(bit);
	if (bit == _boss_key_prize)
	{
		boss->prize_tier = royale_config_tier(value);
		return boss->prize_tier != NONE;
	}
	if (!value->is_string || value->count != 1 || !value->strings[0][0])
		return FALSE;
	for (length = 0; value->strings[0][length]; length++)
	{
		char character = value->strings[0][length];

		if (character != '_' && !(character >= 'a' && character <= 'z') && !(character >= 'A' && character <= 'Z') &&
			!(character >= '0' && character <= '9'))
		{
			return FALSE;
		}
		boss->encounter[length] = character;
	}
	boss->encounter[length] = 0;
	return TRUE;
}

/* (Glassed's) the fire's key and its value: FALSE for a key it has not, a
key given twice, or a value that is not a number (its limits are
royale_config_glassed_valid's) */
static boolean royale_config_set_fire(
	struct royale_glassed_fire *fire,
	char const *key,
	short *keys,
	struct royale_config_value const *value)
{
	static char const *const names[NUMBER_OF_FIRE_KEYS] = { "start_share", "full_seconds", "rise_seconds",
		"top_seconds", "top_share", "cool_seconds", "back_seconds", "back_share" };
	real *const numbers[NUMBER_OF_FIRE_KEYS] = { &fire->start_share, &fire->full_seconds, &fire->rise_seconds,
		&fire->top_seconds, &fire->top_share, &fire->cool_seconds, &fire->back_seconds, &fire->back_share };
	short bit;

	for (bit = 0; bit < NUMBER_OF_FIRE_KEYS; bit++)
	{
		if (!strcmp(key, names[bit]))
			break;
	}
	if (bit == NUMBER_OF_FIRE_KEYS || TEST_FLAG(*keys, bit))
		return FALSE;
	*keys |= FLAG(bit);
	return royale_config_number(value, numbers[bit]);
}

/* (Glassed's) a sealed door's key ("glow", "sealed_line") on the blocked box
from 0, and its value: the box's door (made with its first key, as a fifth
fails), FALSE for a key given twice or a value of the wrong kind (the glow's
sides by name, each once, at least one; the line 1 to
ROYALE_GLASSED_DOOR_LINE_LENGTH printable letters: a longer one, cut to 31 as
every string of the file, is still too long) */
static boolean royale_config_set_door(
	struct royale_glassed_config *glassed,
	short box,
	char const *key,
	short *door_keys,
	struct royale_config_value const *value)
{
	short bit = !strcmp(key, "glow") ? _door_key_glow : _door_key_line;
	struct royale_glassed_door *door;
	short index;

	if (glassed->door_count == 0 || glassed->doors[glassed->door_count - 1].box != box)
	{
		if (glassed->door_count >= ROYALE_GLASSED_MAXIMUM_DOORS)
			return FALSE;
		glassed->doors[glassed->door_count].box = box;
		glassed->door_count++;
	}
	door = &glassed->doors[glassed->door_count - 1];
	if (TEST_FLAG(door_keys[glassed->door_count - 1], bit))
		return FALSE;
	door_keys[glassed->door_count - 1] |= FLAG(bit);
	if (!value->is_string || value->count < 1)
		return FALSE;
	if (bit == _door_key_glow)
	{
		for (index = 0; index < value->count; index++)
		{
			short side = royale_config_side(value->strings[index]);

			if (side == NONE || TEST_FLAG(door->sides, side))
				return FALSE;
			door->sides |= FLAG(side);
		}
		return TRUE;
	}
	if (value->count != 1 || !value->strings[0][0])
		return FALSE;
	for (index = 0; value->strings[0][index]; index++)
	{
		char character = value->strings[0][index];

		if (index >= ROYALE_GLASSED_DOOR_LINE_LENGTH || character < ' ' || character > '~')
			return FALSE;
		door->line[index] = character;
	}
	door->line[index] = 0;
	return TRUE;
}

/* a point inside a box (its faces too) */
static boolean royale_config_point_inside(
	struct royale_bounds const *bounds,
	real_point3d const *point)
{
	return point->x >= bounds->minimum.x && point->x <= bounds->maximum.x && point->y >= bounds->minimum.y &&
		point->y <= bounds->maximum.y && point->z >= bounds->minimum.z && point->z <= bounds->maximum.z;
}

/* Glassed's keys as a whole, with the stages read: a ring has its distance,
the land's box is the right way up and its cut corners each leave its middle
on it, each surge is a stage the file has, the gulag closes at a surge it has,
each beacon has a place (beacon_placed) inside the play bounds, each vehicle
has its three keys (vehicle_keys) and stands inside the play bounds, outside
the gulag's box and every blocked box, and each Covenant squad has its two
keys (covenant_keys), an encounter no other lists, and a loot spot of the
file's, and the Marines have their four keys (marines_keys), an encounter no
squad lists, and a squad of the file's to fight, and the boss its two keys
(boss_keys) and an encounter no squad and not the Marines list, the fire its
eight keys (fire_keys), each within its limits, and each sealed door its
glow */
static boolean royale_config_glassed_valid(
	struct royale_map_config const *config,
	struct royale_glassed_config const *glassed,
	boolean const *beacon_placed,
	short const *vehicle_keys,
	short const *covenant_keys,
	short const *marines_keys,
	short const *boss_keys,
	short fire_keys)
{
	real middle_x = 0.5f * (glassed->land_minimum[0] + glassed->land_maximum[0]);
	real middle_y = 0.5f * (glassed->land_minimum[1] + glassed->land_maximum[1]);
	boolean land = glassed->land_minimum[0] != 0.0f || glassed->land_minimum[1] != 0.0f ||
		glassed->land_maximum[0] != 0.0f || glassed->land_maximum[1] != 0.0f;
	boolean corners = glassed->land_corners[0] != 0.0f || glassed->land_corners[1] != 0.0f ||
		glassed->land_corners[2] != 0.0f || glassed->land_corners[3] != 0.0f;
	short index;
	short surges = 0;

	if (glassed->beam_shape == ROYALE_BEAM_RING && !(glassed->ring_distance > 0.0f))
		return FALSE;
	if (land && !(glassed->land_minimum[0] < glassed->land_maximum[0] && glassed->land_minimum[1] < glassed->land_maximum[1]))
		return FALSE;
	if (corners && (!land || !(glassed->land_corners[0] > middle_x + middle_y) ||
		!(glassed->land_corners[1] > middle_y - middle_x) || !(glassed->land_corners[2] > -middle_x - middle_y) ||
		!(glassed->land_corners[3] > middle_x - middle_y)))
	{
		return FALSE;
	}
	for (index = 0; index < config->beam_stage_count; index++)
	{
		struct royale_beam_stage const *stage = &config->beam_stages[index];

		/* (the fire never goes back: a stage ends no nearer than it starts,
		and starts no nearer than the last one ended; the bots and the
		Pelicans count on it) */
		if (stage->end < stage->start || (index > 0 && stage->start < config->beam_stages[index - 1].end))
			return FALSE;
	}
	for (index = 0; index < ROYALE_MAXIMUM_BEAM_STAGES; index++)
	{
		if (glassed->surge_stages & FLAG(index))
		{
			if (index >= config->beam_stage_count)
				return FALSE;
			surges++;
		}
	}
	for (index = 0; index < glassed->beacon_count; index++)
	{
		real_point3d const *beacon = &glassed->beacons[index];

		if (!beacon_placed[index] || beacon->x < config->bounds.minimum.x || beacon->x > config->bounds.maximum.x ||
			beacon->y < config->bounds.minimum.y || beacon->y > config->bounds.maximum.y ||
			beacon->z < config->bounds.minimum.z || beacon->z > config->bounds.maximum.z)
		{
			return FALSE;
		}
	}
	for (index = 0; index < glassed->vehicle_count; index++)
	{
		struct royale_glassed_vehicle const *vehicle = &glassed->vehicles[index];
		short box;

		if (!TEST_FLAG(vehicle_keys[index], _vehicle_key_kind))
			return FALSE;
		if (!TEST_FLAG(vehicle_keys[index], _vehicle_key_position))
			return FALSE;
		if (!TEST_FLAG(vehicle_keys[index], _vehicle_key_yaw))
			return FALSE;
		if (vehicle->position.x < config->bounds.minimum.x || vehicle->position.x > config->bounds.maximum.x)
			return FALSE;
		if (vehicle->position.y < config->bounds.minimum.y || vehicle->position.y > config->bounds.maximum.y)
			return FALSE;
		if (vehicle->position.z < config->bounds.minimum.z || vehicle->position.z > config->bounds.maximum.z)
			return FALSE;
		if (royale_config_point_inside(&config->gulag.bounds, &vehicle->position))
			return FALSE;
		for (box = 0; box < config->blocked_entrance_count; box++)
		{
			if (royale_config_point_inside(&config->blocked_entrances[box].bounds, &vehicle->position))
				return FALSE;
		}
	}
	for (index = 0; index < glassed->covenant_count; index++)
	{
		struct royale_glassed_covenant const *covenant = &glassed->covenant[index];
		short other;
		boolean guarded = FALSE;

		if (covenant_keys[index] != (FLAG(_covenant_key_encounter) | FLAG(_covenant_key_loot)))
			return FALSE;
		for (other = 0; other < index; other++)
		{
			if (!strcmp(glassed->covenant[other].encounter, covenant->encounter))
				return FALSE;
		}
		for (other = 0; other < config->loot_spot_count; other++)
		{
			real_point3d const *spot = &config->loot_spots[other].position;

			if (spot->x == covenant->loot.x && spot->y == covenant->loot.y && spot->z == covenant->loot.z)
				guarded = TRUE;
		}
		if (!guarded)
			return FALSE;
	}
	for (index = 0; index < glassed->marines_count; index++)
	{
		struct royale_glassed_marines const *marines = &glassed->marines[index];
		short other;
		boolean fought = FALSE;

		if (marines_keys[index] != FLAG(NUMBER_OF_MARINES_KEYS) - 1)
			return FALSE;
		for (other = 0; other < glassed->covenant_count; other++)
		{
			if (!strcmp(glassed->covenant[other].encounter, marines->encounter))
				return FALSE;
			if (!strcmp(glassed->covenant[other].encounter, marines->covenant))
				fought = TRUE;
		}
		if (!fought)
			return FALSE;
	}
	if (glassed->fire_count)
	{
		struct royale_glassed_fire const *fire = &glassed->fire;

		if (fire_keys != FLAG(NUMBER_OF_FIRE_KEYS) - 1)
			return FALSE;
		if (!(fire->start_share > 0.0f && fire->start_share <= 1.0f && fire->full_seconds > 0.0f))
			return FALSE;
		if (!(fire->rise_seconds >= fire->full_seconds && fire->top_seconds > fire->rise_seconds &&
			fire->top_seconds <= ROYALE_CONFIG_FIRE_TOP_LIMIT))
		{
			return FALSE;
		}
		if (!(fire->top_share >= 1.0f && fire->top_share <= ROYALE_CONFIG_FIRE_SHARE_LIMIT))
			return FALSE;
		if (!(fire->cool_seconds >= 0.0f && fire->cool_seconds <= ROYALE_CONFIG_FIRE_WAIT_LIMIT &&
			fire->back_seconds >= 0.0f && fire->back_seconds <= ROYALE_CONFIG_FIRE_WAIT_LIMIT))
		{
			return FALSE;
		}
		if (!(fire->back_share > 0.0f && fire->back_share <= 1.0f))
			return FALSE;
	}
	/* (a door's line only with its glow) */
	for (index = 0; index < glassed->door_count; index++)
	{
		if (!glassed->doors[index].sides)
			return FALSE;
	}
	for (index = 0; index < glassed->boss_count; index++)
	{
		struct royale_glassed_boss const *boss = &glassed->boss[index];
		short other;

		if (boss_keys[index] != FLAG(NUMBER_OF_BOSS_KEYS) - 1)
			return FALSE;
		for (other = 0; other < glassed->covenant_count; other++)
		{
			if (!strcmp(glassed->covenant[other].encounter, boss->encounter))
				return FALSE;
		}
		for (other = 0; other < glassed->marines_count; other++)
		{
			if (!strcmp(glassed->marines[other].encounter, boss->encounter))
				return FALSE;
		}
	}
	return glassed->gulag_closes_at_surge <= surges;
}

/* a [table] or [[array of tables]] header: its section (a new element of
an array), _section_unknown for one skipped, NONE if full */
static short royale_config_section(
	struct royale_map_config *config,
	char const *name,
	boolean array)
{
	if (array && !strcmp(name, "flight_path"))
		return config->flight_path_count < ROYALE_MAXIMUM_FLIGHT_PATHS ?
			(config->flight_path_count++, _section_flight_path) : NONE;
	if (array && !strcmp(name, "beam_stage"))
		return config->beam_stage_count < ROYALE_MAXIMUM_BEAM_STAGES ?
			(config->beam_stage_count++, _section_beam_stage) : NONE;
	if (array && !strcmp(name, "loot"))
		return config->loot_spot_count < ROYALE_MAXIMUM_LOOT_SPOTS ?
			(config->loot_spot_count++, _section_loot) : NONE;
	if (array && !strcmp(name, "pod"))
		return config->pod_spot_count < ROYALE_MAXIMUM_POD_SPOTS ? (config->pod_spot_count++, _section_pod) : NONE;
	if (array && !strcmp(name, "blocked"))
		return config->blocked_entrance_count < ROYALE_MAXIMUM_BLOCKED_ENTRANCES ?
			(config->blocked_entrance_count++, _section_blocked) : NONE;
	if (!array && !strcmp(name, "gulag"))
		return _section_gulag;
	return _section_unknown;
}

/* a box's minimum is no more than its maximum (all zero: none given) */
static boolean royale_config_bounds_valid(
	struct royale_bounds const *bounds)
{
	return bounds->minimum.x <= bounds->maximum.x && bounds->minimum.y <= bounds->maximum.y &&
		bounds->minimum.z <= bounds->maximum.z;
}

/* the values in range, as a whole (each number is finite already) */
static boolean royale_config_valid(
	struct royale_map_config const *config)
{
	short index;

	if (!royale_config_bounds_valid(&config->bounds) || !royale_config_bounds_valid(&config->gulag.bounds))
		return FALSE;
	for (index = 0; index < config->blocked_entrance_count; index++)
	{
		if (!royale_config_bounds_valid(&config->blocked_entrances[index].bounds))
			return FALSE;
	}
	for (index = 0; index < config->beam_stage_count; index++)
	{
		struct royale_beam_stage const *stage = &config->beam_stages[index];

		/* (a stage moves over some time, after no negative wait, within the
		map's length, hurting no less than nothing) */
		if (!(stage->duration > 0.0f) || stage->delay < 0.0f || stage->start < 0.0f || stage->start > 1.0f ||
			stage->end < 0.0f || stage->end > 1.0f || stage->damage_per_second < 0.0f)
		{
			return FALSE;
		}
	}
	return TRUE;
}

/* the text into config, and Glassed's keys into glassed if given (NULL:
skipped, as Royale reads its file) */
static boolean royale_config_parse_text(
	char const *text,
	struct royale_map_config *config,
	struct royale_glassed_config *glassed)
{
	short section = _section_root;
	long line_number = 0;
	boolean beacon_placed[ROYALE_GLASSED_MAXIMUM_BEACONS] = { FALSE };
	short vehicle_keys[ROYALE_GLASSED_MAXIMUM_VEHICLES] = { 0 };
	short covenant_keys[ROYALE_GLASSED_MAXIMUM_COVENANT] = { 0 };
	short marines_keys[ROYALE_GLASSED_MAXIMUM_MARINES] = { 0 };
	short boss_keys[ROYALE_GLASSED_MAXIMUM_BOSSES] = { 0 };
	short fire_keys = 0;
	short door_keys[ROYALE_GLASSED_MAXIMUM_DOORS] = { 0 };

	csmemset(config, 0, sizeof(*config));
	if (glassed)
		csmemset(glassed, 0, sizeof(*glassed));
	while (text && *text)
	{
		char const *line = royale_config_skip_space(text);
		char const *next = strchr(text, '\n');

		line_number++;
		text = next ? next + 1 : NULL;
		if (*line == '#' || *line == '\n' || !*line)
			continue;
		if (*line == '[')
		{
			boolean array = line[1] == '[';
			char name[32];
			short length = 0;
			char const *cursor = line + (array ? 2 : 1);

			while (*cursor && *cursor != ']' && *cursor != '\n' && length < (short)sizeof(name) - 1)
				name[length++] = *cursor++;
			name[length] = 0;
			if (*cursor != ']' || (array && cursor[1] != ']'))
				goto fail;
			/* (Glassed's beacons; Royale's reader skips them as a table it
			does not know) */
			if (array && glassed && !strcmp(name, "beacon"))
			{
				if (glassed->beacon_count >= ROYALE_GLASSED_MAXIMUM_BEACONS)
					goto fail;
				glassed->beacon_count++;
				section = _section_beacon;
				continue;
			}
			/* (Glassed's vehicles, as its beacons) */
			if (array && glassed && !strcmp(name, "vehicle"))
			{
				if (glassed->vehicle_count >= ROYALE_GLASSED_MAXIMUM_VEHICLES)
					goto fail;
				glassed->vehicle_count++;
				section = _section_vehicle;
				continue;
			}
			/* (Glassed's Covenant, as its vehicles) */
			if (array && glassed && !strcmp(name, "covenant"))
			{
				if (glassed->covenant_count >= ROYALE_GLASSED_MAXIMUM_COVENANT)
					goto fail;
				glassed->covenant_count++;
				section = _section_covenant;
				continue;
			}
			/* (Glassed's Marines, the same) */
			if (array && glassed && !strcmp(name, "marines"))
			{
				if (glassed->marines_count >= ROYALE_GLASSED_MAXIMUM_MARINES)
					goto fail;
				glassed->marines_count++;
				section = _section_marines;
				continue;
			}
			/* (Glassed's boss, the same) */
			if (array && glassed && !strcmp(name, "boss"))
			{
				if (glassed->boss_count >= ROYALE_GLASSED_MAXIMUM_BOSSES)
					goto fail;
				glassed->boss_count++;
				section = _section_boss;
				continue;
			}
			/* (Glassed's fire, one table) */
			if (!array && glassed && !strcmp(name, "fire"))
			{
				if (glassed->fire_count)
					goto fail;
				glassed->fire_count++;
				section = _section_fire;
				continue;
			}
			section = royale_config_section(config, name, array);
			if (section == NONE)
				goto fail;
			continue;
		}
		{
			char key[32];
			short length = 0;
			char const *cursor = line;
			struct royale_config_value value;

			while ((*cursor == '_' || (*cursor >= 'a' && *cursor <= 'z') || (*cursor >= 'A' && *cursor <= 'Z') ||
				(*cursor >= '0' && *cursor <= '9')) && length < (short)sizeof(key) - 1)
			{
				key[length++] = *cursor++;
			}
			key[length] = 0;
			cursor = royale_config_skip_space(cursor);
			if (!length || *cursor != '=')
				goto fail;
			cursor = royale_config_value_parse(cursor + 1, &value);
			if (!cursor)
				goto fail;
			cursor = royale_config_skip_space(cursor);
			if (*cursor && *cursor != '\n' && *cursor != '#')
				goto fail;
			if (section == _section_root && glassed && royale_config_glassed_key(key))
			{
				if (!royale_config_set_glassed(glassed, key, &value))
					goto fail;
			}
			else if (section == _section_beacon)
			{
				if (!strcmp(key, "position"))
				{
					if (!royale_config_point(&value, &glassed->beacons[glassed->beacon_count - 1]))
						goto fail;
					beacon_placed[glassed->beacon_count - 1] = TRUE;
				}
			}
			else if (section == _section_vehicle)
			{
				short vehicle = glassed->vehicle_count - 1;
				short bit = royale_config_vehicle_key(key);

				/* (strictly, unlike the beacons: each of its keys once, and no
				other) */
				if (bit == NONE)
					goto fail;
				if (TEST_FLAG(vehicle_keys[vehicle], bit))
					goto fail;
				if (!royale_config_set_vehicle(&glassed->vehicles[vehicle], bit, &value))
					goto fail;
				vehicle_keys[vehicle] |= FLAG(bit);
			}
			else if (section == _section_covenant)
			{
				short covenant = glassed->covenant_count - 1;

				/* (strictly, as the vehicles) */
				if (!royale_config_set_covenant(&glassed->covenant[covenant], key, &covenant_keys[covenant], &value))
					goto fail;
			}
			else if (section == _section_marines)
			{
				short marines = glassed->marines_count - 1;

				if (!royale_config_set_marines(&glassed->marines[marines], key, &marines_keys[marines], &value))
					goto fail;
			}
			else if (section == _section_boss)
			{
				short boss = glassed->boss_count - 1;

				if (!royale_config_set_boss(&glassed->boss[boss], key, &boss_keys[boss], &value))
					goto fail;
			}
			else if (section == _section_fire)
			{
				if (!royale_config_set_fire(&glassed->fire, key, &fire_keys, &value))
					goto fail;
			}
			else if (section == _section_blocked && glassed && (!strcmp(key, "glow") || !strcmp(key, "sealed_line")))
			{
				/* (Glassed's keys on a blocked box; Royale's reader skips them
				as keys it does not know) */
				if (!royale_config_set_door(glassed, (short)(config->blocked_entrance_count - 1), key, door_keys, &value))
					goto fail;
			}
			else if (section != _section_unknown && !royale_config_set(config, section, key, &value))
				goto fail;
		}
	}
	if (!royale_config_valid(config) || (glassed && !royale_config_glassed_valid(config, glassed, beacon_placed,
		vehicle_keys, covenant_keys, marines_keys, boss_keys, fire_keys)))
	{
		platform_log("royale: map config: a value out of range");
		csmemset(config, 0, sizeof(*config));
		if (glassed)
			csmemset(glassed, 0, sizeof(*glassed));
		return FALSE;
	}
	return TRUE;

fail:
	platform_log("royale: map config: line %ld does not parse", line_number);
	csmemset(config, 0, sizeof(*config));
	if (glassed)
		csmemset(glassed, 0, sizeof(*glassed));
	return FALSE;
}

boolean royale_map_config_parse(
	char const *text,
	struct royale_map_config *config)
{
	return royale_config_parse_text(text, config, NULL);
}

boolean royale_map_config_parse_glassed(
	char const *text,
	struct royale_map_config *config,
	struct royale_glassed_config *glassed)
{
	return royale_config_parse_text(text, config, glassed);
}

/* a map's built-in config, the current mode's (Glassed's own files in a
Glassed game: royale_glassed), NULL if none */
static char const *royale_map_config_builtin(
	char const *map_name)
{
	short index;

	if (royale_glassed())
	{
		for (index = 0; index < (short)NUMBEROF(glassed_maps); index++)
		{
			if (glassed_maps[index].name && !strcmp(glassed_maps[index].name, map_name))
				return glassed_maps[index].text;
		}
		return NULL;
	}
	for (index = 0; index < (short)NUMBEROF(royale_maps); index++)
	{
		if (royale_maps[index].name && !strcmp(royale_maps[index].name, map_name))
			return royale_maps[index].text;
	}
	return NULL;
}

boolean royale_map_config_load_glassed(
	char const *map_name,
	struct royale_map_config *config,
	struct royale_glassed_config *glassed)
{
	/* (a test's file: royale_test_setting) */
	char const *path = royale_test_setting("HALO_ROYALE_MAP_CONFIG");
	char const *text;

	csmemset(config, 0, sizeof(*config));
	if (glassed)
		csmemset(glassed, 0, sizeof(*glassed));
	if (path && *path)
	{
		FILE *file = fopen(path, "rb");

		/* (a path of the machine's the game may not see as it is: the file's
		name in the data folder, the game's own) */
		if (!file)
		{
			char const *name = strrchr(path, '/');

			file = fopen(name ? name + 1 : path, "rb");
		}

		if (file)
		{
			long size;
			char *text;
			boolean parsed = FALSE;

			fseek(file, 0, SEEK_END);
			size = ftell(file);
			fseek(file, 0, SEEK_SET);
			text = size > 0 && size < 4 * 1024 * 1024 ? (char *)malloc((size_t)size + 1) : NULL;
			if (text && fread(text, 1, (size_t)size, file) == (size_t)size)
			{
				text[size] = 0;
				parsed = royale_config_parse_text(text, config, glassed);
			}
			free(text);
			fclose(file);
			platform_log("royale: map config %s %s", path, parsed ? "read" : "refused");
			if (parsed)
				return TRUE;
		}
		else
			platform_log("royale: map config %s not found", path);
	}
	text = royale_map_config_builtin(map_name);
	return text ? royale_config_parse_text(text, config, glassed) : FALSE;
}

boolean royale_map_config_load(
	char const *map_name,
	struct royale_map_config *config)
{
	return royale_map_config_load_glassed(map_name, config, NULL);
}

unsigned long royale_map_config_hash(
	struct royale_map_config const *config)
{
	byte const *bytes = (byte const *)config;
	unsigned long hash = 2166136261UL;
	unsigned long index;

	/* (FNV-1a) */
	for (index = 0; index < (unsigned long)sizeof(*config); index++)
		hash = ((hash ^ bytes[index]) * 16777619UL) & 0xFFFFFFFFUL;
	return hash;
}

unsigned long royale_glassed_config_hash(
	unsigned long hash,
	struct royale_glassed_config const *glassed)
{
	byte const *bytes = (byte const *)glassed;
	/* (the beacons, after the keys, only when the file has some: a file with
	none hashes as it did before they were read, so no hash moved with them) */
	unsigned long size = glassed->beacon_count > 0 ? (unsigned long)offsetof(struct royale_glassed_config, vehicle_count) :
		(unsigned long)offsetof(struct royale_glassed_config, beacon_count);
	/* (then the vehicles, only when the file has some, beacons or not: the
	same) */
	unsigned long vehicle_size = glassed->vehicle_count > 0 ?
		(unsigned long)offsetof(struct royale_glassed_config, covenant_count) : 0;
	/* (then the Covenant's squads, only when the file has some, vehicles or
	not: the same) */
	unsigned long covenant_size = glassed->covenant_count > 0 ?
		(unsigned long)offsetof(struct royale_glassed_config, marines_count) : 0;
	/* (then the Marines, only when the file has some: the same) */
	unsigned long marines_size = glassed->marines_count > 0 ?
		(unsigned long)offsetof(struct royale_glassed_config, boss_count) : 0;
	/* (then the boss, only when the file has one: the same) */
	unsigned long boss_size = glassed->boss_count > 0 ?
		(unsigned long)offsetof(struct royale_glassed_config, fire_count) : 0;
	/* (then the fire's table, only when the file has it: the same; the sealed
	doors after it are each machine's own, as their drawing is, and are left
	out) */
	unsigned long fire_size = glassed->fire_count > 0 ?
		(unsigned long)offsetof(struct royale_glassed_config, door_count) : 0;
	unsigned long index;
	unsigned long vehicle_index;

	/* (FNV-1a, on from the map config's) */
	for (index = 0; index < size; index++)
		hash = ((hash ^ bytes[index]) * 16777619UL) & 0xFFFFFFFFUL;
	for (vehicle_index = (unsigned long)offsetof(struct royale_glassed_config, vehicle_count);
		vehicle_index < vehicle_size; vehicle_index++)
	{
		hash = ((hash ^ bytes[vehicle_index]) * 16777619UL) & 0xFFFFFFFFUL;
	}
	for (index = (unsigned long)offsetof(struct royale_glassed_config, covenant_count); index < covenant_size; index++)
		hash = ((hash ^ bytes[index]) * 16777619UL) & 0xFFFFFFFFUL;
	for (index = (unsigned long)offsetof(struct royale_glassed_config, marines_count); index < marines_size; index++)
		hash = ((hash ^ bytes[index]) * 16777619UL) & 0xFFFFFFFFUL;
	for (index = (unsigned long)offsetof(struct royale_glassed_config, boss_count); index < boss_size; index++)
		hash = ((hash ^ bytes[index]) * 16777619UL) & 0xFFFFFFFFUL;
	for (index = (unsigned long)offsetof(struct royale_glassed_config, fire_count); index < fire_size; index++)
		hash = ((hash ^ bytes[index]) * 16777619UL) & 0xFFFFFFFFUL;
	return hash;
}
