/*
ROYALE_BEAM.C (test)

The real sweep of Royale's glassing beam (port/linux/game/royale_beam.c):
royale_beam_status_at, where the front is at a tick (each stage holds, then
moves its front from its start to its end over its duration; the last
stage's end stays), and how much damage it does; royale_beam_depth_at, how
far a point is behind the front (out of the bounds counts as behind); and
royale_beam_choose_side, the side drawn from the game's seed among the
config's. test_royale_beam.py takes the code (under_test.inc).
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

/* a ring on the box (-100, -50) .. (100, 150), its point 45 off a side's
middle or a corner (north, east, south, west, south-west) */
static struct royale_beam_geometry ring_on(short where)
{
	struct royale_beam_geometry ring = { ROYALE_BEAM_RING, 0, { -100.0f, -50.0f, 100.0f, 150.0f } };
	/* (the way round from the south side's west end: each side's middle, the
	south-west corner's quarter circle halfway) */
	real arc = 0.5f * ROYALE_BEAM_PI * 45.0f;
	real round = 2.0f * (200.0f + 200.0f + 2.0f * arc);
	real along[5] = { 200.0f + 200.0f + 2.0f * arc + 100.0f, 200.0f + arc + 100.0f, 100.0f,
		2.0f * 200.0f + 200.0f + 3.0f * arc + 100.0f, round - 0.5f * arc };

	royale_beam_ring_place(&ring, 45.0f, along[where] / round);
	return ring;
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
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
