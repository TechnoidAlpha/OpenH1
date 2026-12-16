/*
ROYALE_VEHICLES.C (test)

Glassed's island file's vehicles (port/linux/game/royale_config.c's
[[vehicle]] table): up to eight, each of exactly three keys (a kind it
knows, a place inside the play bounds and outside the gulag's and every
blocked box, a yaw in radians), read strictly; Royale's reader skips them;
the hash takes them only when a file has some, so no hash moved with them.
And the test's switch that makes them (port/linux/game/royale_vehicles.c's
royale_vehicles_switch_parse), read strictly; and the fire's count of a
vehicle (royale_vehicles_fire_step): its grace, a taking called off, and a
vehicle that does not die tried again a few times. And what every machine
draws burnt (royale_vehicles_drawn_burnt): a Warthog of its list, by its
whole handle, dead; and its light (royale_vehicles_burnt_color): soot's.
test_royale_vehicles.py takes the code (royale_config.inc,
royale_vehicles_switch.inc, royale_vehicles_fire.inc,
royale_vehicles_burnt.inc).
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
static boolean royale_glassed(void)
{
	return TRUE;
}

#include "royale_config.inc"
#include "royale_vehicles_switch.inc"
#include "royale_vehicles_fire.inc"

/* (real_math.h's, the fields the light's code reads) */
typedef struct { real red, green, blue; } real_rgb_color;

#include "royale_vehicles_burnt.inc"

/* the fire's grace and its wait between tries in ticks, as the game has
them (a second each at 30 ticks) */
#define GRACE 30
#define RETRY 30

/* n ticks of one kind given to a vehicle's fire clock: how many of them it
took on, and the step of the last */
static short fire_ticks(struct royale_vehicles_fire_clock *clock, short n, boolean behind, boolean rider, short *takes)
{
	short step = _vehicles_fire_wait;

	*takes = 0;
	while (n-- > 0)
	{
		step = royale_vehicles_fire_step(clock, behind, rider, GRACE, RETRY);
		*takes += step == _vehicles_fire_take;
	}
	return step;
}

/* n ticks with no rider behind the front given to a taken vehicle's clock:
the ticks (from 1) of its tries again and of its leaving, -1 for none */
static void fire_retries(struct royale_vehicles_fire_clock *clock, short n, short *again, short *again_count,
	short *left, short *left_count)
{
	short tick;

	*again_count = 0;
	*left_count = 0;
	*left = -1;
	for (tick = 1; tick <= n; tick++)
	{
		short step = royale_vehicles_fire_step(clock, TRUE, FALSE, GRACE, RETRY);

		CHECK(step != _vehicles_fire_take && step != _vehicles_fire_call_off, "step %d on a taken vehicle's tick %d",
			step, tick);
		if (step == _vehicles_fire_again && *again_count < ROYALE_VEHICLES_FIRE_TRIES)
			again[(*again_count)++] = tick;
		else if (step == _vehicles_fire_again)
			(*again_count)++;
		if (step == _vehicles_fire_left)
		{
			*left = tick;
			(*left_count)++;
		}
	}
}

/* Royale's b30 config hashed (royale_map_config_hash) on master, 7552d9e5e */
#define ROYALE_B30_HASH 0x95C61240UL
/* Glassed's shipped b30 hashed (royale_glassed_config_hash on from its map
config's) before beacons were read */
#define GLASSED_B30_HASH 0x958B1852UL
/* Glassed's shipped b30 with one beacon (ONE_BEACON) hashed before vehicles
were read (on 16b78350f): it must hash so still */
#define GLASSED_B30_ONE_BEACON_HASH 0x086357A2UL

#define ONE_BEACON "\n[[beacon]]\nposition = [-56.5, 42.5, 1.0]\n"
#define TWO_VEHICLES \
	"\n[[vehicle]]\nkind = \"warthog\"\nposition = [-60.30, 41.64, 0.69]\nyaw = 0.810\n" \
	"\n[[vehicle]]\nkind = \"ghost\"\nposition = [8.67, -41.16, 19.89]\nyaw = -0.431\n"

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

/* Glassed's shipped b30 with extra appended, read with Glassed's keys (into
read_config and keys) */
static struct royale_map_config read_config;
static struct royale_glassed_config keys;
static boolean reads(char const *extra)
{
	static char text[64 * 1024];
	char const *base = b30_text(TRUE);

	CHECK(base && strlen(base) + strlen(extra) < sizeof(text), "no Glassed b30");
	snprintf(text, sizeof(text), "%s%s", base, extra);
	return royale_map_config_parse_glassed(text, &read_config, &keys);
}

/* Glassed's shipped b30 with extra appended: its hash (0 if refused) */
static unsigned long hash_of(char const *extra)
{
	if (!reads(extra))
		return 0;
	return royale_glassed_config_hash(royale_map_config_hash(&read_config), &keys);
}

/* one vehicle's table with one line of it changed: whether the file reads */
static boolean vehicle_reads(char const *kind, char const *position, char const *yaw, char const *more)
{
	static char extra[1024];

	snprintf(extra, sizeof(extra), "\n[[vehicle]]\n%s%s%s%s", kind, position, yaw, more);
	return reads(extra);
}

#define KIND "kind = \"ghost\"\n"
#define POSITION "position = [8.67, -41.16, 19.89]\n"
#define YAW "yaw = -0.431\n"

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	/* a file with two vehicles reads both: kind, place and yaw */
	CASE("vehicles-read")
	{
		CHECK(reads("") && keys.vehicle_count == 0, "the shipped file read with %d vehicles", keys.vehicle_count);
		CHECK(reads(TWO_VEHICLES), "two vehicles refused");
		CHECK(keys.vehicle_count == 2, "two vehicles read as %d", keys.vehicle_count);
		CHECK(keys.vehicles[0].kind == ROYALE_GLASSED_VEHICLE_WARTHOG &&
			keys.vehicles[1].kind == ROYALE_GLASSED_VEHICLE_GHOST, "the kinds read as %d and %d", keys.vehicles[0].kind,
			keys.vehicles[1].kind);
		CHECK(keys.vehicles[0].position.x == -60.30f && keys.vehicles[0].position.y == 41.64f &&
			keys.vehicles[0].position.z == 0.69f && keys.vehicles[1].position.x == 8.67f &&
			keys.vehicles[1].position.y == -41.16f && keys.vehicles[1].position.z == 19.89f,
			"the places read otherwise");
		CHECK(keys.vehicles[0].yaw == 0.810f && keys.vehicles[1].yaw == -0.431f, "the yaws read as %f and %f",
			keys.vehicles[0].yaw, keys.vehicles[1].yaw);
		CHECK(keys.beacon_count == 0, "the vehicles read as %d beacons", keys.beacon_count);
		return 0;
	}
	/* Royale's reader skips them: the same map config as without, and
	Royale's own b30 with them appended still hashes as master's */
	CASE("royale-skips")
	{
		static struct royale_map_config plain;
		static struct royale_map_config with;
		static char text[64 * 1024];
		char const *glassed_text = b30_text(TRUE);
		char const *royale_text = b30_text(FALSE);

		CHECK(glassed_text && royale_text, "no built-in b30");
		CHECK(royale_map_config_parse(glassed_text, &plain), "Glassed's b30 refused by Royale's reader");
		snprintf(text, sizeof(text), "%s%s", glassed_text, TWO_VEHICLES);
		CHECK(royale_map_config_parse(text, &with), "Glassed's b30 with vehicles refused by Royale's reader");
		CHECK(!memcmp(&plain, &with, sizeof(plain)), "the vehicles changed the map config Royale's reader makes");
		snprintf(text, sizeof(text), "%s%s", royale_text, TWO_VEHICLES);
		CHECK(royale_map_config_parse(text, &with), "Royale's b30 with vehicles refused by Royale's reader");
		CHECK(royale_map_config_hash(&with) == ROYALE_B30_HASH, "Royale's b30 with vehicles hashes to %08lx, not %08lx",
			royale_map_config_hash(&with), (unsigned long)ROYALE_B30_HASH);
		return 0;
	}
	/* the hashes pinned: the shipped b30, and a file of beacons alone, as
	before vehicles were read (bytes of the game's 32-bit ABI) */
	CASE("pinned-hashes")
	{
		unsigned long hash = hash_of("");

		CHECK(hash == GLASSED_B30_HASH, "Glassed's b30 hashes to %08lx, not %08lx", hash, (unsigned long)GLASSED_B30_HASH);
		hash = hash_of(ONE_BEACON);
		CHECK(hash == GLASSED_B30_ONE_BEACON_HASH, "a file of one beacon hashes to %08lx, not %08lx as before vehicles",
			hash, (unsigned long)GLASSED_B30_ONE_BEACON_HASH);
		return 0;
	}
	/* vehicles move the hash, with beacons or without, and where they stand
	moves it */
	CASE("hash-tiers")
	{
		unsigned long plain = hash_of("");
		unsigned long beacon = hash_of(ONE_BEACON);
		unsigned long vehicles = hash_of(TWO_VEHICLES);
		unsigned long both = hash_of(ONE_BEACON TWO_VEHICLES);
		unsigned long moved;

		CHECK(plain && beacon && vehicles && both, "a file refused");
		CHECK(vehicles != plain, "vehicles with no beacons left out of the hash");
		moved = hash_of("\n[[vehicle]]\nkind = \"warthog\"\nposition = [-60.30, 41.74, 0.69]\nyaw = 0.810\n"
			"\n[[vehicle]]\nkind = \"ghost\"\nposition = [8.67, -41.16, 19.89]\nyaw = -0.431\n");
		CHECK(moved && moved != vehicles, "a vehicle moved by 0.1 hashes the same");
		CHECK(both != beacon, "vehicles beside a beacon left out of the hash");
		return 0;
	}
	/* each refused, one at a time: the file is refused whole */
	CASE("refusals")
	{
		static char eight[4096];
		static char nine[4096];
		short index;

		CHECK(vehicle_reads(KIND, POSITION, YAW, ""), "a good vehicle refused");
		eight[0] = 0;
		for (index = 0; index < 8; index++)
		{
			snprintf(eight + strlen(eight), sizeof(eight) - strlen(eight),
				"\n[[vehicle]]\nkind = \"ghost\"\nposition = [%d.0, 1.0, 2.0]\nyaw = 0\n", index);
		}
		snprintf(nine, sizeof(nine), "%s\n[[vehicle]]\nkind = \"ghost\"\nposition = [9.0, 1.0, 2.0]\nyaw = 0\n", eight);
		CHECK(reads(eight) && keys.vehicle_count == 8 && keys.vehicles[7].position.x == 7.0f,
			"eight vehicles refused or read otherwise");
		CHECK(!reads(nine), "a ninth vehicle read");
		CHECK(!vehicle_reads("kind = \"scorpion\"\n", POSITION, YAW, ""), "a kind of scorpion read");
		CHECK(!vehicle_reads("kind = 1\n", POSITION, YAW, ""), "a kind given as a number read");
		CHECK(!vehicle_reads("kind = [\"ghost\", \"warthog\"]\n", POSITION, YAW, ""), "a kind of two values read");
		CHECK(!vehicle_reads("", POSITION, YAW, ""), "a vehicle with no kind read");
		CHECK(!vehicle_reads(KIND, "", YAW, ""), "a vehicle with no position read");
		CHECK(!vehicle_reads(KIND, POSITION, "", ""), "a vehicle with no yaw read");
		CHECK(!vehicle_reads(KIND, POSITION, YAW, "yaw = 0.5\n"), "a repeated key read");
		CHECK(!vehicle_reads(KIND, POSITION, YAW, "colour = \"red\"\n"), "an unknown key read");
		CHECK(!vehicle_reads(KIND, POSITION, "yaw = 3.5\n", ""), "a yaw of 3.5 read");
		CHECK(!vehicle_reads(KIND, POSITION, "yaw = -3.5\n", ""), "a yaw of -3.5 read");
		CHECK(!vehicle_reads(KIND, "position = [109.0, 0.0, 1.0]\n", YAW, ""), "a vehicle past the bounds on x read");
		CHECK(!vehicle_reads(KIND, "position = [0.0, -91.0, 1.0]\n", YAW, ""), "a vehicle past the bounds on y read");
		CHECK(!vehicle_reads(KIND, "position = [0.0, 0.0, 121.0]\n", YAW, ""), "a vehicle past the bounds on z read");
		/* (b30's first blocked box, the north tower's door, and the gulag's) */
		CHECK(!vehicle_reads(KIND, "position = [-6.0, 28.5, 14.0]\n", YAW, ""), "a vehicle inside a blocked box read");
		CHECK(!vehicle_reads(KIND, "position = [8.0, 20.0, 12.0]\n", YAW, ""), "a vehicle inside the gulag's box read");
		return 0;
	}
	/* HALO_ROYALE_VEHICLES: "make", or "make:<second>:<slot>" in whole
	numbers in range; anything else refused with nothing written (the switch
	stays off) */
	CASE("switch-parse")
	{
		static char const *const refused[] = { "make:", "make:40", "make:40:", "make:abc:0", "make:40:-1", "make:40:128",
			"make:0:0", "drive", "make:40:1x", "makex", "make ", " make", "make:3601:0", "make:40:1:2", "Make", "",
			"make:1234567890:0" };
		long second = -7;
		long slot = -7;
		short index;

		CHECK(royale_vehicles_switch_parse("make", &second, &slot) && second == NONE && slot == NONE,
			"\"make\" read as %ld, %ld", second, slot);
		CHECK(royale_vehicles_switch_parse("make:40:0", &second, &slot) && second == 40 && slot == 0,
			"\"make:40:0\" read as %ld, %ld", second, slot);
		CHECK(royale_vehicles_switch_parse("make:1:127", &second, &slot) && second == 1 && slot == 127,
			"the first second and the last slot refused");
		CHECK(royale_vehicles_switch_parse("make:3600:5", &second, &slot) && second == 3600 && slot == 5,
			"the last second refused");
		for (index = 0; index < (short)NUMBEROF(refused); index++)
		{
			second = slot = -7;
			CHECK(!royale_vehicles_switch_parse(refused[index], &second, &slot), "\"%s\" read", refused[index]);
			CHECK(second == -7 && slot == -7, "\"%s\" refused but written", refused[index]);
		}
		return 0;
	}
	/* the fire takes a vehicle behind its front only after GRACE ticks in a
	row with no living rider, on the tick after them; a tick ahead of the
	front or with a living rider starts the count again */
	CASE("fire-grace")
	{
		struct royale_vehicles_fire_clock clock = { 0, FALSE };
		short takes;
		short step;

		step = fire_ticks(&clock, GRACE, TRUE, FALSE, &takes);
		CHECK(takes == 0 && step == _vehicles_fire_wait, "taken within the grace (%d takes)", takes);
		step = fire_ticks(&clock, 1, TRUE, FALSE, &takes);
		CHECK(step == _vehicles_fire_take && clock.taken, "not taken on the tick after the grace (step %d)", step);
		step = fire_ticks(&clock, 10 * GRACE, TRUE, FALSE, &takes);
		CHECK(takes == 0, "taken %d times more", takes);
		/* a living rider all the while: never taken */
		memset(&clock, 0, sizeof(clock));
		step = fire_ticks(&clock, 5 * GRACE, TRUE, TRUE, &takes);
		CHECK(takes == 0 && !clock.taken, "taken with a living rider (%d takes)", takes);
		/* a living rider for a tick near the grace's end: the count starts again */
		memset(&clock, 0, sizeof(clock));
		fire_ticks(&clock, GRACE - 1, TRUE, FALSE, &takes);
		fire_ticks(&clock, 1, TRUE, TRUE, &takes);
		step = fire_ticks(&clock, GRACE, TRUE, FALSE, &takes);
		CHECK(takes == 0, "the count kept across a tick with a living rider");
		step = fire_ticks(&clock, 1, TRUE, FALSE, &takes);
		CHECK(step == _vehicles_fire_take, "not taken a whole grace after the rider (step %d)", step);
		/* a tick ahead of the front: the count starts again */
		memset(&clock, 0, sizeof(clock));
		fire_ticks(&clock, GRACE - 1, TRUE, FALSE, &takes);
		fire_ticks(&clock, 1, FALSE, FALSE, &takes);
		step = fire_ticks(&clock, GRACE, TRUE, FALSE, &takes);
		CHECK(takes == 0, "the count kept across a tick ahead of the front");
		step = fire_ticks(&clock, 1, TRUE, FALSE, &takes);
		CHECK(step == _vehicles_fire_take, "not taken a whole grace after the tick ahead (step %d)", step);
		/* ahead of the front with no rider: never taken */
		memset(&clock, 0, sizeof(clock));
		fire_ticks(&clock, 5 * GRACE, FALSE, FALSE, &takes);
		CHECK(takes == 0 && !clock.taken, "taken ahead of the front (%d takes)", takes);
		return 0;
	}
	/* a vehicle taken but not yet dead with a living rider in it: the taking
	called off at once, and the fire waits a whole grace again once the rider
	is gone */
	CASE("fire-call-off")
	{
		struct royale_vehicles_fire_clock clock = { 0, FALSE };
		short takes;
		short step;

		fire_ticks(&clock, GRACE + 1, TRUE, FALSE, &takes);
		CHECK(takes == 1 && clock.taken, "not taken after the grace (%d takes)", takes);
		step = fire_ticks(&clock, 1, TRUE, TRUE, &takes);
		CHECK(step == _vehicles_fire_call_off && !clock.taken, "a rider's getting in not called off (step %d)", step);
		/* the rider out on the next tick */
		step = fire_ticks(&clock, GRACE, TRUE, FALSE, &takes);
		CHECK(takes == 0, "taken again within a grace of the rider's going");
		step = fire_ticks(&clock, 1, TRUE, FALSE, &takes);
		CHECK(step == _vehicles_fire_take, "not taken a grace after the rider's going (step %d)", step);
		/* called off again; the rider stays: never taken, never called off twice */
		step = fire_ticks(&clock, 1, TRUE, TRUE, &takes);
		CHECK(step == _vehicles_fire_call_off, "a second rider's getting in not called off (step %d)", step);
		step = fire_ticks(&clock, 3 * GRACE, TRUE, TRUE, &takes);
		CHECK(step == _vehicles_fire_wait && takes == 0 && !clock.taken, "the rider's vehicle taken again (step %d)",
			step);
		return 0;
	}
	/* a taken vehicle not dead: tried again each RETRY ticks, the take
	counted, so ROYALE_VEHICLES_FIRE_TRIES tries in all; left once a try
	later, told once; then nothing. A rider getting in calls it off, and the
	fire starts over after a grace */
	CASE("fire-retry")
	{
		struct royale_vehicles_fire_clock clock = { 0, FALSE, 0, 0 };
		short again[ROYALE_VEHICLES_FIRE_TRIES];
		short again_count;
		short left;
		short left_count;
		short takes;
		short index;

		CHECK(ROYALE_VEHICLES_FIRE_TRIES >= 2, "the fire tries %d times", ROYALE_VEHICLES_FIRE_TRIES);
		fire_ticks(&clock, GRACE + 1, TRUE, FALSE, &takes);
		CHECK(takes == 1 && clock.taken, "not taken after the grace (%d takes)", takes);
		fire_retries(&clock, 30 * RETRY, again, &again_count, &left, &left_count);
		CHECK(again_count == ROYALE_VEHICLES_FIRE_TRIES - 1, "tried again %d times, not %d", again_count,
			ROYALE_VEHICLES_FIRE_TRIES - 1);
		for (index = 0; index < again_count; index++)
		{
			CHECK(again[index] == (index + 1) * RETRY, "try %d again at tick %d, not %d", index + 2, again[index],
				(index + 1) * RETRY);
		}
		CHECK(left_count == 1 && left == ROYALE_VEHICLES_FIRE_TRIES * RETRY, "left %d times, at tick %d, not once at %d",
			left_count, left, ROYALE_VEHICLES_FIRE_TRIES * RETRY);
		/* a rider in the vehicle left alive: called off, and the fire starts over */
		CHECK(fire_ticks(&clock, 1, TRUE, TRUE, &takes) == _vehicles_fire_call_off, "a left vehicle's rider not called off");
		fire_ticks(&clock, GRACE + 1, TRUE, FALSE, &takes);
		CHECK(takes == 1, "a left vehicle not taken again after its rider went (%d takes)", takes);
		fire_retries(&clock, 2 * RETRY, again, &again_count, &left, &left_count);
		CHECK(again_count == 2 && left_count == 0, "after the rider, tried again %d times in two retries' time",
			again_count);
		return 0;
	}
	CASE("burnt-which")
	{
		/* the list: a Warthog, a Ghost, a Warthog not made (NONE); past its
		count, a Warthog left from before */
		struct royale_vehicles_watched list[ROYALE_GLASSED_MAXIMUM_VEHICLES];
		long const warthog = 0xE1230007L;
		long const ghost = 0xE1240008L;
		long const stale = 0xE1250009L;

		memset(list, 0, sizeof(list));
		list[0].object_index = warthog;
		list[0].kind = ROYALE_GLASSED_VEHICLE_WARTHOG;
		list[1].object_index = ghost;
		list[1].kind = ROYALE_GLASSED_VEHICLE_GHOST;
		list[2].object_index = NONE;
		list[2].kind = ROYALE_GLASSED_VEHICLE_WARTHOG;
		list[3].object_index = stale;
		list[3].kind = ROYALE_GLASSED_VEHICLE_WARTHOG;
		CHECK(royale_vehicles_drawn_burnt(list, 3, warthog, TRUE), "the list's dead Warthog not drawn burnt");
		CHECK(!royale_vehicles_drawn_burnt(list, 3, warthog, FALSE), "a living Warthog drawn burnt");
		CHECK(!royale_vehicles_drawn_burnt(list, 3, ghost, TRUE), "a dead Ghost drawn burnt");
		CHECK(!royale_vehicles_drawn_burnt(list, 3, 0xE126000AL, TRUE), "a dead object not of the list drawn burnt");
		CHECK(!royale_vehicles_drawn_burnt(list, 3, 0xE9990007L, TRUE),
			"another object in a listed Warthog's slot drawn burnt");
		CHECK(!royale_vehicles_drawn_burnt(list, 3, NONE, TRUE), "no object (NONE) drawn burnt");
		CHECK(!royale_vehicles_drawn_burnt(list, 3, stale, TRUE), "a dead Warthog past the list's count drawn burnt");
		CHECK(!royale_vehicles_drawn_burnt(list, 0, warthog, TRUE), "a dead Warthog of an empty list drawn burnt");
		return 0;
	}
	CASE("burnt-color")
	{
		/* a light of each channel's full strength, and one of a level's
		dim ambient: each darkened to between a tenth and a third, never
		below zero, warm (red kept most, blue least) */
		real_rgb_color full = { 1.0f, 1.0f, 1.0f };
		real_rgb_color dim = { 0.3f, 0.32f, 0.36f };

		royale_vehicles_burnt_color(&full);
		CHECK(full.red >= 0.1f && full.red <= 0.34f, "red kept at %.3f of full", full.red);
		CHECK(full.green >= 0.1f && full.green <= 0.34f, "green kept at %.3f of full", full.green);
		CHECK(full.blue >= 0.1f && full.blue <= 0.34f, "blue kept at %.3f of full", full.blue);
		CHECK(full.red >= full.green && full.green >= full.blue, "not warm: %.3f %.3f %.3f", full.red, full.green,
			full.blue);
		royale_vehicles_burnt_color(&dim);
		CHECK(dim.red > 0.0f && dim.red < 0.3f * 0.34f && dim.green > 0.0f && dim.green < 0.32f * 0.34f &&
			dim.blue > 0.0f && dim.blue < 0.36f * 0.34f, "a dim light kept at %.3f %.3f %.3f", dim.red, dim.green,
			dim.blue);
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
