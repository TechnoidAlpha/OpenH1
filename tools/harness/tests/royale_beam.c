/*
ROYALE_BEAM.C (test)

The real sweep of Royale's glassing beam (port/linux/game/royale_beam.c):
royale_beam_status_at, where the front is at a tick (each stage holds, then
moves its front from its start to its end over its duration; the last
stage's end stays), and how much damage it does; royale_beam_depth_at, how
far a point is behind the front (out of the bounds counts as behind); and
royale_beam_choose_side, the side drawn from the game's seed among the
config's; and royale_beam_margin_ahead, the margin some ticks from now, on
the game's clock and beam stood in for below. And royale_beam_door_keep,
Glassed's sealed door's glow kept on the passage's floor, a pocket over it
left out. test_royale_beam.py takes the code (under_test.inc,
under_test_ahead.inc).
*/

#include "harness.h"

#include <math.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define NUMBEROF(array) ((long)(sizeof(array) / sizeof((array)[0])))
#define PIN(value, least, most) ((value) < (least) ? (least) : (value) > (most) ? (most) : (value))
#define ROYALE_MAXIMUM_BEAM_STAGES 8
#define ROYALE_BEAM_PI 3.14159265f

typedef struct { real x, y; } real_point2d;
typedef struct { real i, j; } real_vector2d;
typedef struct { short y0, x0, y1, x1; } rectangle2d;

#include "under_test.inc"

/* Glassed's b30 ring (port/assets/glassed/b30.toml): creeps with no wait,
four surges (stages 1, 3, 5 and 7) at 2:30, 4:00, 5:30 and 6:45, all taken
at 7:30 */
static struct royale_beam_stage const ring_stages[] =
{
	{ 0.0f, 0.00f, 0.20f, 150.0f, 0.03f },
	{ 0.0f, 0.20f, 0.50f, 10.0f, 0.05f },
	{ 0.0f, 0.50f, 0.56f, 80.0f, 0.05f },
	{ 0.0f, 0.56f, 0.68f, 10.0f, 0.08f },
	{ 0.0f, 0.68f, 0.74f, 80.0f, 0.08f },
	{ 0.0f, 0.74f, 0.855f, 10.0f, 0.12f },
	{ 0.0f, 0.855f, 0.90f, 65.0f, 0.12f },
	{ 0.0f, 0.90f, 1.00f, 45.0f, 0.30f },
};
#define RING_SURGES ((1L << 1) | (1L << 3) | (1L << 5) | (1L << 7))

/* the share of the way round the box (-100, -50) .. (100, 150) of a point 45
off a side's middle or a corner (north, east, south, west, south-west) */
static real ring_share(short where)
{
	/* (the way round from the south side's west end: each side's middle, the
	south-west corner's quarter circle halfway) */
	real arc = 0.5f * ROYALE_BEAM_PI * 45.0f;
	real round = 2.0f * (200.0f + 200.0f + 2.0f * arc);
	real along[5] = { 200.0f + 200.0f + 2.0f * arc + 100.0f, 200.0f + arc + 100.0f, 100.0f,
		2.0f * 200.0f + 200.0f + 3.0f * arc + 100.0f, round - 0.5f * arc };

	return along[where] / round;
}

/* a ring on that box, its point there, its land the box itself */
static struct royale_beam_geometry ring_on(short where)
{
	struct royale_beam_geometry ring = { ROYALE_BEAM_RING, 0, { -100.0f, -50.0f, 100.0f, 150.0f } };

	bots_royale_land_from_box(&ring.box, NULL, &ring.land);
	royale_beam_ring_place(&ring, 45.0f, ring_share(where));
	return ring;
}

/* b30 as Glassed has it (port/assets/glassed/b30.toml): the play bounds, and
the land, a box round the shore with its corners cut; a ring's point at a
share of the way round */
static struct royale_beam_geometry b30_ring(real share)
{
	static float const corners[4] = { 127.5f, 113.5f, 135.0f, 116.0f };
	struct royale_beam_geometry ring = { ROYALE_BEAM_RING, 0, { -95.0f, -90.0f, 108.0f, 80.0f } };
	struct bots_royale_box land = { -80.5f, -80.0f, 102.5f, 76.5f };

	bots_royale_land_from_box(&land, corners, &ring.land);
	royale_beam_ring_place(&ring, 45.0f, share);
	return ring;
}

/* a grid of the land's points, a step apart (count of them) */
/* royale_beam_margin_ahead's world: the beam's state, the PLAY phase's
start and the match's time (ticks), and the margin now as the game asks it */
static struct
{
	boolean running;
	struct royale_beam_geometry geometry;
	short stage_count;
	struct royale_beam_stage stages[ROYALE_MAXIMUM_BEAM_STAGES];
	long surges;
	real ticks_per_second;
	struct royale_beam_status status;
	short surge_count;
	short gulag_surge;
	long play_start;
	long ticks;
	long damage;
} royale_beam;
static long play_start_time = NONE;
static long match_time;

static long royale_play_start_time(void)
{
	return play_start_time;
}

static long royale_match_time(void)
{
	return match_time;
}

static real royale_beam_margin(real_point3d const *point, boolean target)
{
	(void)target;
	if (!royale_beam.running)
		return BOTS_ROYALE_NO_BEAM;
	return royale_beam_margin_at(&royale_beam.geometry, royale_beam.status.front, point->x, point->y);
}

#include "under_test_ahead.inc"
#include "under_test_readers.inc"

/* the ring's sweep at a tick of PLAY, as royale_beam_tick keeps it */
static void sweep_at(long tick)
{
	royale_beam.play_start = 1;
	royale_beam.ticks = tick;
	royale_beam_ring_status_at(royale_beam.stages, royale_beam.stage_count, royale_beam.surges,
		royale_beam.ticks_per_second, tick, &royale_beam.status);
}

static short land_grid(struct bots_royale_land const *land, real step, real_point2d *points, short most)
{
	short count = 0;
	real x, y;

	for (x = -land->limit[4]; x <= land->limit[0]; x += step)
	{
		for (y = -land->limit[6]; y <= land->limit[2]; y += step)
		{
			if (count < most && bots_royale_land_contains(land, x, y))
			{
				points[count].x = x;
				points[count].y = y;
				count++;
			}
		}
	}
	return count;
}

/* how far a point is from the box (0 inside) */
static real off_box(struct royale_beam_geometry const *ring, real x, real y)
{
	real dx = MAX(MAX(ring->box.minimum_x - x, x - ring->box.maximum_x), 0.0f);
	real dy = MAX(MAX(ring->box.minimum_y - y, y - ring->box.maximum_y), 0.0f);

	return sqrtf(dx * dx + dy * dy);
}

/* two stages at 30 ticks a second: hold 10 s, 0 -> 0.5 over 20 s; hold 5 s,
0.5 -> 0.9 over 10 s (its damage the default's) */
static struct royale_beam_stage const stages[] =
{
	{ 10.0f, 0.0f, 0.5f, 20.0f, 3.0f },
	{ 5.0f, 0.5f, 0.9f, 10.0f, 0.0f },
};

static struct royale_bounds const bounds = { { -100.0f, -50.0f, 0.0f }, { 100.0f, 150.0f, 50.0f } };

static boolean near(real a, real b)
{
	return fabsf(a - b) < 1.0e-4f;
}

/* the damage a player standing at x, y takes over ticks [0, end): as the
game does it, a share of the stage's per second each tick behind the front */
static real damage_over(real x, real y, short side, long end)
{
	real total = 0.0f;
	long tick;

	for (tick = 0; tick < end; tick++)
	{
		struct royale_beam_status status;

		royale_beam_status_at(stages, 2, 30.0f, tick, &status);
		if (royale_beam_depth_at(&bounds, side, status.front, x, y) > 0.0f)
			total += status.damage_per_second / 30.0f;
	}
	return total;
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	struct royale_beam_status status;

	CASE("readers")
	{
		/* the surges at 2:30, 4:00, 5:30 and 6:45, the third closing the gulag */
		static long const tick[] = { 0, 4499, 4500, 9899, 9900, 12149, 12150, 20000 };
		static short const started[] = { 0, 0, 1, 2, 3, 3, 4, 4 };
		static short const stage[] = { 0, 0, 1, 4, 5, 6, 7, 7 };
		short index;

		memset(&royale_beam, 0, sizeof(royale_beam));
		CHECK(royale_beam_stage_now() == NONE && royale_beam_last_surge_start() == NONE &&
			royale_beam_damage_definition() == NONE && royale_beam_surges_started() == 0, "a beam read with none");
		royale_beam.running = TRUE;
		royale_beam.geometry.shape = ROYALE_BEAM_RING;
		royale_beam.stage_count = 8;
		memcpy(royale_beam.stages, ring_stages, sizeof(ring_stages));
		royale_beam.surges = RING_SURGES;
		royale_beam.surge_count = 4;
		royale_beam.gulag_surge = 3;
		royale_beam.ticks_per_second = 30.0f;
		royale_beam.damage = 7;
		royale_beam.play_start = NONE;
		CHECK(royale_beam_stage_now() == NONE, "a stage before PLAY");
		CHECK(royale_beam_surges_started() == 0, "a surge before PLAY");
		CHECK(royale_beam_damage_definition() == 7, "the damage's tag %ld", royale_beam_damage_definition());
		CHECK(royale_beam_last_surge_start() == 12150, "the last surge at %ld, not 12150",
			royale_beam_last_surge_start());
		for (index = 0; index < (short)NUMBEROF(tick); index++)
		{
			sweep_at(tick[index]);
			CHECK(royale_beam_surges_started() == started[index], "%d surges started at tick %ld, not %d",
				royale_beam_surges_started(), tick[index], started[index]);
			CHECK(royale_beam_stage_now() == stage[index], "stage %d at tick %ld, not %d", royale_beam_stage_now(),
				tick[index], stage[index]);
			CHECK(royale_beam_gulag_closed_ticks() == (tick[index] >= 9900 ? tick[index] - 9900 : NONE),
				"the gulag closed %ld ticks at tick %ld", royale_beam_gulag_closed_ticks(), tick[index]);
		}
		sweep_at(30000);
		CHECK(royale_beam_stage_now() == 7, "stage %d once the sweep is done", royale_beam_stage_now());
		royale_beam.geometry.shape = ROYALE_BEAM_LINE;
		royale_beam.surges = 0;
		royale_beam.surge_count = 0;
		CHECK(royale_beam_surges_started() == 0 && royale_beam_last_surge_start() == NONE &&
			royale_beam_gulag_closed_ticks() == NONE, "a line's surges read");
		return 0;
	}
	CASE("hold")
	{
		royale_beam_status_at(stages, 2, 30.0f, 0, &status);
		CHECK(status.stage == 0 && !status.moving, "the first tick is not the first stage's hold");
		CHECK(near(status.front, 0.0f) && near(status.target, 0.5f), "the hold's front %f, target %f",
			status.front, status.target);
		CHECK(status.ticks_to_move == 300, "the countdown is %ld ticks, not 300", status.ticks_to_move);
		royale_beam_status_at(stages, 2, 30.0f, 299, &status);
		CHECK(!status.moving && status.ticks_to_move == 1, "the hold's last tick moves (%ld left)",
			status.ticks_to_move);
		return 0;
	}
	CASE("move")
	{
		royale_beam_status_at(stages, 2, 30.0f, 300, &status);
		CHECK(status.moving && near(status.front, 0.0f), "the move does not start at the stage's start");
		royale_beam_status_at(stages, 2, 30.0f, 300 + 300, &status);
		CHECK(status.moving && near(status.front, 0.25f), "halfway through the move the front is %f", status.front);
		CHECK(status.ticks_to_move == 0, "a moving front counts down");
		royale_beam_status_at(stages, 2, 30.0f, 900, &status);
		CHECK(status.stage == 1 && !status.moving && near(status.front, 0.5f),
			"after the first move the second stage does not hold at 0.5 (stage %d, front %f)",
			status.stage, status.front);
		CHECK(status.ticks_to_move == 150, "the second hold counts %ld", status.ticks_to_move);
		return 0;
	}
	CASE("end")
	{
		royale_beam_status_at(stages, 2, 30.0f, 900 + 150 + 300, &status);
		CHECK(status.stage == 2 && !status.moving && near(status.front, 0.9f),
			"after the last stage the front is not at its end (stage %d, front %f)", status.stage, status.front);
		royale_beam_status_at(stages, 2, 30.0f, 1000000, &status);
		CHECK(near(status.front, 0.9f) && status.ticks_to_move == 0, "long after, the front moved on");
		/* the same tick, the same front, whatever the rate's ticks */
		royale_beam_status_at(stages, 2, 120.0f, 4 * 600, &status);
		CHECK(near(status.front, 0.25f), "at 120 ticks a second the front is %f, not 0.25", status.front);
		return 0;
	}
	CASE("depth")
	{
		/* from the north (+y, the bounds 200 long): a quarter glassed is y above 100 */
		CHECK(near(royale_beam_depth_at(&bounds, 0, 0.25f, 0.0f, 120.0f), 20.0f), "behind the north front");
		CHECK(royale_beam_depth_at(&bounds, 0, 0.25f, 0.0f, 80.0f) < 0.0f, "ahead of the north front");
		/* from the west (-x, 200 long): half glassed is x below 0 */
		CHECK(near(royale_beam_depth_at(&bounds, 3, 0.5f, -30.0f, 0.0f), 30.0f), "behind the west front");
		CHECK(royale_beam_depth_at(&bounds, 3, 0.5f, 30.0f, 0.0f) < 0.0f, "ahead of the west front");
		/* east and south */
		CHECK(royale_beam_depth_at(&bounds, 1, 0.5f, 30.0f, 0.0f) > 0.0f, "behind the east front");
		CHECK(royale_beam_depth_at(&bounds, 2, 0.5f, 0.0f, 0.0f) > 0.0f, "behind the south front");
		/* out of the bounds is behind, whatever the front */
		CHECK(royale_beam_depth_at(&bounds, 0, 0.0f, 120.0f, 50.0f) > 0.0f, "out of the bounds is safe");
		CHECK(royale_beam_depth_at(&bounds, 0, 0.0f, 0.0f, 50.0f) < 0.0f, "inside, nothing glassed, is behind");
		return 0;
	}
	CASE("damage")
	{
		/* at the north edge's band (y 140), glassed when the front passes 0.05
		(tick 300 + 0.1 * 600 = 360): 3 a second until tick 900, then the
		default second stage's 0.04 a second for 150 ticks (past the front from tick 361) */
		real taken = damage_over(0.0f, 140.0f, 0, 900 + 150);
		real safe = damage_over(0.0f, -40.0f, 0, 900 + 150);

		CHECK(fabsf(taken - (3.0f * (900 - 361) / 30.0f + 0.04f * 150 / 30.0f)) < 0.05f,
			"the glassed band took %f", taken);
		CHECK(safe == 0.0f, "the far side took %f before the front reached it", safe);
		/* none during the first hold */
		CHECK(damage_over(0.0f, 140.0f, 0, 300) == 0.0f, "damage during the first hold");
		return 0;
	}
	CASE("side")
	{
		long seed;
		short counts[4] = { 0, 0, 0, 0 };

		for (seed = 0; seed < 400; seed++)
		{
			short side = royale_beam_choose_side((unsigned long)seed * 7919UL, 0);

			CHECK(side >= 0 && side < 4, "side %d", side);
			CHECK(side == royale_beam_choose_side((unsigned long)seed * 7919UL, 0), "the same seed, another side");
			counts[side]++;
			/* only the config's sides (east, west) */
			side = royale_beam_choose_side((unsigned long)seed, (1L << 1) | (1L << 3));
			CHECK(side == 1 || side == 3, "a side the config left out: %d", side);
		}
		CHECK(counts[0] > 40 && counts[1] > 40 && counts[2] > 40 && counts[3] > 40,
			"the seeds favor a side: %d %d %d %d", counts[0], counts[1], counts[2], counts[3]);
		return 0;
	}
	/* the questions every part asks (royale_beam_margin_at, _refuge_at,
	_safe_way_at) give a line exactly the bots' old answers, from every side */
	CASE("line-questions")
	{
		struct royale_beam_geometry line = { ROYALE_BEAM_LINE, 0, { -100.0f, -50.0f, 100.0f, 150.0f } };
		short side;

		for (side = 0; side < 4; side++)
		{
			real x, y, old_x, old_y;
			real_vector2d way;
			short point;

			line.side = side;
			for (point = 0; point < 25; point++)
			{
				real px = -110.0f + 9.0f * point, py = -60.0f + 8.5f * point;

				CHECK(royale_beam_margin_at(&line, 0.37f, px, py) ==
					bots_royale_beam_margin(side, 0.37f, &line.box, px, py),
					"side %d, (%f, %f): the margin is not the bots' old one", side, px, py);
				x = old_x = px;
				y = old_y = py;
				royale_beam_refuge_at(&line, 0.6f, 20.0f, &x, &y);
				bots_royale_beam_refuge(side, 0.6f, &line.box, 20.0f, &old_x, &old_y);
				CHECK(x == old_x && y == old_y, "side %d: the refuge (%f, %f), not the old (%f, %f)", side, x, y,
					old_x, old_y);
			}
			royale_beam_safe_way_at(&line, 0.0f, 0.0f, &way);
			/* (away from its side: north's way is -y, east's -x, south's +y, west's +x) */
			CHECK(way.i == (side == 1 ? -1.0f : side == 3 ? 1.0f : 0.0f) &&
				way.j == (side == 0 ? -1.0f : side == 2 ? 1.0f : 0.0f), "side %d: the way to safety (%f, %f)",
				side, way.i, way.j);
		}
		return 0;
	}
	/* a ring's sweep (royale_beam_ring_status_at): a creep holds, counting
	down to the next surge's start; a surge moves; the target is where the
	next surge lands; after the last, nothing to come and the whole map */
	CASE("ring-status")
	{
		royale_beam_ring_status_at(ring_stages, 8, RING_SURGES, 30.0f, 0, &status);
		CHECK(!status.moving && status.surge == 1 && status.ticks_to_move == 150 * 30,
			"the first creep: moving %d, surge %d, countdown %ld", status.moving, status.surge, status.ticks_to_move);
		CHECK(near(status.front, 0.0f) && near(status.target, 0.5f), "the first creep's front %f, target %f",
			status.front, status.target);
		royale_beam_ring_status_at(ring_stages, 8, RING_SURGES, 30.0f, 75 * 30, &status);
		CHECK(!status.moving && near(status.front, 0.1f) && status.ticks_to_move == 75 * 30,
			"halfway through the creep: moving %d, front %f, countdown %ld", status.moving, status.front,
			status.ticks_to_move);
		royale_beam_ring_status_at(ring_stages, 8, RING_SURGES, 30.0f, 150 * 30, &status);
		CHECK(status.moving && status.surge == 1 && status.ticks_to_move == 0 && near(status.front, 0.2f) &&
			near(status.target, 0.5f), "surge 1 at 2:30: moving %d, surge %d, front %f, target %f", status.moving,
			status.surge, status.front, status.target);
		royale_beam_ring_status_at(ring_stages, 8, RING_SURGES, 30.0f, 160 * 30, &status);
		CHECK(!status.moving && status.surge == 2 && status.ticks_to_move == 80 * 30 && near(status.target, 0.68f),
			"the creep at 2:40: moving %d, surge %d, countdown %ld, target %f", status.moving, status.surge,
			status.ticks_to_move, status.target);
		royale_beam_ring_status_at(ring_stages, 8, RING_SURGES, 30.0f, 330 * 30 + 1, &status);
		CHECK(status.moving && status.surge == 3 && near(status.target, 0.855f), "surge 3 at 5:30: surge %d",
			status.surge);
		royale_beam_ring_status_at(ring_stages, 8, RING_SURGES, 30.0f, 405 * 30, &status);
		CHECK(status.moving && status.surge == 4 && near(status.target, 1.0f) && near(status.damage_per_second, 0.30f),
			"surge 4 at 6:45: surge %d, target %f", status.surge, status.target);
		royale_beam_ring_status_at(ring_stages, 8, RING_SURGES, 30.0f, 450 * 30, &status);
		CHECK(!status.moving && status.surge == 0 && status.ticks_to_move == 0 && near(status.front, 1.0f) &&
			near(status.target, 1.0f), "after 7:30: moving %d, surge %d, countdown %ld, front %f", status.moving,
			status.surge, status.ticks_to_move, status.front);
		/* (the same time at another rate, the same sweep) */
		royale_beam_ring_status_at(ring_stages, 8, RING_SURGES, 60.0f, 160 * 60, &status);
		CHECK(status.surge == 2 && status.ticks_to_move == 80 * 60, "at 60 ticks a second the countdown %ld",
			status.ticks_to_move);
		return 0;
	}
	/* a ring's point (royale_beam_ring_share, _place): 45 off the box all
	round it, its reach from the box's nearest edge to its farthest corner,
	drawn from the seed round the whole island */
	CASE("ring-point")
	{
		short where;
		long seed;
		short sides[4] = { 0, 0, 0, 0 };

		for (where = 0; where < 5; where++)
		{
			struct royale_beam_geometry ring = ring_on(where);
			real farthest = 0.0f;
			short corner;

			CHECK(fabsf(off_box(&ring, ring.point.x, ring.point.y) - 45.0f) < 0.01f,
				"place %d: the point (%f, %f) is %f off the box", where, ring.point.x, ring.point.y,
				off_box(&ring, ring.point.x, ring.point.y));
			CHECK(fabsf(ring.nearest - 45.0f) < 0.01f, "place %d: the reach starts at %f", where, ring.nearest);
			for (corner = 0; corner < 4; corner++)
			{
				real dx = (corner & 1 ? 100.0f : -100.0f) - ring.point.x;
				real dy = (corner & 2 ? 150.0f : -50.0f) - ring.point.y;

				farthest = MAX(farthest, sqrtf(dx * dx + dy * dy));
			}
			CHECK(fabsf(ring.farthest - farthest) < 0.01f, "place %d: the reach ends at %f, not %f", where,
				ring.farthest, farthest);
		}
		CHECK(near(ring_on(0).point.x, 0.0f) && near(ring_on(0).point.y, 195.0f), "the north point (%f, %f)",
			ring_on(0).point.x, ring_on(0).point.y);
		CHECK(near(ring_on(3).point.x, -145.0f) && near(ring_on(3).point.y, 50.0f), "the west point (%f, %f)",
			ring_on(3).point.x, ring_on(3).point.y);
		for (seed = 0; seed < 400; seed++)
		{
			struct royale_beam_geometry ring = { ROYALE_BEAM_RING, 0, { -100.0f, -50.0f, 100.0f, 150.0f } };
			real share = royale_beam_ring_share((unsigned long)seed * 7919UL);

			CHECK(share >= 0.0f && share < 1.0f && share == royale_beam_ring_share((unsigned long)seed * 7919UL),
				"seed %ld: the share %f", seed, share);
			bots_royale_land_from_box(&ring.box, NULL, &ring.land);
			royale_beam_ring_place(&ring, 45.0f, share);
			sides[ring.point.y > 150.0f ? 0 : ring.point.x > 100.0f ? 1 : ring.point.y < -50.0f ? 2 : 3]++;
		}
		CHECK(sides[0] > 40 && sides[1] > 40 && sides[2] > 40 && sides[3] > 40,
			"the seeds favor a side: %d %d %d %d", sides[0], sides[1], sides[2], sides[3]);
		return 0;
	}
	/* a ring's questions (royale_beam_margin_at, _refuge_at, _safe_way_at),
	the beam on each side and a corner: nearer it than the reach is behind;
	the reach at 0 touches the box, at 1 its last corner; the refuge is that
	far ahead, in the box; safety is straight away from the beam */
	CASE("ring-questions")
	{
		short where;

		for (where = 0; where < 5; where++)
		{
			struct royale_beam_geometry ring = ring_on(where);
			real cx = 0.0f, cy = 50.0f;
			real toward = sqrtf((cx - ring.point.x) * (cx - ring.point.x) + (cy - ring.point.y) * (cy - ring.point.y));
			real ux = (cx - ring.point.x) / toward, uy = (cy - ring.point.y) / toward;
			real x, y;
			real_vector2d way;
			short corner;
			real last = -1.0e9f;

			/* (the middle of the box, toward the beam and away from it) */
			CHECK(royale_beam_margin_at(&ring, 0.0f, cx, cy) > 0.0f, "place %d: the middle behind the fire at 0",
				where);
			CHECK(royale_beam_margin_at(&ring, 1.0f, cx, cy) < 0.0f, "place %d: the middle ahead of all of it",
				where);
			/* (at 0, the box's point nearest the beam on the fire's edge) */
			CHECK(fabsf(royale_beam_margin_at(&ring, 0.0f, PIN(ring.point.x, -100.0f, 100.0f),
				PIN(ring.point.y, -50.0f, 150.0f))) < 0.01f, "place %d: the reach at 0 not at the box's nearest edge",
				where);
			CHECK(fabsf(royale_beam_margin_at(&ring, 0.5f, ring.point.x + ux * (toward - 10.0f),
				ring.point.y + uy * (toward - 10.0f)) - royale_beam_margin_at(&ring, 0.5f, cx, cy) + 10.0f) < 0.01f,
				"place %d: ten units toward the beam is not ten less ahead", where);
			/* (at 1, the farthest corner on the fire's edge, every other behind) */
			for (corner = 0; corner < 4; corner++)
			{
				real margin = royale_beam_margin_at(&ring, 1.0f, corner & 1 ? 100.0f : -100.0f,
					corner & 2 ? 150.0f : -50.0f);

				CHECK(margin <= 0.01f, "place %d: corner %d ahead of the whole fire (%f)", where, corner, margin);
				last = MAX(last, margin);
			}
			CHECK(fabsf(last) < 0.01f, "place %d: the last corner %f from the fire's edge at 1", where, last);
			x = cx;
			y = cy;
			royale_beam_refuge_at(&ring, 0.5f, 20.0f, &x, &y);
			CHECK(royale_beam_margin_at(&ring, 0.5f, x, y) >= 20.0f - 0.01f &&
				x >= -96.0f && x <= 96.0f && y >= -46.0f && y <= 146.0f,
				"place %d: the refuge (%f, %f), %f ahead", where, x, y, royale_beam_margin_at(&ring, 0.5f, x, y));
			royale_beam_safe_way_at(&ring, cx, cy, &way);
			CHECK(fabsf(way.i * way.i + way.j * way.j - 1.0f) < 0.001f && way.i * ux + way.j * uy > 0.999f,
				"place %d: the way to safety (%f, %f) is not straight away from the beam", where, way.i, way.j);
		}
		return 0;
	}
	/* a ring's arc drawn where it crosses the bounds (royale_beam_ring_span,
	_front_point): the span covers every corner of the box, its points are on
	the ring, and those it calls inside are the box's */
	CASE("ring-arc")
	{
		short where;

		for (where = 0; where < 5; where++)
		{
			struct royale_beam_geometry ring = ring_on(where);
			real least, most;
			real reach = royale_beam_ring_reach(&ring, 0.6f);
			short corner, step, inside = 0;

			royale_beam_ring_span(&ring, &least, &most);
			CHECK(most > least && most - least < ROYALE_BEAM_PI, "place %d: the span %f .. %f", where, least, most);
			for (corner = 0; corner < 4; corner++)
			{
				real angle = atan2f((corner & 2 ? 150.0f : -50.0f) - ring.point.y,
					(corner & 1 ? 100.0f : -100.0f) - ring.point.x);

				/* (the turn's same direction, from the span's least on) */
				while (angle < least - 0.001f)
					angle += 2.0f * ROYALE_BEAM_PI;
				while (angle >= least + 2.0f * ROYALE_BEAM_PI - 0.001f)
					angle -= 2.0f * ROYALE_BEAM_PI;
				CHECK(angle <= most + 0.001f, "place %d: corner %d out of the span", where, corner);
			}
			for (step = 0; step <= 200; step++)
			{
				real_point2d point;
				boolean in = royale_beam_ring_front_point(&ring, reach, (real)step / 200.0f, &point);
				real distance = sqrtf((point.x - ring.point.x) * (point.x - ring.point.x) +
					(point.y - ring.point.y) * (point.y - ring.point.y));

				CHECK(fabsf(distance - reach) < 0.01f, "place %d: a point %f from the beam, not %f", where, distance,
					reach);
				CHECK(in == (point.x >= -100.0f && point.x <= 100.0f && point.y >= -50.0f && point.y <= 150.0f),
					"place %d: (%f, %f) called %s", where, point.x, point.y, in ? "inside" : "outside");
				inside += in;
			}
			CHECK(inside > 20, "place %d: only %d of the arc's points in the box", where, inside);
		}
		return 0;
	}
	/* a ring's reach over its land, not the box (royale_beam_ring_place,
	bots_royale_land_*): a land well inside the box, its corners cut; at 0 the
	fire touches the land's nearest point, at 1 its farthest corner, every
	other corner behind */
	CASE("land-reach")
	{
		static float const cuts[4] = { 150.0f, 110.0f, 50.0f, 60.0f };
		struct bots_royale_box land_box = { -60.0f, -20.0f, 70.0f, 120.0f };
		short where;
		real x, y;

		for (where = 0; where < 5; where++)
		{
			struct royale_beam_geometry ring = ring_on(where);
			real last = -1.0e9f;
			short corner;

			bots_royale_land_from_box(&land_box, cuts, &ring.land);
			royale_beam_ring_place(&ring, 45.0f, ring_share(where));
			x = ring.point.x;
			y = ring.point.y;
			bots_royale_land_nearest(&ring.land, &x, &y);
			CHECK(bots_royale_land_contains(&ring.land, x, y), "place %d: the land's nearest (%f, %f) off it", where,
				x, y);
			CHECK(fabsf(ring.nearest - sqrtf((x - ring.point.x) * (x - ring.point.x) +
				(y - ring.point.y) * (y - ring.point.y))) < 0.01f && fabsf(royale_beam_margin_at(&ring, 0.0f, x, y)) < 0.01f,
				"place %d: the reach at 0 (%f) not at the land's nearest point (%f, %f)", where, ring.nearest, x, y);
			CHECK(ring.nearest > off_box(&ring, ring.point.x, ring.point.y) + 20.0f,
				"place %d: the reach starts at the box (%f), not the land", where, ring.nearest);
			/* (no point of the land nearer the beam) */
			{
				static real_point2d points[20000];
				short count = land_grid(&ring.land, 1.0f, points, (short)NUMBEROF(points)), point;

				for (point = 0; point < count; point++)
				{
					CHECK(sqrtf((points[point].x - ring.point.x) * (points[point].x - ring.point.x) +
						(points[point].y - ring.point.y) * (points[point].y - ring.point.y)) >= ring.nearest - 0.01f,
						"place %d: (%f, %f) of the land nearer the beam than its reach at 0", where, points[point].x,
						points[point].y);
				}
			}
			for (corner = 0; corner < BOTS_ROYALE_LAND_EDGES; corner++)
			{
				real margin;

				bots_royale_land_corner(&ring.land, corner, &x, &y);
				margin = royale_beam_margin_at(&ring, 1.0f, x, y);
				CHECK(margin <= 0.01f, "place %d: land corner %d ahead of the whole fire (%f)", where, corner, margin);
				last = MAX(last, margin);
			}
			CHECK(fabsf(last) < 0.01f, "place %d: the land's last corner %f from the fire's edge at 1", where, last);
		}
		/* (its corners: the north-east one where x 70 meets x + y 150; one
		cut wider than the box's corner is the box's) */
		{
			struct bots_royale_land land;
			static float const wide[4] = { 500.0f, 110.0f, 50.0f, 60.0f };

			bots_royale_land_from_box(&land_box, cuts, &land);
			bots_royale_land_corner(&land, 0, &x, &y);
			CHECK(near(x, 70.0f) && near(y, 80.0f), "the east and north-east edges meet at (%f, %f)", x, y);
			bots_royale_land_corner(&land, 1, &x, &y);
			CHECK(near(x, 30.0f) && near(y, 120.0f), "the north-east and north edges meet at (%f, %f)", x, y);
			CHECK(!bots_royale_land_contains(&land, 69.0f, 119.0f) && bots_royale_land_contains(&land, 0.0f, 0.0f),
				"the cut corner on the land");
			bots_royale_land_from_box(&land_box, wide, &land);
			bots_royale_land_corner(&land, 0, &x, &y);
			CHECK(near(x, 70.0f) && near(y, 120.0f), "a cut wider than the corner: (%f, %f)", x, y);
		}
		return 0;
	}
	/* the land sweep, on b30 as Glassed has it: for ring points all round,
	nothing of the land burns before the first creep, some is still ahead of
	the fire when each surge starts and where it lands, up to the last surge's
	start, and none once the fire's sweep is done */
	CASE("land-sweep")
	{
		static real_point2d points[8000];
		static real const marks[7] = { 0.20f, 0.50f, 0.56f, 0.68f, 0.74f, 0.855f, 0.90f };
		short share;

		for (share = 0; share < 200; share++)
		{
			struct royale_beam_geometry ring = b30_ring((real)share / 200.0f);
			short count = land_grid(&ring.land, 2.0f, points, (short)NUMBEROF(points));
			short mark, point, ahead, behind = 0;

			CHECK(count > 3000, "share %d: %d land points", share, count);
			for (point = 0; point < count; point++)
				behind += royale_beam_margin_at(&ring, 0.0f, points[point].x, points[point].y) < -0.01f;
			CHECK(behind == 0, "share %d: %d land points burning before the creep starts", share, behind);
			for (mark = 0; mark < 7; mark++)
			{
				for (ahead = 0, point = 0; point < count; point++)
					ahead += royale_beam_margin_at(&ring, marks[mark], points[point].x, points[point].y) > 0.0f;
				CHECK(ahead > 0, "share %d: no land ahead of the fire at %f", share, marks[mark]);
			}
			for (ahead = 0, point = 0; point < count; point++)
				ahead += royale_beam_margin_at(&ring, 1.0f, points[point].x, points[point].y) > 0.01f;
			CHECK(ahead == 0, "share %d: %d land points left at the sweep's end", share, ahead);
		}
		return 0;
	}
	/* a ring's refuge (royale_beam_refuge_at) on b30, from points all over
	the bounds (the sea's too): always on the land, a little in from its
	edges; the margin ahead wherever the land has such a point, and the
	nearest of them (sliding along the edge, not off to the far corner) */
	CASE("land-refuge")
	{
		static real_point2d points[8000];
		static real_point2d safe[8000];
		static real const fractions[4] = { 0.3f, 0.6f, 0.85f, 0.95f };
		short share, fraction;

		for (share = 0; share < 20; share++)
		{
			struct royale_beam_geometry ring = b30_ring((real)share / 20.0f + 0.013f);
			struct bots_royale_land inner;
			short count;

			bots_royale_land_inset(&ring.land, 4.0f, &inner);
			count = land_grid(&inner, 2.0f, points, (short)NUMBEROF(points));
			for (fraction = 0; fraction < 4; fraction++)
			{
				short safe_count = 0, point;
				real sx, sy;

				for (point = 0; point < count; point++)
				{
					if (royale_beam_margin_at(&ring, fractions[fraction], points[point].x, points[point].y) >= 20.0f)
						safe[safe_count++] = points[point];
				}
				for (sx = -95.0f; sx <= 108.0f; sx += 20.0f)
				{
					for (sy = -90.0f; sy <= 80.0f; sy += 20.0f)
					{
						real x = sx, y = sy, nearest = 1.0e9f, moved;

						royale_beam_refuge_at(&ring, fractions[fraction], 20.0f, &x, &y);
						CHECK(bots_royale_land_contains(&inner, x, y), "share %d, %f, from (%f, %f): the refuge (%f, %f) "
							"off the land", share, fractions[fraction], sx, sy, x, y);
						if (!safe_count)
							continue;
						for (point = 0; point < safe_count; point++)
						{
							nearest = MIN(nearest, sqrtf((safe[point].x - sx) * (safe[point].x - sx) +
								(safe[point].y - sy) * (safe[point].y - sy)));
						}
						moved = sqrtf((x - sx) * (x - sx) + (y - sy) * (y - sy));
						CHECK(royale_beam_margin_at(&ring, fractions[fraction], x, y) >= 19.99f,
							"share %d, %f, from (%f, %f): the refuge (%f, %f) only %f ahead", share, fractions[fraction],
							sx, sy, x, y, royale_beam_margin_at(&ring, fractions[fraction], x, y));
						CHECK(moved <= nearest + 1.5f, "share %d, %f, from (%f, %f): the refuge (%f, %f) %f away, safe "
							"ground %f away", share, fractions[fraction], sx, sy, x, y, moved, nearest);
					}
				}
			}
		}
		return 0;
	}
	/* the HUD's way to safe ground (royale_beam_hud_away): a line's out of
	the front where it stands in it, else past its target; a ring's, standing
	in a creep with a surge to come, past where the surge lands */
	CASE("hud-away")
	{
		CHECK(royale_beam_hud_away(ROYALE_BEAM_LINE, 5.0f, 40.0f) == 5.0f, "a line's, in the fire: out of it");
		CHECK(royale_beam_hud_away(ROYALE_BEAM_LINE, -5.0f, 40.0f) == 40.0f, "a line's, ahead: past its target");
		CHECK(royale_beam_hud_away(ROYALE_BEAM_RING, 5.0f, 40.0f) == 40.0f,
			"a ring's, in the creep: %f, not past where the surge lands", royale_beam_hud_away(ROYALE_BEAM_RING, 5.0f,
			40.0f));
		CHECK(royale_beam_hud_away(ROYALE_BEAM_RING, 12.0f, -3.0f) == 12.0f, "a ring's, deeper than the target");
		CHECK(royale_beam_hud_away(ROYALE_BEAM_RING, -5.0f, 40.0f) == 40.0f, "a ring's, ahead: past its target");
		return 0;
	}
	/* who the fire reaches (royale_beam_state_burns): a player standing on
	the island, alive or downed; not one in the gulag or its line, in a
	Pelican, falling or out */
	CASE("gulag-no-fire")
	{
		CHECK(royale_beam_state_burns(ROYALE_PLAYER_ALIVE) && royale_beam_state_burns(ROYALE_PLAYER_DOWNED),
			"the island's players untouched");
		CHECK(!royale_beam_state_burns(ROYALE_PLAYER_GULAG), "the gulag's players burn");
		CHECK(!royale_beam_state_burns(ROYALE_PLAYER_IN_PELICAN) && !royale_beam_state_burns(ROYALE_PLAYER_FALLING) &&
			!royale_beam_state_burns(ROYALE_PLAYER_SPECTATING) && !royale_beam_state_burns(ROYALE_PLAYER_ELIMINATED) &&
			!royale_beam_state_burns(ROYALE_PLAYER_NONE), "a player off the island burns");
		return 0;
	}
	/* the margin some ticks from now: where the stages put the front then,
	counted from the PLAY phase's start; now with no ticks or before PLAY;
	none with no beam */
	CASE("margin-ahead")
	{
		real_point3d point = { 20.0f, -10.0f, 0.0f };
		struct royale_beam_status then;
		real now, later, expected;
		short index;

		/* (b30's ring at 30 ticks a second, PLAY from 30 s in, now 2:20 into
		it: 30 s on is 2:50, after the first surge) */
		royale_beam.running = TRUE;
		royale_beam.geometry = b30_ring(0.3f);
		royale_beam.stage_count = NUMBEROF(ring_stages);
		for (index = 0; index < royale_beam.stage_count; index++)
			royale_beam.stages[index] = ring_stages[index];
		royale_beam.surges = RING_SURGES;
		royale_beam.ticks_per_second = 30.0f;
		play_start_time = 900;
		match_time = 900 + 140 * 30;
		royale_beam_ring_status_at(ring_stages, royale_beam.stage_count, RING_SURGES, 30.0f, 140 * 30, &royale_beam.status);
		now = royale_beam_margin(&point, FALSE);
		CHECK(near(royale_beam_margin_ahead(&point, 0), now), "no ticks ahead is not now");
		later = royale_beam_margin_ahead(&point, 30 * 30);
		royale_beam_ring_status_at(ring_stages, royale_beam.stage_count, RING_SURGES, 30.0f, 170 * 30, &then);
		expected = royale_beam_margin_at(&royale_beam.geometry, then.front, point.x, point.y);
		CHECK(near(later, expected), "30 s on, the margin %f, not %f", later, expected);
		CHECK(later < now - 10.0f, "the surge 30 s on unseen (now %f, then %f)", now, later);
		/* (a line: the same, with Royale's own stages; 20 s into PLAY, its
		front halfway through the first move) */
		royale_beam.geometry.shape = ROYALE_BEAM_LINE;
		royale_beam.geometry.side = 0;
		royale_beam.stage_count = NUMBEROF(stages);
		for (index = 0; index < royale_beam.stage_count; index++)
			royale_beam.stages[index] = stages[index];
		royale_beam.surges = 0;
		match_time = 900;
		expected = royale_beam_margin_at(&royale_beam.geometry, 0.25f, point.x, point.y);
		CHECK(near(royale_beam_margin_ahead(&point, 20 * 30), expected), "a line's margin 20 s on %f, not %f",
			royale_beam_margin_ahead(&point, 20 * 30), expected);
		/* (before PLAY: now; no beam: none) */
		royale_beam.status.front = 0.1f;
		play_start_time = NONE;
		CHECK(near(royale_beam_margin_ahead(&point, 900), royale_beam_margin(&point, FALSE)), "before PLAY, not now");
		royale_beam.running = FALSE;
		CHECK(royale_beam_margin_ahead(&point, 900) == BOTS_ROYALE_NO_BEAM, "no beam, a margin");
		return 0;
	}
	CASE("door-keep")
	{
		/* (Glassed's sealed door) b30's west side as a game found it: a
		pocket under the hill (floor 13.0 to 13.3, a ceiling 0.7 to 1.3 over
		it), no floor at y 28 to 28.5 (marked by no headroom), then the
		passage (12.73 to 12.76 under the box's top); a column with less than
		a player's headroom on the lowest floor of all counted out */
		real const floors[17] = { 13.30f, 13.00f, 13.00f, 13.00f, 13.00f, 13.30f, 11.50f, 11.50f, 11.50f,
			12.76f, 12.76f, 12.76f, 12.75f, 12.74f, 12.74f, 12.73f, 12.73f };
		real const tops[17] = { 14.00f, 14.30f, 14.30f, 14.30f, 14.30f, 14.00f, 11.50f, 11.50f, 11.50f,
			17.50f, 17.50f, 17.50f, 17.50f, 17.50f, 17.50f, 17.50f, 17.50f };
		/* (the north side: the passage all along, its floor 12.72 to 12.79,
		a low ceiling over its middle; one column on a ledge 0.4 under the
		rest with no headroom) */
		real const north_floors[6] = { 12.73f, 12.79f, 12.77f, 12.77f, 12.33f, 12.72f };
		real const north_tops[6] = { 17.50f, 15.50f, 13.50f, 13.50f, 12.70f, 16.76f };
		boolean kept[17];
		short column;
		short total = royale_beam_door_keep(floors, tops, 17, kept);

		CHECK(total == 8, "the west side kept %d columns, not the passage's 8", total);
		for (column = 0; column < 6; column++)
			CHECK(!kept[column], "the pocket's column %d kept", column);
		for (column = 6; column < 9; column++)
			CHECK(!kept[column], "the column %d with no floor kept", column);
		for (column = 9; column < 17; column++)
			CHECK(kept[column], "the passage's column %d left out", column);
		total = royale_beam_door_keep(north_floors, north_tops, 6, kept);
		CHECK(total == 5 && !kept[4], "the north side kept %d columns (the ledge's %d), not the passage's 5", total,
			kept[4]);
		/* (a side with no floor at all: nothing) */
		CHECK(royale_beam_door_keep(floors + 6, tops + 6, 3, kept) == 0, "%s", "a side with no floor kept a column");
		return 0;
	}
	CASE("door-apart")
	{
		/* (Glassed's sealed door) the glow's strip broken only where a
		column was left out between two kept: by the side's own spacing (a
		40-unit side's 96 columns stand 0.42 apart), along the side alone (a
		column found 0.25 further out, over b30's low stretch, no break) */
		real_point2d a = { -8.50f, 30.55f };
		real_point2d b = { -8.25f, 30.80f };
		real_point2d c = { -7.75f, 30.80f };
		real_point2d far_a = { 0.0f, 10.0f };
		real_point2d far_b = { 0.0f, 10.42f };
		real_point2d far_c = { 0.0f, 11.26f };

		CHECK(!royale_beam_door_apart(ROYALE_SIDE_NORTH, &a, &b, 0.25f), "%s", "a column further out broke the strip");
		CHECK(royale_beam_door_apart(ROYALE_SIDE_NORTH, &b, &c, 0.25f), "%s", "a column left out did not break the strip");
		CHECK(!royale_beam_door_apart(ROYALE_SIDE_WEST, &far_a, &far_b, 40.0f / 95.0f), "%s",
			"a long side's next column broke the strip");
		CHECK(royale_beam_door_apart(ROYALE_SIDE_WEST, &far_b, &far_c, 40.0f / 95.0f), "%s",
			"a long side's column left out did not break the strip");
		return 0;
	}
	CASE("glow-bands")
	{
		/* (the burning edges) the eight bands' strips, on a screen larger
		than the window as the HUD's is: each point within eight bands of an
		edge under one strip alone, of the band of its nearest edge (the
		corners square, not drawn twice in steps), and nothing further in */
		static unsigned char under[300][400];
		static signed char of_band[300][400];
		rectangle2d screen;
		short const bands = 8;
		short const thickness = 9;
		short band;
		short strip;
		int x;
		int y;

		screen.x0 = -20; screen.y0 = -12; screen.x1 = 420; screen.y1 = 312;
		memset(under, 0, sizeof(under));
		memset(of_band, -1, sizeof(of_band));
		for (band = 0; band < bands; band++)
		{
			rectangle2d strips[4];

			royale_beam_glow_band(&screen, band, thickness, strips);
			for (strip = 0; strip < 4; strip++)
			{
				for (y = MAX(strips[strip].y0, 0); y < MIN(strips[strip].y1, 300); y++)
				{
					for (x = MAX(strips[strip].x0, 0); x < MIN(strips[strip].x1, 400); x++)
					{
						under[y][x]++;
						of_band[y][x] = (signed char)band;
					}
				}
			}
		}
		for (y = 0; y < 300; y++)
		{
			for (x = 0; x < 400; x++)
			{
				int in = MIN(MIN(x - screen.x0, screen.x1 - 1 - x), MIN(y - screen.y0, screen.y1 - 1 - y)) / thickness;

				if (in < bands)
				{
					CHECK(under[y][x] == 1, "(%d, %d), band %d in, drawn %d times", x, y, in, under[y][x]);
					CHECK(of_band[y][x] == in, "(%d, %d) drawn as band %d, not %d (its nearest edge's)", x, y,
						of_band[y][x], in);
				}
				else
					CHECK(under[y][x] == 0, "(%d, %d), past the bands, drawn %d times", x, y, under[y][x]);
			}
		}
		return 0;
	}
	CASE("glow-fire-alone")
	{
		/* (the burning edges' distance) a ring's, ahead of the fire: by its
		front alone, whatever the map's edge; behind it or out of the bounds,
		and a line's: the depth as it is */
		struct royale_beam_geometry ring = ring_on(0);
		struct royale_beam_geometry line = ring;
		real toward = sqrtf((0.0f - ring.point.x) * (0.0f - ring.point.x) + (50.0f - ring.point.y) * (50.0f - ring.point.y));
		real ux = (0.0f - ring.point.x) / toward, uy = (50.0f - ring.point.y) / toward;
		real reach = royale_beam_ring_reach(&ring, 0.25f);
		real x, y, depth, glow;
		short corner;

		line.shape = ROYALE_BEAM_LINE;
		/* (ten units ahead of the front, toward the box's middle) */
		x = ring.point.x + ux * (reach + 10.0f);
		y = ring.point.y + uy * (reach + 10.0f);
		glow = royale_beam_glow_depth(&ring, 0.25f, -10.0f, x, y);
		CHECK(fabsf(glow + 10.0f) < 0.01f, "ten units ahead of the fire: %f", glow);
		/* (each corner of the box the fire has not reached, a unit in from
		its two edges: as far as the fire is, not a unit) */
		for (corner = 0; corner < 4; corner++)
		{
			real margin;

			x = corner & 1 ? 99.0f : -99.0f;
			y = corner & 2 ? 149.0f : -49.0f;
			margin = royale_beam_margin_at(&ring, 0.25f, x, y);
			if (margin <= 0.0f)
				continue;
			depth = MAX(-margin, -1.0f);
			glow = royale_beam_glow_depth(&ring, 0.25f, depth, x, y);
			CHECK(fabsf(glow + margin) < 0.01f, "corner %d, a unit from the map's edge and %f from the fire: %f", corner,
				margin, glow);
		}
		/* (the box's middle at the start: far from both, as far as the fire) */
		glow = royale_beam_glow_depth(&ring, 0.0f, -50.0f, 0.0f, 50.0f);
		CHECK(fabsf(glow + royale_beam_margin_at(&ring, 0.0f, 0.0f, 50.0f)) < 0.01f, "the middle: %f", glow);
		/* (behind the front, and out of the bounds with the fire far off:
		burning, so as it is) */
		CHECK(royale_beam_glow_depth(&ring, 0.25f, 7.0f, ring.point.x + ux * (reach - 7.0f),
			ring.point.y + uy * (reach - 7.0f)) == 7.0f, "behind the front");
		CHECK(royale_beam_glow_depth(&ring, 0.0f, 3.0f, 0.0f, 153.0f) == 3.0f, "out of the bounds");
		/* (the island's south beach, 11 units from the map's south edge,
		wherever the fire starts: as far as the fire) */
		{
			short step;

			for (step = 0; step < 16; step++)
			{
				struct royale_beam_geometry island = b30_ring((real)step / 16.0f);
				real margin = royale_beam_margin_at(&island, 0.0f, 22.7f, -78.8f);

				if (margin <= 0.0f)
					continue;
				glow = royale_beam_glow_depth(&island, 0.0f, MAX(-margin, -11.2f), 22.7f, -78.8f);
				CHECK(fabsf(glow + margin) < 0.01f, "the south beach, the fire %f away at share %d of 16: %f", margin, step,
					glow);
			}
		}
		/* (a line's: as it is, near its bounds too) */
		CHECK(royale_beam_glow_depth(&line, 0.25f, -1.0f, 99.0f, 149.0f) == -1.0f, "a line's near its bounds");
		CHECK(royale_beam_glow_depth(&line, 0.25f, 12.0f, 0.0f, 50.0f) == 12.0f, "a line's behind its front");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
