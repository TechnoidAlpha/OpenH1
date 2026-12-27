/*
ROYALE_INSERTION.C

Royale's insertion (royale_insertion.h): the Pelicans' scripted flights with
squads aboard, the jump, the free fall with air control and no falling damage
until the landing, the landing's impact, and the gulag winners' redeploy (in
a Glassed game in play, their ride back: a Pelican of its own for each,
flown in after the drop by the match's clock).

Who does what:
- The host (or a game of one machine) draws the paths, makes the Pelicans,
  seats the squads, places each Pelican on its path every tick, puts the
  jumpers out and moves the players' states (IN_PELICAN -> FALLING -> ALIVE).
  The network carries the Pelicans, the seats and the bipeds to the clients.
- Every machine steers its falling players (a client predicts its own),
  keeps them from falling damage and shows a landing's impact to its own
  players. In a Glassed game it keeps a landed player from falling damage
  too, until they have stood steady: the ground they first touch may be a
  cliff's edge or a steep slope, which slides them off.
*/

#include "cseries.h"
#include "cseries/errors.h"
#include "effects/material_effects.h"
#include "effects/player_effects.h"
#include "game/game.h"
#include "game/game_globals.h"
#include "game/players.h"
#include "math/real_math.h"
#include "networking/network_game_globals.h"
#include "objects/damage.h"
#include "objects/damage_effect_definitions.h"
#include "objects/objects.h"
#include "physics/collisions.h"
#include "scenario/scenario.h"
#include "cache/cache_files.h"
#include "tag_files/tag_files.h"
#include "tag_files/tag_groups.h"
#include "units/biped_definitions.h"
#include "units/bipeds.h"
#include "units/units.h"
#include "units/vehicle_definitions.h"

#include "halo_port_limits.h"
#include "royale.h"
#include "royale_insertion.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

void platform_log(char const *format, ...);

/* ---------- constants */

#define PELICAN_TAG_NAME "vehicles\\pelican\\pelican"
#define PELICAN_SEAT_SUBSTRING "rider"
/* a jumper starts this far below the Pelican's origin (clear of its hull),
spread sideways by their seat */
#define JUMP_DROP 3.0f
#define JUMP_SPREAD 0.7f
/* the landing's shake (the game's falling damage effect, without its
damage) and dust (the biped's jump-land material effect, about the feet) */
#define LANDING_SHAKE_SCALE 0.8f
#define LANDING_DUST_POINTS 6
#define LANDING_DUST_RADIUS 0.6f
/* (bipeds.c's _material_effect_biped_jump_land) */
#define MATERIAL_EFFECT_BIPED_JUMP_LAND 5
#define INSERTION_SEED_SALT 0x52594C45UL
/* (Glassed's) the level's own ground under a falling player's feet: looked
for from this far above their origin to this far below it */
#define INSERTION_GROUND_ABOVE 0.4f
#define INSERTION_GROUND_BELOW 0.6f
/* (Glassed's redeploy) the ground looked for down from the drop height this
far, and round each loot spot in this many directions, at half the steady
reach and at all of it */
#define INSERTION_GROUND_SEARCH 200.0f
#define INSERTION_STEADY_DIRECTIONS 8
/* (Glassed's drop) the last land of a ride looked for back from where the
Pelican leaves the play area, a look each this many of its ticks (1.5 world
units at b30's speed) */
#define INSERTION_LAND_STEP_TICKS 5

/* the head of game globals' falling damage block (bipeds.c's
struct game_globals_falling_damage) */
struct insertion_falling_damage
{
	long falling_unused[2];
	real falling_distance_lower_bound;
	real falling_distance_upper_bound;
	struct tag_reference falling_damage;
};

/* ---------- globals */

struct insertion_pelican
{
	long object_index;
	struct royale_flight_path path;
	long start_tick; /* the insertion tick it starts flying on */
	long enter_ticks, leave_ticks; /* its jump window, in its own ticks */
	boolean done;
};

struct insertion_player
{
	short pelican; /* NONE when not aboard */
	short seat_slot; /* the order boarded, for the spread */
	boolean jump_requested;
	boolean jump_was_down;
	boolean falling;
	long falling_ticks;
	long ground_ticks; /* on the ground without a break */
	boolean perched; /* (Glassed's) settled on an object, not the level's ground, logged once a fall */
	boolean impact_shown;
	long unit_index; /* the unit falling */
	/* the unit this machine saw land, until the host's state says it is
	no longer falling (a client's land comes before the host's ALIVE) */
	long landed_unit;
	/* (Glassed's) the landed unit still kept from falling damage (NONE: none),
	the ticks since its landing, and those at one height, counted from steady_z */
	long steady_unit;
	long steady_landed_ticks;
	long steady_ticks;
	real steady_z;
	/* (Glassed's ride back, the host's) the ride aboard, NONE when none;
	the ride's spot, kept until the landing (royale_insertion_ride_spot) */
	short ride;
	boolean ride_spot_known;
	real ride_spot_x, ride_spot_y;
};

/* (Glassed's ride back, the host's) a Pelican flown in after the drop for one
rider: made the tick after the ride starts, its clock the match's */
struct insertion_ride
{
	boolean used;
	short reason; /* enum royale_insertion_ride_reason */
	long player_index; /* the rider, NONE once they are out or gone */
	boolean made; /* the Pelican made (pelican.object_index NONE after: lost or gone) */
	boolean seated;
	boolean respawn; /* the rider's unit lost: a new one asked for, waited for */
	long seated_time; /* the match tick the rider sat */
	long lead_ticks; /* its path begun this much further out: behind another flying the same way */
	short side; /* the side it comes in from (enum royale_side) */
	short spot_index; /* the loot spot, NONE for a point that is none */
	real spot_x, spot_y;
	struct insertion_pelican pelican; /* its start_tick a match tick */
};

static struct
{
	boolean started;
	boolean boarded;
	boolean creating; /* (royale_insertion_creating) */
	boolean bounds_from_players;
	unsigned long seed;
	long insertion_ticks;
	struct royale_bounds bounds;
	real height;
	struct royale_map_config const *config;
	short pelican_count;
	struct insertion_pelican pelicans[ROYALE_INSERTION_MAXIMUM_PELICANS];
	struct insertion_player players[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	/* (Glassed's redeploy, the host's) the loot spots with no deadly drop
	beside them, found from the level's ground at the first redeploy */
	boolean steady_known;
	short steady_count;
	boolean steady[ROYALE_MAXIMUM_LOOT_SPOTS];
	/* (Glassed's ride back, the host's) the rides flying; the table's size
	(a test's HALO_ROYALE_RIDES caps it); the ticks into a ride its Pelican
	is deleted at (a test's HALO_ROYALE_RIDE_LOSE, 0 for never) */
	struct insertion_ride rides[ROYALE_INSERTION_MAXIMUM_RIDES];
	short ride_limit;
	long debug_ride_lose_ticks;
	/* (a test's HALO_ROYALE_RIDE_STRAND, 0 for never) 1: a winner the full
	table turns away is not dropped, as one with no unit yet, and is left for
	insertion_ride_strays; 2: that left off too, the test's control */
	short debug_ride_strand;
} insertion;

static void insertion_log_area(char const *from);
static void insertion_bounds_from_players(long const *players, short player_count);
static void insertion_leave_over_land(struct insertion_pelican *pelican);

/* ---------- the rules (pure) */

static real path_length(struct royale_flight_path const *path, real_vector3d *direction)
{
	real_vector3d d;
	real length;

	d.i = path->end.x - path->start.x;
	d.j = path->end.y - path->start.y;
	d.k = path->end.z - path->start.z;
	length = sqrtf(d.i * d.i + d.j * d.j + d.k * d.k);
	if (direction)
	{
		if (length > 0.0f)
		{
			d.i /= length;
			d.j /= length;
			d.k /= length;
		}
		*direction = d;
	}
	return length;
}

/* the part of the line p + t d (horizontal) inside the box, as [t0, t1]:
FALSE if it misses */
static boolean line_box2d(real px, real py, real dx, real dy, struct royale_bounds const *box, real margin,
	real *t0, real *t1)
{
	real lo = -1.0e30f;
	real hi = 1.0e30f;
	real p[2] = { px, py };
	real d[2] = { dx, dy };
	real mn[2] = { box->minimum.x - margin, box->minimum.y - margin };
	real mx[2] = { box->maximum.x + margin, box->maximum.y + margin };
	int axis;

	for (axis = 0; axis < 2; axis++)
	{
		if (fabsf(d[axis]) < 1.0e-6f)
		{
			if (p[axis] < mn[axis] || p[axis] > mx[axis])
				return FALSE;
		}
		else
		{
			real a = (mn[axis] - p[axis]) / d[axis];
			real b = (mx[axis] - p[axis]) / d[axis];

			if (a > b)
			{
				real swap = a;

				a = b;
				b = swap;
			}
			if (a > lo)
				lo = a;
			if (b < hi)
				hi = b;
		}
	}
	if (lo > hi)
		return FALSE;
	*t0 = lo;
	*t1 = hi;
	return TRUE;
}

void royale_insertion_path_draw(struct royale_bounds const *bounds, real height, real speed,
	unsigned long *seed, struct royale_flight_path *path)
{
	real angle = real_seed_random_range(seed, 0.0f, 2.0f * _pi);
	real size_x = bounds->maximum.x - bounds->minimum.x;
	real size_y = bounds->maximum.y - bounds->minimum.y;
	real cx = 0.5f * (bounds->minimum.x + bounds->maximum.x) +
		real_seed_random_range(seed, -ROYALE_INSERTION_PATH_SPREAD, ROYALE_INSERTION_PATH_SPREAD) * 0.5f * size_x;
	real cy = 0.5f * (bounds->minimum.y + bounds->maximum.y) +
		real_seed_random_range(seed, -ROYALE_INSERTION_PATH_SPREAD, ROYALE_INSERTION_PATH_SPREAD) * 0.5f * size_y;
	real dx = cosf(angle);
	real dy = sinf(angle);
	real t0 = 0.0f;
	real t1 = 0.0f;

	/* (the middle is inside the box, so the line always crosses it) */
	line_box2d(cx, cy, dx, dy, bounds, ROYALE_INSERTION_PATH_MARGIN, &t0, &t1);
	path->start.x = cx + dx * t0;
	path->start.y = cy + dy * t0;
	path->start.z = height;
	path->end.x = cx + dx * t1;
	path->end.y = cy + dy * t1;
	path->end.z = height;
	path->speed = speed;
}

real royale_insertion_path_speed(struct royale_flight_path const *path)
{
	real speed = path->speed;

	if (!(speed > 0.0f))
	{
		speed = path_length(path, NULL) / ROYALE_INSERTION_DEFAULT_CROSSING_SECONDS;
		speed = PIN(speed, ROYALE_INSERTION_MINIMUM_SPEED, ROYALE_INSERTION_MAXIMUM_SPEED);
	}
	return speed;
}

boolean royale_insertion_path_point(struct royale_flight_path const *path, long ticks,
	real_point3d *position, real_vector3d *velocity)
{
	real_vector3d direction;
	real length = path_length(path, &direction);
	real per_tick = royale_insertion_path_speed(path) / (real)TICKS_PER_SECOND;
	real along;

	if (ticks < 0)
		ticks = 0;
	along = per_tick * (real)ticks;
	if (along > length)
		along = length;
	position->x = path->start.x + direction.i * along;
	position->y = path->start.y + direction.j * along;
	position->z = path->start.z + direction.k * along;
	velocity->i = direction.i * per_tick;
	velocity->j = direction.j * per_tick;
	velocity->k = direction.k * per_tick;
	return per_tick * (real)ticks < length;
}

boolean royale_insertion_path_window(struct royale_flight_path const *path, struct royale_bounds const *bounds,
	long *enter_ticks, long *leave_ticks)
{
	real_vector3d direction;
	real length = path_length(path, &direction);
	real per_tick = royale_insertion_path_speed(path) / (real)TICKS_PER_SECOND;
	real horizontal = sqrtf(direction.i * direction.i + direction.j * direction.j);
	real t0;
	real t1;

	if (!(length > 0.0f) || !(horizontal > 0.0f) ||
		!line_box2d(path->start.x, path->start.y, direction.i, direction.j, bounds, 0.0f, &t0, &t1))
	{
		return FALSE;
	}
	if (t1 < 0.0f || t0 > length)
		return FALSE;
	if (t0 < 0.0f)
		t0 = 0.0f;
	if (t1 > length)
		t1 = length;
	*enter_ticks = (long)ceilf(t0 / per_tick);
	*leave_ticks = (long)floorf(t1 / per_tick);
	return *leave_ticks >= *enter_ticks;
}

boolean royale_insertion_over_play_area(struct royale_bounds const *bounds, real_point3d const *position)
{
	return position->x >= bounds->minimum.x - ROYALE_INSERTION_EDGE_SLACK &&
		position->x <= bounds->maximum.x + ROYALE_INSERTION_EDGE_SLACK &&
		position->y >= bounds->minimum.y - ROYALE_INSERTION_EDGE_SLACK &&
		position->y <= bounds->maximum.y + ROYALE_INSERTION_EDGE_SLACK;
}

short royale_insertion_ride_path(struct royale_bounds const *bounds, real height, real speed, real spot_x,
	real spot_y, struct royale_flight_path *path)
{
	real x = PIN(spot_x, bounds->minimum.x, bounds->maximum.x);
	real y = PIN(spot_y, bounds->minimum.y, bounds->maximum.y);
	real edge[NUMBER_OF_ROYALE_SIDES];
	short side = ROYALE_SIDE_NORTH;
	short index;

	edge[ROYALE_SIDE_NORTH] = bounds->maximum.y - y;
	edge[ROYALE_SIDE_EAST] = bounds->maximum.x - x;
	edge[ROYALE_SIDE_SOUTH] = y - bounds->minimum.y;
	edge[ROYALE_SIDE_WEST] = x - bounds->minimum.x;
	for (index = 1; index < NUMBER_OF_ROYALE_SIDES; index++)
	{
		if (edge[index] < edge[side])
			side = index;
	}
	/* (in square to its side, over the spot, out the far side) */
	path->start.x = path->end.x = x;
	path->start.y = path->end.y = y;
	switch (side)
	{
	case ROYALE_SIDE_NORTH:
		path->start.y = bounds->maximum.y + ROYALE_INSERTION_PATH_MARGIN;
		path->end.y = bounds->minimum.y - ROYALE_INSERTION_PATH_MARGIN;
		break;
	case ROYALE_SIDE_EAST:
		path->start.x = bounds->maximum.x + ROYALE_INSERTION_PATH_MARGIN;
		path->end.x = bounds->minimum.x - ROYALE_INSERTION_PATH_MARGIN;
		break;
	case ROYALE_SIDE_SOUTH:
		path->start.y = bounds->minimum.y - ROYALE_INSERTION_PATH_MARGIN;
		path->end.y = bounds->maximum.y + ROYALE_INSERTION_PATH_MARGIN;
		break;
	default:
		path->start.x = bounds->minimum.x - ROYALE_INSERTION_PATH_MARGIN;
		path->end.x = bounds->maximum.x + ROYALE_INSERTION_PATH_MARGIN;
		break;
	}
	path->start.z = height;
	path->end.z = height;
	path->speed = speed;
	return side;
}

boolean royale_insertion_ride_window(struct royale_flight_path const *path, struct royale_bounds const *bounds,
	real spot_x, real spot_y, long *enter_ticks, long *leave_ticks)
{
	real_vector3d direction;
	real per_tick = royale_insertion_path_speed(path) / (real)TICKS_PER_SECOND;
	real along;
	long past;

	path_length(path, &direction);
	if (!royale_insertion_path_window(path, bounds, enter_ticks, leave_ticks))
		return FALSE;
	/* (the spot's place along the path, and a little beyond it) */
	along = (spot_x - path->start.x) * direction.i + (spot_y - path->start.y) * direction.j;
	past = (long)floorf((along + ROYALE_INSERTION_RIDE_PAST) / per_tick);
	if (past < *leave_ticks)
		*leave_ticks = past;
	return *leave_ticks >= *enter_ticks;
}

long royale_insertion_ride_start(long earliest, real end_x, real end_y, real const *other_x, real const *other_y,
	long const *other_start, short count)
{
	long start = earliest;
	boolean moved = TRUE;
	short pass;
	short index;

	/* (it only moves later, past one ride at a time: each moves it once at
	most, so a pass more than the rides settles it) */
	for (pass = 0; moved && pass <= count; pass++)
	{
		moved = FALSE;
		for (index = 0; index < count; index++)
		{
			real dx = other_x[index] - end_x;
			real dy = other_y[index] - end_y;

			if (dx * dx + dy * dy < ROYALE_INSERTION_RIDE_APART * ROYALE_INSERTION_RIDE_APART &&
				start > other_start[index] - ROYALE_INSERTION_RIDE_GAP_TICKS &&
				start < other_start[index] + ROYALE_INSERTION_RIDE_GAP_TICKS)
			{
				start = other_start[index] + ROYALE_INSERTION_RIDE_GAP_TICKS;
				moved = TRUE;
			}
		}
	}
	return start;
}

void royale_insertion_ride_lead(struct royale_flight_path *path, long ticks)
{
	real_vector3d direction;
	real speed = royale_insertion_path_speed(path);
	real back = speed / (real)TICKS_PER_SECOND * (real)ticks;

	path_length(path, &direction);
	path->start.x -= direction.i * back;
	path->start.y -= direction.j * back;
	path->start.z -= direction.k * back;
	/* (kept: a path with no speed of its own flies by its length) */
	path->speed = speed;
}

void royale_insertion_air_control(real_vector3d *velocity, real throttle_forward, real throttle_left,
	real_vector3d const *facing)
{
	real fi = facing->i;
	real fj = facing->j;
	real fl = sqrtf(fi * fi + fj * fj);
	real wish_i;
	real wish_j;
	real throttle = sqrtf(throttle_forward * throttle_forward + throttle_left * throttle_left);
	real speed = ROYALE_INSERTION_AIR_SPEED / (real)TICKS_PER_SECOND;
	real step = ROYALE_INSERTION_AIR_ACCELERATION / (real)(TICKS_PER_SECOND * TICKS_PER_SECOND);
	real di;
	real dj;
	real change;

	if (fl > 0.0f)
	{
		fi /= fl;
		fj /= fl;
	}
	else
	{
		fi = 1.0f;
		fj = 0.0f;
	}
	if (throttle > 1.0f)
	{
		throttle_forward /= throttle;
		throttle_left /= throttle;
	}
	/* (left of the facing is its turn a quarter counterclockwise) */
	wish_i = (fi * throttle_forward - fj * throttle_left) * speed;
	wish_j = (fj * throttle_forward + fi * throttle_left) * speed;
	/* with no throttle, keep what the jump carried: steer only where asked */
	if (throttle <= 0.0f)
		return;
	di = wish_i - velocity->i;
	dj = wish_j - velocity->j;
	change = sqrtf(di * di + dj * dj);
	if (change > step)
	{
		di *= step / change;
		dj *= step / change;
	}
	velocity->i += di;
	velocity->j += dj;
}

boolean royale_insertion_landed(long ticks_falling, long ground_ticks)
{
	return ticks_falling > ROYALE_INSERTION_LANDING_GRACE_TICKS && ground_ticks >= ROYALE_INSERTION_SETTLE_TICKS;
}

boolean royale_insertion_landed_on_ground(long ticks_falling, long ground_ticks, boolean on_structure)
{
	return royale_insertion_landed(ticks_falling, ground_ticks) &&
		(on_structure || ground_ticks >= ROYALE_INSERTION_PERCHED_TICKS ||
		ticks_falling >= ROYALE_INSERTION_FALL_LIMIT_TICKS);
}

boolean royale_insertion_fall_spent(long ticks_falling, boolean airborne)
{
	return !airborne && ticks_falling >= ROYALE_INSERTION_FALL_LIMIT_TICKS;
}

long royale_insertion_steady_ticks(long steady_ticks, real *steady_z, real z, boolean airborne)
{
	if (airborne || fabsf(z - *steady_z) > ROYALE_INSERTION_STEADY_HEIGHT)
	{
		*steady_z = z;
		return 0;
	}
	return steady_ticks + 1;
}

boolean royale_insertion_steady(long ticks_landed, long steady_ticks, boolean airborne)
{
	return steady_ticks >= ROYALE_INSERTION_STEADY_TICKS ||
		ticks_landed >= (airborne ? ROYALE_INSERTION_STEADY_AIR_LIMIT_TICKS : ROYALE_INSERTION_STEADY_LIMIT_TICKS);
}

void royale_insertion_safe_area(struct royale_bounds const *bounds, short side, real target_fraction,
	struct royale_bounds *safe)
{
	real fraction = PIN(target_fraction, 0.0f, 0.95f);
	real size_x = bounds->maximum.x - bounds->minimum.x;
	real size_y = bounds->maximum.y - bounds->minimum.y;

	*safe = *bounds;
	switch (side)
	{
	case ROYALE_SIDE_NORTH: safe->maximum.y = bounds->maximum.y - size_y * fraction; break;
	case ROYALE_SIDE_SOUTH: safe->minimum.y = bounds->minimum.y + size_y * fraction; break;
	case ROYALE_SIDE_EAST: safe->maximum.x = bounds->maximum.x - size_x * fraction; break;
	case ROYALE_SIDE_WEST: safe->minimum.x = bounds->minimum.x + size_x * fraction; break;
	default: break;
	}
}

void royale_insertion_redeploy_point(struct royale_bounds const *safe, real height, unsigned long *seed,
	real_point3d *point)
{
	real margin_x = MIN(ROYALE_INSERTION_REDEPLOY_MARGIN, 0.25f * (safe->maximum.x - safe->minimum.x));
	real margin_y = MIN(ROYALE_INSERTION_REDEPLOY_MARGIN, 0.25f * (safe->maximum.y - safe->minimum.y));

	point->x = real_seed_random_range(seed, safe->minimum.x + margin_x, safe->maximum.x - margin_x);
	point->y = real_seed_random_range(seed, safe->minimum.y + margin_y, safe->maximum.y - margin_y);
	point->z = height;
}

short royale_insertion_ring_spot(real const *margins, short count, real const *draws, short draw_count)
{
	short index;
	short best = 0;

	for (index = 0; index < draw_count; index++)
	{
		short spot = (short)PIN((short)(draws[index] * (real)count), 0, count - 1);

		if (margins[spot] >= ROYALE_INSERTION_REDEPLOY_MARGIN)
			return spot;
	}
	for (index = 1; index < count; index++)
	{
		if (margins[index] > margins[best])
			best = index;
	}
	return best;
}

short royale_insertion_ring_spot_steady(real const *margins, boolean const *steady, short count,
	real const *draws, short draw_count)
{
	short index;
	short best = NONE;

	for (index = 0; index < draw_count; index++)
	{
		short spot = (short)PIN((short)(draws[index] * (real)count), 0, count - 1);

		if (steady[spot] && margins[spot] >= ROYALE_INSERTION_REDEPLOY_MARGIN)
			return spot;
	}
	for (index = 0; index < count; index++)
	{
		if (steady[index] && margins[index] >= ROYALE_INSERTION_REDEPLOY_MARGIN &&
			(best == NONE || margins[index] > margins[best]))
		{
			best = index;
		}
	}
	return best;
}

boolean royale_insertion_spot_steady(real ground, real const *around, short count)
{
	short index;

	for (index = 0; index < count; index++)
	{
		if (!(around[index] >= ground - ROYALE_INSERTION_STEADY_DROP))
			return FALSE;
	}
	return TRUE;
}

boolean royale_insertion_spot_dry(real ground, real const *around, short count)
{
	short index;

	if (!(ground > ROYALE_INSERTION_SEA_LEVEL))
		return FALSE;
	for (index = 0; index < count; index++)
	{
		if (!(around[index] > ROYALE_INSERTION_SEA_LEVEL))
			return FALSE;
	}
	return royale_insertion_spot_steady(ground, around, count);
}

/* ---------- the game */

static boolean insertion_authority(void)
{
	return !network_game_distributed_client();
}

static struct insertion_player *insertion_player_get(long player_index)
{
	long slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);

	return player_index != NONE && VALID_INDEX(slot, HALO_PORT_MAXIMUM_NETWORK_PLAYERS) ?
		&insertion.players[slot] : NULL;
}

static long insertion_player_unit(long player_index)
{
	struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;

	return player && player->unit_index != NONE && biped_try_and_get(player->unit_index) ?
		player->unit_index : NONE;
}

static long insertion_pelican_tag(void)
{
	long tag_index = tag_loaded(VEHICLE_DEFINITION_TAG, PELICAN_TAG_NAME);

	if (tag_index == NONE)
	{
		struct tag_iterator iterator;

		/* (another map's Pelican: the first vehicle named for one) */
		tag_iterator_new(&iterator, VEHICLE_DEFINITION_TAG);
		for (tag_index = tag_iterator_next(&iterator); tag_index != NONE; tag_index = tag_iterator_next(&iterator))
		{
			char const *name = tag_get_name(tag_index);

			if (name && strstr(name, "pelican"))
				break;
		}
	}
	return tag_index;
}

/* a Pelican where its path says, ticks into its flight */
static void insertion_pelican_place(struct insertion_pelican *pelican, long ticks)
{
	real_point3d position;
	real_vector3d velocity;
	real_vector3d forward;
	struct object_datum *object;

	if (pelican->object_index == NONE || !object_try_and_get_and_verify_type(pelican->object_index, _object_mask_unit))
	{
		pelican->object_index = NONE;
		return;
	}
	if (!royale_insertion_path_point(&pelican->path, ticks, &position, &velocity))
		pelican->done = TRUE;
	forward = velocity;
	forward.k = 0.0f;
	if (normalize3d(&forward) == 0.0f)
		forward = *global_forward3d;
	object_set_position(pelican->object_index, &position, &forward, global_up3d);
	object = object_get(pelican->object_index);
	/* (it flies on, waiting for its start: still) */
	if (ticks < 0 || pelican->done)
		velocity = *global_zero_vector3d;
	object->object.translational_velocity = velocity;
	object->object.angular_velocity = *global_zero_vector3d;
	object->object.flags &= ~FLAG(_object_at_rest_bit);
}

static short insertion_pelican_seats(long vehicle_index, short *seats)
{
	return vehicle_scripting_find_available_seats(vehicle_index, PELICAN_SEAT_SUBSTRING, NONE, seats,
		ROYALE_INSERTION_MAXIMUM_SEATS);
}

static void insertion_set_falling_immunity(long unit_index, boolean immune)
{
	struct unit_datum *unit = unit_try_and_get(unit_index);

	if (unit)
		SET_FLAG(unit->unit.flags, _unit_no_falling_damage_bit, immune);
}

static void insertion_fall_begin(long player_index, long unit_index)
{
	struct insertion_player *state = insertion_player_get(player_index);

	if (!state)
		return;
	state->pelican = NONE;
	state->falling = TRUE;
	state->falling_ticks = 0;
	state->ground_ticks = 0;
	state->perched = FALSE;
	state->impact_shown = FALSE;
	state->unit_index = unit_index;
	state->jump_requested = FALSE;
	insertion_set_falling_immunity(unit_index, TRUE);
	if (insertion_authority())
		royale_set_player_state(player_index, ROYALE_PLAYER_FALLING);
}

/* a rider out of the Pelican: below its hull, carrying part of its speed */
static void insertion_jump(long player_index, struct insertion_pelican *pelican)
{
	struct insertion_player *state = insertion_player_get(player_index);
	long unit_index = insertion_player_unit(player_index);
	struct object_datum *vehicle;
	real_point3d position;
	real_vector3d left;
	real side;

	if (!state || unit_index == NONE)
		return;
	if (object_get(unit_index)->object.parent_object_index != NONE)
		unit_exit_seat_end(unit_index);
	/* (the Pelican's handle checked: one gone leaves the jumper where they are) */
	vehicle = pelican->object_index != NONE ?
		object_try_and_get_and_verify_type(pelican->object_index, _object_mask_unit) : NULL;
	if (vehicle)
	{
		left.i = -vehicle->object.forward.j;
		left.j = vehicle->object.forward.i;
		left.k = 0.0f;
		side = ((state->seat_slot & 1) ? 1.0f : -1.0f) * (1 + state->seat_slot / 2) * JUMP_SPREAD;
		position = vehicle->object.position;
		position.x += left.i * side;
		position.y += left.j * side;
		position.z -= JUMP_DROP;
		object_set_position(unit_index, &position, NULL, NULL);
		object_get(unit_index)->object.translational_velocity.i =
			vehicle->object.translational_velocity.i * ROYALE_INSERTION_EXIT_CARRY;
		object_get(unit_index)->object.translational_velocity.j =
			vehicle->object.translational_velocity.j * ROYALE_INSERTION_EXIT_CARRY;
		object_get(unit_index)->object.translational_velocity.k = 0.0f;
	}
	insertion_fall_begin(player_index, unit_index);
}

/* a rider who never jumped, put out where the ride ends. In a Glassed game
straight down: that is the last of the land, and the Pelican's speed, kept
all the way down with nobody steering, would carry them out to sea */
static void insertion_put_out(long player_index, struct insertion_pelican *pelican)
{
	long unit_index = insertion_player_unit(player_index);

	insertion_jump(player_index, pelican);
	if (royale_glassed() && unit_index != NONE)
	{
		object_get(unit_index)->object.translational_velocity.i = 0.0f;
		object_get(unit_index)->object.translational_velocity.j = 0.0f;
	}
}

/* a player into a Pelican's seat. In a free-for-all every rider is every
other's enemy, and a unit may not sit beside an enemy (unit_can_enter_seat):
the riders aboard take the boarding unit's team for the moment it sits */
static boolean insertion_enter_seat(long unit_index, long vehicle_index, short seat_index)
{
	short team = object_get(unit_index)->object.owner_team_index;
	short teams[ROYALE_INSERTION_MAXIMUM_SEATS + 4];
	long children[ROYALE_INSERTION_MAXIMUM_SEATS + 4];
	short count = 0;
	long child_index;
	boolean entered;

	for (child_index = object_get(vehicle_index)->object.first_child_object_index;
		child_index != NONE && count < (short)NUMBEROF(children);
		child_index = object_get(child_index)->object.next_object_index)
	{
		struct object_datum *child = object_get(child_index);

		if (TEST_FLAG(_object_mask_unit, child->object.type))
		{
			children[count] = child_index;
			teams[count++] = child->object.owner_team_index;
			child->object.owner_team_index = team;
		}
	}
	entered = unit_enter_seat(unit_index, vehicle_index, seat_index);
	while (count-- > 0)
		object_get(children[count])->object.owner_team_index = teams[count];
	return entered;
}

/* the squads' players in the order they board: squad by squad, a squad's
players together; players of no squad after */
static short insertion_boarding_order(long *players, short maximum)
{
	short count = 0;
	short squad;
	struct data_iterator iterator;
	struct player_datum *player;

	for (squad = 0; squad < ROYALE_MAXIMUM_SQUADS; squad++)
	{
		short seat;

		for (seat = 0; seat < ROYALE_SQUAD_SIZE; seat++)
		{
			long player_index = royale_squad_member(squad, seat);

			if (player_index != NONE && count < maximum && insertion_player_unit(player_index) != NONE)
				players[count++] = player_index;
		}
	}
	data_iterator_new(&iterator, player_data);
	while ((player = data_iterator_next(&iterator)) != NULL)
	{
		if (royale_squad_of(iterator.datum_index) == NONE && count < maximum &&
			insertion_player_unit(iterator.datum_index) != NONE)
		{
			players[count++] = iterator.datum_index;
		}
	}
	return count;
}

static void insertion_board(void)
{
	long tag_index = insertion_pelican_tag();
	long players[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	short player_count = insertion_boarding_order(players, (short)NUMBEROF(players));
	short seats[ROYALE_INSERTION_MAXIMUM_SEATS];
	short seats_per_pelican = 0;
	short pelican_count;
	short players_per_pelican;
	short index;
	short next = 0;

	short config_paths[ROYALE_MAXIMUM_FLIGHT_PATHS];
	short config_path_count = 0;

	insertion.boarded = TRUE;
	if (insertion.bounds_from_players)
		insertion_bounds_from_players(players, player_count);
	/* the map's paths with a length, shuffled */
	if (insertion.config)
	{
		short path_index;

		for (path_index = 0; path_index < insertion.config->flight_path_count &&
			path_index < ROYALE_MAXIMUM_FLIGHT_PATHS; path_index++)
		{
			struct royale_flight_path const *path = &insertion.config->flight_paths[path_index];

			if (path_length(path, NULL) > 1.0f)
				config_paths[config_path_count++] = path_index;
		}
		for (path_index = config_path_count - 1; path_index > 0; path_index--)
		{
			short other = seed_random_range(&insertion.seed, 0, (short)(path_index + 1));
			short swap = config_paths[path_index];

			config_paths[path_index] = config_paths[other];
			config_paths[other] = swap;
		}
	}
	if (tag_index == NONE || player_count == 0)
	{
		if (tag_index == NONE)
			error(_error_log, "royale insertion: no Pelican in this map: players drop from the sky");
		/* (no Pelican: everyone drops from their own path's start) */
		for (index = 0; index < player_count; index++)
		{
			long unit_index = insertion_player_unit(players[index]);
			real_point3d point;

			royale_insertion_redeploy_point(&insertion.bounds, insertion.height, &insertion.seed, &point);
			object_set_position(unit_index, &point, NULL, NULL);
			insertion_fall_begin(players[index], unit_index);
		}
		return;
	}
	for (index = 0; index < ROYALE_INSERTION_MAXIMUM_PELICANS && next < player_count; index++)
	{
		struct insertion_pelican *pelican = &insertion.pelicans[index];
		struct object_placement_data placement;
		real_point3d position;
		real_vector3d velocity;
		short seat_count;
		short seat;
		short boarded = 0;

		csmemset(pelican, 0, sizeof(*pelican));
		pelican->object_index = NONE;
		if (index < config_path_count)
		{
			/* (the map's own paths, drawn in a random order, each flown
			either way) */
			pelican->path = insertion.config->flight_paths[config_paths[index]];
			if (seed_random_range(&insertion.seed, 0, 2))
			{
				real_point3d swap = pelican->path.start;

				pelican->path.start = pelican->path.end;
				pelican->path.end = swap;
			}
		}
		else
		{
			royale_insertion_path_draw(&insertion.bounds, insertion.height, 0.0f, &insertion.seed, &pelican->path);
		}
		if (!royale_insertion_path_window(&pelican->path, &insertion.bounds, &pelican->enter_ticks,
			&pelican->leave_ticks))
		{
			pelican->enter_ticks = 0;
			pelican->leave_ticks = 0;
		}
		if (royale_glassed())
			insertion_leave_over_land(pelican);
		pelican->start_tick = index * ROYALE_INSERTION_STAGGER_TICKS;
		royale_insertion_path_point(&pelican->path, 0, &position, &velocity);
		object_placement_data_new(&placement, tag_index, NONE);
		placement.position = position;
		placement.forward = velocity;
		placement.forward.k = 0.0f;
		if (normalize3d(&placement.forward) == 0.0f)
			placement.forward = *global_forward3d;
		placement.up = *global_up3d;
		SET_FLAG(placement.flags, _new_object_never_automatically_delete_bit, TRUE);
		insertion.creating = TRUE;
		pelican->object_index = object_new(&placement);
		insertion.creating = FALSE;
		if (pelican->object_index == NONE)
		{
			error(_error_log, "royale insertion: Pelican %d not made at %.1f %.1f %.1f", index, position.x,
				position.y, position.z);
			break;
		}
		insertion.pelican_count = index + 1;
		SET_FLAG(object_get(pelican->object_index)->object.damage_flags, _object_cannot_take_damage_bit, TRUE);
		unit_set_enterable_by_player(pelican->object_index, FALSE);
		object_set_automatic_deactivation(pelican->object_index, FALSE);

		seat_count = insertion_pelican_seats(pelican->object_index, seats);
		error(_error_log, "royale insertion: Pelican %d (%d seats) from %.1f %.1f to %.1f %.1f at %.1f, window %ld..%ld",
			index, seat_count, pelican->path.start.x, pelican->path.start.y, pelican->path.end.x, pelican->path.end.y,
			pelican->path.start.z, pelican->enter_ticks, pelican->leave_ticks);
		if (seats_per_pelican == 0)
			seats_per_pelican = seat_count;
		/* (spread the players evenly over as many Pelicans as they need, an
		even count to each so a squad's two board together) */
		pelican_count = (short)((player_count + MAX(1, seats_per_pelican) - 1) / MAX(1, seats_per_pelican));
		pelican_count = (short)PIN(pelican_count, 1, ROYALE_INSERTION_MAXIMUM_PELICANS);
		players_per_pelican = (short)((player_count + pelican_count - 1) / pelican_count);
		players_per_pelican = (short)MIN((players_per_pelican + 1) & ~1, seat_count);
		for (seat = 0; seat < seat_count && boarded < players_per_pelican && next < player_count; seat++)
		{
			long player_index = players[next];
			long unit_index = insertion_player_unit(player_index);
			struct insertion_player *state = insertion_player_get(player_index);

			next++;
			if (!state || unit_index == NONE)
				continue;
			if (object_get(unit_index)->object.parent_object_index != NONE)
				unit_exit_seat_end(unit_index);
			object_set_position(unit_index, &position, NULL, NULL);
			if (!insertion_enter_seat(unit_index, pelican->object_index, seats[seat]))
			{
				/* (a seat it can't take: it drops over the play area) */
				real_point3d point;

				royale_insertion_redeploy_point(&insertion.bounds, insertion.height, &insertion.seed, &point);
				object_set_position(unit_index, &point, NULL, NULL);
				insertion_fall_begin(player_index, unit_index);
				continue;
			}
			state->pelican = index;
			state->seat_slot = boarded;
			state->falling = FALSE;
			state->jump_requested = FALSE;
			state->jump_was_down = TRUE;
			insertion_set_falling_immunity(unit_index, TRUE);
			royale_set_player_state(player_index, ROYALE_PLAYER_IN_PELICAN);
			boarded++;
		}
		insertion_pelican_place(pelican, insertion.insertion_ticks - pelican->start_tick);
	}
	/* (more players than seats: the rest drop at once) */
	for (; next < player_count; next++)
	{
		long unit_index = insertion_player_unit(players[next]);
		real_point3d point;

		royale_insertion_redeploy_point(&insertion.bounds, insertion.height, &insertion.seed, &point);
		object_set_position(unit_index, &point, NULL, NULL);
		insertion_fall_begin(players[next], unit_index);
	}
}

/* the host's Pelicans and riders, each tick */
static void insertion_fly(void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	short index;

	for (index = 0; index < insertion.pelican_count; index++)
	{
		struct insertion_pelican *pelican = &insertion.pelicans[index];

		if (pelican->object_index != NONE)
			insertion_pelican_place(pelican, insertion.insertion_ticks - pelican->start_tick);
	}
	data_iterator_new(&iterator, player_data);
	while ((player = data_iterator_next(&iterator)) != NULL)
	{
		struct insertion_player *state = insertion_player_get(iterator.datum_index);
		struct insertion_pelican *pelican;
		struct unit_datum *unit;
		long ticks;
		boolean jump_down;

		if (!state || state->pelican == NONE || !VALID_INDEX(state->pelican, insertion.pelican_count))
			continue;
		pelican = &insertion.pelicans[state->pelican];
		if (player->unit_index == NONE || !(unit = unit_try_and_get(player->unit_index)))
		{
			state->pelican = NONE;
			continue;
		}
		ticks = insertion.insertion_ticks - pelican->start_tick;
		jump_down = TEST_FLAG(unit->unit.control_flags, _unit_control_jump_bit) != 0;
		if (unit->object.parent_object_index != pelican->object_index)
		{
			/* (out by the action button, or the seat lost) */
			insertion_jump(iterator.datum_index, pelican);
		}
		else if (ticks >= pelican->leave_ticks || pelican->done || pelican->object_index == NONE)
		{
			insertion_put_out(iterator.datum_index, pelican);
		}
		else if (ticks >= pelican->enter_ticks && ((jump_down && !state->jump_was_down) || state->jump_requested))
		{
			insertion_jump(iterator.datum_index, pelican);
		}
		state->jump_was_down = jump_down;
	}
	/* Pelicans flown out, and empty, go */
	for (index = 0; index < insertion.pelican_count; index++)
	{
		struct insertion_pelican *pelican = &insertion.pelicans[index];

		if (pelican->object_index != NONE && pelican->done)
		{
			if (object_try_and_get_and_verify_type(pelican->object_index, _object_mask_unit))
				object_delete(pelican->object_index);
			pelican->object_index = NONE;
		}
	}
}

static void insertion_landing_impact(long player_index, long unit_index)
{
	struct biped_datum *biped = biped_try_and_get(unit_index);
	struct game_globals *globals = scenario_get_game_globals();

	if (!biped)
		return;
	/* the shake: the game's falling damage effect's, on this player's screen
	if it is ours, with no damage */
	if (globals && globals->falling_damage.count > 0)
	{
		struct insertion_falling_damage *falling = TAG_BLOCK_GET_ELEMENT(&globals->falling_damage, 0,
			struct insertion_falling_damage);

		if (falling->falling_damage.index != NONE && player_try_and_get(player_index) &&
			player_get(player_index)->local_player_index != NONE)
		{
			struct damage_data damage;
			struct damage_effect_definition *definition = damage_effect_definition_get(falling->falling_damage.index);
			struct screen_flash_definition flash = definition->screen_flash;

			/* (its shake, impulse and thud, not its red flash: a safe
			landing is no hurt one) */
			damage_data_new(&damage, falling->falling_damage.index);
			csmemset(&definition->screen_flash, 0, sizeof(definition->screen_flash));
			player_effect_start(player_index, &damage, global_down3d, LANDING_SHAKE_SCALE, 0.0f);
			definition->screen_flash = flash;
		}
	}
	/* the dust: the biped's jump-land effect in a ring about the feet */
	{
		struct biped_definition *definition = biped_definition_get(biped->definition_index);

		if (definition->biped.material_effects.index != NONE &&
			material_effect_visible(&biped->object.bounding_sphere_center))
		{
			short point;

			for (point = 0; point < LANDING_DUST_POINTS; point++)
			{
				real angle = (real)point * (2.0f * _pi / LANDING_DUST_POINTS);
				real_point3d where = biped->object.position;

				where.x += cosf(angle) * LANDING_DUST_RADIUS;
				where.y += sinf(angle) * LANDING_DUST_RADIUS;
				material_effect_new_from_point(definition->biped.material_effects.index,
					MATERIAL_EFFECT_BIPED_JUMP_LAND, &where, 1.0f);
			}
		}
	}
}

/* (Glassed's) whether a unit stands on the level's own ground (its
structure), not on an object: a tree's canopy holds a player long enough to
settle, and they walk or slide off it to a fall that kills */
static boolean insertion_on_structure(long unit_index)
{
	struct collision_result collision;
	real_point3d start;
	real_vector3d down;

	object_get_origin(unit_index, &start);
	start.z += INSERTION_GROUND_ABOVE;
	down.i = 0.0f;
	down.j = 0.0f;
	down.k = -(INSERTION_GROUND_ABOVE + INSERTION_GROUND_BELOW);
	return collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit),
		&start, &down, NONE, &collision) && collision.type == _collision_result_structure;
}

/* a seat that ends a fall: one in a vehicle that is not a Pelican (a rider
of the drop's or a ride back's Pelican stays as before, on every machine) */
static boolean insertion_seat_ends_fall(long parent_index)
{
	struct object_datum *parent = object_try_and_get(parent_index);

	return parent && parent->object.type == _object_type_vehicle && parent->definition_index != insertion_pelican_tag();
}

/* (Glassed's) a landed player kept from falling damage until they have stood
steady, or the limit; a death, a seat or a new unit ends it */
static void insertion_steady(struct player_datum *player, struct insertion_player *state)
{
	struct biped_datum *biped = biped_try_and_get(state->steady_unit);
	boolean over = !biped || player->unit_index != state->steady_unit ||
		TEST_FLAG(biped->object.damage_flags, _object_dead_bit) || biped->object.parent_object_index != NONE;

	if (!over)
	{
		boolean airborne = TEST_FLAG(biped->biped.flags, _biped_airborne_bit) != 0;

		state->steady_landed_ticks++;
		state->steady_ticks = royale_insertion_steady_ticks(state->steady_ticks, &state->steady_z,
			biped->object.position.z, airborne);
		over = royale_insertion_steady(state->steady_landed_ticks, state->steady_ticks, airborne);
	}
	insertion_set_falling_immunity(state->steady_unit, !over);
	if (over)
		state->steady_unit = NONE;
}

/* every machine's falling players: steering, the immunity, the landing */
static void insertion_fall(void)
{
	struct data_iterator iterator;
	struct player_datum *player;

	data_iterator_new(&iterator, player_data);
	while ((player = data_iterator_next(&iterator)) != NULL)
	{
		struct insertion_player *state = insertion_player_get(iterator.datum_index);
		struct biped_datum *biped;
		boolean airborne;
		boolean landed;

		if (!state)
			continue;
		/* (a client: falling as the host says, but not again for a unit it
		saw land, before the host's ALIVE comes) */
		if (royale_player_state(iterator.datum_index) != ROYALE_PLAYER_FALLING)
			state->landed_unit = NONE;
		if (!state->falling && royale_player_state(iterator.datum_index) == ROYALE_PLAYER_FALLING &&
			player->unit_index != NONE && player->unit_index != state->landed_unit)
		{
			state->falling = TRUE;
			state->falling_ticks = 0;
			state->ground_ticks = 0;
			state->perched = FALSE;
			state->impact_shown = FALSE;
			state->unit_index = player->unit_index;
			state->steady_unit = NONE;
		}
		if (!state->falling)
		{
			if (state->steady_unit != NONE)
				insertion_steady(player, state);
			continue;
		}
		if (player->unit_index != state->unit_index || !(biped = biped_try_and_get(state->unit_index)) ||
			TEST_FLAG(biped->object.damage_flags, _object_dead_bit))
		{
			/* (died, or a new unit: core's) */
			insertion_set_falling_immunity(state->unit_index, FALSE);
			state->falling = FALSE;
			continue;
		}
		if (biped->object.parent_object_index != NONE)
		{
			/* (seated in a vehicle while falling, by their own action or a
			test's: the fall ends there, as a landing ends it; the fall's
			tick skips a seated unit, so it would never land) */
			if (!insertion_seat_ends_fall(biped->object.parent_object_index))
				continue;
			insertion_set_falling_immunity(state->unit_index, FALSE);
			state->falling = FALSE;
			state->landed_unit = state->unit_index;
			state->ride_spot_known = FALSE;
			if (insertion_authority() && royale_player_state(iterator.datum_index) == ROYALE_PLAYER_FALLING)
			{
				platform_log("royale insertion: slot %ld takes a seat while falling, the fall ends, match tick %ld",
					DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index), royale_match_time());
				royale_set_player_state(iterator.datum_index, ROYALE_PLAYER_ALIVE);
			}
			continue;
		}
		state->falling_ticks++;
		SET_FLAG(biped->unit.flags, _unit_no_falling_damage_bit, TRUE);
		airborne = TEST_FLAG(biped->biped.flags, _biped_airborne_bit) != 0;
		/* (the impact at the first touch of the ground; the fall ends once
		they stand: a brush of a ledge or a tree on the way down keeps them
		falling, and immune) */
		state->ground_ticks = airborne ? 0 : state->ground_ticks + 1;
		if (!airborne && !state->impact_shown && state->falling_ticks > ROYALE_INSERTION_LANDING_GRACE_TICKS)
		{
			state->impact_shown = TRUE;
			insertion_landing_impact(iterator.datum_index, state->unit_index);
		}
		landed = royale_insertion_landed(state->falling_ticks, state->ground_ticks);
		/* (Glassed's: only on the level's own ground; settled on an object
		they stay falling, and immune, until they come off it, stand there
		too long or the fall passes its limit) */
		if (landed && royale_glassed())
		{
			boolean on_structure = insertion_on_structure(state->unit_index);

			landed = royale_insertion_landed_on_ground(state->falling_ticks, state->ground_ticks, on_structure);
			if (!on_structure && !state->perched && insertion_authority())
			{
				state->perched = TRUE;
				platform_log("royale insertion: slot %ld stands on an object at (%.1f, %.1f, %.1f), still falling, "
					"match tick %ld", DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index), biped->object.position.x,
					biped->object.position.y, biped->object.position.z, royale_match_time());
			}
		}
		/* (past the fall's limit any tick on the ground ends it: one who hops
		without a break never settles) */
		if (royale_insertion_fall_spent(state->falling_ticks, airborne))
			landed = TRUE;
		if (landed)
		{
			if (royale_glassed())
			{
				state->steady_unit = state->unit_index;
				state->steady_landed_ticks = 0;
				state->steady_ticks = 0;
				state->steady_z = biped->object.position.z;
			}
			else
			{
				insertion_set_falling_immunity(state->unit_index, FALSE);
			}
			state->falling = FALSE;
			state->landed_unit = state->unit_index;
			state->ride_spot_known = FALSE;
			/* (a landing stands only the falling: one downed or out on the
			way down stays so) */
			if (insertion_authority() && royale_player_state(iterator.datum_index) == ROYALE_PLAYER_FALLING)
			{
				royale_set_player_state(iterator.datum_index, ROYALE_PLAYER_ALIVE);
				error(_error_log, "royale insertion: player %ld landed at %.1f %.1f %.1f after %ld ticks",
					DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index), biped->object.position.x,
					biped->object.position.y, biped->object.position.z, state->falling_ticks);
				/* (Glassed's, in the game's log: where each drop and redeploy came
				down, for its checks) */
				if (royale_glassed())
				{
					platform_log("royale insertion: slot %ld landed at (%.1f, %.1f, %.1f), match tick %ld",
						DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index), biped->object.position.x,
						biped->object.position.y, biped->object.position.z, royale_match_time());
				}
			}
			continue;
		}
		if (airborne)
		{
			royale_insertion_air_control(&biped->object.translational_velocity, biped->unit.throttle.i,
				biped->unit.throttle.j, &biped->unit.desired_facing_vector);
		}
	}
}

/* (Glassed's redeploy) the top of the level's ground at x, y, where a player
let go at the drop height comes down; -REAL_MAX over none */
static real insertion_ground_top(real x, real y)
{
	struct collision_result collision;
	real_point3d start;
	real_vector3d down;

	start.x = x;
	start.y = y;
	start.z = insertion.height;
	down.i = 0.0f;
	down.j = 0.0f;
	down.k = -INSERTION_GROUND_SEARCH;
	if (collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit),
		&start, &down, NONE, &collision) && collision.type == _collision_result_structure)
	{
		return collision.point.z;
	}
	return -REAL_MAX;
}

/* (Glassed's) the level's ground round x, y, at half the steady reach and at
all of it in each direction: 2 * INSERTION_STEADY_DIRECTIONS heights */
static void insertion_ground_around(real x, real y, real *around)
{
	short direction;

	for (direction = 0; direction < INSERTION_STEADY_DIRECTIONS; direction++)
	{
		real angle = (real)direction * (2.0f * _pi / INSERTION_STEADY_DIRECTIONS);
		real dx = cosf(angle) * ROYALE_INSERTION_STEADY_REACH;
		real dy = sinf(angle) * ROYALE_INSERTION_STEADY_REACH;

		around[2 * direction] = insertion_ground_top(x + 0.5f * dx, y + 0.5f * dy);
		around[2 * direction + 1] = insertion_ground_top(x + dx, y + dy);
	}
}

/* (Glassed's drop) the jump window's end moved back from the play area's edge,
which is out at sea, to the last point of the ride over dry, steady land
(whoever is put out there comes down on it: the look round takes in the
squad's outer seats); with none, over the last ground above the sea; with none
of that either, as it was. No draw, so a seed's match stays the same */
static void insertion_leave_over_land(struct insertion_pelican *pelican)
{
	long land_ticks = NONE;
	long ticks;

	for (ticks = pelican->leave_ticks; ticks >= pelican->enter_ticks; ticks -= INSERTION_LAND_STEP_TICKS)
	{
		real around[2 * INSERTION_STEADY_DIRECTIONS];
		real_point3d position;
		real_vector3d velocity;
		real ground;

		royale_insertion_path_point(&pelican->path, ticks, &position, &velocity);
		ground = insertion_ground_top(position.x, position.y);
		if (land_ticks == NONE && ground > ROYALE_INSERTION_SEA_LEVEL)
			land_ticks = ticks;
		insertion_ground_around(position.x, position.y, around);
		if (royale_insertion_spot_dry(ground, around, (short)NUMBEROF(around)))
		{
			land_ticks = ticks;
			break;
		}
	}
	if (land_ticks != NONE)
		pelican->leave_ticks = land_ticks;
}

/* (Glassed's redeploy) which loot spots are steady, once a match: the level's
ground does not change, so every run of a seed finds the same */
static void insertion_steady_spots(struct royale_map_config const *config)
{
	short index;

	if (insertion.steady_known)
		return;
	insertion.steady_known = TRUE;
	insertion.steady_count = 0;
	for (index = 0; index < config->loot_spot_count; index++)
	{
		real_point3d const *spot = &config->loot_spots[index].position;
		real ground = insertion_ground_top(spot->x, spot->y);
		real around[2 * INSERTION_STEADY_DIRECTIONS];

		insertion_ground_around(spot->x, spot->y, around);
		insertion.steady[index] = ground > -REAL_MAX &&
			royale_insertion_spot_steady(ground, around, (short)NUMBEROF(around));
		if (insertion.steady[index])
			insertion.steady_count++;
	}
	platform_log("royale insertion: %d of %d loot spots steady for a redeploy (no drop over %.1f within %.1f)",
		insertion.steady_count, config->loot_spot_count, ROYALE_INSERTION_STEADY_DROP, ROYALE_INSERTION_STEADY_REACH);
}

/* where a gulag winner comes back down, ahead of the fire (a redeploy's
point, and a ride's): the loot spot's index, NONE for a point that is none.
The same draws from the lane's seed for either */
static short insertion_return_point(real_point3d *point)
{
	short spot = NONE;

	if (royale_beam_shape() == ROYALE_BEAM_RING)
	{
		struct royale_map_config const *config = royale_map_config_get();
		real margins[ROYALE_MAXIMUM_LOOT_SPOTS];
		real draws[ROYALE_INSERTION_RING_TRIES];
		short index;

		/* (a ring's safe ground is no box, and the bounds reach out to sea: a
		few draws among the island's loot spots, land every one, for one ahead
		of where the next surge lands, else the spot farthest ahead of it) */
		point->z = insertion.height;
		for (index = 0; index < ROYALE_INSERTION_RING_TRIES; index++)
			draws[index] = real_seed_random_range(&insertion.seed, 0.0f, 1.0f);
		if (config && config->loot_spot_count > 0)
		{
			for (index = 0; index < config->loot_spot_count; index++)
				margins[index] = royale_beam_margin(&config->loot_spots[index].position, TRUE);
			index = NONE;
			/* (Glassed's: a steady spot, not one beside a deadly drop; with
			none ahead, the spot as before) */
			if (royale_glassed())
			{
				insertion_steady_spots(config);
				index = royale_insertion_ring_spot_steady(margins, insertion.steady, config->loot_spot_count, draws,
					ROYALE_INSERTION_RING_TRIES);
			}
			if (index == NONE)
				index = royale_insertion_ring_spot(margins, config->loot_spot_count, draws, ROYALE_INSERTION_RING_TRIES);
			point->x = config->loot_spots[index].position.x;
			point->y = config->loot_spots[index].position.y;
			spot = index;
		}
		else
		{
			royale_insertion_redeploy_point(&insertion.bounds, insertion.height, &insertion.seed, point);
			royale_beam_refuge(TRUE, ROYALE_INSERTION_REDEPLOY_MARGIN, &point->x, &point->y);
		}
	}
	else
	{
		struct royale_bounds safe;

		royale_insertion_safe_area(&insertion.bounds, royale_beam_side(), royale_beam_target(), &safe);
		royale_insertion_redeploy_point(&safe, insertion.height, &insertion.seed, point);
	}
	return spot;
}

/* a player's unit put high over a point, still, falling */
static void insertion_drop_over(long player_index, long unit_index, real_point3d const *point)
{
	if (!player_teleport(player_index, NONE, point))
	{
		if (object_get(unit_index)->object.parent_object_index != NONE)
			unit_exit_seat_end(unit_index);
		object_set_position(unit_index, point, NULL, NULL);
	}
	object_get(unit_index)->object.translational_velocity = *global_zero_vector3d;
	insertion_fall_begin(player_index, unit_index);
}

/* ---------- (Glassed's) the ride back, the host's */

static char const *insertion_side_name(short side)
{
	switch (side)
	{
	case ROYALE_SIDE_NORTH: return "north";
	case ROYALE_SIDE_EAST: return "east";
	case ROYALE_SIDE_SOUTH: return "south";
	default: return "west";
	}
}

/* a living unit of the player's, NONE if none */
static long insertion_ride_unit(long player_index)
{
	long unit_index = player_index != NONE ? insertion_player_unit(player_index) : NONE;

	return unit_index != NONE && !TEST_FLAG(object_get(unit_index)->object.damage_flags, _object_dead_bit) ?
		unit_index : NONE;
}

/* the island file's flight speed (its first path's), else none: a speed from
the path's length (royale_insertion_path_speed) */
static real insertion_ride_speed(void)
{
	short index;

	for (index = 0; insertion.config && index < insertion.config->flight_path_count &&
		index < ROYALE_MAXIMUM_FLIGHT_PATHS; index++)
	{
		if (insertion.config->flight_paths[index].speed > 0.0f)
			return insertion.config->flight_paths[index].speed;
	}
	return 0.0f;
}

/* the log's line for a rider out of a ride: how, where, how far from the
spot, how long they sat */
static void insertion_ride_log_out(short index, long player_index, char const *how)
{
	struct insertion_ride const *ride = &insertion.rides[index];
	long unit_index = insertion_ride_unit(player_index);
	long seated = ride->seated ? royale_match_time() - ride->seated_time : 0;
	real_point3d position;

	if (unit_index == NONE)
	{
		platform_log("royale insertion: slot %ld out of ride %d: %s, no unit, %ld ticks seated, match tick %ld",
			DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), index, how, seated, royale_match_time());
		return;
	}
	object_get_origin(unit_index, &position);
	platform_log("royale insertion: slot %ld out of ride %d: %s at (%.1f, %.1f, %.1f), %.1f from the spot, "
		"%ld ticks seated, match tick %ld", DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), index, how, position.x,
		position.y, position.z, sqrtf((position.x - ride->spot_x) * (position.x - ride->spot_x) +
			(position.y - ride->spot_y) * (position.y - ride->spot_y)), seated, royale_match_time());
}

/* the rider no longer the ride's */
static void insertion_ride_release(struct insertion_ride *ride)
{
	struct insertion_player *state = insertion_player_get(ride->player_index);

	if (state)
		state->ride = NONE;
	ride->player_index = NONE;
}

/* the seated rider out: jumped, keeping half the Pelican's speed as the
drop's jumpers do; or put out, straight down over the spot (one who does
nothing comes down on it) */
static void insertion_ride_out(short index, boolean put_out, char const *how)
{
	struct insertion_ride *ride = &insertion.rides[index];
	long player_index = ride->player_index;
	long unit_index = insertion_ride_unit(player_index);

	insertion_jump(player_index, &ride->pelican);
	if (put_out && unit_index != NONE)
	{
		object_get(unit_index)->object.translational_velocity.i = 0.0f;
		object_get(unit_index)->object.translational_velocity.j = 0.0f;
	}
	insertion_ride_log_out(index, player_index, how);
	insertion_ride_release(ride);
}

/* no ride after all: the rider falls over the spot, as a redeploy's do */
static void insertion_ride_fall_back(short index, char const *why)
{
	struct insertion_ride *ride = &insertion.rides[index];
	long player_index = ride->player_index;
	long unit_index = insertion_ride_unit(player_index);
	real_point3d point;

	point.x = ride->spot_x;
	point.y = ride->spot_y;
	point.z = insertion.height;
	if (unit_index != NONE)
	{
		if (object_get(unit_index)->object.parent_object_index != NONE)
			unit_exit_seat_end(unit_index);
		insertion_drop_over(player_index, unit_index, &point);
	}
	platform_log("royale insertion: slot %ld falls over the spot instead (ride %d: %s)%s, match tick %ld",
		DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), index, why, unit_index == NONE ? ", no unit" : "",
		royale_match_time());
	insertion_ride_release(ride);
}

/* a ride over: its Pelican gone (the rider out of it first) */
static void insertion_ride_end(short index)
{
	struct insertion_ride *ride = &insertion.rides[index];

	if (ride->pelican.object_index != NONE &&
		object_try_and_get_and_verify_type(ride->pelican.object_index, _object_mask_unit))
	{
		object_delete(ride->pelican.object_index);
	}
	ride->pelican.object_index = NONE;
	ride->used = FALSE;
}

/* a ride's Pelican at its path's start, as the drop's (insertion_board) */
static long insertion_ride_make(struct insertion_ride const *ride)
{
	long tag_index = insertion_pelican_tag();
	struct object_placement_data placement;
	real_vector3d velocity;
	long object_index;

	if (tag_index == NONE)
		return NONE;
	object_placement_data_new(&placement, tag_index, NONE);
	royale_insertion_path_point(&ride->pelican.path, 0, &placement.position, &velocity);
	placement.forward = velocity;
	placement.forward.k = 0.0f;
	if (normalize3d(&placement.forward) == 0.0f)
		placement.forward = *global_forward3d;
	placement.up = *global_up3d;
	SET_FLAG(placement.flags, _new_object_never_automatically_delete_bit, TRUE);
	insertion.creating = TRUE;
	object_index = object_new(&placement);
	insertion.creating = FALSE;
	if (object_index == NONE)
		return NONE;
	SET_FLAG(object_get(object_index)->object.damage_flags, _object_cannot_take_damage_bit, TRUE);
	unit_set_enterable_by_player(object_index, FALSE);
	object_set_automatic_deactivation(object_index, FALSE);
	return object_index;
}

/* the rider into a seat of the ride's Pelican */
static boolean insertion_ride_seat(struct insertion_ride *ride, long unit_index)
{
	struct insertion_player *state = insertion_player_get(ride->player_index);
	long vehicle_index = ride->pelican.object_index;
	short seats[ROYALE_INSERTION_MAXIMUM_SEATS];
	real_point3d position = object_get(vehicle_index)->object.position;

	if (!state || insertion_pelican_seats(vehicle_index, seats) <= 0)
		return FALSE;
	if (object_get(unit_index)->object.parent_object_index != NONE)
		unit_exit_seat_end(unit_index);
	object_set_position(unit_index, &position, NULL, NULL);
	if (!insertion_enter_seat(unit_index, vehicle_index, seats[0]))
		return FALSE;
	state->seat_slot = 0;
	state->falling = FALSE;
	state->jump_requested = FALSE;
	state->jump_was_down = TRUE;
	insertion_set_falling_immunity(unit_index, TRUE);
	return TRUE;
}

/* a rider with no ride: the ride gave them up while they had no unit (the
table full, no Pelican, or never seated in time, with a spawn still to come)
and the unit came after. No one is left aboard nothing, where the fire burns
no one and their squad counts as alive for good: they fall over their ride's
spot, as its fallbacks do */
static void insertion_ride_strays(void)
{
	struct data_iterator iterator;

	data_iterator_new(&iterator, player_data);
	while (data_iterator_next(&iterator) != NULL)
	{
		struct insertion_player *state = insertion_player_get(iterator.datum_index);
		real_point3d point;
		long unit_index;

		if (!state || state->ride != NONE || !state->ride_spot_known ||
			royale_player_state(iterator.datum_index) != ROYALE_PLAYER_IN_PELICAN)
		{
			continue;
		}
		unit_index = insertion_ride_unit(iterator.datum_index);
		if (unit_index == NONE)
			continue;
		point.x = state->ride_spot_x;
		point.y = state->ride_spot_y;
		point.z = insertion.height;
		insertion_drop_over(iterator.datum_index, unit_index, &point);
		platform_log("royale insertion: slot %ld aboard no ride: falls over the spot (%.1f, %.1f), match tick %ld",
			DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index), point.x, point.y, royale_match_time());
	}
}

/* each tick, in any phase while a ride flies: the Pelican made at its start,
the rider seated once they have a living unit, the Pelican flown on its path
by the match's clock, the rider out (the drop's order: out of the seat, past
the window, a fresh jump inside it), and the Pelican gone once it has flown
its path empty. The round over: anyone aboard out, every Pelican gone */
static void insertion_ride_fly(void)
{
	boolean over = royale_phase() != ROYALE_PHASE_PLAY && royale_phase() != ROYALE_PHASE_ENDGAME;
	long now = royale_match_time();
	short index;

	for (index = 0; index < ROYALE_INSERTION_MAXIMUM_RIDES; index++)
	{
		struct insertion_ride *ride = &insertion.rides[index];
		struct player_datum *player;
		struct insertion_player *state;
		struct unit_datum *unit;
		long player_index;
		long unit_index;
		long ticks;
		boolean jump_down;

		if (!ride->used)
			continue;
		ticks = now - ride->pelican.start_tick;
		player_index = ride->player_index;
		player = player_index != NONE ? player_try_and_get(player_index) : NULL;
		/* (the rider gone: killed aboard, left the game, or put out of the
		round: the Pelican flies on empty) */
		if (player_index != NONE &&
			(!player || player->quit_out_of_game || royale_player_state(player_index) != ROYALE_PLAYER_IN_PELICAN))
		{
			unit_index = insertion_ride_unit(player_index);
			if (unit_index != NONE && object_get(unit_index)->object.parent_object_index != NONE)
				unit_exit_seat_end(unit_index);
			platform_log("royale insertion: slot %ld out of ride %d: %s (state %d), match tick %ld",
				DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), index, !player || player->quit_out_of_game ?
				"left the game" : "no longer aboard", royale_player_state(player_index), now);
			insertion_ride_release(ride);
			player_index = NONE;
		}
		if (over)
		{
			if (player_index != NONE && ride->seated && ride->pelican.object_index != NONE)
				insertion_ride_out(index, TRUE, "put out: the round is over");
			else if (player_index != NONE)
				insertion_ride_fall_back(index, "the round is over");
			insertion_ride_end(index);
			continue;
		}
		if (!ride->made)
		{
			if (ticks < 0)
				continue;
			ride->made = TRUE;
			ride->pelican.object_index = insertion_ride_make(ride);
			if (ride->pelican.object_index == NONE)
			{
				if (player_index != NONE)
					insertion_ride_fall_back(index, "no Pelican made");
				insertion_ride_end(index);
				continue;
			}
		}
		state = insertion_player_get(player_index);
		unit_index = insertion_ride_unit(player_index);
		/* (the Pelican lost: deleted, and a seated rider's unit with it. The
		rider falls over the spot, once the new unit asked for comes) */
		if (ride->pelican.object_index == NONE ||
			!object_try_and_get_and_verify_type(ride->pelican.object_index, _object_mask_unit))
		{
			ride->pelican.object_index = NONE;
			if (player_index != NONE && unit_index != NONE)
				insertion_ride_fall_back(index, "the Pelican lost");
			else if (player_index != NONE && !ride->respawn)
			{
				ride->respawn = TRUE;
				royale_request_spawn(player_index);
				platform_log("royale insertion: slot %ld lost their unit with ride %d's Pelican: a new unit asked for, "
					"match tick %ld", DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), index, now);
			}
			if (ride->player_index == NONE)
				insertion_ride_end(index);
			continue;
		}
		insertion_pelican_place(&ride->pelican, ticks);
		if (player_index != NONE && ride->seated && unit_index == NONE)
		{
			/* (a seated rider's unit lost, the Pelican not: a new one asked
			for, seated if it comes in time) */
			ride->seated = FALSE;
			ride->respawn = TRUE;
			royale_request_spawn(player_index);
			platform_log("royale insertion: slot %ld lost their unit aboard ride %d: a new unit asked for, match tick %ld",
				DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), index, now);
		}
		else if (player_index != NONE && !ride->seated)
		{
			if (unit_index != NONE && ticks < ride->pelican.leave_ticks && !ride->pelican.done)
			{
				if (insertion_ride_seat(ride, unit_index))
				{
					real_point3d const *at = &object_get(ride->pelican.object_index)->object.position;

					ride->seated = TRUE;
					ride->seated_time = now;
					state->ride = index;
					platform_log("royale insertion: slot %ld seated in ride %d's Pelican at (%.1f, %.1f, %.1f), match tick %ld",
						DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), index, at->x, at->y, at->z, now);
				}
				else
				{
					insertion_ride_fall_back(index, "no seat");
				}
			}
			else if (unit_index != NONE || (!ride->respawn && (ticks >= ride->pelican.leave_ticks || ride->pelican.done)))
			{
				insertion_ride_fall_back(index, "never seated in time");
			}
		}
		else if (player_index != NONE)
		{
			unit = unit_get(unit_index);
			jump_down = TEST_FLAG(unit->unit.control_flags, _unit_control_jump_bit) != 0;
			if (unit->object.parent_object_index != ride->pelican.object_index)
				insertion_ride_out(index, FALSE, "jumped (out of the seat)");
			else if (ticks >= ride->pelican.leave_ticks || ride->pelican.done)
				insertion_ride_out(index, TRUE, "put out over the spot");
			else if (ticks >= ride->pelican.enter_ticks && ((jump_down && !state->jump_was_down) || state->jump_requested))
				insertion_ride_out(index, FALSE, "jumped");
			else
				state->jump_was_down = jump_down;
		}
		/* (flown its path, and empty: gone) */
		if (ride->pelican.done && ride->player_index == NONE)
		{
			insertion_ride_end(index);
		}
		/* (a test's: the Pelican deleted this far into the ride,
		HALO_ROYALE_RIDE_LOSE) */
		else if (insertion.debug_ride_lose_ticks > 0 && ticks == insertion.debug_ride_lose_ticks)
		{
			platform_log("royale insertion: ride %d's Pelican deleted (a test's HALO_ROYALE_RIDE_LOSE), match tick %ld",
				index, now);
			object_delete(ride->pelican.object_index);
		}
	}
	if (!over && insertion.debug_ride_strand != 2)
		insertion_ride_strays();
}

/* ---------- public code */

void royale_insertion_start(struct royale_map_config const *config)
{
	short index;

	csmemset(&insertion, 0, sizeof(insertion));
	for (index = 0; index < (short)NUMBEROF(insertion.players); index++)
	{
		insertion.players[index].pelican = NONE;
		insertion.players[index].unit_index = NONE;
		insertion.players[index].landed_unit = NONE;
		insertion.players[index].steady_unit = NONE;
		insertion.players[index].ride = NONE;
	}
	for (index = 0; index < ROYALE_INSERTION_MAXIMUM_PELICANS; index++)
		insertion.pelicans[index].object_index = NONE;
	insertion.ride_limit = ROYALE_INSERTION_MAXIMUM_RIDES;
	{
		char const *value = royale_test_setting("HALO_ROYALE_RIDES");

		if (value)
			insertion.ride_limit = (short)PIN(atol(value), 0, ROYALE_INSERTION_MAXIMUM_RIDES);
		value = royale_test_setting("HALO_ROYALE_RIDE_LOSE");
		insertion.debug_ride_lose_ticks = value ? MAX(atol(value), 0) : 0;
		value = royale_test_setting("HALO_ROYALE_RIDE_STRAND");
		insertion.debug_ride_strand = value ? (short)PIN(atol(value), 0, 2) : 0;
	}
	insertion.config = config;
	insertion.started = TRUE;
	/* (the game's seeded random, drawn once: its own sequence after, so
	nothing else's draws move) */
	insertion.seed = *get_global_random_seed_address() ^ INSERTION_SEED_SALT;
	if (config)
	{
		insertion.bounds = config->bounds;
		insertion.height = config->drop_height;
	}
	/* (a map with no config: the play area is where the players stand when
	they board, insertion_bounds_from_players; the BSP's own box can be far
	larger than the level, out where nothing is drawn) */
	insertion.bounds_from_players = insertion.bounds.maximum.x <= insertion.bounds.minimum.x ||
		insertion.bounds.maximum.y <= insertion.bounds.minimum.y;
	if (!insertion.bounds_from_players)
	{
		if (!(insertion.height > insertion.bounds.minimum.z))
			insertion.height = insertion.bounds.minimum.z + ROYALE_INSERTION_DEFAULT_HEIGHT_ABOVE_PLAYERS;
		insertion_log_area("map config");
	}
}

static void insertion_log_area(char const *from)
{
	error(_error_log, "royale insertion: play area %.1f..%.1f x %.1f..%.1f, drop height %.1f (%s)",
		insertion.bounds.minimum.x, insertion.bounds.maximum.x, insertion.bounds.minimum.y,
		insertion.bounds.maximum.y, insertion.height, from);
}

/* the play area from the players' units (they stood at the level's spawns),
widened by the margin, and the height above the highest of them */
static void insertion_bounds_from_players(long const *players, short player_count)
{
	short index;
	boolean any = FALSE;

	for (index = 0; index < player_count; index++)
	{
		long unit_index = insertion_player_unit(players[index]);
		real_point3d const *p;

		if (unit_index == NONE)
			continue;
		p = &object_get(unit_index)->object.position;
		if (!any)
		{
			insertion.bounds.minimum = *p;
			insertion.bounds.maximum = *p;
			any = TRUE;
		}
		insertion.bounds.minimum.x = MIN(insertion.bounds.minimum.x, p->x);
		insertion.bounds.minimum.y = MIN(insertion.bounds.minimum.y, p->y);
		insertion.bounds.minimum.z = MIN(insertion.bounds.minimum.z, p->z);
		insertion.bounds.maximum.x = MAX(insertion.bounds.maximum.x, p->x);
		insertion.bounds.maximum.y = MAX(insertion.bounds.maximum.y, p->y);
		insertion.bounds.maximum.z = MAX(insertion.bounds.maximum.z, p->z);
	}
	if (!any)
		return;
	insertion.bounds.minimum.x -= ROYALE_INSERTION_PLAYERS_MARGIN;
	insertion.bounds.minimum.y -= ROYALE_INSERTION_PLAYERS_MARGIN;
	insertion.bounds.maximum.x += ROYALE_INSERTION_PLAYERS_MARGIN;
	insertion.bounds.maximum.y += ROYALE_INSERTION_PLAYERS_MARGIN;
	insertion.height = insertion.bounds.maximum.z + ROYALE_INSERTION_DEFAULT_HEIGHT_ABOVE_PLAYERS;
	insertion_log_area("the players' spawns");
}

void royale_insertion_tick(void)
{
	if (!insertion.started || !royale_active())
		return;
	if (royale_phase() == ROYALE_PHASE_INSERTION)
	{
		if (insertion_authority())
		{
			if (!insertion.boarded)
				insertion_board();
			insertion_fly();
		}
		insertion.insertion_ticks++;
	}
	else if (insertion.boarded && insertion.pelican_count > 0 && insertion_authority())
	{
		short index;

		/* (the phase over: anyone still aboard out, the Pelicans gone) */
		for (index = 0; index < insertion.pelican_count; index++)
			insertion.pelicans[index].done = TRUE;
		insertion_fly();
		insertion.pelican_count = 0;
	}
	/* (Glassed's rides back, the host's) */
	if (royale_glassed() && insertion_authority())
		insertion_ride_fly();
	insertion_fall();
}

void royale_insertion_draw(void)
{
}

boolean royale_insertion_pelican_position(long player_index, real_point3d *position, real_vector3d *velocity)
{
	struct insertion_player *state = insertion_player_get(player_index);
	struct object_datum *object;
	long object_index = NONE;

	if (!state)
		return FALSE;
	if (state->pelican != NONE && VALID_INDEX(state->pelican, insertion.pelican_count))
		object_index = insertion.pelicans[state->pelican].object_index;
	/* (Glassed's: a seated rider's ride back) */
	else if (state->ride != NONE && VALID_INDEX(state->ride, ROYALE_INSERTION_MAXIMUM_RIDES) &&
		insertion.rides[state->ride].used && insertion.rides[state->ride].seated)
	{
		object_index = insertion.rides[state->ride].pelican.object_index;
	}
	if (object_index == NONE)
		return FALSE;
	/* (a Pelican destroyed, or its handle stale: none) */
	object = object_try_and_get_and_verify_type(object_index, _object_mask_unit);
	if (!object)
		return FALSE;
	*position = object->object.position;
	*velocity = object->object.translational_velocity;
	return TRUE;
}

boolean royale_insertion_ride_spot(long player_index, real *x, real *y)
{
	struct insertion_player *state = insertion_player_get(player_index);
	enum royale_player_state player_state = royale_player_state(player_index);

	if (!state || !state->ride_spot_known ||
		(player_state != ROYALE_PLAYER_IN_PELICAN && player_state != ROYALE_PLAYER_FALLING))
	{
		return FALSE;
	}
	*x = state->ride_spot_x;
	*y = state->ride_spot_y;
	return TRUE;
}

boolean royale_insertion_on_ground(long player_index)
{
	struct insertion_player *state = insertion_player_get(player_index);

	return state && state->pelican == NONE && state->ride == NONE && !state->falling;
}

/* (the jump windows are the host's: a client knows its Pelican by the seat
its player's unit is in) */
boolean royale_insertion_may_jump(long player_index)
{
	struct object_datum *pelican;
	long unit_index;

	if (!insertion.started || royale_player_state(player_index) != ROYALE_PLAYER_IN_PELICAN)
		return FALSE;
	unit_index = insertion_player_unit(player_index);
	if (unit_index == NONE || object_get(unit_index)->object.parent_object_index == NONE)
		return FALSE;
	pelican = object_try_and_get(object_get(unit_index)->object.parent_object_index);
	return pelican && royale_insertion_over_play_area(&insertion.bounds, &pelican->object.position);
}

boolean royale_insertion_running(void)
{
	return TRUE;
}

boolean royale_insertion_creating(void)
{
	/* (and Glassed's vehicles: royale_vehicles.c) */
	return insertion.creating || royale_vehicles_creating();
}

boolean royale_insertion_jump(long player_index)
{
	struct insertion_player *state = insertion_player_get(player_index);

	if (!state || state->pelican == NONE)
		return FALSE;
	state->jump_requested = TRUE;
	return TRUE;
}

void royale_insertion_redeploy(long player_index)
{
	struct insertion_player *state = insertion_player_get(player_index);
	long unit_index = insertion_player_unit(player_index);
	real_point3d point;
	short spot;

	if (!state || unit_index == NONE || !insertion_authority())
		return;
	if (!insertion.started)
		royale_insertion_start(royale_map_config_get());
	spot = insertion_return_point(&point);
	if (spot != NONE && royale_glassed())
	{
		platform_log("royale insertion: slot %ld redeploys over loot spot %d (%.1f, %.1f), %s, match tick %ld",
			DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), spot, point.x, point.y,
			insertion.steady[spot] ? "steady" : "not steady (none steady ahead)", royale_match_time());
	}
	insertion_drop_over(player_index, unit_index, &point);
}

/* (a beacon's ride) the seconds from its call to its rider's landing (the
ride itself takes about 10.5), and the time to get clear of the fire after */
#define ROYALE_INSERTION_BEACON_RIDE_SECONDS 30.0f

void royale_insertion_ride(long player_index, short reason, short beacon)
{
	struct insertion_player *state = insertion_player_get(player_index);
	struct insertion_ride *ride;
	real_point3d point;
	real_point3d beacon_point;
	/* (a beacon's ride: over the island file's beacon named, if it has it) */
	boolean over_beacon = reason == ROYALE_INSERTION_RIDE_BEACON && beacon != NONE &&
		royale_glassed_beacon(beacon, &beacon_point);
	short spot;
	short index;

	if (!state || !insertion_authority())
		return;
	if (!insertion.started)
		royale_insertion_start(royale_map_config_get());
	/* (a rider an earlier ride still holds: killed aboard it and brought back
	before its fly step saw them gone. That ride lets go, or the two would
	both seat the new unit; its Pelican flies on empty) */
	for (index = 0; index < ROYALE_INSERTION_MAXIMUM_RIDES; index++)
	{
		struct insertion_ride *held = &insertion.rides[index];

		if (held->used && held->player_index == player_index)
		{
			long unit_index = insertion_ride_unit(player_index);

			if (unit_index != NONE && held->pelican.object_index != NONE &&
				object_get(unit_index)->object.parent_object_index == held->pelican.object_index)
			{
				unit_exit_seat_end(unit_index);
			}
			platform_log("royale insertion: slot %ld out of ride %d: taken by a new ride, match tick %ld",
				DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), index, royale_match_time());
			insertion_ride_release(held);
		}
	}
	/* (a beacon the fire will be at, or within a redeploy's margin of, by
	ROYALE_INSERTION_BEACON_RIDE_SECONDS after the call: the landing and the
	time to get clear. The fire only moves forward, so a beacon clear then was
	clear all the ride. The ride would drop its rider in the fire, or just
	ahead of a surge no one outruns, so it goes where a gulag winner's would; a
	surge further off leaves the beacon's ride as it is) */
	if (over_beacon)
	{
		real now = royale_beam_margin(&beacon_point, FALSE);
		real later = royale_beam_margin_ahead(&beacon_point,
			(long)(ROYALE_INSERTION_BEACON_RIDE_SECONDS * TICKS_PER_SECOND));

		if (now < ROYALE_INSERTION_REDEPLOY_MARGIN || later < ROYALE_INSERTION_REDEPLOY_MARGIN)
		{
			platform_log("royale insertion: slot %ld's ride passes over beacon %d (the fire %.1f from it, %.1f in %.0f s), "
				"match tick %ld", DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), beacon, now, later,
				ROYALE_INSERTION_BEACON_RIDE_SECONDS, royale_match_time());
			over_beacon = FALSE;
		}
	}
	/* (the spot as a redeploy's, the same draws; a beacon's draws nothing) */
	if (over_beacon)
	{
		point.x = beacon_point.x;
		point.y = beacon_point.y;
		point.z = insertion.height;
		spot = NONE;
	}
	else
		spot = insertion_return_point(&point);
	/* (the spot for a riding bot's jump and fall, a fallback's too) */
	state->ride_spot_known = TRUE;
	state->ride_spot_x = point.x;
	state->ride_spot_y = point.y;
	for (index = 0; index < insertion.ride_limit && insertion.rides[index].used; index++)
		;
	if (index >= insertion.ride_limit)
	{
		long unit_index = insertion_player_unit(player_index);

		platform_log("royale insertion: slot %ld falls over %s %d (%.1f, %.1f) instead (the rides' table full), "
			"match tick %ld", DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), over_beacon ? "beacon" : "loot spot",
			over_beacon ? beacon : spot, point.x, point.y, royale_match_time());
		/* (with no unit yet, or a test's HALO_ROYALE_RIDE_STRAND: left for
		insertion_ride_strays, once a unit comes) */
		if (unit_index != NONE && insertion.debug_ride_strand == 0)
			insertion_drop_over(player_index, unit_index, &point);
		return;
	}
	ride = &insertion.rides[index];
	csmemset(ride, 0, sizeof(*ride));
	ride->used = TRUE;
	ride->reason = reason;
	ride->player_index = player_index;
	ride->spot_index = spot;
	ride->spot_x = point.x;
	ride->spot_y = point.y;
	ride->pelican.object_index = NONE;
	/* (its Pelican made at the next tick: a default win's unit is born this
	tick, in the spawn before the lanes' tick) */
	ride->pelican.start_tick = royale_match_time() + 1;
	ride->side = royale_insertion_ride_path(&insertion.bounds, insertion.height, insertion_ride_speed(), point.x,
		point.y, &ride->pelican.path);
	/* (a ride flying the same way that came in less than the gap before:
	two squads' calls done together at one beacon. This one's path begins
	further out, so it comes in the gap behind, its Pelican never inside the
	other) */
	{
		real other_x[ROYALE_INSERTION_MAXIMUM_RIDES];
		real other_y[ROYALE_INSERTION_MAXIMUM_RIDES];
		long other_start[ROYALE_INSERTION_MAXIMUM_RIDES];
		short others = 0;
		short other;

		for (other = 0; other < ROYALE_INSERTION_MAXIMUM_RIDES; other++)
		{
			if (other == index || !insertion.rides[other].used)
				continue;
			other_x[others] = insertion.rides[other].pelican.path.end.x;
			other_y[others] = insertion.rides[other].pelican.path.end.y;
			other_start[others] = insertion.rides[other].pelican.start_tick + insertion.rides[other].lead_ticks;
			others++;
		}
		ride->lead_ticks = royale_insertion_ride_start(ride->pelican.start_tick, ride->pelican.path.end.x,
			ride->pelican.path.end.y, other_x, other_y, other_start, others) - ride->pelican.start_tick;
		royale_insertion_ride_lead(&ride->pelican.path, ride->lead_ticks);
	}
	if (!royale_insertion_ride_window(&ride->pelican.path, &insertion.bounds, point.x, point.y,
		&ride->pelican.enter_ticks, &ride->pelican.leave_ticks))
	{
		ride->pelican.enter_ticks = 0;
		ride->pelican.leave_ticks = 0;
	}
	state->ride = index;
	platform_log("royale insertion: slot %ld rides back in ride %d (%s) over %s %d (%.1f, %.1f)%s, in from the %s "
		"at (%.1f, %.1f), window %ld..%ld, match tick %ld", DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), index,
		reason == ROYALE_INSERTION_RIDE_BEACON ? "a beacon" : "the gulag", over_beacon ? "beacon" : "loot spot",
		over_beacon ? beacon : spot, point.x, point.y,
		spot != NONE && insertion.steady[spot] ? ", steady" : "", insertion_side_name(ride->side),
		ride->pelican.path.start.x, ride->pelican.path.start.y, ride->pelican.enter_ticks, ride->pelican.leave_ticks,
		royale_match_time());
	if (ride->lead_ticks > 0)
	{
		platform_log("royale insertion: slot %ld's ride %d comes in %.1f s behind another flying the same way, match "
			"tick %ld", DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), index, (real)ride->lead_ticks / TICKS_PER_SECOND,
			royale_match_time());
	}
}

/* (royale.h) not started: no Pelicans, no one aboard or falling */
void royale_insertion_reset(void)
{
	short index;

	csmemset(&insertion, 0, sizeof(insertion));
	for (index = 0; index < (short)NUMBEROF(insertion.players); index++)
	{
		insertion.players[index].pelican = NONE;
		insertion.players[index].unit_index = NONE;
		insertion.players[index].ride = NONE;
	}
	for (index = 0; index < ROYALE_INSERTION_MAXIMUM_PELICANS; index++)
		insertion.pelicans[index].object_index = NONE;
}
