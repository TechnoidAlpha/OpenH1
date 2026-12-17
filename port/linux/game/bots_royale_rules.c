/*
BOTS_ROYALE_RULES.C

The bots' Royale decisions as plain rules (bots_royale_rules.h): the beam's
margins and the way out from behind it, the squads' jump points and
landings, the free fall's steering, and what a bot does first in play. No
game state and no random numbers of its own: the same numbers in give the
same decision on every machine and every run.
*/

#include <math.h>

#include "bots_royale_rules.h"

#define BOTS_ROYALE_PI 3.14159265358979f
/* (a refuge kept this far inside the box's edges) */
#define BOTS_ROYALE_EDGE 4.0f

static float bots_royale_clamp(float value, float least, float most)
{
	return value < least ? least : value > most ? most : value;
}

float bots_royale_beam_margin(short side, float fraction, struct bots_royale_box const *box, float x, float y)
{
	float width = box->maximum_x - box->minimum_x;
	float depth = box->maximum_y - box->minimum_y;

	switch (side)
	{
	case _bots_royale_side_north: return (box->maximum_y - fraction * depth) - y;
	case _bots_royale_side_south: return y - (box->minimum_y + fraction * depth);
	case _bots_royale_side_east: return (box->maximum_x - fraction * width) - x;
	case _bots_royale_side_west: return x - (box->minimum_x + fraction * width);
	default: return BOTS_ROYALE_NO_BEAM;
	}
}

void bots_royale_beam_refuge(short side, float fraction, struct bots_royale_box const *box, float margin,
	float *x, float *y)
{
	float width = box->maximum_x - box->minimum_x;
	float depth = box->maximum_y - box->minimum_y;
	float least_x = box->minimum_x + BOTS_ROYALE_EDGE, most_x = box->maximum_x - BOTS_ROYALE_EDGE;
	float least_y = box->minimum_y + BOTS_ROYALE_EDGE, most_y = box->maximum_y - BOTS_ROYALE_EDGE;

	/* (no room left ahead of it: as far in as the box goes) */
	switch (side)
	{
	case _bots_royale_side_north:
	{
		float line = box->maximum_y - fraction * depth - margin;

		if (*y > line)
			*y = line;
		break;
	}
	case _bots_royale_side_south:
	{
		float line = box->minimum_y + fraction * depth + margin;

		if (*y < line)
			*y = line;
		break;
	}
	case _bots_royale_side_east:
	{
		float line = box->maximum_x - fraction * width - margin;

		if (*x > line)
			*x = line;
		break;
	}
	case _bots_royale_side_west:
	{
		float line = box->minimum_x + fraction * width + margin;

		if (*x < line)
			*x = line;
		break;
	}
	default:
		break;
	}
	*x = bots_royale_clamp(*x, least_x, most_x);
	*y = bots_royale_clamp(*y, least_y, most_y);
}

float bots_royale_ring_margin(float beam_x, float beam_y, float reach, float x, float y)
{
	float dx = x - beam_x, dy = y - beam_y;

	return (float)sqrt(dx * dx + dy * dy) - reach;
}

/* (the land's edges' outward ways, east first, counterclockwise: unit
length or a diagonal's root two) */
static float const bots_royale_land_way_x[BOTS_ROYALE_LAND_EDGES] = { 1.0f, 1.0f, 0.0f, -1.0f, -1.0f, -1.0f, 0.0f, 1.0f };
static float const bots_royale_land_way_y[BOTS_ROYALE_LAND_EDGES] = { 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, -1.0f, -1.0f, -1.0f };

void bots_royale_land_from_box(struct bots_royale_box const *box, float const *corners, struct bots_royale_land *land)
{
	short index;

	land->limit[0] = box->maximum_x;
	land->limit[2] = box->maximum_y;
	land->limit[4] = -box->minimum_x;
	land->limit[6] = -box->minimum_y;
	/* (a diagonal edge between two sides: no wider than their corner) */
	for (index = 1; index < BOTS_ROYALE_LAND_EDGES; index += 2)
	{
		float corner = land->limit[index - 1] + land->limit[(index + 1) % BOTS_ROYALE_LAND_EDGES];

		land->limit[index] = corners && corners[index / 2] < corner ? corners[index / 2] : corner;
	}
}

void bots_royale_land_inset(struct bots_royale_land const *land, float inset, struct bots_royale_land *inner)
{
	short index;

	for (index = 0; index < BOTS_ROYALE_LAND_EDGES; index += 2)
		inner->limit[index] = land->limit[index] - inset;
	/* (a diagonal drawn in as far, no wider than the sides' corner) */
	for (index = 1; index < BOTS_ROYALE_LAND_EDGES; index += 2)
	{
		float corner = inner->limit[index - 1] + inner->limit[(index + 1) % BOTS_ROYALE_LAND_EDGES];
		float limit = land->limit[index] - inset * 1.41421356f;

		inner->limit[index] = limit < corner ? limit : corner;
	}
}

void bots_royale_land_corner(struct bots_royale_land const *land, short index, float *x, float *y)
{
	short next = (short)((index + 1) % BOTS_ROYALE_LAND_EDGES);
	float ax = bots_royale_land_way_x[index], ay = bots_royale_land_way_y[index];
	float bx = bots_royale_land_way_x[next], by = bots_royale_land_way_y[next];
	float determinant = ax * by - ay * bx;

	/* (where the two edges' lines cross) */
	*x = (land->limit[index] * by - ay * land->limit[next]) / determinant;
	*y = (ax * land->limit[next] - land->limit[index] * bx) / determinant;
}

int bots_royale_land_contains(struct bots_royale_land const *land, float x, float y)
{
	short index;

	for (index = 0; index < BOTS_ROYALE_LAND_EDGES; index++)
	{
		if (bots_royale_land_way_x[index] * x + bots_royale_land_way_y[index] * y > land->limit[index] + 0.001f)
			return 0;
	}
	return 1;
}

void bots_royale_land_nearest(struct bots_royale_land const *land, float *x, float *y)
{
	float best_x = *x, best_y = *y, best = 1.0e30f;
	short index;

	if (bots_royale_land_contains(land, *x, *y))
		return;
	/* (off it: the nearest point of its edges, each from the corner before
	it to its own) */
	for (index = 0; index < BOTS_ROYALE_LAND_EDGES; index++)
	{
		float ax, ay, bx, by, dx, dy, length2, along, px, py, distance2;

		bots_royale_land_corner(land, (short)((index + BOTS_ROYALE_LAND_EDGES - 1) % BOTS_ROYALE_LAND_EDGES), &ax, &ay);
		bots_royale_land_corner(land, index, &bx, &by);
		dx = bx - ax;
		dy = by - ay;
		length2 = dx * dx + dy * dy;
		along = length2 > 0.000001f ? bots_royale_clamp(((*x - ax) * dx + (*y - ay) * dy) / length2, 0.0f, 1.0f) : 0.0f;
		px = ax + along * dx;
		py = ay + along * dy;
		distance2 = (px - *x) * (px - *x) + (py - *y) * (py - *y);
		if (distance2 < best)
		{
			best = distance2;
			best_x = px;
			best_y = py;
		}
	}
	*x = best_x;
	*y = best_y;
}

void bots_royale_land_reach(struct bots_royale_land const *land, float from_x, float from_y, float *nearest,
	float *farthest)
{
	float x = from_x, y = from_y;
	short index;

	bots_royale_land_nearest(land, &x, &y);
	*nearest = (float)sqrt((x - from_x) * (x - from_x) + (y - from_y) * (y - from_y));
	*farthest = 0.0f;
	for (index = 0; index < BOTS_ROYALE_LAND_EDGES; index++)
	{
		float distance;

		bots_royale_land_corner(land, index, &x, &y);
		distance = (float)sqrt((x - from_x) * (x - from_x) + (y - from_y) * (y - from_y));
		if (distance > *farthest)
			*farthest = distance;
	}
}

/* (a ring's refuge) a candidate point: kept if on the land, the margin ahead
and nearer where the bot stands than the best so far */
static void bots_royale_refuge_consider(struct bots_royale_land const *inner, float beam_x, float beam_y, float wanted,
	float from_x, float from_y, float x, float y, float *best, float *best_x, float *best_y)
{
	float distance2 = (x - from_x) * (x - from_x) + (y - from_y) * (y - from_y);

	if (distance2 < *best && bots_royale_land_contains(inner, x, y) &&
		(x - beam_x) * (x - beam_x) + (y - beam_y) * (y - beam_y) >= (wanted - 0.005f) * (wanted - 0.005f))
	{
		*best = distance2;
		*best_x = x;
		*best_y = y;
	}
}

void bots_royale_ring_refuge(float beam_x, float beam_y, float reach, struct bots_royale_land const *land, float margin,
	float *x, float *y)
{
	struct bots_royale_land inner;
	float from_x = *x, from_y = *y;
	float dx = *x - beam_x, dy = *y - beam_y;
	float distance = (float)sqrt(dx * dx + dy * dy);
	float wanted = reach + margin;
	float best = 1.0e30f, best_x = 0.0f, best_y = 0.0f, farthest = -1.0e30f, far_x = 0.0f, far_y = 0.0f;
	short index;

	bots_royale_land_inset(land, BOTS_ROYALE_EDGE, &inner);
	/* (where it stands, if on the land and the margin ahead) */
	bots_royale_refuge_consider(&inner, beam_x, beam_y, wanted, from_x, from_y, from_x, from_y, &best, &best_x, &best_y);
	if (best < 1.0e30f)
		return;
	/* (straight away from the beam, out to the margin; standing on the beam's
	point, toward the land's middle) */
	if (distance < 0.001f)
	{
		dx = 0.5f * (inner.limit[0] - inner.limit[4]) - beam_x;
		dy = 0.5f * (inner.limit[2] - inner.limit[6]) - beam_y;
		distance = (float)sqrt(dx * dx + dy * dy);
	}
	if (distance >= 0.001f)
	{
		bots_royale_refuge_consider(&inner, beam_x, beam_y, wanted, from_x, from_y, beam_x + dx / distance * wanted,
			beam_y + dy / distance * wanted, &best, &best_x, &best_y);
	}
	/* (the land's edge in the way: sliding along it, the nearest of its
	points the margin ahead, the edges' own nearest to where it stands, where
	the ring's circle crosses them, and their corners; with none, the corner
	farthest from the beam) */
	for (index = 0; index < BOTS_ROYALE_LAND_EDGES; index++)
	{
		float ax, ay, bx, by, ex, ey, fx, fy, a, b, c, root, length2, along;
		short end;

		bots_royale_land_corner(&inner, (short)((index + BOTS_ROYALE_LAND_EDGES - 1) % BOTS_ROYALE_LAND_EDGES), &ax, &ay);
		bots_royale_land_corner(&inner, index, &bx, &by);
		if (bots_royale_ring_margin(beam_x, beam_y, reach, bx, by) > farthest)
		{
			farthest = bots_royale_ring_margin(beam_x, beam_y, reach, bx, by);
			far_x = bx;
			far_y = by;
		}
		bots_royale_refuge_consider(&inner, beam_x, beam_y, wanted, from_x, from_y, bx, by, &best, &best_x, &best_y);
		ex = bx - ax;
		ey = by - ay;
		length2 = ex * ex + ey * ey;
		if (length2 < 0.000001f)
			continue;
		along = bots_royale_clamp(((from_x - ax) * ex + (from_y - ay) * ey) / length2, 0.0f, 1.0f);
		bots_royale_refuge_consider(&inner, beam_x, beam_y, wanted, from_x, from_y, ax + along * ex, ay + along * ey,
			&best, &best_x, &best_y);
		/* (the circle wanted from the beam across the edge from a to b) */
		fx = ax - beam_x;
		fy = ay - beam_y;
		a = length2;
		b = 2.0f * (fx * ex + fy * ey);
		c = fx * fx + fy * fy - wanted * wanted;
		if (b * b - 4.0f * a * c < 0.0f)
			continue;
		root = (float)sqrt(b * b - 4.0f * a * c);
		for (end = 0; end < 2; end++)
		{
			along = (-b + (end ? root : -root)) / (2.0f * a);
			if (along >= 0.0f && along <= 1.0f)
			{
				bots_royale_refuge_consider(&inner, beam_x, beam_y, wanted, from_x, from_y, ax + along * ex,
					ay + along * ey, &best, &best_x, &best_y);
			}
		}
	}
	*x = best < 1.0e30f ? best_x : far_x;
	*y = best < 1.0e30f ? best_y : far_y;
}

float bots_royale_jump_fraction(short rank, short count, float random)
{
	float share;

	if (count < 1)
		count = 1;
	if (rank < 0)
		rank = 0;
	rank = (short)(rank % count);
	/* (the path's ends left: the squads jump between a tenth and nine
	tenths of the way, each in its own share, anywhere in its middle half) */
	share = 0.8f / (float)count;
	return 0.1f + share * ((float)rank + 0.25f + 0.5f * bots_royale_clamp(random, 0.0f, 1.0f));
}

void bots_royale_landing(float start_x, float start_y, float end_x, float end_y, float fraction,
	float side_random, float spread, struct bots_royale_box const *box, float *x, float *y)
{
	float dx = end_x - start_x, dy = end_y - start_y;
	float length = (float)sqrt(dx * dx + dy * dy);
	float px, py;

	px = start_x + dx * fraction;
	py = start_y + dy * fraction;
	if (length > 0.001f)
	{
		/* (to the side: the path's normal) */
		px += -dy / length * side_random * spread;
		py += dx / length * side_random * spread;
	}
	*x = bots_royale_clamp(px, box->minimum_x + BOTS_ROYALE_EDGE, box->maximum_x - BOTS_ROYALE_EDGE);
	*y = bots_royale_clamp(py, box->minimum_y + BOTS_ROYALE_EDGE, box->maximum_y - BOTS_ROYALE_EDGE);
}

int bots_royale_chord(struct bots_royale_box const *box, float x, float y, float velocity_x, float velocity_y,
	float *start_x, float *start_y, float *end_x, float *end_y)
{
	float low = -1.0e30f, high = 1.0e30f;
	float origin[2], velocity[2], least[2], most[2];
	int axis;

	origin[0] = x; origin[1] = y;
	velocity[0] = velocity_x; velocity[1] = velocity_y;
	least[0] = box->minimum_x; least[1] = box->minimum_y;
	most[0] = box->maximum_x; most[1] = box->maximum_y;
	if (velocity_x * velocity_x + velocity_y * velocity_y < 0.000001f)
		return 0;
	/* (the slabs: each axis's span of the line inside the box) */
	for (axis = 0; axis < 2; axis++)
	{
		if (fabs(velocity[axis]) < 0.000001f)
		{
			if (origin[axis] < least[axis] || origin[axis] > most[axis])
				return 0;
		}
		else
		{
			float a = (least[axis] - origin[axis]) / velocity[axis];
			float b = (most[axis] - origin[axis]) / velocity[axis];

			if (a > b)
			{
				float swap = a;
				a = b;
				b = swap;
			}
			if (a > low)
				low = a;
			if (b < high)
				high = b;
		}
	}
	if (low > high)
		return 0;
	*start_x = x + velocity_x * low;
	*start_y = y + velocity_y * low;
	*end_x = x + velocity_x * high;
	*end_y = y + velocity_y * high;
	return 1;
}

float bots_royale_path_progress(float start_x, float start_y, float end_x, float end_y, float x, float y)
{
	float dx = end_x - start_x, dy = end_y - start_y;
	float length2 = dx * dx + dy * dy;

	if (length2 < 0.000001f)
		return 1.0f;
	return ((x - start_x) * dx + (y - start_y) * dy) / length2;
}

int bots_royale_should_jump(float progress, float fraction, int over_island)
{
	/* (never off the island, before the way over it starts, nor past it:
	the Pelican's line in and out of the bounds) */
	if (!over_island || progress < 0.0f || progress > 1.0f)
		return 0;
	return progress >= fraction || progress >= 0.9f;
}

void bots_royale_fall_steer(float x, float y, float to_x, float to_y, float *yaw, float *throttle)
{
	float dx = to_x - x, dy = to_y - y;
	float distance = (float)sqrt(dx * dx + dy * dy);

	*yaw = distance > 0.001f ? (float)atan2(dy, dx) : 0.0f;
	/* (full on, easing off over the last four units: no circling the
	landing) */
	*throttle = bots_royale_clamp(distance / 4.0f, 0.0f, 1.0f);
}

float bots_royale_ring_move_in_seconds(float run)
{
	float seconds = run / BOTS_ROYALE_RUN_SPEED * 1.5f + 10.0f;

	return seconds > BOTS_ROYALE_MOVE_IN_SECONDS ? seconds : BOTS_ROYALE_MOVE_IN_SECONDS;
}

short bots_royale_decide(struct bots_royale_view const *view)
{
#ifdef BOTS_ROYALE_RULES_MUTATION
	/* (tools/test_bots_royale.py's negative control: a fight before the
	beam, which its checks must catch) */
	if (view->fighting && !view->in_gulag)
		return _bots_royale_decide_default;
#endif
	/* the gulag: its 1v1, nothing else (its walls keep the beam off) */
	if (view->in_gulag)
		return _bots_royale_decide_gulag;
	/* behind or at the beam: out, before any fight */
	if (view->margin_now < BOTS_ROYALE_FLEE_MARGIN)
		return _bots_royale_decide_flee_beam;
	/* the front moving on to it, or about to: inwards in time */
	if (view->margin_target < BOTS_ROYALE_MOVE_IN_MARGIN &&
		(view->beam_moving || view->seconds_to_move <
			(view->move_in_seconds > 0.0f ? view->move_in_seconds : BOTS_ROYALE_MOVE_IN_SECONDS)))
	{
		return _bots_royale_decide_move_in;
	}
	/* a downed squadmate, no enemy about, and they are not in the beam */
	if (view->mate_downed && !view->fighting && view->seconds_since_enemy >= BOTS_ROYALE_REVIVE_CALM_SECONDS &&
		view->mate_margin_now >= BOTS_ROYALE_FLEE_MARGIN)
	{
		return _bots_royale_decide_revive;
	}
	/* (Glassed's) its squadmate out, a beacon lit and out of the beam, no
	enemy about: a Pelican called for them */
	if (view->mate_out && view->beacon_lit && !view->fighting &&
		view->seconds_since_enemy >= BOTS_ROYALE_REVIVE_CALM_SECONDS && view->beacon_margin_now >= BOTS_ROYALE_FLEE_MARGIN)
	{
		return _bots_royale_decide_beacon;
	}
	/* strayed from its squadmate, out of a fight */
	if (view->mate_standing && !view->fighting && view->mate_distance > BOTS_ROYALE_REGROUP_DISTANCE)
		return _bots_royale_decide_regroup;
	return _bots_royale_decide_default;
}

int bots_royale_decision_in_fight(short decision)
{
	/* (the beam's, and the gulag's: at its opponent, armed or not, never
	off after the island's loot) */
	return decision == _bots_royale_decide_flee_beam || decision == _bots_royale_decide_move_in ||
		decision == _bots_royale_decide_gulag;
}

short bots_royale_tier_value(short tier)
{
	/* (bots.c's values run 3 to 9 a weapon: a tier up beats a weapon a
	little better, a legendary pistol a common rocket launcher's near
	match) */
	return tier < 0 ? (short)0 : (short)(2 * tier);
}

void bots_royale_count_out(signed char *way, int by_beam, long *out_by_beam, long *out_by_combat)
{
	/* (counted before, and brought back since: that way taken back) */
	if (*way == _bots_royale_out_beam)
		(*out_by_beam)--;
	else if (*way == _bots_royale_out_combat)
		(*out_by_combat)--;
	if (by_beam)
	{
		(*out_by_beam)++;
		*way = _bots_royale_out_beam;
	}
	else
	{
		(*out_by_combat)++;
		*way = _bots_royale_out_combat;
	}
}
