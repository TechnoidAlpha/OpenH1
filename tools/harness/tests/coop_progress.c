#include "harness.h"

/* A network co-op host's measure of how far along each player is (players.c's
players_coop_progress: the trigger volume the scripts last found each player
in, and when the scripts first found anyone in each volume and each BSP),
which a team wipe regroups by, and its place among a demo's later parts
(demo.c's demo_later_parts_held): a demo recorded before it holds the parts
before it and still plays, and the measure goes through a G record and back
as it was. */
#include "config.inc"
#define csmemset memset
#define VALID_INDEX(index, count) ((index) >= 0 && (index) < (count))
#define _object_mask_unit 1
struct unit_datum { struct { long player_index; } unit; };
struct object_datum { int unused; };
static struct unit_datum units[4];
static long tick;
static short structure_bsp;
static long game_time_get(void) { return tick; }
static short global_structure_bsp_index_get(void) { return structure_bsp; }
static boolean network_coop_active(void) { return TRUE; }
static short game_connection(void) { return _game_connection_network_server; }
static struct object_datum *object_try_and_get_and_verify_type(long index, long mask)
{
	(void)mask;
	return index >= 0 && index < 4 ? (struct object_datum *)&units[index] : NULL;
}
static struct unit_datum *unit_get(long index) { return &units[index]; }
/* (the later parts before the measure: the revert's stamp, the map's save, the scripted camera's time) */
static long stamp, camera_time;
static char saving;
static void *game_state_port_demo_state(long *size) { *size = sizeof(stamp); return &stamp; }
static void *main_port_demo_saving_state(long *size) { *size = sizeof(saving); return &saving; }
static void *scripted_camera_port_demo_state(long *size) { *size = sizeof(camera_time); return &camera_time; }
void *players_coop_progress_port_demo_state(long *size);
#include "under_test.inc"

/* the state's size with every later part, as a G record of this build's
holds it after the parts before them (any size: those are not looked at) */
#define EARLIER_PARTS 100UL

static unsigned long later_size(short parts)
{
	unsigned long size = 0;
	long part_size;
	short part;

	for (part = 0; part < parts && demo_outside_later_part(part, &part_size); part++)
		size += (unsigned long)part_size;
	return size;
}

/* player a (unit a) found by the scripts in volume v at tick t, on BSP b */
static void found(long a, short v, long t, short b)
{
	tick = t;
	structure_bsp = b;
	players_coop_note_volume(v, a);
}

int main(int argc, char **argv)
{
	const char *case_name = argv[1];
	unsigned long whole = EARLIER_PARTS + later_size(32);
	short index;

	for (index = 0; index < 4; index++)
		units[index].unit.player_index = index;
	players_coop_progress_forget();

	CASE("held_all")
	{
		CHECK(demo_later_parts_held(whole, whole) == 4, "this build's G record does not hold its four later parts");
	}
	CASE("held_before_progress")
	{
		/* a demo recorded before the measure: the three parts before it */
		CHECK(demo_later_parts_held(EARLIER_PARTS + later_size(3), whole) == 3,
			"a demo recorded before the measure of progress is refused");
	}
	CASE("held_none")
	{
		CHECK(demo_later_parts_held(EARLIER_PARTS, whole) == 0, "a demo recorded before the later parts is refused");
	}
	CASE("held_other")
	{
		CHECK(demo_later_parts_held(whole - 1, whole) == NONE, "a G record of another size is taken");
		CHECK(demo_later_parts_held(whole + 4, whole) == NONE, "a larger G record is taken");
	}
	CASE("ahead")
	{
		/* both pass volume 3; then player 1 reaches volume 7, the team's newest; player 0
		goes back into volume 3, found long before */
		found(0, 3, 100, 0);
		found(1, 3, 110, 0);
		found(1, 7, 500, 0);
		found(0, 3, 600, 0);
		CHECK(players_coop_progress_ahead(&players_coop_progress.now, 1, 0), "the player in the newest volume is not ahead");
		CHECK(!players_coop_progress_ahead(&players_coop_progress.now, 0, 1), "going back into an old volume is ahead");
		/* the BSP first: player 0 then found on BSP 2, which the team first comes to after
		volume 7, in a volume found long before (on BSP 0: it crosses the BSPs' seam) */
		found(0, 9, 50, 0);
		CHECK(!players_coop_progress_ahead(&players_coop_progress.now, 0, 1), "an old volume is ahead");
		found(0, 9, 700, 2);
		CHECK(players_coop_progress_ahead(&players_coop_progress.now, 0, 1), "the newer BSP does not come first");
	}
	CASE("unknown")
	{
		/* nobody found anywhere (a game loaded from a saved game): nobody ahead, the host's
		player then */
		CHECK(!players_coop_progress_ahead(&players_coop_progress.now, 0, 1) &&
			!players_coop_progress_ahead(&players_coop_progress.now, 1, 0), "a player found nowhere is ahead");
		found(1, 2, 10, 0);
		CHECK(players_coop_progress_ahead(&players_coop_progress.now, 1, 0), "a player found is not ahead of one found nowhere");
		players_coop_progress_forget();
		CHECK(!players_coop_progress_ahead(&players_coop_progress.now, 1, 0), "the measure kept after a saved game's load");
	}
	CASE("round_trip")
	{
		/* the measure, recorded as a G record's later part and written back over the
		playback's own, says the same */
		static unsigned char record[sizeof(players_coop_progress)];
		long size;
		void *address;

		found(0, 5, 100, 1);
		found(1, 6, 200, 1);
		players_coop_progress.checkpoint = players_coop_progress.now;
		address = players_coop_progress_port_demo_state(&size);
		CHECK(size == (long)sizeof(record), "the part's size is not the measure's");
		memcpy(record, address, (size_t)size);
		players_coop_progress_forget();
		memcpy(players_coop_progress_port_demo_state(&size), record, (size_t)size);
		CHECK(players_coop_progress_ahead(&players_coop_progress.now, 1, 0), "the measure lost through the demo");
		CHECK(players_coop_progress_ahead(&players_coop_progress.checkpoint, 1, 0), "the checkpoint's measure lost");
	}
	return 0;
}
