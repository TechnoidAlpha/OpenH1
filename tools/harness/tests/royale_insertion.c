#include "harness.h"
#include <math.h>

#define TICKS_PER_SECOND 30
#define _pi ((real)3.14159265358979323846f)
#define MIN(a,b) ((a)>(b)?(b):(a))
#define MAX(a,b) ((a)>(b)?(a):(b))
#define PIN(n,floor,ceiling) ((n)<(floor) ? (floor) : MIN((n),(ceiling)))
#define REAL_MAX 3.4028235e38f
#include "config.inc"

/* the game's seeded random's shape: a sequence of its own from the seed */
static real real_seed_random_range(unsigned long *seed, real lower, real upper)
{
	*seed = *seed * 1664525UL + 1013904223UL;
	return lower + (upper - lower) * (real)((*seed >> 8) & 0xFFFF) / 65536.0f;
}

#include "under_test.inc"

static struct royale_bounds island(void)
{
	struct royale_bounds bounds = { { -80.0f, -60.0f, 0.0f }, { 120.0f, 90.0f, 25.0f } };

	return bounds;
}

static boolean inside2d(struct royale_bounds const *b, real_point3d const *p, real slack)
{
	return p->x >= b->minimum.x - slack && p->x <= b->maximum.x + slack &&
		p->y >= b->minimum.y - slack && p->y <= b->maximum.y + slack;
}

/* paths from random directions: each starts and ends outside the play area
by the margin, at the height, and crosses it; the directions cover the compass */
static void case_crosses(void)
{
	struct royale_bounds bounds = island();
	unsigned long seed = 12345;
	int quadrants = 0;
	int index;

	for (index = 0; index < 64; index++)
	{
		struct royale_flight_path path;
		long enter;
		long leave;
		real dx;
		real dy;

		royale_insertion_path_draw(&bounds, 55.0f, 0.0f, &seed, &path);
		CHECK(path.start.z == 55.0f && path.end.z == 55.0f, "path %d not at the height", index);
		CHECK(!inside2d(&bounds, &path.start, ROYALE_INSERTION_PATH_MARGIN - 0.5f), "path %d starts inside", index);
		CHECK(!inside2d(&bounds, &path.end, ROYALE_INSERTION_PATH_MARGIN - 0.5f), "path %d ends inside", index);
		CHECK(royale_insertion_path_window(&path, &bounds, &enter, &leave), "path %d misses the island", index);
		CHECK(enter > 0 && leave > enter, "path %d window %ld..%ld", index, enter, leave);
		dx = path.end.x - path.start.x;
		dy = path.end.y - path.start.y;
		quadrants |= 1 << ((dx >= 0.0f) + 2 * (dy >= 0.0f));
	}
	CHECK(quadrants == 15, "directions don't cover the compass (%x)", quadrants);
}

/* the same seed draws the same paths; another seed others */
static void case_seeded(void)
{
	struct royale_bounds bounds = island();
	unsigned long a = 777;
	unsigned long b = 777;
	unsigned long c = 778;
	struct royale_flight_path pa;
	struct royale_flight_path pb;
	struct royale_flight_path pc;

	royale_insertion_path_draw(&bounds, 50.0f, 0.0f, &a, &pa);
	royale_insertion_path_draw(&bounds, 50.0f, 0.0f, &b, &pb);
	royale_insertion_path_draw(&bounds, 50.0f, 0.0f, &c, &pc);
	CHECK(!memcmp(&pa, &pb, sizeof(pa)), "same seed, another path");
	CHECK(memcmp(&pa, &pc, sizeof(pa)), "another seed, the same path");
}

/* the Pelican's place along the path: the start at 0, the speed per tick,
the end held and FALSE past it */
static void case_point(void)
{
	struct royale_flight_path path = { { 0.0f, 0.0f, 40.0f }, { 300.0f, 0.0f, 40.0f }, 10.0f };
	real_point3d position;
	real_vector3d velocity;
	long last = (long)(300.0f / (10.0f / TICKS_PER_SECOND));

	CHECK(royale_insertion_path_point(&path, 0, &position, &velocity), "not flying at its start");
	CHECK(position.x == 0.0f && position.z == 40.0f, "start %f", position.x);
	CHECK(fabsf(velocity.i - 10.0f / TICKS_PER_SECOND) < 1e-6f && velocity.j == 0.0f, "velocity %f", velocity.i);
	CHECK(royale_insertion_path_point(&path, 30, &position, &velocity), "stopped at a second");
	CHECK(fabsf(position.x - 10.0f) < 1e-3f, "a second in: %f", position.x);
	CHECK(!royale_insertion_path_point(&path, last + 1, &position, &velocity), "flying past its end");
	CHECK(fabsf(position.x - 300.0f) < 1e-3f, "past the end: %f", position.x);
	/* (no speed: the crossing time's, within the limits) */
	path.speed = 0.0f;
	CHECK(fabsf(royale_insertion_path_speed(&path) - 300.0f / ROYALE_INSERTION_DEFAULT_CROSSING_SECONDS) < 1e-3f,
		"speed %f", royale_insertion_path_speed(&path));
	path.end.x = 10000.0f;
	CHECK(royale_insertion_path_speed(&path) == ROYALE_INSERTION_MAXIMUM_SPEED, "speed over the limit");
}

/* the jump window: inside the island from its first tick to its last, and
not before or after */
static void case_window(void)
{
	struct royale_bounds bounds = island();
	unsigned long seed = 99;
	int index;

	for (index = 0; index < 16; index++)
	{
		struct royale_flight_path path;
		real_point3d position;
		real_vector3d velocity;
		long enter;
		long leave;

		royale_insertion_path_draw(&bounds, 50.0f, 0.0f, &seed, &path);
		CHECK(royale_insertion_path_window(&path, &bounds, &enter, &leave), "no window");
		royale_insertion_path_point(&path, enter, &position, &velocity);
		CHECK(inside2d(&bounds, &position, 0.01f), "outside at the window's start");
		royale_insertion_path_point(&path, leave, &position, &velocity);
		CHECK(inside2d(&bounds, &position, 0.01f), "outside at the window's end");
		royale_insertion_path_point(&path, enter - 2, &position, &velocity);
		CHECK(!inside2d(&bounds, &position, 0.0f), "inside before the window");
		royale_insertion_path_point(&path, leave + 2, &position, &velocity);
		CHECK(!inside2d(&bounds, &position, 0.0f), "inside after the window");
	}
	/* (a path beside the island has none) */
	{
		struct royale_flight_path beside = { { -200.0f, 200.0f, 50.0f }, { 200.0f, 200.0f, 50.0f }, 10.0f };
		long enter;
		long leave;

		CHECK(!royale_insertion_path_window(&beside, &bounds, &enter, &leave), "a window beside the island");
	}
}

/* air control: only where steered, by at most the acceleration a tick, up
to the air speed, horizontally only */
static void case_air(void)
{
	real_vector3d facing = { 0.0f, 1.0f, 0.0f };
	real_vector3d velocity = { 0.05f, 0.0f, -0.5f };
	real step = ROYALE_INSERTION_AIR_ACCELERATION / (real)(TICKS_PER_SECOND * TICKS_PER_SECOND);
	real speed = ROYALE_INSERTION_AIR_SPEED / (real)TICKS_PER_SECOND;
	int tick;

	royale_insertion_air_control(&velocity, 0.0f, 0.0f, &facing);
	CHECK(velocity.i == 0.05f && velocity.j == 0.0f && velocity.k == -0.5f, "moved with no throttle");
	velocity.i = 0.0f;
	royale_insertion_air_control(&velocity, 1.0f, 0.0f, &facing);
	CHECK(velocity.j > 0.0f && fabsf(velocity.j - step) < 1e-6f, "forward step %f (%f)", velocity.j, step);
	CHECK(velocity.k == -0.5f, "vertical changed");
	for (tick = 0; tick < 600; tick++)
		royale_insertion_air_control(&velocity, 1.0f, 0.0f, &facing);
	CHECK(fabsf(velocity.j - speed) < 1e-5f && fabsf(velocity.i) < 1e-6f, "top speed %f %f", velocity.i, velocity.j);
	/* (left of north is west) */
	velocity.i = velocity.j = 0.0f;
	royale_insertion_air_control(&velocity, 0.0f, 1.0f, &facing);
	CHECK(velocity.i < 0.0f && fabsf(velocity.j) < 1e-6f, "left went %f %f", velocity.i, velocity.j);
	/* (a full diagonal is no faster) */
	velocity.i = velocity.j = 0.0f;
	for (tick = 0; tick < 600; tick++)
		royale_insertion_air_control(&velocity, 1.0f, 1.0f, &facing);
	CHECK(sqrtf(velocity.i * velocity.i + velocity.j * velocity.j) <= speed + 1e-5f, "diagonal too fast");
}

/* the landing: grounded after the grace, not in the step off the deck, not
in the air */
static void case_landed(void)
{
	CHECK(!royale_insertion_landed(1, 1), "landed stepping off");
	CHECK(!royale_insertion_landed(ROYALE_INSERTION_LANDING_GRACE_TICKS, ROYALE_INSERTION_SETTLE_TICKS),
		"landed in the grace");
	CHECK(!royale_insertion_landed(200, 0), "landed in the air");
	/* (a brush of a ledge on the way down: still falling, still immune) */
	CHECK(!royale_insertion_landed(200, 1), "landed brushing a ledge");
	CHECK(!royale_insertion_landed(200, ROYALE_INSERTION_SETTLE_TICKS - 1), "landed before settling");
	CHECK(royale_insertion_landed(200, ROYALE_INSERTION_SETTLE_TICKS), "not landed on the ground");
}

/* (Glassed's landing) only on the level's own ground: settled on a tree's
canopy still falling, and immune; on it too long, or a fall past its limit,
landed anyway */
static void case_landed_ground(void)
{
	CHECK(royale_insertion_landed_on_ground(200, ROYALE_INSERTION_SETTLE_TICKS, TRUE), "not landed on the ground");
	CHECK(!royale_insertion_landed_on_ground(200, ROYALE_INSERTION_SETTLE_TICKS, FALSE), "landed on a canopy");
	CHECK(!royale_insertion_landed_on_ground(200, ROYALE_INSERTION_PERCHED_TICKS - 1, FALSE),
		"landed on a canopy before the perched ticks");
	CHECK(royale_insertion_landed_on_ground(200, ROYALE_INSERTION_PERCHED_TICKS, FALSE),
		"kept falling on a canopy for good");
	CHECK(!royale_insertion_landed_on_ground(ROYALE_INSERTION_FALL_LIMIT_TICKS - 1, ROYALE_INSERTION_SETTLE_TICKS, FALSE),
		"landed on a canopy before the fall's limit");
	CHECK(royale_insertion_landed_on_ground(ROYALE_INSERTION_FALL_LIMIT_TICKS, ROYALE_INSERTION_SETTLE_TICKS, FALSE),
		"kept falling past the fall's limit");
	/* (the ground's own rule still: not in the air, nor brushing it) */
	CHECK(!royale_insertion_landed_on_ground(200, 0, TRUE), "landed in the air");
	CHECK(!royale_insertion_landed_on_ground(200, 1, TRUE), "landed brushing the ground");
	CHECK(!royale_insertion_landed_on_ground(ROYALE_INSERTION_FALL_LIMIT_TICKS, 0, FALSE),
		"landed in the air past the fall's limit");
}

/* past the fall's limit, any tick on the ground ends it: a fall that never
settles; never in the air, never before the limit */
static void case_spent(void)
{
	CHECK(!royale_insertion_fall_spent(ROYALE_INSERTION_FALL_LIMIT_TICKS, TRUE), "over in the air at the limit");
	CHECK(!royale_insertion_fall_spent(5000, TRUE), "over in the air past the limit");
	CHECK(!royale_insertion_fall_spent(ROYALE_INSERTION_FALL_LIMIT_TICKS - 1, FALSE), "over before the limit");
	CHECK(royale_insertion_fall_spent(ROYALE_INSERTION_FALL_LIMIT_TICKS, FALSE), "on the ground at the limit, falling");
}

/* one who holds jump hops off again after five ticks on the ground, on
objects and on the ground alike: their fall never settles (insertion_fall's
count and its rules in its order), and is over the first time they touch the
ground past its limit */
static void case_hopper(void)
{
	long ground_ticks = 0;
	long landed_at = NONE;
	long expected = NONE;
	long tick;

	for (tick = 1; tick <= 1000 && landed_at == NONE; tick++)
	{
		boolean airborne = tick % 17 >= 5;
		boolean landed;

		ground_ticks = airborne ? 0 : ground_ticks + 1;
		landed = royale_insertion_landed(tick, ground_ticks);
		if (landed)
			landed = royale_insertion_landed_on_ground(tick, ground_ticks, FALSE);
		CHECK(!landed, "tick %ld: a hopper settled, the case is not one", tick);
		if (royale_insertion_fall_spent(tick, airborne))
			landed = TRUE;
		if (expected == NONE && tick >= ROYALE_INSERTION_FALL_LIMIT_TICKS && !airborne)
			expected = tick;
		if (landed)
			landed_at = tick;
	}
	CHECK(landed_at != NONE, "a hopper kept falling for good");
	CHECK(landed_at == expected, "landed at tick %ld, not %ld", landed_at, expected);
}

/* (Glassed's) a landed player's immunity: over once they stand at one height,
not while they slide down a slope (3.4 units a second, as seen on the east
ledge) or drop off its edge, and over at the limits whatever they do */
static void case_steady(void)
{
	real from = 18.0f;
	long ticks = 0;
	long tick;

	for (tick = 1; tick < ROYALE_INSERTION_STEADY_TICKS; tick++)
	{
		ticks = royale_insertion_steady_ticks(ticks, &from, 18.0f, FALSE);
		CHECK(!royale_insertion_steady(tick, ticks, FALSE), "steady after %ld ticks", tick);
	}
	ticks = royale_insertion_steady_ticks(ticks, &from, 18.0f, FALSE);
	CHECK(royale_insertion_steady(tick, ticks, FALSE), "never steady on flat ground");
	CHECK(!royale_insertion_steady_ticks(ticks, &from, 18.0f, TRUE), "steady in the air");
	/* (the slide, then the drop) */
	ticks = 0;
	from = 7.3f;
	for (tick = 1; tick <= 60; tick++)
	{
		ticks = royale_insertion_steady_ticks(ticks, &from, 7.3f - 3.4f * (real)tick / 30.0f, FALSE);
		CHECK(!royale_insertion_steady(tick, ticks, FALSE), "steady sliding, tick %ld", tick);
	}
	ticks = royale_insertion_steady_ticks(ticks, &from, 0.4f, TRUE);
	CHECK(ticks == 0 && !royale_insertion_steady(tick, ticks, TRUE), "steady dropping off the slope");
	CHECK(!royale_insertion_steady(ROYALE_INSERTION_STEADY_LIMIT_TICKS - 1, 0, FALSE), "over before the limit");
	CHECK(royale_insertion_steady(ROYALE_INSERTION_STEADY_LIMIT_TICKS, 0, FALSE), "immune for good");
	/* (a slide off an edge just before the limit still lands unhurt) */
	CHECK(!royale_insertion_steady(ROYALE_INSERTION_STEADY_LIMIT_TICKS, 0, TRUE), "over in the middle of a drop");
	CHECK(royale_insertion_steady(ROYALE_INSERTION_STEADY_AIR_LIMIT_TICKS, 0, TRUE), "immune in the air for good");
}

/* the safe area: what the beam has not reached, and redeploys inside it */
static void case_safe(void)
{
	struct royale_bounds bounds = island();
	struct royale_bounds safe;
	unsigned long seed = 4;
	int side;

	royale_insertion_safe_area(&bounds, NONE, 0.5f, &safe);
	CHECK(!memcmp(&safe, &bounds, sizeof(safe)), "no beam, a smaller area");
	for (side = 0; side < NUMBER_OF_ROYALE_SIDES; side++)
	{
		int draw;

		royale_insertion_safe_area(&bounds, (short)side, 0.5f, &safe);
		CHECK(fabsf((safe.maximum.x - safe.minimum.x) * (safe.maximum.y - safe.minimum.y) -
			0.5f * (bounds.maximum.x - bounds.minimum.x) * (bounds.maximum.y - bounds.minimum.y)) < 1.0f,
			"side %d: not half", side);
		for (draw = 0; draw < 32; draw++)
		{
			real_point3d point;
			real_point3d glassed = { 0.0f, 0.0f, 0.0f };

			royale_insertion_redeploy_point(&safe, 60.0f, &seed, &point);
			CHECK(inside2d(&safe, &point, 0.0f) && point.z == 60.0f, "side %d: dropped outside", side);
			/* (the glassed half: the side's own edge) */
			switch (side)
			{
			case ROYALE_SIDE_NORTH: CHECK(point.y < 15.0f, "north: in the glass (%f)", point.y); break;
			case ROYALE_SIDE_SOUTH: CHECK(point.y > 15.0f, "south: in the glass (%f)", point.y); break;
			case ROYALE_SIDE_EAST: CHECK(point.x < 20.0f, "east: in the glass (%f)", point.x); break;
			case ROYALE_SIDE_WEST: CHECK(point.x > 20.0f, "west: in the glass (%f)", point.x); break;
			}
			(void)glassed;
		}
	}
}

/* (a ring's redeploy, royale_insertion_ring_spot) always one of the island's
loot spots, land every one: the first drawn far enough ahead of where the
next surge lands, else the one farthest ahead (never a draw behind it) */
static void case_ring_spot(void)
{
	real margins[10] = { -30.0f, -5.0f, 7.9f, 25.0f, -12.0f, 8.0f, 40.0f, -1.0f, 3.0f, 0.0f };
	real behind[4] = { -30.0f, -5.0f, -2.0f, -40.0f };
	real draws[3] = { 0.05f, 0.25f, 0.55f };
	real misses[3] = { 0.0f, 0.12f, 0.95f };
	short spot;

	/* (spots 0, 2: short of the margin; 5: just at it) */
	spot = royale_insertion_ring_spot(margins, 10, draws, 3);
	CHECK(spot == 5, "the first drawn spot ahead is 5, not %d", spot);
	spot = royale_insertion_ring_spot(margins, 10, misses, 3);
	CHECK(spot == 6, "none drawn ahead: the farthest ahead is 6, not %d", spot);
	spot = royale_insertion_ring_spot(behind, 4, misses, 3);
	CHECK(spot == 2, "all behind: the least behind is 2, not %d", spot);
	spot = royale_insertion_ring_spot(margins, 10, draws, 0);
	CHECK(spot == 6, "no draws: the farthest ahead is 6, not %d", spot);
}

/* (Glassed's redeploy, royale_insertion_ring_spot_steady) as the ring's
spot, among the steady spots only: never one beside a drop; none steady
ahead, NONE (the caller then takes the ring's spot as before) */
static void case_ring_spot_steady(void)
{
	real margins[10] = { -30.0f, -5.0f, 7.9f, 25.0f, -12.0f, 8.0f, 40.0f, -1.0f, 3.0f, 0.0f };
	boolean all[10] = { TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE };
	/* (5, the first drawn ahead, and 6, the farthest ahead, beside drops) */
	boolean some[10] = { TRUE, TRUE, TRUE, TRUE, TRUE, FALSE, FALSE, TRUE, TRUE, TRUE };
	/* (only spots behind the fire steady) */
	boolean behind[10] = { TRUE, TRUE, TRUE, FALSE, TRUE, FALSE, FALSE, TRUE, TRUE, TRUE };
	real draws[3] = { 0.05f, 0.25f, 0.55f };
	real misses[3] = { 0.0f, 0.12f, 0.95f };
	/* (a draw on 3, ahead and steady) */
	real later[4] = { 0.05f, 0.55f, 0.35f, 0.65f };
	short spot;

	spot = royale_insertion_ring_spot_steady(margins, all, 10, draws, 3);
	CHECK(spot == 5, "all steady: the first drawn spot ahead is 5, not %d", spot);
	spot = royale_insertion_ring_spot_steady(margins, all, 10, misses, 3);
	CHECK(spot == 6, "all steady, none drawn ahead: the farthest ahead is 6, not %d", spot);
	spot = royale_insertion_ring_spot_steady(margins, some, 10, later, 4);
	CHECK(spot == 3, "the drawn spot ahead beside a drop taken: %d, not 3", spot);
	spot = royale_insertion_ring_spot_steady(margins, some, 10, misses, 3);
	CHECK(spot == 3, "none drawn: the farthest ahead and steady is 3, not %d", spot);
	spot = royale_insertion_ring_spot_steady(margins, behind, 10, draws, 3);
	CHECK(spot == NONE, "none steady ahead: %d, not NONE", spot);
}

/* (Glassed's redeploy, royale_insertion_spot_steady) no ground round a spot
more than the drop below its own, and none found counts as a drop */
static void case_spot_steady(void)
{
	real flat[4] = { 10.0f, 10.2f, 9.8f, 12.0f };
	real step[4] = { 10.0f, 10.0f, 10.0f - ROYALE_INSERTION_STEADY_DROP + 0.1f, 10.0f };
	real ledge[4] = { 10.0f, 10.0f, 10.0f - ROYALE_INSERTION_STEADY_DROP - 0.1f, 10.0f };
	real sea[4] = { 10.0f, 10.0f, 10.0f, -REAL_MAX };

	CHECK(royale_insertion_spot_steady(10.0f, flat, 4), "%s", "flat ground and a rise not steady");
	CHECK(royale_insertion_spot_steady(10.0f, step, 4), "%s", "a step under the drop not steady");
	CHECK(!royale_insertion_spot_steady(10.0f, ledge, 4), "%s", "a drop over the limit steady");
	CHECK(!royale_insertion_spot_steady(10.0f, sea, 4), "%s", "no ground beside it steady");
}

/* (Glassed's ride back) in from the side nearest the spot, the margin out,
at the height, straight over the spot and out the far side by the margin;
every side taken for a spot beside it */
static void case_ride_path(void)
{
	struct royale_bounds bounds = island();
	real spots[6][2] = { { 0.0f, 85.0f }, { 110.0f, 10.0f }, { 20.0f, -55.0f }, { -75.0f, 30.0f },
		{ 20.0f, 15.0f }, { 60.0f, 70.0f } };
	short wanted[6] = { ROYALE_SIDE_NORTH, ROYALE_SIDE_EAST, ROYALE_SIDE_SOUTH, ROYALE_SIDE_WEST, NONE, NONE };
	int sides = 0;
	int index;

	for (index = 0; index < 6; index++)
	{
		struct royale_flight_path path;
		real sx = spots[index][0];
		real sy = spots[index][1];
		real nearest = MIN(MIN(bounds.maximum.y - sy, sy - bounds.minimum.y),
			MIN(bounds.maximum.x - sx, sx - bounds.minimum.x));
		short side = royale_insertion_ride_path(&bounds, 60.0f, 9.0f, sx, sy, &path);
		real dx = path.end.x - path.start.x;
		real dy = path.end.y - path.start.y;
		real length = sqrtf(dx * dx + dy * dy);
		real cross = fabsf((sx - path.start.x) * dy - (sy - path.start.y) * dx) / length;
		real along = ((sx - path.start.x) * dx + (sy - path.start.y) * dy) / length;

		CHECK(wanted[index] == NONE || side == wanted[index], "spot %d: in from side %d, not %d", index, side,
			wanted[index]);
		sides |= 1 << side;
		CHECK(path.start.z == 60.0f && path.end.z == 60.0f && path.speed == 9.0f, "spot %d: height or speed", index);
		CHECK(cross < 1e-3f, "spot %d: passes %f off the spot", index, cross);
		CHECK(fabsf(along - (nearest + ROYALE_INSERTION_PATH_MARGIN)) < 1e-3f,
			"spot %d: %f from its start to the spot, not the nearest side's %f and the margin", index, along, nearest);
		CHECK(!inside2d(&bounds, &path.start, ROYALE_INSERTION_PATH_MARGIN - 0.5f), "spot %d: starts inside", index);
		CHECK(inside2d(&bounds, &path.start, ROYALE_INSERTION_PATH_MARGIN + 0.01f), "spot %d: starts too far out",
			index);
		CHECK(!inside2d(&bounds, &path.end, ROYALE_INSERTION_PATH_MARGIN - 0.5f), "spot %d: ends inside", index);
		CHECK(along < length - ROYALE_INSERTION_PATH_MARGIN, "spot %d: ends before the far side", index);
	}
	CHECK(sides == 15, "not every side taken (%x)", sides);
}

/* (Glassed's ride back) the window: from the edge in to a little past the
spot, over the island all the way */
static void case_ride_window(void)
{
	struct royale_bounds bounds = island();
	real spots[5][2] = { { 0.0f, 85.0f }, { 110.0f, 10.0f }, { 20.0f, -55.0f }, { -75.0f, 30.0f }, { 20.0f, 15.0f } };
	int index;

	for (index = 0; index < 5; index++)
	{
		struct royale_flight_path path;
		real_point3d position;
		real_vector3d velocity;
		real per_tick = 9.0f / TICKS_PER_SECOND;
		long enter;
		long leave;
		long path_enter;
		long path_leave;
		real past;

		royale_insertion_ride_path(&bounds, 60.0f, 9.0f, spots[index][0], spots[index][1], &path);
		CHECK(royale_insertion_ride_window(&path, &bounds, spots[index][0], spots[index][1], &enter, &leave),
			"spot %d: no window", index);
		royale_insertion_path_window(&path, &bounds, &path_enter, &path_leave);
		CHECK(enter == path_enter && enter > 0, "spot %d: opens at %ld, not at the edge %ld", index, enter, path_enter);
		royale_insertion_path_point(&path, enter, &position, &velocity);
		CHECK(inside2d(&bounds, &position, 0.01f), "spot %d: outside at the window's start", index);
		royale_insertion_path_point(&path, enter - 2, &position, &velocity);
		CHECK(!inside2d(&bounds, &position, 0.0f), "spot %d: inside before the window", index);
		royale_insertion_path_point(&path, leave, &position, &velocity);
		CHECK(inside2d(&bounds, &position, 0.01f), "spot %d: outside at the window's end", index);
		past = (position.x - spots[index][0]) * velocity.i / per_tick + (position.y - spots[index][1]) * velocity.j / per_tick;
		CHECK(past >= ROYALE_INSERTION_RIDE_PAST - per_tick - 1e-3f && past <= ROYALE_INSERTION_RIDE_PAST + 1e-3f,
			"spot %d: closes %f past the spot", index, past);
		CHECK(leave <= path_leave, "spot %d: closes past the island", index);
	}
}

/* (Glassed's ride back) two squads' calls done on one tick at one beacon: the
second ride comes in the gap behind the first, its path begun further out,
and the two Pelicans stay apart all the way; a third comes in behind both, a
later call behind the one still on its way in. A ride another way, one that
came in long before, or one far enough to the side is not waited for */
static void case_ride_start(void)
{
	struct royale_bounds bounds = island();
	struct royale_flight_path first_path;
	struct royale_flight_path second_path;
	struct royale_flight_path other_path;
	real x[3];
	real y[3];
	long starts[3];
	real_point3d usual;
	real_point3d at;
	real_vector3d velocity;
	long first;
	long second;
	long third;
	long tick;
	real closest = REAL_MAX;

	royale_insertion_ride_path(&bounds, 60.0f, 9.0f, 65.7f, 45.1f, &first_path);
	royale_insertion_ride_path(&bounds, 60.0f, 9.0f, 65.7f, 45.1f, &second_path);
	usual = second_path.start;
	x[0] = first_path.end.x;
	y[0] = first_path.end.y;
	first = royale_insertion_ride_start(1181, first_path.end.x, first_path.end.y, x, y, starts, 0);
	CHECK(first == 1181, "the first ride did not come in at once (%ld)", first);
	starts[0] = first;
	second = royale_insertion_ride_start(1181, second_path.end.x, second_path.end.y, x, y, starts, 1);
	CHECK(second == 1181 + ROYALE_INSERTION_RIDE_GAP_TICKS, "the second ride at one beacon comes in at %ld, not the gap"
		" behind the first", second);
	/* (both Pelicans made on one tick, the second's path begun the gap
	further out: it comes past the usual start the gap later, at the same
	speed, and the two stay apart all the way) */
	royale_insertion_ride_lead(&second_path, second - 1181);
	royale_insertion_path_point(&second_path, second - 1181, &at, &velocity);
	CHECK(fabsf(at.x - usual.x) < 0.01f && fabsf(at.y - usual.y) < 0.01f && fabsf(at.z - usual.z) < 0.01f,
		"the second Pelican at (%.2f %.2f %.2f) when it should come past the usual start", at.x, at.y, at.z);
	CHECK(royale_insertion_path_speed(&second_path) == 9.0f && second_path.end.x == first_path.end.x &&
		second_path.end.y == first_path.end.y, "%s", "the second path's speed or end changed");
	for (tick = 0; tick < 600; tick++)
	{
		real_point3d a;
		real_point3d b;
		real dx;
		real dy;

		royale_insertion_path_point(&first_path, tick, &a, &velocity);
		royale_insertion_path_point(&second_path, tick, &b, &velocity);
		dx = a.x - b.x;
		dy = a.y - b.y;
		if (sqrtf(dx * dx + dy * dy) < closest)
			closest = sqrtf(dx * dx + dy * dy);
	}
	CHECK(closest >= 20.0f, "the two Pelicans came %.1f apart", closest);
	/* (a third at once: behind both, the one still on its way in listed
	first) */
	x[1] = x[0];
	y[1] = y[0];
	starts[1] = first;
	x[0] = second_path.end.x;
	y[0] = second_path.end.y;
	starts[0] = second;
	third = royale_insertion_ride_start(1181, first_path.end.x, first_path.end.y, x, y, starts, 2);
	CHECK(third == 1181 + 2 * ROYALE_INSERTION_RIDE_GAP_TICKS, "a third ride comes in at %ld, not behind both", third);
	/* (a call done 1 s later, the first ride's Pelican gone: inside the
	gap before the one still on its way in) */
	third = royale_insertion_ride_start(1211, first_path.end.x, first_path.end.y, x, y, starts, 1);
	CHECK(third == 1181 + 2 * ROYALE_INSERTION_RIDE_GAP_TICKS, "a later ride comes in at %ld, inside the gap of the one"
		" on its way in", third);
	x[0] = x[1];
	y[0] = y[1];
	starts[0] = starts[1];
	/* (the gap's end: a ride that came in the gap before is not waited for) */
	CHECK(royale_insertion_ride_start(1181 + ROYALE_INSERTION_RIDE_GAP_TICKS, first_path.end.x, first_path.end.y, x, y,
		starts, 1) == 1181 + ROYALE_INSERTION_RIDE_GAP_TICKS, "%s", "a ride that came in the whole gap before waited for");
	CHECK(royale_insertion_ride_start(1181 + 400, first_path.end.x, first_path.end.y, x, y, starts, 1) == 1581, "%s",
		"a ride that came in long before waited for");
	/* (another way: in from the south, or from the north but well to the side) */
	royale_insertion_ride_path(&bounds, 60.0f, 9.0f, 20.0f, -55.0f, &other_path);
	CHECK(royale_insertion_ride_start(1181, other_path.end.x, other_path.end.y, x, y, starts, 1) == 1181, "%s",
		"a ride in from another side waited for");
	royale_insertion_ride_path(&bounds, 60.0f, 9.0f, 65.7f + ROYALE_INSERTION_RIDE_APART + 0.5f, 45.1f, &other_path);
	CHECK(royale_insertion_ride_start(1181, other_path.end.x, other_path.end.y, x, y, starts, 1) == 1181, "%s",
		"a ride well to the side waited for");
	royale_insertion_ride_path(&bounds, 60.0f, 9.0f, 65.7f + 2.0f, 45.1f, &other_path);
	CHECK(royale_insertion_ride_start(1181, other_path.end.x, other_path.end.y, x, y, starts, 1) ==
		1181 + ROYALE_INSERTION_RIDE_GAP_TICKS, "%s", "a ride 2 units to the side not waited for");
	/* (no lead: the path as it was) */
	royale_insertion_ride_lead(&other_path, 0);
	CHECK(other_path.start.y == bounds.maximum.y + ROYALE_INSERTION_PATH_MARGIN, "%s", "a path with no lead moved");
}

/* a Pelican over the play area, as any machine tells one from its place: so
on every tick of the jump window, and on none outside it but the two at its
ends (the window's whole ticks) */
static void case_over(void)
{
	struct royale_bounds bounds = island();
	unsigned long seed = 7;
	int index;

	for (index = 0; index < 64; index++)
	{
		struct royale_flight_path path;
		real_point3d position;
		real_vector3d velocity;
		long enter;
		long leave;
		long tick;

		royale_insertion_path_draw(&bounds, 50.0f, 0.0f, &seed, &path);
		CHECK(royale_insertion_path_window(&path, &bounds, &enter, &leave), "no window");
		for (tick = 0; tick <= leave + 60; tick++)
		{
			boolean over;

			royale_insertion_path_point(&path, tick, &position, &velocity);
			over = royale_insertion_over_play_area(&bounds, &position);
			CHECK(over || tick < enter || tick > leave, "path %d tick %ld: in the window, not over it", index, tick);
			CHECK(!over || (tick >= enter - 1 && tick <= leave + 1), "path %d tick %ld: over it, the window %ld to %ld",
				index, tick, enter, leave);
		}
	}
}

int main(int argc, char **argv)
{
	const char *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "crosses")) case_crosses();
	else if (!strcmp(name, "seeded")) case_seeded();
	else if (!strcmp(name, "point")) case_point();
	else if (!strcmp(name, "window")) case_window();
	else if (!strcmp(name, "air")) case_air();
	else if (!strcmp(name, "landed")) case_landed();
	else if (!strcmp(name, "landed-ground")) case_landed_ground();
	else if (!strcmp(name, "spent")) case_spent();
	else if (!strcmp(name, "hopper")) case_hopper();
	else if (!strcmp(name, "steady")) case_steady();
	else if (!strcmp(name, "safe")) case_safe();
	else if (!strcmp(name, "ring-spot")) case_ring_spot();
	else if (!strcmp(name, "ring-spot-steady")) case_ring_spot_steady();
	else if (!strcmp(name, "spot-steady")) case_spot_steady();
	else if (!strcmp(name, "ride-path")) case_ride_path();
	else if (!strcmp(name, "ride-window")) case_ride_window();
	else if (!strcmp(name, "ride-start")) case_ride_start();
	else if (!strcmp(name, "over")) case_over();
	else
	{
		fprintf(stderr, "no case %s\n", name);
		return 2;
	}
	return 0;
}
