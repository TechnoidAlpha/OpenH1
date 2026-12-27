/*
ROYALE_LOOT.C (test)

The real loot plan of Royale (port/linux/game/royale_loot.c): each loot
spot's kind drawn by its tier's rarity weights among the kinds the map has,
the supply pods' spots, times and contents, all from the match's seed with
the game's seeded random (seed_random_range, random_math.c). The same seed
must give the same plan (every machine draws its own); another seed another.
Then the rules of the game's side, and the host's tick as it asks them.
test_royale_loot.py takes the code (generated.inc).
*/

#include "harness.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define NUMBEROF(array) ((long)(sizeof(array) / sizeof((array)[0])))
#define csmemset memset

struct player_datum { long unit_index; };
struct data_iterator { long datum_index; };

#include "generated.inc"

/* ---------- the host's tick, its sweeps counted */
static struct { boolean started, placed; } royale_loot;
static enum royale_phase fake_phase;
static long fake_phase_time, fake_sweeps;
static short fake_guards;
static struct data_array *player_data;

static boolean network_game_distributed_client(void) { return FALSE; }
static boolean royale_active(void) { return TRUE; }
static enum royale_phase royale_phase(void) { return fake_phase; }
static long royale_phase_time(void) { return fake_phase_time; }
static long royale_seconds_to_ticks(real seconds) { return (long)(seconds * 30.0f); }
static short glassed_ai_covenant_units(long const **units) { *units = NULL; return fake_guards; }
static void data_iterator_new(struct data_iterator *iterator, struct data_array *data) { }
static void *data_iterator_next(struct data_iterator *iterator) { return NULL; }
static void royale_loot_note_held(void) { }
static void royale_loot_purge(void) { fake_sweeps++; }
static void royale_loot_place_ground(void) { }
static void royale_loot_give_kit(long player_index) { }
static void royale_loot_pods_tick(void) { }

#include "tick.inc"

/* the sweeps of one tick, the ground loot placed or not */
static long swept(boolean placed, enum royale_phase phase, long phase_time, short guards)
{
	royale_loot.started = TRUE;
	royale_loot.placed = placed;
	fake_phase = phase;
	fake_phase_time = phase_time;
	fake_guards = guards;
	fake_sweeps = 0;
	royale_loot_tick();
	CHECK(royale_loot.placed, "the ground loot not placed");
	return fake_sweeps;
}

/* b30's kinds: no shotgun, sniper rifle or fuel rod gun */
static unsigned long const b30 = (1UL << NUMBER_OF_ROYALE_LOOT_KINDS) - 1 &
	~(1UL << ROYALE_LOOT_SHOTGUN) & ~(1UL << ROYALE_LOOT_SNIPER_RIFLE) & ~(1UL << ROYALE_LOOT_FUEL_ROD);
static unsigned long const every = (1UL << NUMBER_OF_ROYALE_LOOT_KINDS) - 1;

static short tiers[ROYALE_MAXIMUM_LOOT_SPOTS];
static struct royale_loot_plan first, second;

static void tiers_all(short tier)
{
	long index;

	for (index = 0; index < ROYALE_MAXIMUM_LOOT_SPOTS; index++)
		tiers[index] = tier;
}

static void tiers_mixed(void)
{
	long index;

	for (index = 0; index < ROYALE_MAXIMUM_LOOT_SPOTS; index++)
		tiers[index] = (short)(index % NUMBER_OF_ROYALE_LOOT_TIERS);
}

static short rarity_of(byte kind)
{
	return kind == ROYALE_LOOT_KIND_NONE ? NONE : royale_loot_kinds[kind].rarity;
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	unsigned long seed;
	long index;

	CASE("determinism")
	{
		/* the same seed: the same plan, spot for spot, pod for pod */
		tiers_mixed();
		for (seed = 1; seed < 50; seed++)
		{
			royale_loot_plan_make(seed * 2654435761UL, tiers, 300, 12, b30, &first);
			royale_loot_plan_make(seed * 2654435761UL, tiers, 300, 12, b30, &second);
			CHECK(!memcmp(&first, &second, sizeof(first)), "seed %lu: two plans differ", seed);
		}
		/* another seed: another plan */
		royale_loot_plan_make(1234, tiers, 300, 12, b30, &first);
		royale_loot_plan_make(1235, tiers, 300, 12, b30, &second);
		CHECK(memcmp(first.spot_kinds, second.spot_kinds, sizeof(first.spot_kinds)),
			"seeds 1234 and 1235 give the same ground loot");
		return 0;
	}
	CASE("tiers")
	{
		/* the rarities fall near their tier's weights over many spots */
		long counts[NUMBER_OF_ROYALE_LOOT_TIERS][1 + NUMBER_OF_ROYALE_LOOT_RARITIES];
		long total = 0;
		short tier;
		short rarity;

		memset(counts, 0, sizeof(counts));
		for (tier = 0; tier < NUMBER_OF_ROYALE_LOOT_TIERS; tier++)
		{
			tiers_all(tier);
			for (seed = 0; seed < 40; seed++)
			{
				royale_loot_plan_make(seed, tiers, ROYALE_MAXIMUM_LOOT_SPOTS, 0, every, &first);
				for (index = 0; index < first.spot_count; index++)
					counts[tier][1 + rarity_of(first.spot_kinds[index])]++;
			}
		}
		for (rarity = 0; rarity <= NUMBER_OF_ROYALE_LOOT_RARITIES; rarity++)
			total += royale_loot_tier_weights[0][rarity];
		for (tier = 0; tier < NUMBER_OF_ROYALE_LOOT_TIERS; tier++)
		{
			long weight_total = 0;

			for (rarity = 0; rarity <= NUMBER_OF_ROYALE_LOOT_RARITIES; rarity++)
				weight_total += royale_loot_tier_weights[tier][rarity];
			for (rarity = 0; rarity <= NUMBER_OF_ROYALE_LOOT_RARITIES; rarity++)
			{
				real expected = (real)royale_loot_tier_weights[tier][rarity] / (real)weight_total;
				real seen = (real)counts[tier][rarity] / (real)(40 * ROYALE_MAXIMUM_LOOT_SPOTS);

				CHECK(seen > expected - 0.02f && seen < expected + 0.02f,
					"tier %d, rarity %d: %.3f of the spots, %.3f expected", tier, rarity - 1, seen, expected);
				if (!royale_loot_tier_weights[tier][rarity])
					CHECK(!counts[tier][rarity], "tier %d drew rarity %d, weighted 0", tier, rarity - 1);
			}
		}
		/* a common spot is mostly common loot; a legendary one never empty nor common */
		CHECK(counts[ROYALE_LOOT_COMMON][1 + ROYALE_LOOT_RARITY_COMMON] > counts[ROYALE_LOOT_COMMON][1 + ROYALE_LOOT_RARITY_RARE] * 5,
			"common spots are not mostly common loot");
		CHECK(!counts[ROYALE_LOOT_LEGENDARY][0] && !counts[ROYALE_LOOT_LEGENDARY][1 + ROYALE_LOOT_RARITY_COMMON],
			"a legendary spot was empty or common");
		(void)total;
		return 0;
	}
	CASE("available")
	{
		/* only the kinds the map has; a rare roll on a map without rare
		weapons becomes common loot */
		unsigned long no_rare = b30 & ~(1UL << ROYALE_LOOT_ROCKET_LAUNCHER);
		long rockets = 0;

		tiers_all(ROYALE_LOOT_LEGENDARY);
		for (seed = 0; seed < 20; seed++)
		{
			royale_loot_plan_make(seed, tiers, ROYALE_MAXIMUM_LOOT_SPOTS, 8, b30, &first);
			for (index = 0; index < first.spot_count; index++)
			{
				byte kind = first.spot_kinds[index];

				CHECK(kind != ROYALE_LOOT_KIND_NONE && (b30 & (1UL << kind)), "spot %ld: kind %d not on the map", index, kind);
				rockets += kind == ROYALE_LOOT_ROCKET_LAUNCHER;
			}
			royale_loot_plan_make(seed, tiers, ROYALE_MAXIMUM_LOOT_SPOTS, 8, no_rare, &first);
			for (index = 0; index < first.spot_count; index++)
				CHECK(rarity_of(first.spot_kinds[index]) != ROYALE_LOOT_RARITY_RARE, "a rare kind on a map without");
		}
		CHECK(rockets > 0, "b30's rare loot never drew its rocket launcher");
		return 0;
	}
	CASE("pods")
	{
		/* a few pods on distinct spots, in order, each full of loot */
		tiers_all(ROYALE_LOOT_COMMON);
		for (seed = 0; seed < 200; seed++)
		{
			short pod;

			royale_loot_plan_make(seed, tiers, 10, 5, b30, &first);
			CHECK(first.pod_count == ROYALE_LOOT_POD_COUNT, "%d pods", first.pod_count);
			for (pod = 0; pod < first.pod_count; pod++)
			{
				short other;
				short item;

				CHECK(first.pods[pod].spot >= 0 && first.pods[pod].spot < 5, "pod %d on spot %d", pod, first.pods[pod].spot);
				for (other = 0; other < pod; other++)
				{
					CHECK(first.pods[other].spot != first.pods[pod].spot, "seed %lu: pods %d and %d share spot %d", seed,
						other, pod, first.pods[pod].spot);
					CHECK(first.pods[other].drop_second < first.pods[pod].drop_second, "pods out of order");
				}
				for (item = 0; item < ROYALE_LOOT_POD_ITEMS; item++)
					CHECK(rarity_of(first.pods[pod].kinds[item]) >= ROYALE_LOOT_RARITY_RARE, "a pod holds common loot or none");
			}
		}
		royale_loot_plan_make(1, tiers, 10, 2, b30, &first);
		CHECK(first.pod_count == 2, "two pod spots, %d pods", first.pod_count);
		royale_loot_plan_make(1, tiers, 10, 0, b30, &first);
		CHECK(first.pod_count == 0, "no pod spots, %d pods", first.pod_count);
		return 0;
	}
	CASE("stable")
	{
		/* a spot's tier changes only its own loot: each spot takes as much
		of the seed */
		/* (the first spots common, some of them empty, then legendary,
		never empty) */
		tiers_mixed();
		for (index = 0; index < 20; index++)
			tiers[index] = ROYALE_LOOT_COMMON;
		royale_loot_plan_make(99, tiers, 200, 4, b30, &first);
		for (index = 0; index < 20; index++)
			CHECK(index < 19 || memchr(first.spot_kinds, ROYALE_LOOT_KIND_NONE, 20), "no empty spot to test with");
		for (index = 0; index < 20; index++)
			tiers[index] = ROYALE_LOOT_LEGENDARY;
		royale_loot_plan_make(99, tiers, 200, 4, b30, &second);
		CHECK(!memcmp(first.spot_kinds + 20, second.spot_kinds + 20, 180), "a tier changed shifts later spots' loot");
		CHECK(!memcmp(first.pods, second.pods, sizeof(first.pods)), "a tier changed shifts the pods");
		return 0;
	}
	/* a pod falls at its time into PLAY from the match clock, or at
	ENDGAME's start if that comes first (also straight from the drop) */
	CASE("pod-clock")
	{
		CHECK(royale_loot_pod_fall_start(NONE, NONE, 100) == NONE, "a pod before PLAY");
		CHECK(royale_loot_pod_fall_start(500, NONE, 100) == 600, "in PLAY: %ld", royale_loot_pod_fall_start(500, NONE, 100));
		CHECK(royale_loot_pod_fall_start(500, 550, 100) == 550, "ENDGAME first: %ld",
			royale_loot_pod_fall_start(500, 550, 100));
		CHECK(royale_loot_pod_fall_start(500, 700, 100) == 600, "ENDGAME after it fell: %ld",
			royale_loot_pod_fall_start(500, 700, 100));
		CHECK(royale_loot_pod_fall_start(500, 500, 100) == 500, "straight to ENDGAME: %ld",
			royale_loot_pod_fall_start(500, 500, 100));
		return 0;
	}
	/* the start kit: the lobby's and the drop's units, again after a seat's
	drop; never over a gulag fighter's, a gulag winner's (Royale's: Glassed's is
	owed the start kit again, test_royale_return_kit.py) or a redeployed one's
	weapons */
	CASE("kit")
	{
		CHECK(royale_loot_kit_action(ROYALE_PHASE_LOBBY, ROYALE_PLAYER_IN_PELICAN, FALSE, TRUE) == ROYALE_LOOT_KIT_GIVE,
			"no kit in the lobby");
		CHECK(royale_loot_kit_action(ROYALE_PHASE_LOBBY, ROYALE_PLAYER_IN_PELICAN, TRUE, TRUE) == ROYALE_LOOT_KIT_LEAVE,
			"a kitted unit kitted again");
		CHECK(royale_loot_kit_action(ROYALE_PHASE_INSERTION, ROYALE_PLAYER_FALLING, TRUE, FALSE) == ROYALE_LOOT_KIT_GIVE,
			"a rider out of the seat with nothing not kitted again");
		CHECK(royale_loot_kit_action(ROYALE_PHASE_PLAY, ROYALE_PLAYER_GULAG, FALSE, TRUE) == ROYALE_LOOT_KIT_KEEP,
			"a gulag fighter's unit not taken as their own");
		/* (the winner: the same unit, ALIVE then FALLING on the redeploy) */
		CHECK(royale_loot_kit_action(ROYALE_PHASE_PLAY, ROYALE_PLAYER_ALIVE, TRUE, TRUE) == ROYALE_LOOT_KIT_LEAVE,
			"a gulag winner's weapons taken");
		CHECK(royale_loot_kit_action(ROYALE_PHASE_PLAY, ROYALE_PLAYER_FALLING, TRUE, TRUE) == ROYALE_LOOT_KIT_LEAVE,
			"a redeployed player's weapons taken");
		CHECK(royale_loot_kit_action(ROYALE_PHASE_INSERTION, ROYALE_PLAYER_ALIVE, TRUE, TRUE) == ROYALE_LOOT_KIT_LEAVE,
			"a gulag winner of the drop's time disarmed");
		/* (a unit come after the drop, whatever it holds, is left so) */
		CHECK(royale_loot_kit_action(ROYALE_PHASE_PLAY, ROYALE_PLAYER_ALIVE, FALSE, TRUE) == ROYALE_LOOT_KIT_KEEP,
			"a unit of PLAY disarmed");
		return 0;
	}
	/* the sweep deletes only the map's own: never loot's, nor a weapon a unit
	held (a real drop); a loose start kit pistol goes */
	CASE("sweep")
	{
		long placed[] = { 11, 12 };
		long held[] = { 21, 22, 31 };
		long kits[] = { 31 };

		CHECK(royale_loot_purge_spares(11, placed, 2, held, 3, kits, 1), "loot's swept");
		CHECK(royale_loot_purge_spares(22, placed, 2, held, 3, kits, 1), "a real drop swept");
		CHECK(!royale_loot_purge_spares(40, placed, 2, held, 3, kits, 1), "the map's own spared");
		CHECK(!royale_loot_purge_spares(31, placed, 2, held, 3, kits, 1), "a loose kit pistol spared");
		return 0;
	}
	/* the sweep's times: before the ground loot, then each second of the
	lobby and the drop, until a Glassed game's guards are out: what one of
	them drops while others still land stays */
	CASE("sweep-clock")
	{
		short phase;
		long tick;

		for (phase = ROYALE_PHASE_LOBBY; phase <= ROYALE_PHASE_RESULTS; phase++)
			CHECK(swept(FALSE, phase, 7, 0) == 1, "phase %d: the map's own left under the ground loot", phase);
		CHECK(swept(FALSE, ROYALE_PHASE_LOBBY, 0, 0) == 1, "the map's own left under the ground loot of a held lobby");
		CHECK(!swept(TRUE, ROYALE_PHASE_LOBBY, 0, 0), "swept each tick of a lobby held at 0");
		CHECK(swept(TRUE, ROYALE_PHASE_LOBBY, 30, 0) == 1, "a second of the lobby not swept");
		CHECK(!swept(TRUE, ROYALE_PHASE_LOBBY, 31, 0), "the lobby swept between seconds");
		/* (the drop's first tick: the guards come after it) */
		CHECK(swept(TRUE, ROYALE_PHASE_INSERTION, 0, 0) == 1, "the drop's first tick not swept");
		CHECK(swept(TRUE, ROYALE_PHASE_INSERTION, 60, 0) == 1, "a second of a drop with no guards not swept");
		CHECK(!swept(TRUE, ROYALE_PHASE_INSERTION, 61, 0), "the drop swept between seconds");
		for (tick = 1; tick <= 120 * 30; tick++)
			CHECK(!swept(TRUE, ROYALE_PHASE_INSERTION, tick, 24), "a guard's drop swept at tick %ld of the drop", tick);
		for (phase = ROYALE_PHASE_PLAY; phase <= ROYALE_PHASE_RESULTS; phase++)
			CHECK(!swept(TRUE, phase, 60, 0), "phase %d swept", phase);
		return 0;
	}
	/* the boss's prize: always something, never a health pack, of each tier,
	and still a power-up now and then (camouflage or the overshield) */
	CASE("prize")
	{
		short tier;
		long powerups = 0;

		for (tier = 0; tier < NUMBER_OF_ROYALE_LOOT_TIERS; tier++)
		{
			for (seed = 0; seed < 400; seed++)
			{
				unsigned long prize_seed = seed * 2654435761UL; /* (spread, as a match seed is) */
				byte kind = royale_loot_prize_kind(&prize_seed, tier, b30);

				CHECK(kind != ROYALE_LOOT_HEALTH_PACK, "tier %d, seed %ld: a health pack as the prize", tier, (long)seed);
				CHECK(tier == ROYALE_LOOT_COMMON || kind != ROYALE_LOOT_KIND_NONE, "tier %d, seed %ld: no prize", tier, (long)seed);
				powerups += kind == ROYALE_LOOT_CAMOUFLAGE || kind == ROYALE_LOOT_OVERSHIELD;
			}
		}
		CHECK(powerups > 0, "the prize never a power-up");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
