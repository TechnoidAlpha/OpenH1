/*
ROYALE_BEAM_BURN.C (test)

The real fire on the players of a Glassed game (royale_beam.c's
royale_beam_burn_tick, royale_beam_burn_step and royale_beam_damage_tick)
over made-up players, the fire behind a front along x: more the longer they
stay in it, by the shipped island file's [fire] table, until the last surge.
The damage it deals is added up here, each player's whole health 1.
test_royale_beam_burn.py takes the code (under_test.inc), the structures
(under_test_header.inc) and the file's numbers (under_test_numbers.inc).
*/

#include "harness.h"
#include <math.h>

#define VALID_INDEX(index, count) ((index) >= 0 && (index) < (count))
#define csmemset memset
enum { _object_dead_bit = 2 };

#include "under_test_header.inc"

#define HEALTH 150.0f
#define LAST_SURGE 12150

struct player_datum { long unit_index; };
struct unit_datum
{
	struct { unsigned long damage_flags; real body_vitality, shield_vitality; real_point3d position; } object;
};
struct data_iterator { long next; long datum_index; };
struct damage_data
{
	long definition_index;
	real_point3d origin, epicenter;
	real_vector3d direction;
	real scale, multiplier;
	long location;
};

static struct
{
	long damage;
	real damage_per_point;
	struct { real damage_per_second; real front; } status;
	long fire_death_ticks[ROYALE_MAXIMUM_PLAYERS];
	real ticks_per_second;
	long ticks;
} royale_beam;
static struct royale_beam_fire royale_beam_fire;
static struct royale_beam_burn royale_beam_burns[ROYALE_MAXIMUM_PLAYERS];

/* the players: an id of 0 where there is none */
static long ids[ROYALE_MAXIMUM_PLAYERS];
/* (the rules') the player who holds each slot */
static long holders[ROYALE_MAXIMUM_PLAYERS];
static long royale_slot_player(long slot) { return holders[slot] ? holders[slot] : NONE; }
/* the fire's record as a death by it found it, read inside the hit */
static long died_heat, died_back;
static real died_share;
static void royale_beam_burn_record(long player_index, long *heat, real *share, long *back);
static struct player_datum players[ROYALE_MAXIMUM_PLAYERS];
static struct unit_datum units[ROYALE_MAXIMUM_PLAYERS];
static enum royale_player_state states[ROYALE_MAXIMUM_PLAYERS];
/* what the fire has dealt each, of their health, and its last hit */
static double taken[ROYALE_MAXIMUM_PLAYERS];
static real last_hit[ROYALE_MAXIMUM_PLAYERS];
static int hits[ROYALE_MAXIMUM_PLAYERS];
static void *player_data;
static boolean client;
static char log_text[65536];
static real_vector3d const down = { 0.0f, 0.0f, -1.0f };
static real_vector3d const *global_down3d = &down;

static boolean network_game_distributed_client(void) { return client; }
static boolean royale_glassed(void) { return TRUE; }
static long royale_match_time(void) { return royale_beam.ticks; }
static long last_surge = LAST_SURGE;
static long royale_beam_last_surge_start(void) { return last_surge; }
static enum royale_player_state royale_player_state(long index) { return states[DATUM_INDEX_TO_ABSOLUTE_INDEX(index)]; }
static struct player_datum *player_try_and_get(long index) { return &players[DATUM_INDEX_TO_ABSOLUTE_INDEX(index)]; }
/* (the test's) squads of two: slots 0 and 1, 2 and 3 ... */
static boolean royale_glassed_mates(long index, long other)
{
	return index != other && DATUM_INDEX_TO_ABSOLUTE_INDEX(index) / 2 == DATUM_INDEX_TO_ABSOLUTE_INDEX(other) / 2;
}

static void platform_log(char const *format, ...)
{
	size_t used = strlen(log_text);
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(log_text + used, sizeof(log_text) - used, format, arguments);
	va_end(arguments);
	used = strlen(log_text);
	snprintf(log_text + used, sizeof(log_text) - used, "\n");
}

static void data_iterator_new(struct data_iterator *iterator, void *data)
{
	(void)data;
	iterator->next = 0;
	iterator->datum_index = NONE;
}

static void *data_iterator_next(struct data_iterator *iterator)
{
	while (iterator->next < ROYALE_MAXIMUM_PLAYERS)
	{
		long slot = iterator->next++;

		if (ids[slot])
		{
			iterator->datum_index = ids[slot];
			return &players[slot];
		}
	}
	return NULL;
}

static struct unit_datum *unit_try_and_get(long index) { return index == NONE ? NULL : &units[index]; }
static struct unit_datum *unit_get(long index) { return &units[index]; }
static void object_get_origin(long index, real_point3d *origin) { *origin = units[index].object.position; }
static real object_get_maximum_body_vitality(long index, boolean ignore) { (void)index; (void)ignore; return HEALTH / 2; }
static real object_get_maximum_shield_vitality(long index, boolean ignore) { (void)index; (void)ignore; return HEALTH / 2; }
static real royale_beam_depth(real_point3d const *point) { return royale_beam.status.front - point->x; }
static void scenario_location_from_point(long *location, real_point3d const *point) { (void)point; *location = 0; }
static void damage_data_new(struct damage_data *damage, long definition_index)
{
	memset(damage, 0, sizeof(*damage));
	damage->definition_index = definition_index;
}

static void object_cause_damage(struct damage_data *damage, long unit_index, int a, int b, int c, void *d)
{
	(void)a; (void)b; (void)c; (void)d;
	last_hit[unit_index] = damage->multiplier;
	taken[unit_index] += (double)damage->multiplier / HEALTH;
	hits[unit_index]++;
	if (taken[unit_index] >= 1.0)
	{
		units[unit_index].object.damage_flags |= FLAG(_object_dead_bit);
		royale_beam_burn_record(ids[unit_index], &died_heat, &died_share, &died_back);
	}
}

#include "under_test.inc"

/* the shipped file's table at 30 ticks a second, its stage at 3 in the
hundred a second, the fire on everything west of 0 */
static void world(void)
{
	struct royale_glassed_fire file = SHIPPED_FIRE;
	long slot;

	memset(&royale_beam, 0, sizeof(royale_beam));
	memset(&royale_beam_fire, 0, sizeof(royale_beam_fire));
	memset(royale_beam_burns, 0, sizeof(royale_beam_burns));
	memset(ids, 0, sizeof(ids));
	memset(holders, 0, sizeof(holders));
	died_heat = died_back = 0;
	died_share = 0.0f;
	memset(units, 0, sizeof(units));
	memset(taken, 0, sizeof(taken));
	memset(hits, 0, sizeof(hits));
	log_text[0] = 0;
	client = FALSE;
	royale_beam.damage = 1;
	royale_beam.damage_per_point = 1.0f;
	royale_beam.status.damage_per_second = 0.03f;
	royale_beam.ticks_per_second = 30.0f;
	for (slot = 0; slot < ROYALE_MAXIMUM_PLAYERS; slot++)
		royale_beam.fire_death_ticks[slot] = NONE;
	royale_beam_fire_set(&royale_beam_fire, &file, royale_beam.ticks_per_second);
}

static void stand(long slot, boolean inside)
{
	units[slot].object.position.x = inside ? -10.0f : 10.0f;
}

static void join(long slot, short salt, boolean inside)
{
	ids[slot] = holders[slot] = ((long)salt << 16) | slot;
	players[slot].unit_index = slot;
	states[slot] = ROYALE_PLAYER_ALIVE;
	stand(slot, inside);
}

static void run_ticks(long count)
{
	while (count-- > 0)
	{
		royale_beam_burn_tick();
		royale_beam_damage_tick();
		royale_beam.ticks++;
	}
}

/* a slot's count after a tick, and the share the fire took of it */
static real share_of(long slot)
{
	return royale_beam_burns[slot].share;
}

/* the share the fire took as a share of what the time in it alone gives */
static real lighter(long slot)
{
	return share_of(slot) / royale_beam_build_share(&royale_beam_fire, royale_beam_burns[slot].heat);
}

/* the fire's damage to a slot, in seconds of the stage's */
static double seconds_of(long slot)
{
	return taken[slot] / 0.03;
}

static boolean near(double a, double b, double slack)
{
	return fabs(a - b) <= slack;
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("build-up")
	{
		long ticks = 0;

		world();
		join(0, 1, TRUE);
		run_ticks(30);
		CHECK(near(seconds_of(0), 0.56, 0.05), "1 s cost %.3f s of the stage's damage", seconds_of(0));
		run_ticks(120);
		CHECK(near(seconds_of(0), 3.99, 0.05), "5 s cost %.3f", seconds_of(0));
		run_ticks(300);
		CHECK(near(seconds_of(0), 15.2, 0.05), "15 s cost %.3f", seconds_of(0));
		run_ticks(600);
		CHECK(royale_beam_burns[0].inside == 600, "the count %ld, not stopped at 20 s", royale_beam_burns[0].inside);
		CHECK(share_of(0) == 2.0f, "past 20 s: %.3f", share_of(0));
		CHECK(royale_beam_build_share(&royale_beam_fire, 900) == 2.0f, "%s", "more than the most");
		world();
		join(0, 1, TRUE);
		while (taken[0] < 1.0 && ticks < 3000)
		{
			run_ticks(1);
			ticks++;
		}
		CHECK(near(ticks / 30.0, 24.7, 0.05), "a full player dead after %.2f s", ticks / 30.0);
		CHECK(strstr(log_text, "slot 0 in the fire, sweep tick 0\n"), "%s", log_text);
		return 0;
	}
	CASE("build-no-surges")
	{
		/* a file with no surges has no last one: the time in the fire counts */
		last_surge = NONE;
		world();
		join(0, 1, TRUE);
		run_ticks(900);
		CHECK(share_of(0) == 2.0f, "with no surges, 30 s in: %.3f", share_of(0));
		return 0;
	}
	CASE("build-in-and-out")
	{
		short time;

		world();
		join(0, 1, TRUE);
		for (time = 0; time < 20; time++)
		{
			stand(0, TRUE);
			run_ticks(30);
			stand(0, FALSE);
			run_ticks(60);
		}
		CHECK(royale_beam_burns[0].inside == 600, "1 s in, 2 s out for 60 s: %ld", royale_beam_burns[0].inside);
		stand(0, TRUE);
		run_ticks(1);
		CHECK(share_of(0) == 2.0f, "and back in at %.3f", share_of(0));
		world();
		join(0, 1, TRUE);
		run_ticks(300);
		stand(0, FALSE);
		run_ticks(180);
		CHECK(royale_beam_burns[0].inside == 300, "6 s out: %ld", royale_beam_burns[0].inside);
		CHECK(!strstr(log_text, "cooled"), "%s", log_text);
		run_ticks(299);
		CHECK(royale_beam_burns[0].inside == 1, "a tick short of 16 s out: %ld", royale_beam_burns[0].inside);
		run_ticks(1);
		CHECK(royale_beam_burns[0].inside == 0, "16 s out: %ld", royale_beam_burns[0].inside);
		CHECK(strstr(log_text, "slot 0 cooled"), "%s", log_text);
		/* (the hold starts again on each way out) */
		stand(0, TRUE);
		run_ticks(30);
		stand(0, FALSE);
		run_ticks(150);
		stand(0, TRUE);
		run_ticks(1);
		stand(0, FALSE);
		run_ticks(180);
		CHECK(royale_beam_burns[0].inside == 31, "a touch starts the hold again: %ld", royale_beam_burns[0].inside);
		return 0;
	}
	CASE("build-just-back")
	{
		static enum royale_player_state const from[] =
			{ ROYALE_PLAYER_GULAG, ROYALE_PLAYER_SPECTATING, ROYALE_PLAYER_GULAG };
		/* (by Pelican and fall, the same from a beacon; and dropped at once) */
		static short const aboard[] = { 100, 100, 0 };
		short way;
		long tick;

		for (way = 0; way < 3; way++)
		{
			long light = 0;

			world();
			join(0, 1, TRUE);
			units[0].object.body_vitality = 1.0f;
			units[0].object.shield_vitality = 0.5f;
			run_ticks(600);
			states[0] = from[way];
			run_ticks(30);
			if (aboard[way])
			{
				states[0] = ROYALE_PLAYER_IN_PELICAN;
				run_ticks(aboard[way]);
			}
			states[0] = ROYALE_PLAYER_FALLING;
			run_ticks(100);
			CHECK(royale_beam_burns[0].back == 300, "way %d: the time run in the air, %ld left", way,
				royale_beam_burns[0].back);
			states[0] = ROYALE_PLAYER_ALIVE;
			for (tick = 0; tick < 600; tick++)
			{
				run_ticks(1);
				if (near(lighter(0), 0.5, 1e-5))
				{
					CHECK(tick == light, "way %d: lighter again at tick %ld", way, tick);
					light++;
				}
				else
					CHECK(near(lighter(0), 1.0, 1e-5), "way %d, tick %ld: %.3f", way, tick, lighter(0));
			}
			CHECK(light == 300, "way %d: lighter for %ld ticks from standing", way, light);
			CHECK(royale_beam_burns[0].inside == 600, "way %d: the count %ld", way, royale_beam_burns[0].inside);
			CHECK(strstr(log_text, "slot 0 just back"), "%s", log_text);
			CHECK(strstr(log_text, "lighter fire over (time), health 1.000, shields 0.500"), "%s", log_text);
		}
		/* (lands in the fire: half of half) */
		world();
		join(0, 1, TRUE);
		states[0] = ROYALE_PLAYER_GULAG;
		run_ticks(1);
		states[0] = ROYALE_PLAYER_ALIVE;
		run_ticks(1);
		CHECK(share_of(0) == 0.25f, "a returner's first tick: %.3f", share_of(0));
		/* (the first drop: nothing of it) */
		world();
		join(0, 1, TRUE);
		states[0] = ROYALE_PLAYER_IN_PELICAN;
		run_ticks(100);
		states[0] = ROYALE_PLAYER_FALLING;
		run_ticks(100);
		states[0] = ROYALE_PLAYER_ALIVE;
		run_ticks(1);
		CHECK(near(lighter(0), 1.0, 1e-5), "the first drop: %.3f", lighter(0));
		CHECK(!strstr(log_text, "just back"), "%s", log_text);
		return 0;
	}
	CASE("build-back-hurt")
	{
		world();
		join(0, 1, TRUE);
		join(1, 1, FALSE);
		join(2, 1, FALSE);
		states[0] = ROYALE_PLAYER_GULAG;
		run_ticks(1);
		states[0] = ROYALE_PLAYER_ALIVE;
		run_ticks(30);
		royale_beam_player_hurt(ids[0], ids[0]);
		run_ticks(1);
		CHECK(near(lighter(0), 0.5, 1e-5), "%s", "their own hurt ended it");
		royale_beam_player_hurt(ids[0], ids[1]);
		run_ticks(1);
		CHECK(near(lighter(0), 0.5, 1e-5), "%s", "a squad-mate's hurt ended it");
		royale_beam_player_hurt(ids[2], ids[0]);
		royale_beam_player_hurt(NONE, ids[0]);
		run_ticks(1);
		CHECK(near(lighter(0), 0.5, 1e-5), "%s", "being hurt ended it");
		CHECK(!strstr(log_text, "lighter fire over"), "%s", log_text);
		royale_beam_player_hurt(ids[0], ids[2]);
		run_ticks(1);
		CHECK(near(lighter(0), 1.0, 1e-5), "after a hit on another squad: %.3f", lighter(0));
		CHECK(strstr(log_text, "slot 0's lighter fire over (they hurt another squad)"), "%s", log_text);
		/* a hit from the Pelican: they land with none */
		states[0] = ROYALE_PLAYER_SPECTATING;
		run_ticks(1);
		states[0] = ROYALE_PLAYER_IN_PELICAN;
		run_ticks(10);
		royale_beam_player_hurt(ids[0], ids[2]);
		states[0] = ROYALE_PLAYER_FALLING;
		run_ticks(10);
		states[0] = ROYALE_PLAYER_ALIVE;
		run_ticks(1);
		CHECK(near(lighter(0), 1.0, 1e-5), "hit while aboard: %.3f", lighter(0));
		return 0;
	}
	CASE("build-last-surge")
	{
		static long const tick[] = { LAST_SURGE, 13499, 13500, 20000 };
		short index;

		world();
		join(0, 1, TRUE);
		run_ticks(600);
		royale_beam.ticks = LAST_SURGE - 1;
		run_ticks(1);
		CHECK(share_of(0) == 2.0f, "the tick before 6:45: %.3f", share_of(0));
		join(1, 1, TRUE);
		for (index = 0; index < 4; index++)
		{
			royale_beam.ticks = tick[index];
			run_ticks(1);
			CHECK(share_of(0) == 1.0f, "hot, at sweep tick %ld: %.3f", tick[index], share_of(0));
			CHECK(share_of(1) == 1.0f, "cold, at sweep tick %ld: %.3f", tick[index], share_of(1));
		}
		/* (just back: before the last surge and in it) */
		world();
		join(0, 1, TRUE);
		states[0] = ROYALE_PLAYER_GULAG;
		royale_beam.ticks = LAST_SURGE - 100;
		run_ticks(1);
		states[0] = ROYALE_PLAYER_ALIVE;
		run_ticks(1);
		CHECK(share_of(0) == 0.25f, "just back before 6:45: %.3f", share_of(0));
		royale_beam.ticks = LAST_SURGE;
		run_ticks(1);
		CHECK(share_of(0) == 1.0f, "and as it comes: %.3f", share_of(0));
		states[0] = ROYALE_PLAYER_SPECTATING;
		run_ticks(1);
		states[0] = ROYALE_PLAYER_ALIVE;
		run_ticks(1);
		CHECK(share_of(0) == 1.0f, "back after 6:45: %.3f", share_of(0));
		return 0;
	}
	CASE("build-wash")
	{
		real start;
		real full;
		real top;

		world();
		start = royale_beam_build_share(&royale_beam_fire, 0);
		full = royale_beam_build_share(&royale_beam_fire, 120);
		top = royale_beam_build_share(&royale_beam_fire, 600);
		CHECK(near(royale_beam_wash(start, FALSE), 0.8, 1e-5), "at first %.3f", royale_beam_wash(start, FALSE));
		CHECK(near(royale_beam_wash(full, FALSE), 1.0, 1e-5), "full %.3f", royale_beam_wash(full, FALSE));
		CHECK(near(royale_beam_wash(top, FALSE), 1.4, 1e-5), "at the most %.3f", royale_beam_wash(top, FALSE));
		CHECK(royale_beam_wash(start, TRUE) == 1.0f, "in the last surge, cold: %.3f", royale_beam_wash(start, TRUE));
		CHECK(near(royale_beam_wash(top, TRUE), 1.4, 1e-5), "in the last surge, hot: %.3f",
			royale_beam_wash(top, TRUE));
		return 0;
	}
	CASE("record-at-death")
	{
		long heat, back;
		real share;

		/* the fire kills one long in it: the record read inside the hit holds
		what it died with */
		world();
		join(0, 1, TRUE);
		run_ticks(200);
		taken[0] = 0.9999;
		run_ticks(1);
		CHECK(units[0].object.damage_flags & FLAG(_object_dead_bit), "not dead");
		CHECK(died_heat == 200 && died_share > 0.9f, "it died with %ld ticks, share %f", died_heat, died_share);
		/* and the next tick of one out clears it */
		states[0] = ROYALE_PLAYER_SPECTATING;
		run_ticks(2);
		royale_beam_burn_record(ids[0], &heat, &share, &back);
		CHECK(heat == 0, "one out keeps %ld", heat);
		/* another player's number in the slot reads nothing */
		royale_beam_burn_record(ids[0] + 0x10000, &heat, &share, &back);
		CHECK(heat == 0 && share == 0.0f && back == 0, "another's record: %ld %f %ld", heat, share, back);
		return 0;
	}
	CASE("slot-swapped")
	{
		long heat, back;
		real share;

		/* one leaves and another joins inside one tick: nothing is kept */
		world();
		join(0, 1, TRUE);
		run_ticks(200);
		CHECK(royale_beam_burns[0].inside == 200, "count %ld", royale_beam_burns[0].inside);
		join(0, 2, TRUE);
		run_ticks(1);
		CHECK(royale_beam_burns[0].holder == ids[0] && royale_beam_burns[0].inside == 1,
			"the new one has %ld of the leaver's ticks", royale_beam_burns[0].inside);
		royale_beam_burn_record(ids[0] - 0x10000, &heat, &share, &back);
		CHECK(heat == 0 && share == 0.0f, "the leaver still read: %ld", heat);
		return 0;
	}
	CASE("build-cleared")
	{
		static enum royale_player_state const out[] =
			{ ROYALE_PLAYER_GULAG, ROYALE_PLAYER_SPECTATING, ROYALE_PLAYER_ELIMINATED };
		short index;

		world();
		join(0, 1, TRUE);
		for (index = 0; index < 3; index++)
		{
			states[0] = ROYALE_PLAYER_ALIVE;
			run_ticks(600);
			states[0] = out[index];
			run_ticks(1);
			CHECK(royale_beam_burns[0].inside == 0, "state %d keeps %ld", out[index], royale_beam_burns[0].inside);
		}
		/* (down, not out: the count stays) */
		states[0] = ROYALE_PLAYER_ALIVE;
		run_ticks(600);
		states[0] = ROYALE_PLAYER_DOWNED;
		run_ticks(1);
		CHECK(royale_beam_burns[0].inside == 600, "downed: %ld", royale_beam_burns[0].inside);
		/* a new player in the slot, the one before gone on the same tick */
		states[0] = ROYALE_PLAYER_ALIVE;
		join(0, 2, TRUE);
		run_ticks(1);
		CHECK(share_of(0) == 0.5f && royale_beam_burns[0].inside == 1, "a new player: %.3f, %ld", share_of(0),
			royale_beam_burns[0].inside);
		/* and one who leaves */
		run_ticks(600);
		ids[0] = 0;
		run_ticks(1);
		CHECK(royale_beam_burns[0].inside == 0 && royale_beam_burns[0].holder == 0, "%s", "a leaver's count kept");
		return 0;
	}
	CASE("each-their-own")
	{
		world();
		join(0, 1, TRUE);
		run_ticks(600);
		join(5, 1, TRUE);
		run_ticks(1);
		CHECK(near(last_hit[0], 2.0 * 0.001 * HEALTH, 1e-5), "the hot one: %f", last_hit[0]);
		CHECK(near(last_hit[5], 0.5 * 0.001 * HEALTH, 1e-5), "the cold one: %f", last_hit[5]);
		return 0;
	}
	CASE("who-burns")
	{
		static enum royale_player_state const state[] = { ROYALE_PLAYER_ALIVE, ROYALE_PLAYER_DOWNED,
			ROYALE_PLAYER_GULAG, ROYALE_PLAYER_IN_PELICAN, ROYALE_PLAYER_FALLING, ROYALE_PLAYER_SPECTATING,
			ROYALE_PLAYER_ALIVE };
		long slot;

		world();
		for (slot = 0; slot < 7; slot++)
		{
			join(slot, 1, slot < 6);
			states[slot] = state[slot];
		}
		run_ticks(30);
		for (slot = 0; slot < 7; slot++)
		{
			boolean burns = slot < 2;

			CHECK(hits[slot] == (burns ? 30 : 0), "slot %ld: %d hits", slot, hits[slot]);
			CHECK(royale_beam_burns[slot].inside == (burns ? 30 : 0), "slot %ld: count %ld", slot,
				royale_beam_burns[slot].inside);
		}
		return 0;
	}
	CASE("host-only")
	{
		world();
		client = TRUE;
		join(0, 1, TRUE);
		run_ticks(300);
		CHECK(royale_beam_burns[0].inside == 300, "a client's count %ld", royale_beam_burns[0].inside);
		CHECK(hits[0] == 0, "a client dealt %d hits", hits[0]);
		CHECK(!log_text[0], "a client logged %s", log_text);
		return 0;
	}
	CASE("plain-status")
	{
		world();
		join(0, 1, TRUE);
		run_ticks(600);
		CHECK(royale_beam.status.damage_per_second == 0.03f, "the stage's damage %f",
			royale_beam.status.damage_per_second);
		return 0;
	}
	CASE("royale-as-before")
	{
		/* (no table: the same sums, bit for bit) */
		volatile float per_tick = 0.03f / 30.0f;
		volatile float plain = per_tick * HEALTH / 1.0f;
		long tick;

		world();
		memset(&royale_beam_fire, 0, sizeof(royale_beam_fire));
		join(0, 1, TRUE);
		for (tick = 0; tick < 700; tick++)
		{
			run_ticks(1);
			CHECK(last_hit[0] == plain, "tick %ld: %.9f, not %.9f", tick, last_hit[0], plain);
		}
		CHECK(hits[0] == 700 && royale_beam_burns[0].inside == 0, "%s", "a count with no table");
		CHECK(!strstr(log_text, "in the fire"), "%s", log_text);
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
