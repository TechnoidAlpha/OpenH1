/* royale_insertion.h: Royale's insertion (port/linux/game/royale_insertion.c)

In the INSERTION phase Pelicans fly straight paths across the map, each from
a direction drawn from the game's seeded random, at the map's drop height,
with squads aboard in their troop bays. A player jumps out with jump (or by
leaving the seat) whenever they like over the play area; anyone still aboard
when their Pelican leaves the play area is put out (in a Glassed game, whose
play area reaches out to sea, at the last point of the ride over land, and
straight down). Spartans fall with no
parachute: while FALLING a player steers in the air and takes no falling
damage, and lands with a heavy impact (screen shake, dust).

The Pelicans are scripted flight, not AI pilots: the host places each where
its path says every tick, and the network carries it to the clients. The
calls royale.h declares for this lane (royale_insertion_start, _tick, _draw,
royale_insertion_pelican_position) are defined in royale_insertion.c. */
#ifndef HALO_ROYALE_INSERTION_H
#define HALO_ROYALE_INSERTION_H

#include "royale.h"

/* ---- for the other lanes */

/* (gulag) a player who won the gulag dropped back in: their unit put high
over the current safe area (outside the glassed part, from the beam's front),
FALLING. Host/simulation, once per gulag win. */
void royale_insertion_redeploy(long player_index);
/* (gulag, Glassed's in play) a player back to the island by Pelican: the spot
picked as the redeploy picks it (a beacon's ride: over the island file's
beacon of that index; with none, NONE, or a gulag's ride, a spot as the
redeploy's; an earlier ride that still holds the player lets go of them
first), a Pelican flown in from the nearest side the
next tick and the player seated (IN_PELICAN, set by the caller), who jumps
when they like over the island or is put out over the spot. With no ride to
be had (the table full, no Pelican, no seat) they fall over the spot as a
redeploy's do. Host/simulation, once per ride */
void royale_insertion_ride(long player_index, short reason, short beacon);

/* (bots) an IN_PELICAN player jumps at the next tick over the play area (as
jump pressed); FALSE if they are not aboard a Pelican */
boolean royale_insertion_jump(long player_index);
/* (core) the insertion lane is linked in */
boolean royale_insertion_running(void);
/* (core: game_engine.c's remap) TRUE while the insertion makes its own
objects (its Pelicans), or the vehicles lane its vehicles
(royale_vehicles_creating), which the game engine's vehicle set leaves
alone */
boolean royale_insertion_creating(void);

/* ---- the rules (pure: the harness tests them, tools/harness/tests/
test_royale_insertion.py) */

enum
{
	/* the Pelicans' passengers' seats are those whose label has this in it
	(vehicles\pelican\pelican: p-riderlf, p-riderrf, p-riderlb ...) */
	ROYALE_INSERTION_MAXIMUM_PELICANS = 16,
	ROYALE_INSERTION_MAXIMUM_SEATS = 16,
	/* the ticks between one Pelican's start and the next's */
	ROYALE_INSERTION_STAGGER_TICKS = 45,
	/* ticks a jumper is airborne before a touch of the ground counts as the
	landing (the step off the deck) */
	ROYALE_INSERTION_LANDING_GRACE_TICKS = 4,
	/* ticks on the ground without a break that end a fall (a ledge or a tree
	brushed on the way down does not) */
	ROYALE_INSERTION_SETTLE_TICKS = 10,
	/* (Glassed's) ticks standing on an object (a tree's canopy, a rock)
	without a break that end a fall anyway; and (both modes') ticks of a fall
	after which any touch of the ground ends it, settled or not: no one is
	kept falling, out of the fire's reach, for good */
	ROYALE_INSERTION_PERCHED_TICKS = 300,
	ROYALE_INSERTION_FALL_LIMIT_TICKS = 900,
	/* (Glassed's) ticks at one height on the ground that end a landed player's
	immunity (a cliff's edge or a steep slope slides them off again), the most
	it lasts after the landing for one on the ground, and for one in the air
	(a slide late on still lands unhurt) */
	ROYALE_INSERTION_STEADY_TICKS = 30,
	ROYALE_INSERTION_STEADY_LIMIT_TICKS = 240,
	ROYALE_INSERTION_STEADY_AIR_LIMIT_TICKS = 480,
	/* (Glassed's) the Pelicans flying riders back after the drop at once:
	two gulag winners close together and a beacon's call */
	ROYALE_INSERTION_MAXIMUM_RIDES = 4,
	/* (Glassed's) the ticks a ride comes in behind another flying the same
	way that came in less than this before it (two squads' calls done
	together at one beacon): 3 s, 27 world units at b30's speed */
	ROYALE_INSERTION_RIDE_GAP_TICKS = 90,
};

/* (Glassed's) why a Pelican flies a rider back */
enum royale_insertion_ride_reason
{
	ROYALE_INSERTION_RIDE_GULAG = 0, /* the gulag's winner */
	ROYALE_INSERTION_RIDE_BEACON, /* a squadmate called back at a beacon */
	NUMBER_OF_ROYALE_INSERTION_RIDE_REASONS
};

/* (Glassed's) how far up or down a landed player may move and still stand (world units) */
#define ROYALE_INSERTION_STEADY_HEIGHT 0.25f
/* the Pelican's speed (world units a second) when the path gives none, and
its flight's length over the play area it aims for (seconds) */
#define ROYALE_INSERTION_DEFAULT_CROSSING_SECONDS 32.0f
#define ROYALE_INSERTION_MINIMUM_SPEED 4.0f
#define ROYALE_INSERTION_MAXIMUM_SPEED 14.0f
/* the drop height above the highest player (or the play area's floor) when the config gives none, and the margin about the players when it gives no bounds */
#define ROYALE_INSERTION_DEFAULT_HEIGHT_ABOVE_PLAYERS 20.0f
#define ROYALE_INSERTION_PLAYERS_MARGIN 10.0f
/* paths begin and end this far outside the play area */
#define ROYALE_INSERTION_PATH_MARGIN 12.0f
/* the share of the play area's size a path's middle may stray from its center */
#define ROYALE_INSERTION_PATH_SPREAD 0.3f
/* a Pelican this near the play area's edge counts as over it (world units) */
#define ROYALE_INSERTION_EDGE_SLACK 0.01f
/* air control: the horizontal speed steered toward (world units a second)
and how fast it is reached (world units a second, a second) */
#define ROYALE_INSERTION_AIR_SPEED 3.5f
#define ROYALE_INSERTION_AIR_ACCELERATION 3.0f
/* the share of the Pelican's velocity a jumper keeps */
#define ROYALE_INSERTION_EXIT_CARRY 0.5f
/* a redeploy's height above the ground's top, and its margin inside the safe area */
#define ROYALE_INSERTION_REDEPLOY_MARGIN 8.0f
/* (a ring's redeploy) the draws among the loot spots for one ahead of the
next surge, before the spot farthest ahead is taken */
#define ROYALE_INSERTION_RING_TRIES 8
/* (Glassed's redeploy) a spot is steady with no ground lower than its own by
more than the drop within the reach of it (world units) */
#define ROYALE_INSERTION_STEADY_DROP 3.0f
#define ROYALE_INSERTION_STEADY_REACH 4.0f
/* (Glassed's drop) land is ground above this: the sea lies at 0, and its bed,
under it, stops a ray from above as land does (world units) */
#define ROYALE_INSERTION_SEA_LEVEL 0.0f
/* (Glassed's ride back) a rider still aboard is put out this far past the
spot (world units) */
#define ROYALE_INSERTION_RIDE_PAST 1.0f
/* (Glassed's ride back) two rides' paths are the same way when they end
nearer than this (world units): each flies straight in from the nearest side */
#define ROYALE_INSERTION_RIDE_APART 8.0f

/* (a ring's redeploy) of count loot spots, each margins ahead of where the
next surge lands: the first drawn (draws, each 0 to 1, a spot's share) that
is ROYALE_INSERTION_REDEPLOY_MARGIN ahead, else the one farthest ahead */
short royale_insertion_ring_spot(real const *margins, short count, real const *draws, short draw_count);
/* (Glassed's) the same among the steady spots only: the first drawn steady
spot ahead, else the steady spot farthest ahead if it is ahead; NONE when no
steady spot is ahead (the caller then takes royale_insertion_ring_spot's) */
short royale_insertion_ring_spot_steady(real const *margins, boolean const *steady, short count,
	real const *draws, short draw_count);
/* (Glassed's) whether a spot whose ground is at height ground is steady: none
of the ground found around it (count heights, -REAL_MAX where none) lower
than its own by more than ROYALE_INSERTION_STEADY_DROP */
boolean royale_insertion_spot_steady(real ground, real const *around, short count);
/* (Glassed's drop) whether a point is dry, steady land: its ground and all the
ground found around it above the sea, and steady (as above) */
boolean royale_insertion_spot_dry(real ground, real const *around, short count);

/* a path across the play area: from a direction drawn from *seed, through a
point near its middle, beyond its edges by the margin, at height */
void royale_insertion_path_draw(struct royale_bounds const *bounds, real height, real speed,
	unsigned long *seed, struct royale_flight_path *path);
/* where a Pelican flying the path is after `ticks` (30 a second) and its
velocity (world units a tick): FALSE once it is past the path's end */
boolean royale_insertion_path_point(struct royale_flight_path const *path, long ticks,
	real_point3d *position, real_vector3d *velocity);
/* the ticks of the path inside the play area (from its edge in to its edge
out): FALSE if it never crosses it */
boolean royale_insertion_path_window(struct royale_flight_path const *path, struct royale_bounds const *bounds,
	long *enter_ticks, long *leave_ticks);
/* a Pelican at a place is over the play area: from its jump window's first
tick to its last (the edge counts, with a little room for rounding) */
boolean royale_insertion_over_play_area(struct royale_bounds const *bounds, real_point3d const *position);
/* (Glassed's ride back) a Pelican's path to a spot: in from the play area's
side nearest it (enum royale_side, returned), ROYALE_INSERTION_PATH_MARGIN
outside it, at height, straight over the spot and on until the margin past
the far side. No draw */
short royale_insertion_ride_path(struct royale_bounds const *bounds, real height, real speed, real spot_x,
	real spot_y, struct royale_flight_path *path);
/* its jump window: from the tick it crosses into the play area to the tick it
is ROYALE_INSERTION_RIDE_PAST beyond the spot; FALSE if it never crosses */
boolean royale_insertion_ride_window(struct royale_flight_path const *path, struct royale_bounds const *bounds,
	real spot_x, real spot_y, long *enter_ticks, long *leave_ticks);
/* (Glassed's ride back) the match tick a ride comes in past a ride path's
usual start (ROYALE_INSERTION_PATH_MARGIN out) on its path (ending at end_x,
end_y): earliest, unless one of count rides already flying (each its path's
end and the tick it came, or comes, past that start) flies the same way and
comes in less than ROYALE_INSERTION_RIDE_GAP_TICKS before or after it; then
the gap after that one, until none does */
long royale_insertion_ride_start(long earliest, real end_x, real end_y, real const *other_x, real const *other_y,
	long const *other_start, short count);
/* (Glassed's ride back) the path begun further out along its line by ticks
of its flight, at the speed it had: a ride behind another flying the same
way flies in that much behind it, never inside it */
void royale_insertion_ride_lead(struct royale_flight_path *path, long ticks);
/* the speed a path flies at: its own, else its length over the crossing time
within the limits */
real royale_insertion_path_speed(struct royale_flight_path const *path);
/* one tick of air control: the velocity (world units a tick) steered by the
throttle (forward, left: -1..1) in the facing's frame; only the horizontal
part changes, by at most the acceleration, toward the air speed */
void royale_insertion_air_control(real_vector3d *velocity, real throttle_forward, real throttle_left,
	real_vector3d const *facing);
/* whether a falling player has landed: the ticks since the jump past
the grace, and on the ground for the settle ticks without a break */
boolean royale_insertion_landed(long ticks_falling, long ground_ticks);
/* (Glassed's) the same, standing on the level's own ground (its structure);
on an object only after the perched ticks, or once the fall is past its
limit */
boolean royale_insertion_landed_on_ground(long ticks_falling, long ground_ticks, boolean on_structure);
/* the fall is past its limit (ROYALE_INSERTION_FALL_LIMIT_TICKS) and they
touch the ground, or an object, this tick: it ends, however short the touch
(one who hops without a break never settles) */
boolean royale_insertion_fall_spent(long ticks_falling, boolean airborne);
/* (Glassed's) the ticks a landed player has been at one height, with this
tick's: 0 in the air, or once they are more than the steady height from
*steady_z, where they were last counted from */
long royale_insertion_steady_ticks(long steady_ticks, real *steady_z, real z, boolean airborne);
/* (Glassed's) whether a landed player's immunity from falling damage is over */
boolean royale_insertion_steady(long ticks_landed, long steady_ticks, boolean airborne);
/* the safe area: the play area less the part the beam has glassed or will by
the current stage's end (side NONE: all of it) */
void royale_insertion_safe_area(struct royale_bounds const *bounds, short side, real target_fraction,
	struct royale_bounds *safe);
/* a point to drop into the safe area, drawn from *seed, inside it by the margin */
void royale_insertion_redeploy_point(struct royale_bounds const *safe, real height, unsigned long *seed,
	real_point3d *point);

#endif
