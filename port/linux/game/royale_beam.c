/*
ROYALE_BEAM.C

Royale's glassing beam (royale.h), the shrinking circle's place: a
Covenant ship glasses the island from one side to the other.

The sweep: the beam comes from a side drawn from the game's seed (among the
map config's beam_sides), and its front, a straight line across the map's
bounds, crosses the map in the config's stages: each holds (the HUD counts
down "GLASSING IN 0:30") and then moves, from its start to its end (as
fractions of the map's length from that side) over its duration. The last
stage leaves the final area on the far side. Where the front is is a
function of the ticks since the PLAY phase began (royale_beam_status_at),
so every machine has the same front, run to run.

The damage: every player's unit behind the front (or out of the map's
bounds) takes the stage's damage per second, a share each tick, from the
host (a client's would be the host's twice). Downed players too; not the
gulag's, nor those in a Pelican. Glassed's own Covenant and Marines burn at
the same rate, the Hunters much more slowly, each hit once a second
(royale_beam_burn_unit, asked by glassed_ai.c). (Glassed's) A player takes
more the longer they stay in it (the island file's [fire] table), until the
last surge; the AI does not. A player just back from the GULAG or by a
beacon takes less for a while, until they hurt a player of another squad.

What is seen and heard (each machine's own, nothing simulated):
- columns of energy at the front, from the ground to far up the sky, drawn
  with a Covenant contrail's material tinted orange and white-hot, swaying
  along the front, with fire and blasts at their feet;
- a glowing seam along the ground at the front, and an orange haze rising
  over the glassed side;
- the glassed side's light: a player behind the front sees the world tinted
  orange-red, the edges of their screen burning;
- a low hum, louder nearer the front;
- the HUD: "GLASSING IN 0:30" while it holds, "MOVE" and an arrow toward
  safety near or behind the front, and the screen's edge warning.

(Glassed's) The island file's sealed doors (blocked boxes it marks) are drawn
here too, after the fire, with its material: a faint Halo-blue wall over each
side the file names, from the floor outside it to the ceiling or the box's
top, pulsing slowly, a little brighter while this machine's player is near.
*/

#include "cseries.h"
#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmap_color_conversion.h"
#include "cache/texture_cache.h"
#include "effects/contrail_definitions.h"
#include "effects/effect_definitions.h"
#include "effects/effects.h"
#include "effects/particle_system_definitions.h"
#include "effects/particle_systems.h"
#include "game/game.h"
#include "game/game_globals.h"
#include "game/players.h"
#include "interface/hud_messaging.h"
#include "math/real_math.h"
#include "memory/data.h"
#include "networking/network_game_globals.h"
#include "objects/damage.h"
#include "objects/damage_effect_definitions.h"
#include "objects/object_definitions.h"
#include "objects/objects.h"
#include "physics/collisions.h"
#include "rasterizer/rasterizer.h"
#include "render/render.h"
#include "scenario/scenario.h"
#include "structures/structure_bsp_definitions.h"
#include "sound/game_sound.h"
#include "sound/sound_definitions.h"
#include "tag_files/tag_groups.h"
#include "text/draw_string.h"
#include "text/font_group.h"
#include "text/unicode.h"
#include "units/units.h"
#include "royale.h"
#include "royale_beam.h"
#include "royale_map.h"
#include "bots_royale_rules.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void platform_log(char const *format, ...);
void draw_quad(rectangle2d const *bounds, pixel32 color);

/* ---- the sweep (simulation) */

#define ROYALE_BEAM_PI 3.14159265f

/* where the beam is, at a tick of its sweep */
struct royale_beam_status
{
	short stage; /* the stage holding or moving; the stage count once done */
	boolean moving;
	real front; /* fraction of the map's length glassed */
	real target; /* where this stage's move ends */
	long ticks_to_move; /* while holding; 0 moving or done */
	real damage_per_second; /* behind the front */
	short surge; /* a ring's: the surge running or next (1 the first), 0 none to come (a line's: 0) */
};

/* the stages' default damage, by stage, where the config gives none (as
the config's: a share of a unit's whole health, shields and body, a
second): rising so that the last stages are lethal in seconds */
static real const royale_beam_default_damage[ROYALE_MAXIMUM_BEAM_STAGES] =
	{ 0.02f, 0.04f, 0.07f, 0.11f, 0.16f, 0.24f, 0.34f, 0.48f };

/* the stages when the config has none: the island in five sweeps, the
final area the far 6% */
static struct royale_beam_stage const royale_beam_default_stages[] =
{
	{ 60.0f, 0.00f, 0.25f, 45.0f, 0.0f },
	{ 45.0f, 0.25f, 0.50f, 40.0f, 0.0f },
	{ 40.0f, 0.50f, 0.70f, 35.0f, 0.0f },
	{ 30.0f, 0.70f, 0.85f, 30.0f, 0.0f },
	{ 25.0f, 0.85f, 0.94f, 25.0f, 0.0f },
};

/* the sweep at a tick (0: the PLAY phase's first): each stage holds for its
delay, the front at its start, then moves to its end over its duration;
after the last the front stays at its end */
static void royale_beam_status_at(
	struct royale_beam_stage const *stages,
	short stage_count,
	real ticks_per_second,
	long ticks,
	struct royale_beam_status *status)
{
	short index;

	status->stage = stage_count;
	status->moving = FALSE;
	status->front = stage_count > 0 ? stages[0].start : 0.0f;
	status->target = status->front;
	status->ticks_to_move = 0;
	status->damage_per_second = 0.0f;
	if (ticks < 0)
		ticks = 0;
	for (index = 0; index < stage_count; index++)
	{
		struct royale_beam_stage const *stage = &stages[index];
		long hold = (long)(stage->delay * ticks_per_second + 0.5f);
		long move = (long)(stage->duration * ticks_per_second + 0.5f);
		real damage = stage->damage_per_second > 0.0f ?
			stage->damage_per_second : royale_beam_default_damage[index];

		if (move < 1)
			move = 1;
		status->damage_per_second = damage;
		if (ticks < hold)
		{
			status->stage = index;
			status->front = stage->start;
			status->target = stage->end;
			status->ticks_to_move = hold - ticks;
			return;
		}
		ticks -= hold;
		if (ticks < move)
		{
			status->stage = index;
			status->moving = TRUE;
			status->front = stage->start + (stage->end - stage->start) * (real)ticks / (real)move;
			status->target = stage->end;
			return;
		}
		ticks -= move;
		status->front = stage->end;
		status->target = stage->end;
	}
}

/* the tick (0: the PLAY phase's first) a stage's move starts at, as
royale_beam_status_at counts its holds and moves */
static long royale_beam_stage_move_start(
	struct royale_beam_stage const *stages,
	short stage_count,
	real ticks_per_second,
	short stage_index)
{
	long ticks = 0;
	short index;

	for (index = 0; index < stage_count && index <= stage_index; index++)
	{
		long hold = (long)(stages[index].delay * ticks_per_second + 0.5f);
		long move = (long)(stages[index].duration * ticks_per_second + 0.5f);

		if (move < 1)
			move = 1;
		ticks += hold;
		if (index == stage_index)
			break;
		ticks += move;
	}
	return ticks;
}

/* a ring's sweep at a tick (Glassed's): royale_beam_status_at's stages and
front, but its creeps (stages that are not surges, waiting no time) count as
holding and only a surge as moving; the countdown is to the next surge's
start, the target where it lands (the one running's end while one runs; the
whole map once none is to come), and the surge its number */
static void royale_beam_ring_status_at(
	struct royale_beam_stage const *stages,
	short stage_count,
	long surges,
	real ticks_per_second,
	long ticks,
	struct royale_beam_status *status)
{
	short index;
	short number = 0;

	royale_beam_status_at(stages, stage_count, ticks_per_second, ticks, status);
	status->surge = 0;
	if (ticks < 0)
		ticks = 0;
	for (index = 0; index < stage_count; index++)
	{
		if (!(surges & FLAG(index)))
			continue;
		number++;
		if (index < status->stage)
			continue;
		status->surge = number;
		status->target = stages[index].end;
		if (index == status->stage && status->moving)
		{
			status->ticks_to_move = 0;
			return;
		}
		status->moving = FALSE;
		status->ticks_to_move = royale_beam_stage_move_start(stages, stage_count, ticks_per_second, index) - ticks;
		return;
	}
	status->moving = FALSE;
	status->ticks_to_move = 0;
	status->target = 1.0f;
}

/* how far a point is behind the front (world units; negative ahead of it):
along the axis from the beam's side, past the front's line, or out of the
bounds, whichever is deeper */
static real royale_beam_depth_at(
	struct royale_bounds const *bounds,
	short side,
	real front,
	real x,
	real y)
{
	real length;
	real from_side;
	real depth;
	real outside;

	switch (side)
	{
	case ROYALE_SIDE_NORTH:
		length = bounds->maximum.y - bounds->minimum.y;
		from_side = bounds->maximum.y - y;
		break;
	case ROYALE_SIDE_EAST:
		length = bounds->maximum.x - bounds->minimum.x;
		from_side = bounds->maximum.x - x;
		break;
	case ROYALE_SIDE_SOUTH:
		length = bounds->maximum.y - bounds->minimum.y;
		from_side = y - bounds->minimum.y;
		break;
	case ROYALE_SIDE_WEST:
		length = bounds->maximum.x - bounds->minimum.x;
		from_side = x - bounds->minimum.x;
		break;
	default:
		return -1.0e9f;
	}
	depth = front * length - from_side;
	outside = MAX(MAX(bounds->minimum.x - x, x - bounds->maximum.x),
		MAX(bounds->minimum.y - y, y - bounds->maximum.y));
	return MAX(depth, outside);
}

/* the side the beam comes from: a hash of the game's seed (the global
random is left alone: it is the host's alone on a network game) among the
config's sides (all if none) */
static short royale_beam_choose_side(
	unsigned long seed,
	long sides)
{
	short allowed[NUMBER_OF_ROYALE_SIDES];
	short count = 0;
	short side;
	unsigned long hash;

	for (side = 0; side < NUMBER_OF_ROYALE_SIDES; side++)
	{
		if (!sides || (sides & (1L << side)))
			allowed[count++] = side;
	}
	if (count == 0)
		return ROYALE_SIDE_NORTH;
	hash = (seed ^ 0x9E3779B9UL) * 2654435761UL;
	hash ^= hash >> 15;
	hash *= 2246822519UL;
	hash ^= hash >> 13;
	return allowed[hash % (unsigned long)count];
}

/* ---- the questions' geometry (pure: royale_beam_margin and the rest ask
these of the beam's own) */

/* the fire's shape: a line from a side across the box, or a ring grown out
from a point off it, its reach (world units from the point) from the land's
nearest edge at 0 to its farthest corner at 1 */
struct royale_beam_geometry
{
	short shape; /* enum royale_beam_shape */
	short side; /* a line's */
	struct bots_royale_box box; /* the config's bounds on the ground */
	real_point2d point; /* a ring's */
	real nearest;
	real farthest;
	struct bots_royale_land land; /* a ring's: Glassed's land (the box, if none) */
};

/* a ring's reach at a fraction of its sweep */
static real royale_beam_ring_reach(
	struct royale_beam_geometry const *geometry,
	real fraction)
{
	return geometry->nearest + fraction * (geometry->farthest - geometry->nearest);
}

/* a share (0 to 1) of the way round the island, from the game's seed (as
the side is: a hash, the game's random left alone) */
static real royale_beam_ring_share(
	unsigned long seed)
{
	unsigned long hash = ((seed ^ 0x52494E47UL) * 2654435761UL) & 0xFFFFFFFFUL;

	hash ^= hash >> 15;
	hash = (hash * 2246822519UL) & 0xFFFFFFFFUL;
	hash ^= hash >> 13;
	return (real)(hash & 0xFFFFFF) / 16777216.0f;
}

/* a ring's point at a share of the way round the box, distance beyond it:
the box's sides and a quarter circle round each corner, from the south side's
west end eastward, counterclockwise; its reach's ends worked out over the
land */
static void royale_beam_ring_place(
	struct royale_beam_geometry *geometry,
	real distance,
	real share)
{
	struct bots_royale_box const *box = &geometry->box;
	real width = box->maximum_x - box->minimum_x;
	real depth = box->maximum_y - box->minimum_y;
	real arc = 0.5f * ROYALE_BEAM_PI * distance;
	real along = PIN(share, 0.0f, 1.0f) * 2.0f * (width + depth + 2.0f * arc);
	real angle = 0.0f;
	boolean round = TRUE;
	real_point2d corner;

	if (along < width)
	{
		round = FALSE;
		geometry->point.x = box->minimum_x + along;
		geometry->point.y = box->minimum_y - distance;
	}
	else if ((along -= width) < arc)
	{
		corner.x = box->maximum_x; corner.y = box->minimum_y;
		angle = -0.5f * ROYALE_BEAM_PI + along / distance;
	}
	else if ((along -= arc) < depth)
	{
		round = FALSE;
		geometry->point.x = box->maximum_x + distance;
		geometry->point.y = box->minimum_y + along;
	}
	else if ((along -= depth) < arc)
	{
		corner.x = box->maximum_x; corner.y = box->maximum_y;
		angle = along / distance;
	}
	else if ((along -= arc) < width)
	{
		round = FALSE;
		geometry->point.x = box->maximum_x - along;
		geometry->point.y = box->maximum_y + distance;
	}
	else if ((along -= width) < arc)
	{
		corner.x = box->minimum_x; corner.y = box->maximum_y;
		angle = 0.5f * ROYALE_BEAM_PI + along / distance;
	}
	else if ((along -= arc) < depth)
	{
		round = FALSE;
		geometry->point.x = box->minimum_x - distance;
		geometry->point.y = box->maximum_y - along;
	}
	else
	{
		along -= depth;
		corner.x = box->minimum_x; corner.y = box->minimum_y;
		angle = ROYALE_BEAM_PI + (distance > 0.0f ? MIN(along, arc) / distance : 0.0f);
	}
	if (round)
	{
		geometry->point.x = corner.x + distance * cosf(angle);
		geometry->point.y = corner.y + distance * sinf(angle);
	}
	/* (its reach: 0 the land's nearest edge, 1 its farthest corner) */
	bots_royale_land_reach(&geometry->land, geometry->point.x, geometry->point.y, &geometry->nearest,
		&geometry->farthest);
}

/* the directions (radians) from a ring's point that cross the box: from the
least to the most of its corners', about the way to its middle (the point is
off the box: less than half a turn) */
static void royale_beam_ring_span(
	struct royale_beam_geometry const *geometry,
	real *least,
	real *most)
{
	struct bots_royale_box const *box = &geometry->box;
	real middle = atan2f(0.5f * (box->minimum_y + box->maximum_y) - geometry->point.y,
		0.5f * (box->minimum_x + box->maximum_x) - geometry->point.x);
	short index;

	*least = 0.0f;
	*most = 0.0f;
	for (index = 0; index < 4; index++)
	{
		real angle = atan2f((index & 2 ? box->maximum_y : box->minimum_y) - geometry->point.y,
			(index & 1 ? box->maximum_x : box->minimum_x) - geometry->point.x) - middle;

		if (angle > ROYALE_BEAM_PI)
			angle -= 2.0f * ROYALE_BEAM_PI;
		if (angle < -ROYALE_BEAM_PI)
			angle += 2.0f * ROYALE_BEAM_PI;
		*least = MIN(*least, angle);
		*most = MAX(*most, angle);
	}
	*least += middle;
	*most += middle;
}

/* the point of a ring's front (at a reach) a share (0..1) of the way across
its span, and whether it is in the box: the part of the arc to draw */
static boolean royale_beam_ring_front_point(
	struct royale_beam_geometry const *geometry,
	real reach,
	real share,
	real_point2d *point)
{
	real least, most, angle;

	royale_beam_ring_span(geometry, &least, &most);
	angle = least + (most - least) * share;
	point->x = geometry->point.x + reach * cosf(angle);
	point->y = geometry->point.y + reach * sinf(angle);
	return point->x >= geometry->box.minimum_x && point->x <= geometry->box.maximum_x &&
		point->y >= geometry->box.minimum_y && point->y <= geometry->box.maximum_y;
}

/* how far (x, y) is ahead of the fire at a fraction of its sweep (negative:
behind it) */
static real royale_beam_margin_at(
	struct royale_beam_geometry const *geometry,
	real fraction,
	real x,
	real y)
{
	/* (a ring: nearer the beam than its reach is behind) */
	if (geometry->shape == ROYALE_BEAM_RING)
		return bots_royale_ring_margin(geometry->point.x, geometry->point.y, royale_beam_ring_reach(geometry, fraction),
			x, y);
	/* (a line: the bots' own arithmetic) */
	return bots_royale_beam_margin(geometry->side, fraction, &geometry->box, x, y);
}

/* the point nearest (x, y) at least margin ahead of the fire at a fraction,
inside the box (a ring's: on the land) */
static void royale_beam_refuge_at(
	struct royale_beam_geometry const *geometry,
	real fraction,
	real margin,
	real *x,
	real *y)
{
	if (geometry->shape == ROYALE_BEAM_RING)
	{
		bots_royale_ring_refuge(geometry->point.x, geometry->point.y, royale_beam_ring_reach(geometry, fraction),
			&geometry->land, margin, x, y);
		return;
	}
	bots_royale_beam_refuge(geometry->side, fraction, &geometry->box, margin, x, y);
}

/* the way toward safety from (x, y): a ring's, straight away from its point
(on it, toward the box's middle); a line's, straight across it away from its
side */
static void royale_beam_safe_way_at(
	struct royale_beam_geometry const *geometry,
	real x,
	real y,
	real_vector2d *way)
{
	if (geometry->shape == ROYALE_BEAM_RING)
	{
		real length;

		way->i = x - geometry->point.x;
		way->j = y - geometry->point.y;
		length = sqrtf(way->i * way->i + way->j * way->j);
		if (length < 0.001f)
		{
			way->i = 0.5f * (geometry->box.minimum_x + geometry->box.maximum_x) - geometry->point.x;
			way->j = 0.5f * (geometry->box.minimum_y + geometry->box.maximum_y) - geometry->point.y;
			length = sqrtf(way->i * way->i + way->j * way->j);
		}
		if (length >= 0.001f)
		{
			way->i /= length;
			way->j /= length;
		}
		return;
	}
	(void)x;
	(void)y;
	way->i = 0.0f;
	way->j = 0.0f;
	switch (geometry->side)
	{
	case ROYALE_SIDE_NORTH: way->j = -1.0f; break;
	case ROYALE_SIDE_EAST: way->i = -1.0f; break;
	case ROYALE_SIDE_SOUTH: way->j = 1.0f; break;
	default: way->i = 1.0f; break;
	}
}

/* how far a point's way to safe ground goes (the HUD's metres and arrow),
from its depth behind the front and behind the target: a line's out of the
front where it stands in it, else past its target; a ring's past the farther
of the two (standing in a creep with a surge to come, past where the surge
lands) */
static real royale_beam_hud_away(
	short shape,
	real depth,
	real target_depth)
{
	if (shape == ROYALE_BEAM_RING && depth > 0.0f)
		return MAX(depth, target_depth);
	return depth > 0.0f ? depth : target_depth;
}

/* ---- the beam's state */

enum
{
	ROYALE_BEAM_COLUMNS = 5,
	ROYALE_BEAM_SEAM_POINTS = 96,
	ROYALE_BEAM_FIRE_EFFECTS = 4,
	ROYALE_BEAM_BLAST_EFFECTS = 4,
};

/* the beam's damage's scale (damage.h: its flash, shake and sound by it; the
amount is the multiplier's) */
#define ROYALE_BEAM_DAMAGE_SCALE 0.08f
/* how far past the HUD's bounds the screen's edge is, a share of its size */
#define ROYALE_BEAM_HUD_EDGE 0.087f
/* a ring's beam: one column this many times a front column's size */
#define ROYALE_BEAM_PILLAR_SCALE 3.0f

/* the beam's tags, the first of each list the map has (b30's first) */
static char const *const royale_beam_contrail_names[] =
{
	"vehicles\\c gun turret\\c gun turret",
	"weapons\\plasma rifle\\plasma charged bolt",
	"weapons\\plasma rifle\\plasma",
	"weapons\\fuel rod gun\\tail",
	"vehicles\\banshee\\banshee wingtip contrail",
};
static char const *const royale_beam_fire_names[ROYALE_BEAM_FIRE_EFFECTS] =
{
	"effects\\burning large",
	"scenery\\emitters\\smoldering_debris\\effects\\smoldering_debris",
	"scenery\\debris\\rocks_smoldering\\effects\\smoking rock",
	"vehicles\\banshee\\effects\\partial damage",
};
static char const *const royale_beam_blast_names[ROYALE_BEAM_BLAST_EFFECTS] =
{
	"vehicles\\banshee\\fuel rod explosion",
	"weapons\\plasma grenade\\effects\\explosion",
	"vehicles\\pelican\\effects\\pelican explosion",
	"weapons\\fuel rod gun\\effects\\explosion",
};
/* (the explosions' effects all do damage: their particles and sound alone) */
static char const *const royale_beam_blast_particle_names[] =
{
	"effects\\particle systems\\explosion large",
	"vehicles\\pelican\\effects\\explosion_pelican",
	"weapons\\fuel rod gun\\effects\\hunter fuel rod explosion",
	"weapons\\plasma grenade\\effects\\explosion",
};
static char const *const royale_beam_blast_sound_names[] =
{
	"sound\\sfx\\weapons\\fuel rod gun\\explosion",
	"sound\\sfx\\weapons\\plasma grenade\\plasmagrenexpl",
	"sound\\sfx\\impulse\\impacts\\elite_sword_boom",
};
static char const *const royale_beam_hum_names[] =
{
	"sound\\sfx\\vehicles\\covydrop",
	"sound\\sfx\\ambience\\computers\\covy_uplink",
	"sound\\sfx\\weapons\\shield fx\\covy_shield",
};
static char const *const royale_beam_damage_names[] =
{
	"globals\\flaming_death",
	"globals\\falling",
	"globals\\distance",
};

/* (Glassed's) the fire on a player (the island file's [fire] table), its
seconds as ticks */
struct royale_beam_fire
{
	boolean on; /* the file has the table (else the stage's damage alone) */
	real start_share;
	real top_share;
	long full_ticks;
	long rise_ticks;
	long top_ticks;
	long cool_ticks;
	real back_share;
	long back_ticks;
};

/* each slot's time in the fire, on every machine (only the host deals by
it) */
struct royale_beam_burn
{
	long holder; /* the player it counts for */
	short state; /* theirs on the last tick */
	long inside; /* the count: ticks in the fire */
	long outside; /* ticks since they were last in it */
	long heat; /* the count the last tick's share was taken from */
	real share; /* the last tick's, of the stage's damage */
	long back; /* just back: ticks of the lighter fire left */
};

static struct
{
	boolean running;
	struct royale_bounds bounds;
	/* the shape the questions ask of (its side is the line's) */
	struct royale_beam_geometry geometry;
	short side;
	short stage_count;
	struct royale_beam_stage stages[ROYALE_MAXIMUM_BEAM_STAGES];
	/* a ring's: its surges (flag per stage), how many, and the one whose
	start closes the gulag (0 none) */
	long surges;
	short surge_count;
	short gulag_surge;
	boolean gulag_closed_logged;
	/* Glassed's: the warning's lead at the test speed (0: the HUD's own) */
	real warning_seconds;
	/* Glassed's (the host's): each player's last death by fire, a match
	tick (NONE: none) */
	long fire_death_ticks[ROYALE_MAXIMUM_PLAYERS];
	real ticks_per_second;
	/* the match time the PLAY phase began at (NONE: not yet) */
	long play_start;
	long ticks;
	struct royale_beam_status status;
	/* the tags (NONE: the map has none) */
	long contrail;
	long fire_effect;
	long blast_effect;
	long blast_particles;
	long blast_sound;
	long hum;
	long damage;
	real damage_per_point; /* the damage tag's own, for a multiplier */
	boolean hum_playing;
	/* each local view's: the ground under the columns, and the seam */
	real column_ground[ROYALE_BEAM_COLUMNS];
	unsigned long effect_seed;
} royale_beam;

/* (apart from the sweep's state above, with each slot's time) */
static struct royale_beam_fire royale_beam_fire;
static struct royale_beam_burn royale_beam_burns[ROYALE_MAXIMUM_PLAYERS];

/* (Glassed's sealed doors) each glowing side's columns, at most
ROYALE_BEAM_SEAM_POINTS a spacing apart, how far outside the side they
stand, and how near this machine's player brightens the wall (world units) */
#define ROYALE_BEAM_DOOR_SPACING 0.25f
#define ROYALE_BEAM_DOOR_OUTSIDE 0.05f
#define ROYALE_BEAM_DOOR_NEAR 2.0f
/* (Glassed's sealed doors) a column's floor searched for down from the box's
top a step at a time, the first with a player's headroom over it; and kept
only within a slack of its side's lowest floor, the passage's */
#define ROYALE_BEAM_DOOR_STEP 0.5f
/* (and where the rock's face stands a little out from the side, over the
passage's low stretch: a column looked for further out, a step at a time,
within the line's reach) */
#define ROYALE_BEAM_DOOR_OUTSIDE_STEP 0.25f
#define ROYALE_BEAM_DOOR_OUTSIDE_MOST 0.55f
#define ROYALE_BEAM_DOOR_HEADROOM 0.5f
#define ROYALE_BEAM_DOOR_FLOOR_SLACK 0.2f

/* (Glassed's sealed doors) each machine's own, found once a game
(royale_beam_find_doors): each side's columns kept, how far apart its columns
were laid (a long side's wider than ROYALE_BEAM_DOOR_SPACING, its count
capped), where each stands, and its wall's floor and top */
static struct
{
	boolean found;
	short columns[ROYALE_GLASSED_MAXIMUM_DOORS][NUMBER_OF_ROYALE_SIDES];
	real spacing[ROYALE_GLASSED_MAXIMUM_DOORS][NUMBER_OF_ROYALE_SIDES];
	real_point2d points[ROYALE_GLASSED_MAXIMUM_DOORS][NUMBER_OF_ROYALE_SIDES][ROYALE_BEAM_SEAM_POINTS];
	real floors[ROYALE_GLASSED_MAXIMUM_DOORS][NUMBER_OF_ROYALE_SIDES][ROYALE_BEAM_SEAM_POINTS];
	real tops[ROYALE_GLASSED_MAXIMUM_DOORS][NUMBER_OF_ROYALE_SIDES][ROYALE_BEAM_SEAM_POINTS];
} royale_beam_doors;

static long royale_beam_first_tag(
	long group,
	char const *const *names,
	short count)
{
	short index;

	for (index = 0; index < count; index++)
	{
		long tag_index = tag_loaded(group, names[index]);

		if (tag_index != NONE)
			return tag_index;
	}
	return NONE;
}

/* an effect only seen and heard: none of its parts makes an object or does
damage (as effects.c judges a gameplay effect), so each machine can play
it alone */
static boolean royale_beam_effect_cosmetic(
	long effect_index)
{
	struct effect_definition *definition;
	long event_index;

	if (effect_index == NONE)
		return FALSE;
	definition = (struct effect_definition *)tag_get(EFFECT_DEFINITION_TAG, effect_index);
	for (event_index = 0; event_index < definition->events.count; event_index++)
	{
		struct effect_event_definition *event = TAG_BLOCK_GET_ELEMENT(
			&definition->events, event_index, struct effect_event_definition);
		long part_index;

		for (part_index = 0; part_index < event->parts.count; part_index++)
		{
			struct effect_part_definition *part = TAG_BLOCK_GET_ELEMENT(
				&event->parts, part_index, struct effect_part_definition);

			if (part->reference.index != NONE && (part->runtime_base_class_tag == OBJECT_DEFINITION_TAG ||
				part->runtime_base_class_tag == DAMAGE_EFFECT_DEFINITION_TAG))
			{
				return FALSE;
			}
		}
	}
	return TRUE;
}

static long royale_beam_first_cosmetic_effect(
	char const *const *names,
	short count)
{
	short index;

	for (index = 0; index < count; index++)
	{
		long tag_index = tag_loaded(EFFECT_DEFINITION_TAG, names[index]);

		if (tag_index != NONE && royale_beam_effect_cosmetic(tag_index))
			return tag_index;
		if (tag_index != NONE)
			platform_log("royale beam: %s does damage or makes objects: not used", names[index]);
	}
	return NONE;
}

static void royale_beam_fire_set(
	struct royale_beam_fire *fire,
	struct royale_glassed_fire const *file,
	real ticks_per_second)
{
	fire->on = TRUE;
	fire->start_share = file->start_share;
	fire->top_share = file->top_share;
	fire->full_ticks = (long)(file->full_seconds * ticks_per_second + 0.5f);
	fire->rise_ticks = (long)(file->rise_seconds * ticks_per_second + 0.5f);
	fire->top_ticks = (long)(file->top_seconds * ticks_per_second + 0.5f);
	fire->cool_ticks = (long)(file->cool_seconds * ticks_per_second + 0.5f);
	fire->back_share = file->back_share;
	fire->back_ticks = (long)(file->back_seconds * ticks_per_second + 0.5f);
}

void royale_beam_start(
	struct royale_map_config const *config)
{
	static char const *const side_names[] = { "north", "east", "south", "west" };
	struct royale_glassed_config const *glassed = royale_glassed_config_get();
	short index;

	csmemset(&royale_beam, 0, sizeof(royale_beam));
	csmemset(&royale_beam_doors, 0, sizeof(royale_beam_doors));
	csmemset(&royale_beam_fire, 0, sizeof(royale_beam_fire));
	csmemset(royale_beam_burns, 0, sizeof(royale_beam_burns));
	royale_beam.play_start = NONE;
	royale_beam.hum = NONE;
	for (index = 0; index < ROYALE_MAXIMUM_PLAYERS; index++)
		royale_beam.fire_death_ticks[index] = NONE;
	if (!config)
		return;
	royale_beam.bounds = config->bounds;
	royale_beam.geometry.box.minimum_x = config->bounds.minimum.x;
	royale_beam.geometry.box.minimum_y = config->bounds.minimum.y;
	royale_beam.geometry.box.maximum_x = config->bounds.maximum.x;
	royale_beam.geometry.box.maximum_y = config->bounds.maximum.y;
	if (royale_beam.bounds.maximum.x <= royale_beam.bounds.minimum.x ||
		royale_beam.bounds.maximum.y <= royale_beam.bounds.minimum.y)
	{
		/* (no bounds: the structure BSP's, a sixth in from each edge, as the
		insertion takes them) */
		struct structure_bsp *bsp = global_structure_bsp_get();
		real_rectangle3d world = bsp ? bsp->world_bounds : (real_rectangle3d){ { -60, 60, -60, 60, 0, 30 } };
		real inset_x = (world.x1 - world.x0) / 6.0f;
		real inset_y = (world.y1 - world.y0) / 6.0f;

		royale_beam.bounds.minimum.x = world.x0 + inset_x;
		royale_beam.bounds.maximum.x = world.x1 - inset_x;
		royale_beam.bounds.minimum.y = world.y0 + inset_y;
		royale_beam.bounds.maximum.y = world.y1 - inset_y;
		royale_beam.bounds.minimum.z = world.z0;
		royale_beam.bounds.maximum.z = world.z1;
	}
	royale_beam.stage_count = (short)MIN(config->beam_stage_count, ROYALE_MAXIMUM_BEAM_STAGES);
	if (royale_beam.stage_count > 0)
	{
		csmemcpy(royale_beam.stages, config->beam_stages, sizeof(royale_beam.stages[0]) * royale_beam.stage_count);
	}
	else
	{
		royale_beam.stage_count = (short)NUMBEROF(royale_beam_default_stages);
		csmemcpy(royale_beam.stages, royale_beam_default_stages, sizeof(royale_beam_default_stages));
	}
	/* tests (royale_test_setting): HALO_ROYALE_BEAM_SPEED runs the stages that many times faster
	(pictures and clips), HALO_ROYALE_BEAM_SIDE picks the side (0 north, 1
	east, 2 south, 3 west) */
	{
		char const *speed_text = royale_test_setting("HALO_ROYALE_BEAM_SPEED");
		real speed = speed_text ? (real)atof(speed_text) : 1.0f;

		if (glassed)
			royale_beam.warning_seconds = glassed->surge_warning_seconds;
		if (speed > 0.0f && speed != 1.0f)
		{
			for (index = 0; index < royale_beam.stage_count; index++)
			{
				royale_beam.stages[index].delay /= speed;
				royale_beam.stages[index].duration /= speed;
			}
			royale_beam.warning_seconds /= speed;
		}
	}
	royale_beam.side = royale_beam_choose_side(royale_match_seed(), config->beam_sides);
	if (royale_test_setting("HALO_ROYALE_BEAM_SIDE"))
		royale_beam.side = (short)(atoi(royale_test_setting("HALO_ROYALE_BEAM_SIDE")) & 3);
	royale_beam.geometry.shape = ROYALE_BEAM_LINE;
	royale_beam.geometry.side = royale_beam.side;
	if (glassed && glassed->beam_shape == ROYALE_BEAM_RING)
	{
		/* (Glassed's ring: its point drawn round the island from the seed, as
		the side is; HALO_ROYALE_BEAM_SIDE puts it off that side's middle) */
		struct bots_royale_box const *box = &royale_beam.geometry.box;
		char const *side_text = royale_test_setting("HALO_ROYALE_BEAM_SIDE");
		real share = royale_beam_ring_share(royale_match_seed());

		royale_beam.geometry.shape = ROYALE_BEAM_RING;
		royale_beam.geometry.box.minimum_x = royale_beam.bounds.minimum.x;
		royale_beam.geometry.box.minimum_y = royale_beam.bounds.minimum.y;
		royale_beam.geometry.box.maximum_x = royale_beam.bounds.maximum.x;
		royale_beam.geometry.box.maximum_y = royale_beam.bounds.maximum.y;
		if (side_text)
		{
			/* (the way round from the south side's west end: each side's middle) */
			real width = box->maximum_x - box->minimum_x;
			real depth = box->maximum_y - box->minimum_y;
			real arc = 0.5f * ROYALE_BEAM_PI * glassed->ring_distance;
			real round = 2.0f * (width + depth + 2.0f * arc);
			real middles[NUMBER_OF_ROYALE_SIDES];

			middles[ROYALE_SIDE_SOUTH] = 0.5f * width;
			middles[ROYALE_SIDE_EAST] = width + arc + 0.5f * depth;
			middles[ROYALE_SIDE_NORTH] = width + depth + 2.0f * arc + 0.5f * width;
			middles[ROYALE_SIDE_WEST] = 2.0f * width + depth + 3.0f * arc + 0.5f * depth;
			share = middles[atoi(side_text) & 3] / round;
		}
		/* (the land the reach is measured over: Glassed's, else the bounds) */
		{
			struct bots_royale_box land_box = *box;
			boolean corners = glassed->land_corners[0] != 0.0f || glassed->land_corners[1] != 0.0f ||
				glassed->land_corners[2] != 0.0f || glassed->land_corners[3] != 0.0f;

			if (glassed->land_maximum[0] > glassed->land_minimum[0])
			{
				land_box.minimum_x = glassed->land_minimum[0];
				land_box.minimum_y = glassed->land_minimum[1];
				land_box.maximum_x = glassed->land_maximum[0];
				land_box.maximum_y = glassed->land_maximum[1];
			}
			bots_royale_land_from_box(&land_box, corners ? glassed->land_corners : NULL, &royale_beam.geometry.land);
		}
		royale_beam_ring_place(&royale_beam.geometry, glassed->ring_distance, share);
		royale_beam.surges = glassed->surge_stages & ((1L << royale_beam.stage_count) - 1);
		for (index = 0; index < royale_beam.stage_count; index++)
		{
			if (royale_beam.surges & FLAG(index))
				royale_beam.surge_count++;
		}
		royale_beam.gulag_surge = glassed->gulag_closes_at_surge;
	}
	royale_beam.ticks_per_second = (real)royale_seconds_to_ticks(100.0f) / 100.0f;
	if (royale_beam.ticks_per_second <= 0.0f)
		royale_beam.ticks_per_second = 30.0f;
	/* (the fire's own seconds: the test's speed moves the front, not them) */
	if (glassed && glassed->fire_count > 0)
		royale_beam_fire_set(&royale_beam_fire, &glassed->fire, royale_beam.ticks_per_second);
	royale_beam.effect_seed = royale_match_seed() ^ 0x676C6173UL;

	royale_beam.contrail = royale_beam_first_tag(CONTRAIL_DEFINITION_TAG,
		royale_beam_contrail_names, (short)NUMBEROF(royale_beam_contrail_names));
	royale_beam.fire_effect = royale_beam_first_cosmetic_effect(royale_beam_fire_names, ROYALE_BEAM_FIRE_EFFECTS);
	royale_beam.blast_effect = royale_beam_first_cosmetic_effect(royale_beam_blast_names, ROYALE_BEAM_BLAST_EFFECTS);
	royale_beam.blast_particles = royale_beam_first_tag(PARTICLE_SYSTEM_DEFINITION_TAG,
		royale_beam_blast_particle_names, (short)NUMBEROF(royale_beam_blast_particle_names));
	royale_beam.blast_sound = royale_beam_first_tag(SOUND_DEFINITION_TAG,
		royale_beam_blast_sound_names, (short)NUMBEROF(royale_beam_blast_sound_names));
	royale_beam.hum = royale_beam_first_tag(LOOPING_SOUND_DEFINITION_TAG,
		royale_beam_hum_names, (short)NUMBEROF(royale_beam_hum_names));
	royale_beam.damage =royale_beam_first_tag(DAMAGE_EFFECT_DEFINITION_TAG,
		royale_beam_damage_names, (short)NUMBEROF(royale_beam_damage_names));
	royale_beam.damage_per_point = 0.0f;
	if (royale_beam.damage != NONE)
	{
		struct damage_definition const *damage =
			&((struct damage_effect_definition *)tag_get(DAMAGE_EFFECT_DEFINITION_TAG, royale_beam.damage))->damage;

		/* (what one hit of it does at ROYALE_BEAM_DAMAGE_SCALE: the scale
		keeps its screen flash and shake faint) */
		royale_beam.damage_per_point = (1.0f - ROYALE_BEAM_DAMAGE_SCALE) * damage->damage_minimum +
			ROYALE_BEAM_DAMAGE_SCALE * 0.5f * (damage->damage_lower_bound + damage->damage_upper_bound);
		platform_log("royale beam: damage %s (%.2f..%.2f, minimum %.2f)", tag_get_name(royale_beam.damage),
			damage->damage_lower_bound, damage->damage_upper_bound, damage->damage_minimum);
	}
	for (index = 0; index < ROYALE_BEAM_COLUMNS; index++)
		royale_beam.column_ground[index] = 0.0f;
	royale_beam.running = TRUE;
	if (royale_beam.geometry.shape == ROYALE_BEAM_RING)
	{
		struct bots_royale_land const *land = &royale_beam.geometry.land;

		royale_beam_ring_status_at(royale_beam.stages, royale_beam.stage_count, royale_beam.surges,
			royale_beam.ticks_per_second, 0, &royale_beam.status);
		platform_log("royale beam: a ring from (%.1f, %.1f), %.0f beyond the bounds, reach %.1f .. %.1f; "
			"%d stages, %d surges, the gulag closing at surge %d", royale_beam.geometry.point.x,
			royale_beam.geometry.point.y, glassed->ring_distance, royale_beam.geometry.nearest,
			royale_beam.geometry.farthest, royale_beam.stage_count, royale_beam.surge_count, royale_beam.gulag_surge);
		platform_log("royale beam: the land x %.1f .. %.1f, y %.1f .. %.1f, its corners cut at x+y %.1f, -x+y %.1f, "
			"-x-y %.1f, x-y %.1f", -land->limit[4], land->limit[0], -land->limit[6], land->limit[2], land->limit[1],
			land->limit[3], land->limit[5], land->limit[7]);
	}
	else
	{
		royale_beam_status_at(royale_beam.stages, royale_beam.stage_count, royale_beam.ticks_per_second, 0,
			&royale_beam.status);
	}
	platform_log("royale beam: from the %s, %d stages, bounds %.0f %.0f .. %.0f %.0f; contrail %s, fire %s, blast %s, hum %s",
		royale_beam.geometry.shape == ROYALE_BEAM_RING ? "ring's point" : side_names[royale_beam.side],
		royale_beam.stage_count,
		royale_beam.bounds.minimum.x, royale_beam.bounds.minimum.y,
		royale_beam.bounds.maximum.x, royale_beam.bounds.maximum.y,
		royale_beam.contrail != NONE ? tag_get_name(royale_beam.contrail) : "none",
		royale_beam.fire_effect != NONE ? tag_get_name(royale_beam.fire_effect) : "none",
		royale_beam.blast_effect != NONE ? tag_get_name(royale_beam.blast_effect) :
			royale_beam.blast_particles != NONE ? tag_get_name(royale_beam.blast_particles) : "none",
		royale_beam.hum != NONE ? tag_get_name(royale_beam.hum) : "none");
}

/* ---- the queries (royale.h's, the bots') */

static boolean royale_beam_sweeping(
	void)
{
	return royale_beam.running && royale_beam.play_start != NONE;
}

short royale_beam_side(void)
{
	return royale_beam.running ? royale_beam.side : NONE;
}

real royale_beam_front(void)
{
	return royale_beam_sweeping() ? royale_beam.status.front : 0.0f;
}

real royale_beam_target(void)
{
	return royale_beam_sweeping() ? royale_beam.status.target : 0.0f;
}

long royale_beam_ticks_to_move(void)
{
	return royale_beam_sweeping() ? royale_beam.status.ticks_to_move : 0;
}

/* how far a point is behind the fire at a fraction of its sweep: a line's
(royale_beam_depth_at), or a ring's, nearer its point than its reach (or out
of the bounds, whichever is deeper) */
static real royale_beam_shape_depth(
	real fraction,
	real x,
	real y)
{
	struct royale_bounds const *bounds = &royale_beam.bounds;

	if (royale_beam.geometry.shape == ROYALE_BEAM_RING)
	{
		real outside = MAX(MAX(bounds->minimum.x - x, x - bounds->maximum.x),
			MAX(bounds->minimum.y - y, y - bounds->maximum.y));

		return MAX(-royale_beam_margin_at(&royale_beam.geometry, fraction, x, y), outside);
	}
	return royale_beam_depth_at(bounds, royale_beam.side, fraction, x, y);
}

real royale_beam_depth(
	real_point3d const *point)
{
	if (!royale_beam_sweeping())
		return -1.0e9f;
	/* (a ring's sweep done takes everything: the sea past the land's last
	corner too) */
	if (royale_beam.geometry.shape == ROYALE_BEAM_RING && royale_beam.status.front >= 1.0f)
		return BOTS_ROYALE_NO_BEAM;
	return royale_beam_shape_depth(royale_beam.status.front, point->x, point->y);
}

short royale_beam_shape(void)
{
	return royale_beam.running ? royale_beam.geometry.shape : ROYALE_BEAM_LINE;
}

boolean royale_beam_ring_point(
	real_point2d *point)
{
	if (!royale_beam.running || royale_beam.geometry.shape != ROYALE_BEAM_RING)
		return FALSE;
	*point = royale_beam.geometry.point;
	return TRUE;
}

/* (a ring's) the tick of the sweep its surge of that number (1 the first)
starts at, NONE with no such surge */
static long royale_beam_surge_start(
	short number)
{
	short index;
	short found = 0;

	if (royale_beam.geometry.shape != ROYALE_BEAM_RING || number <= 0)
		return NONE;
	for (index = 0; index < royale_beam.stage_count; index++)
	{
		if ((royale_beam.surges & FLAG(index)) && ++found == number)
		{
			return royale_beam_stage_move_start(royale_beam.stages, royale_beam.stage_count,
				royale_beam.ticks_per_second, index);
		}
	}
	return NONE;
}

/* (a ring's) the ticks since its closing surge started, NONE before it (or
with none) */
static long royale_beam_gulag_closed_ticks(
	void)
{
	long start;

	if (!royale_beam_sweeping())
		return NONE;
	start = royale_beam_surge_start(royale_beam.gulag_surge);
	return start != NONE && royale_beam.ticks >= start ? royale_beam.ticks - start : NONE;
}

boolean royale_beam_gulag_closed(void)
{
	return royale_beam_gulag_closed_ticks() != NONE;
}

short royale_beam_surges_started(void)
{
	short number = 0;
	long start;

	if (!royale_beam_sweeping())
		return 0;
	while ((start = royale_beam_surge_start((short)(number + 1))) != NONE && royale_beam.ticks >= start)
		number++;
	return number;
}

short royale_beam_stage_now(void)
{
	/* (the sweep done: still its last stage) */
	return royale_beam_sweeping() ? (short)MIN(royale_beam.status.stage, royale_beam.stage_count - 1) : NONE;
}

long royale_beam_last_surge_start(void)
{
	return royale_beam.running ? royale_beam_surge_start(royale_beam.surge_count) : NONE;
}

long royale_beam_damage_definition(void)
{
	return royale_beam.running ? royale_beam.damage : NONE;
}

/* ---- the front's geometry */

/* the front line's two ends (across the map, at the front) and the
direction toward safety */
static void royale_beam_front_line(
	real front,
	real_point2d *a,
	real_point2d *b,
	real_vector2d *safe)
{
	struct royale_bounds const *bounds = &royale_beam.bounds;
	real length;

	switch (royale_beam.side)
	{
	case ROYALE_SIDE_NORTH:
		length = bounds->maximum.y - bounds->minimum.y;
		a->x = bounds->minimum.x; b->x = bounds->maximum.x;
		a->y = b->y = bounds->maximum.y - front * length;
		safe->i = 0.0f; safe->j = -1.0f;
		break;
	case ROYALE_SIDE_EAST:
		length = bounds->maximum.x - bounds->minimum.x;
		a->y = bounds->minimum.y; b->y = bounds->maximum.y;
		a->x = b->x = bounds->maximum.x - front * length;
		safe->i = -1.0f; safe->j = 0.0f;
		break;
	case ROYALE_SIDE_SOUTH:
		length = bounds->maximum.y - bounds->minimum.y;
		a->x = bounds->minimum.x; b->x = bounds->maximum.x;
		a->y = b->y = bounds->minimum.y + front * length;
		safe->i = 0.0f; safe->j = 1.0f;
		break;
	default:
		length = bounds->maximum.x - bounds->minimum.x;
		a->y = bounds->minimum.y; b->y = bounds->maximum.y;
		a->x = b->x = bounds->minimum.x + front * length;
		safe->i = 1.0f; safe->j = 0.0f;
		break;
	}
}

/* ---- the questions, whatever the beam's shape (royale.h's: the bots, the
insertion's redeploy, the effects and the HUD ask these, never the side) */

/* the fraction a question asks of: the front, or the target (a ring's
before PLAY too: where its first surge will land, for the drop) */
static real royale_beam_question_fraction(
	boolean target)
{
	if (target && royale_beam.geometry.shape == ROYALE_BEAM_RING)
		return royale_beam.status.target;
	return target ? royale_beam_target() : royale_beam_front();
}

real royale_beam_margin(
	real_point3d const *point,
	boolean target)
{
	if (!royale_beam.running)
		return BOTS_ROYALE_NO_BEAM;
	return royale_beam_margin_at(&royale_beam.geometry, royale_beam_question_fraction(target), point->x, point->y);
}

/* (the beam's plan is fixed: every machine works out the same) the margin
royale_beam_margin(point, FALSE) will give some ticks from now, the front
where the stages put it then, creeps and surges alike; as now while PLAY has
not started */
real royale_beam_margin_ahead(
	real_point3d const *point,
	long ticks)
{
	struct royale_beam_status status;
	long play_start;

	if (!royale_beam.running)
		return BOTS_ROYALE_NO_BEAM;
	play_start = royale_play_start_time();
	if (play_start == NONE || ticks <= 0)
		return royale_beam_margin(point, FALSE);
	ticks += MAX(royale_match_time() - play_start, 0);
	if (royale_beam.geometry.shape == ROYALE_BEAM_RING)
	{
		royale_beam_ring_status_at(royale_beam.stages, royale_beam.stage_count, royale_beam.surges,
			royale_beam.ticks_per_second, ticks, &status);
	}
	else
	{
		royale_beam_status_at(royale_beam.stages, royale_beam.stage_count, royale_beam.ticks_per_second, ticks,
			&status);
	}
	return royale_beam_margin_at(&royale_beam.geometry, status.front, point->x, point->y);
}

boolean royale_beam_refuge(
	boolean target,
	real margin,
	real *x,
	real *y)
{
	if (!royale_beam.running)
		return FALSE;
	royale_beam_refuge_at(&royale_beam.geometry, royale_beam_question_fraction(target), margin, x, y);
	return TRUE;
}

boolean royale_beam_safe_way(
	real_point3d const *point,
	real_vector2d *way)
{
	if (!royale_beam.running)
		return FALSE;
	royale_beam_safe_way_at(&royale_beam.geometry, point ? point->x : 0.0f, point ? point->y : 0.0f, way);
	return TRUE;
}

/* the ground under a point (the structure's, from high above), or the
fallback's height */
static real royale_beam_ground(
	real x,
	real y,
	real fallback)
{
	struct collision_result collision;
	real_point3d top;
	real_vector3d down;
	unsigned long flags = FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit);

	top.x = x;
	top.y = y;
	top.z = royale_beam.bounds.maximum.z > royale_beam.bounds.minimum.z ?
		royale_beam.bounds.maximum.z + 50.0f : 400.0f;
	down.i = 0.0f;
	down.j = 0.0f;
	down.k = -(top.z - (royale_beam.bounds.maximum.z > royale_beam.bounds.minimum.z ?
		royale_beam.bounds.minimum.z - 50.0f : -200.0f));
	if (collision_test_vector(flags, &top, &down, NONE, &collision))
		return collision.point.z;
	return fallback;
}

/* where a column stands along the front (0..1 across), swaying */
static real royale_beam_column_across(
	short column,
	real seconds)
{
	real base = ((real)column + 0.5f) / (real)ROYALE_BEAM_COLUMNS;
	real sway = 0.35f / (real)ROYALE_BEAM_COLUMNS;

	return base + sway * sinf(seconds * (0.21f + 0.04f * (real)column) + (real)column * 1.7f);
}

/* ---- the tick (simulation, and each machine's sounds and effects) */

static unsigned long royale_beam_next_random(
	void)
{
	royale_beam.effect_seed = royale_beam.effect_seed * 1664525UL + 1013904223UL;
	return royale_beam.effect_seed >> 8;
}

static void royale_beam_spawn_effect(
	long definition_index,
	real_point3d const *point)
{
	/* (the markers damage.c gives an effect: the surface's normal, up here,
	and the gravity's way) */
	static char const *const marker_names[2] = { "normal", "gravity" };
	real_point3d marker_points[2];
	real_vector3d marker_forwards[2];

	if (definition_index == NONE)
		return;
	marker_points[0] = marker_points[1] = *point;
	marker_forwards[0] = *global_up3d;
	marker_forwards[1] = *global_down3d;
	effect_new_unattached_from_markers(definition_index, NONE, global_zero_vector3d,
		2, (char const **)marker_names, marker_points, marker_forwards,
		1.0f, 0.0f, NULL, NULL, FALSE);
}

/* a player the fire reaches, by their state: one standing on the island,
alive or downed; never one in a Pelican, falling, out, nor in the gulag or
its line (a Glassed beam burns the land over the gulag's tunnels while the
gulag is open: its players feel nothing of it) */
static boolean royale_beam_state_burns(
	enum royale_player_state state)
{
	return state == ROYALE_PLAYER_ALIVE || state == ROYALE_PLAYER_DOWNED;
}

/* the share of the stage's damage a player takes after so many ticks in the
fire: rising to all of it, holding there, then rising to the most */
static real royale_beam_build_share(
	struct royale_beam_fire const *fire,
	long ticks)
{
	if (ticks < fire->full_ticks)
		return fire->start_share + (1.0f - fire->start_share) * (real)ticks / (real)fire->full_ticks;
	if (ticks < fire->rise_ticks)
		return 1.0f;
	if (ticks < fire->top_ticks)
	{
		return 1.0f + (fire->top_share - 1.0f) * (real)(ticks - fire->rise_ticks) /
			(real)(fire->top_ticks - fire->rise_ticks);
	}
	return fire->top_share;
}

/* the last surge has begun (a tick of the sweep; NONE: a beam with none):
from then on the fire is the stage's alone */
static boolean royale_beam_burn_flat(
	long tick,
	long last_surge)
{
	return last_surge != NONE && tick >= last_surge;
}

/* the strength of the fire's red on a player's screen, by the share their
time in it gives: fainter at first, stronger the longer they stay; never
fainter than the plain red in the last surge */
static real royale_beam_wash(
	real build,
	boolean flat)
{
	real wash = 0.6f + 0.4f * build;

	return flat && wash < 1.0f ? 1.0f : wash;
}

/* one player's tick of the fire: the share of the stage's damage they take
on it, by the count before this tick is added, then the count moved: up in
the fire; out of it held for a while, then down a tick a tick. One out of
the fight starts cold. One back from the GULAG or by a beacon takes less for
a while, counted from when they stand on the island */
static real royale_beam_burn_step(
	struct royale_beam_fire const *fire,
	struct royale_beam_burn *burn,
	enum royale_player_state state,
	boolean inside,
	boolean flat)
{
	real share;

	if ((burn->state == ROYALE_PLAYER_GULAG || burn->state == ROYALE_PLAYER_SPECTATING) &&
		(state == ROYALE_PLAYER_IN_PELICAN || state == ROYALE_PLAYER_FALLING || state == ROYALE_PLAYER_ALIVE))
	{
		burn->back = fire->back_ticks;
	}
	burn->state = (short)state;
	if (state != ROYALE_PLAYER_ALIVE && state != ROYALE_PLAYER_DOWNED && state != ROYALE_PLAYER_IN_PELICAN &&
		state != ROYALE_PLAYER_FALLING)
	{
		burn->inside = 0;
		burn->outside = 0;
		burn->back = 0;
	}
	if (flat)
		burn->back = 0;
	burn->heat = burn->inside;
	share = flat ? 1.0f : royale_beam_build_share(fire, burn->inside);
	if (burn->back > 0 && (state == ROYALE_PLAYER_ALIVE || state == ROYALE_PLAYER_DOWNED))
	{
		share *= fire->back_share;
		burn->back--;
	}
	if (inside)
	{
		burn->outside = 0;
		if (burn->inside < fire->top_ticks)
			burn->inside++;
	}
	else if (++burn->outside > fire->cool_ticks && burn->inside > 0)
	{
		burn->inside--;
	}
	burn->share = share;
	return share;
}

/* (the host's) a returner's lighter fire has ended, with what is left of
them */
static void royale_beam_back_over(
	long slot,
	long unit_index,
	char const *why)
{
	struct unit_datum *unit = unit_index == NONE ? NULL : (struct unit_datum *)unit_try_and_get(unit_index);

	platform_log("royale beam: slot %ld's lighter fire over (%s), health %.3f, shields %.3f, sweep tick %ld", slot, why,
		unit ? unit->object.body_vitality : 0.0f, unit ? unit->object.shield_vitality : 0.0f, royale_beam.ticks);
}

/* every machine's: each slot's count moved a tick, one with no player
cleared */
static void royale_beam_burn_tick(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	boolean taken[ROYALE_MAXIMUM_PLAYERS];
	boolean flat;
	long slot;

	if (!royale_beam_fire.on)
		return;
	flat = royale_beam_burn_flat(royale_beam.ticks, royale_beam_last_surge_start());
	csmemset(taken, 0, sizeof(taken));
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		enum royale_player_state state = royale_player_state(iterator.datum_index);
		struct royale_beam_burn *burn;
		real_point3d position;
		boolean inside = FALSE;
		long before;
		long before_back;
		long holder;

		slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);
		if (!VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS))
			continue;
		taken[slot] = TRUE;
		burn = &royale_beam_burns[slot];
		/* (a new player in a leaver's slot starts with nothing of theirs: the
		slot's player as the host's rules have them, a client's own) */
		holder = network_game_distributed_client() ? iterator.datum_index : royale_slot_player(slot);
		if (burn->holder != holder)
		{
			csmemset(burn, 0, sizeof(*burn));
			burn->holder = holder;
			burn->state = ROYALE_PLAYER_NONE;
		}
		if (royale_beam_state_burns(state) && player->unit_index != NONE && unit_try_and_get(player->unit_index))
		{
			object_get_origin(player->unit_index, &position);
			inside = royale_beam_depth(&position) > 0.0f;
		}
		before = burn->inside;
		before_back = burn->back;
		royale_beam_burn_step(&royale_beam_fire, burn, state, inside, flat);
		if (network_game_distributed_client())
			continue;
		if (before == 0 && burn->inside > 0)
			platform_log("royale beam: slot %ld in the fire, sweep tick %ld", slot, royale_beam.ticks);
		else if (before > 0 && burn->inside == 0 && royale_beam_state_burns(state))
			platform_log("royale beam: slot %ld cooled, sweep tick %ld", slot, royale_beam.ticks);
		if (before_back == 0 && burn->back > 0)
			platform_log("royale beam: slot %ld just back, the fire lighter for them, sweep tick %ld", slot, royale_beam.ticks);
		else if (before_back > 0 && burn->back == 0 && !flat && royale_beam_state_burns(state))
			royale_beam_back_over(slot, player->unit_index, "time");
	}
	for (slot = 0; slot < ROYALE_MAXIMUM_PLAYERS; slot++)
	{
		if (!taken[slot])
			csmemset(&royale_beam_burns[slot], 0, sizeof(royale_beam_burns[slot]));
	}
}

/* one hit of the fire on a unit where it stands, a share of its whole health
(body and shield); no one's, so no one is credited with it */
static void royale_beam_hit(
	long unit_index,
	real_point3d const *position,
	real share)
{
	struct damage_data damage;

	damage_data_new(&damage, royale_beam.damage);
	damage.origin = *position;
	damage.epicenter = *position;
	damage.direction = *global_down3d;
	damage.scale = ROYALE_BEAM_DAMAGE_SCALE;
	/* (the share of the unit's whole health, in the damage tag's points) */
	damage.multiplier = royale_beam.damage_per_point > 0.0f ?
		share * (object_get_maximum_body_vitality(unit_index, TRUE) +
			object_get_maximum_shield_vitality(unit_index, TRUE)) / royale_beam.damage_per_point :
		0.0f;
	scenario_location_from_point(&damage.location, &damage.epicenter);
	object_cause_damage(&damage, unit_index, NONE, NONE, NONE, NULL);
}

/* the host's: the damage behind the front to the players, a tick's share of
the stage's, more or less by each one's time in it (the level's own AI:
royale_beam_burn_unit) */
static void royale_beam_damage_tick(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	real per_tick;

	if (network_game_distributed_client() || royale_beam.damage == NONE ||
		royale_beam.status.damage_per_second <= 0.0f)
	{
		return;
	}
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		enum royale_player_state state = royale_player_state(iterator.datum_index);
		real_point3d position;
		long slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);
		long unit_index;
		boolean was_dead;

		if (player->unit_index == NONE || !unit_try_and_get(player->unit_index))
			continue;
		if (!royale_beam_state_burns(state))
			continue;
		object_get_origin(player->unit_index, &position);
		if (royale_beam_depth(&position) <= 0.0f)
			continue;
		unit_index = player->unit_index;
		was_dead = TEST_FLAG(((struct unit_datum *)unit_get(unit_index))->object.damage_flags, _object_dead_bit);
		/* (this player's alone: the stage's, which the AI's fire and the HUD
		read, stays as it is) */
		per_tick = royale_beam.status.damage_per_second / royale_beam.ticks_per_second;
		if (royale_beam_fire.on && VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS))
			per_tick *= royale_beam_burns[slot].share;
		royale_beam_hit(unit_index, &position, per_tick);
		/* (Glassed's: a death by fire said where it is dealt, for the bots'
		tally; the unit alive before it, then gone, dead, or not the player's
		any more) */
		if (royale_glassed() && !was_dead)
		{
			struct unit_datum *after = (struct unit_datum *)unit_try_and_get(unit_index);

			if ((!after || TEST_FLAG(after->object.damage_flags, _object_dead_bit) || player->unit_index != unit_index) &&
				VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS))
			{
				royale_beam.fire_death_ticks[slot] = royale_match_time();
				platform_log("royale beam: the fire took slot %ld at (%.1f, %.1f), match tick %ld, reach %.3f",
					slot, position.x, position.y, royale_match_time(), royale_beam.status.front);
			}
		}
	}
}

void royale_beam_burn_record(
	long player_index,
	long *heat,
	real *share,
	long *back)
{
	long slot = player_index == NONE ? NONE : DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);
	boolean theirs = VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS) && royale_beam_burns[slot].holder == player_index;

	*heat = theirs ? royale_beam_burns[slot].heat : 0;
	*share = theirs ? royale_beam_burns[slot].share : 0.0f;
	*back = theirs ? royale_beam_burns[slot].back : 0;
}

/* (royale.c's, the host's) one player has hurt another: a returner who hurts
a player of another squad burns as everyone does from then */
void royale_beam_player_hurt(
	long attacker,
	long victim)
{
	long slot = attacker == NONE ? NONE : DATUM_INDEX_TO_ABSOLUTE_INDEX(attacker);
	struct player_datum *player;

	if (!VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS) || royale_beam_burns[slot].holder != attacker ||
		royale_beam_burns[slot].back <= 0 || attacker == victim || royale_glassed_mates(attacker, victim))
	{
		return;
	}
	royale_beam_burns[slot].back = 0;
	player = player_try_and_get(attacker);
	royale_beam_back_over(slot, player ? player->unit_index : NONE, "they hurt another squad");
}

boolean royale_beam_burn_unit(
	long unit_index,
	real seconds)
{
	enum royale_phase phase = royale_phase();
	struct unit_datum *unit;
	real_point3d position;

	if (network_game_distributed_client() || royale_beam.damage == NONE ||
		royale_beam.status.damage_per_second <= 0.0f ||
		(phase != ROYALE_PHASE_PLAY && phase != ROYALE_PHASE_ENDGAME))
	{
		return FALSE;
	}
	/* (a player's unit is the players' own fire's, which knows their state:
	a gulag's fighter stands under land the fire has passed) */
	unit = (struct unit_datum *)unit_try_and_get(unit_index);
	if (!unit || TEST_FLAG(unit->object.damage_flags, _object_dead_bit) || unit->unit.player_index != NONE)
		return FALSE;
	object_get_origin(unit_index, &position);
	if (royale_beam_depth(&position) <= 0.0f)
		return FALSE;
	royale_beam_hit(unit_index, &position, royale_beam.status.damage_per_second * seconds);
	unit = (struct unit_datum *)unit_try_and_get(unit_index);
	return !unit || TEST_FLAG(unit->object.damage_flags, _object_dead_bit);
}

long royale_beam_fire_death_tick(
	long player_index)
{
	long slot = player_index == NONE ? NONE : DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);

	return royale_beam.running && VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS) ? royale_beam.fire_death_ticks[slot] : NONE;
}

/* the nearest a local player's camera (their unit) is to the front, in
world units, behind it positive; and that player's place */
static boolean royale_beam_local_listener(
	real_point3d *position)
{
	short local_player_index = local_player_get_next(NONE);
	long player_index;
	struct player_datum *player;

	if (local_player_index == NONE)
		return FALSE;
	player_index = local_player_get_player_index(local_player_index);
	player = player_index != NONE ? player_try_and_get(player_index) : NULL;
	if (!player || player->unit_index == NONE || !object_header_try_and_get(player->unit_index))
		return FALSE;
	/* (Glassed's gulag: the fire over its tunnels not played about its fighters) */
	if (royale_glassed() && royale_player_state(player_index) == ROYALE_PLAYER_GULAG)
		return FALSE;
	object_get_origin(player->unit_index, position);
	return TRUE;
}

/* each machine's: the hum's volume, and fire and blasts along the front
near its players */
static void royale_beam_local_tick(
	void)
{
	real_point3d listener;
	real_point2d a, b;
	real_vector2d safe;
	real seconds = (real)royale_beam.ticks / royale_beam.ticks_per_second;
	long fire_period = (long)(royale_beam.ticks_per_second * 0.25f);
	long blast_period = (long)(royale_beam.ticks_per_second * 0.6f);
	boolean has_listener = royale_beam_local_listener(&listener);

	/* the hum: started once the sweep is on (its loudness by the distance
	is royale_fx.c's: the deep rumble, louder as the front nears) */
	if (royale_beam.hum != NONE && !royale_beam.hum_playing)
	{
		scripted_looping_sound_start(royale_beam.hum, NONE, 0.0f);
		royale_beam.hum_playing = TRUE;
	}
	if (!has_listener || royale_beam.status.front <= 0.0f)
		return;
	if (fabsf(royale_beam_depth(&listener)) > 200.0f)
		return;
	royale_beam_front_line(royale_beam.status.front, &a, &b, &safe);
	if (fire_period < 1)
		fire_period = 1;
	if (blast_period < 1)
		blast_period = 1;
	/* fire along the seam, within 80 units of the player across the front */
	if (royale_beam.fire_effect != NONE && royale_beam.ticks % fire_period == 0)
	{
		real_point3d point;
		real offset = ((real)(royale_beam_next_random() % 1000) / 1000.0f - 0.5f) * 160.0f;

		if (royale_beam.geometry.shape == ROYALE_BEAM_RING)
		{
			/* (a ring's: along its arc from the player's side of it) */
			real reach = royale_beam_ring_reach(&royale_beam.geometry, royale_beam.status.front);
			real angle = atan2f(listener.y - royale_beam.geometry.point.y, listener.x - royale_beam.geometry.point.x) +
				offset / MAX(reach, 1.0f);

			point.x = royale_beam.geometry.point.x + (reach - 2.0f) * cosf(angle);
			point.y = royale_beam.geometry.point.y + (reach - 2.0f) * sinf(angle);
		}
		else if (a.x == b.x)
		{
			point.x = a.x + safe.i * -2.0f;
			point.y = PIN(listener.y + offset, MIN(a.y, b.y), MAX(a.y, b.y));
		}
		else
		{
			point.x = PIN(listener.x + offset, MIN(a.x, b.x), MAX(a.x, b.x));
			point.y = a.y + safe.j * -2.0f;
		}
		point.z = royale_beam_ground(point.x, point.y, listener.z);
		royale_beam_spawn_effect(royale_beam.fire_effect, &point);
	}
	/* blasts at the columns' feet */
	if ((royale_beam.blast_effect != NONE || royale_beam.blast_particles != NONE) &&
		royale_beam.ticks % blast_period == 0)
	{
		short column = (short)(royale_beam_next_random() % ROYALE_BEAM_COLUMNS);
		real across = royale_beam_column_across(column, seconds);
		real_point3d point;

		point.x = a.x + (b.x - a.x) * across;
		point.y = a.y + (b.y - a.y) * across;
		if (royale_beam.geometry.shape == ROYALE_BEAM_RING)
		{
			/* (a ring's columns stand on its arc, where it crosses the bounds) */
			real_point2d foot;

			if (!royale_beam_ring_front_point(&royale_beam.geometry,
				royale_beam_ring_reach(&royale_beam.geometry, royale_beam.status.front), across, &foot))
			{
				return;
			}
			point.x = foot.x;
			point.y = foot.y;
		}
		point.z = royale_beam_ground(point.x, point.y, listener.z) + 0.5f;
		if (royale_beam.blast_effect != NONE)
		{
			royale_beam_spawn_effect(royale_beam.blast_effect, &point);
		}
		else
		{
			/* (orange-white, three times the size) */
			real_argb_color color = { 1.0f, 1.0f, 0.62f, 0.25f };

			particle_system_new_unattached(royale_beam.blast_particles, &point, global_zero_vector3d, &color, 3.0f);
		}
		if (royale_beam.blast_sound != NONE)
		{
			struct sound_location location;

			location.position = point;
			location.forward = *global_up3d;
			location.translational_velocity = *global_zero_vector3d;
			scenario_location_from_point(&location.game_location, &point);
			unattached_impulse_sound_new(royale_beam.blast_sound, &location, 1.0f);
		}
	}
}

void royale_beam_tick(
	void)
{
	enum royale_phase phase;

	if (!royale_beam.running)
		return;
	phase = royale_phase();
	if (phase != ROYALE_PHASE_PLAY && phase != ROYALE_PHASE_ENDGAME)
	{
		if (royale_beam.play_start == NONE)
			return;
		/* (RESULTS: the beam stays where it was) */
		return;
	}
	/* (from the match clock every machine keeps alike, each tick: PLAY's
	start is the rules', also when ENDGAME came at once; a client that
	joined late, or whose clock the host corrected, is right at once) */
	royale_beam.play_start = royale_play_start_time();
	if (royale_beam.play_start == NONE)
		return;
	royale_beam.ticks = MAX(royale_match_time() - royale_beam.play_start, 0);
	{
		short stage = royale_beam.status.stage;
		boolean moving = royale_beam.status.moving;

		if (royale_beam.geometry.shape == ROYALE_BEAM_RING)
		{
			royale_beam_ring_status_at(royale_beam.stages, royale_beam.stage_count, royale_beam.surges,
				royale_beam.ticks_per_second, royale_beam.ticks, &royale_beam.status);
		}
		else
		{
			royale_beam_status_at(royale_beam.stages, royale_beam.stage_count, royale_beam.ticks_per_second,
				royale_beam.ticks, &royale_beam.status);
		}
		/* (every machine's, alike: a host and client's logs compare) */
		if (stage != royale_beam.status.stage || moving != royale_beam.status.moving)
		{
			platform_log("royale beam: stage %d %s at match tick %ld (front %.3f)", royale_beam.status.stage,
				royale_beam.status.moving ? "moving" : "holding", royale_match_time(), royale_beam.status.front);
			/* (a ring's surges numbered) */
			if (royale_beam.geometry.shape == ROYALE_BEAM_RING && royale_beam.status.moving && !moving)
			{
				platform_log("royale beam: surge %d of %d at match tick %ld (reach %.3f to %.3f)",
					royale_beam.status.surge, royale_beam.surge_count, royale_match_time(), royale_beam.status.front,
					royale_beam.status.target);
			}
		}
		if (!royale_beam.gulag_closed_logged && royale_beam_gulag_closed())
		{
			royale_beam.gulag_closed_logged = TRUE;
			platform_log("royale beam: the gulag is closed (surge %d) at match tick %ld", royale_beam.gulag_surge,
				royale_match_time());
		}
	}
	royale_beam_burn_tick();
	royale_beam_damage_tick();
	royale_beam_local_tick();
}

/* ---- the world's drawing */

struct royale_beam_vertex
{
	real_point3d point;
	real_point2d texture;
	pixel32 color;
};

typedef char verify_royale_beam_vertex_size[sizeof(struct royale_beam_vertex) == 0x18 ? 1 : -1];

/* a strip of quads (pairs of vertices) through the contrail's material */
struct royale_beam_strip
{
	struct royale_beam_vertex vertices[2 * ROYALE_BEAM_SEAM_POINTS];
	short pairs;
	real_point3d centroid;
};

static pixel32 royale_beam_pixel(
	real red,
	real green,
	real blue,
	real alpha)
{
	real_argb_color color;

	/* (additive materials take no alpha: their colors are faded too) */
	color.alpha = PIN(alpha, 0.0f, 1.0f);
	color.red = PIN(red * color.alpha, 0.0f, 1.0f);
	color.green = PIN(green * color.alpha, 0.0f, 1.0f);
	color.blue = PIN(blue * color.alpha, 0.0f, 1.0f);
	return real_argb_color_to_pixel32(&color);
}

static void royale_beam_strip_add(
	struct royale_beam_strip *strip,
	real_point3d const *p0,
	real_point3d const *p1,
	real u,
	pixel32 color0,
	pixel32 color1)
{
	struct royale_beam_vertex *vertices;

	if (strip->pairs >= ROYALE_BEAM_SEAM_POINTS)
		return;
	vertices = &strip->vertices[2 * strip->pairs];
	vertices[0].point = *p0;
	vertices[0].texture.x = u;
	vertices[0].texture.y = 1.0f;
	vertices[0].color = color0;
	vertices[1].point = *p1;
	vertices[1].texture.x = u;
	vertices[1].texture.y = 0.0f;
	vertices[1].color = color1;
	strip->centroid.x += 0.5f * (p0->x + p1->x);
	strip->centroid.y += 0.5f * (p0->y + p1->y);
	strip->centroid.z += 0.5f * (p0->z + p1->z);
	strip->pairs++;
}

static void royale_beam_strip_draw(
	struct royale_beam_strip *strip)
{
	struct contrail_definition *definition;
	struct bitmap_data *bitmap;
	short segments = (short)(strip->pairs - 1);
	short triangle_count = (short)(2 * segments);
	long triangle_buffer;
	long vertex_buffer;

	if (strip->pairs < 2 || royale_beam.contrail == NONE)
		return;
	definition = contrail_definition_get(royale_beam.contrail);
	bitmap = bitmap_group_get_bitmap_from_sequence(definition->bitmap.index,
		definition->first_sequence_index, 0);
	if (!bitmap)
		return;
	rasterizer_globals.current_lock_operation = _rasterizer_lock_contrail;
	if (_texture_cache_bitmap_get_hardware_format(bitmap, FALSE, TRUE))
	{
		triangle_buffer = rasterizer_dynamic_triangles_new(triangle_count);
		vertex_buffer = rasterizer_dynamic_vertices_new(6, 2 * strip->pairs);
		if (triangle_buffer != NONE && vertex_buffer != NONE)
		{
			short *triangles = rasterizer_dynamic_triangles_lock(triangle_buffer);
			struct royale_beam_vertex *vertices = rasterizer_dynamic_vertices_lock(vertex_buffer);
			short segment;

			if (triangles && vertices)
			{
				csmemcpy(vertices, strip->vertices, sizeof(struct royale_beam_vertex) * 2 * strip->pairs);
				for (segment = 0; segment < segments; segment++)
				{
					triangles[0] = (short)(2 * segment);
					triangles[1] = (short)(2 * segment + 1);
					triangles[2] = (short)(2 * segment + 2);
					triangles[3] = (short)(2 * segment + 2);
					triangles[4] = (short)(2 * segment + 1);
					triangles[5] = (short)(2 * segment + 3);
					triangles += 6;
				}
			}
			rasterizer_dynamic_triangles_unlock(triangle_buffer);
			rasterizer_dynamic_vertices_unlock(vertex_buffer);
			strip->centroid.x /= strip->pairs;
			strip->centroid.y /= strip->pairs;
			strip->centroid.z /= strip->pairs;
			rasterizer_dynamic_unlit_geometry_draw((struct shader const *)&definition->shader, bitmap, 0,
				triangle_buffer, vertex_buffer, triangle_count, &strip->centroid, 0);
		}
		if (triangle_buffer != NONE)
			rasterizer_dynamic_triangles_delete(triangle_buffer);
		if (vertex_buffer != NONE)
			rasterizer_dynamic_vertices_delete(vertex_buffer);
	}
	rasterizer_globals.current_lock_operation = _rasterizer_lock_none;
}

/* a column of light from the ground to the sky at a point, facing the
camera, as several strips: a wide, dim orange glow and a narrow white-hot
core, the material's texture flowing down (its size times scale: a ring's
beam is one huge column) */
static void royale_beam_draw_column(
	real x,
	real y,
	real ground,
	real seconds,
	real intensity,
	real scale)
{
	static struct royale_beam_strip strip;
	real_vector2d to_camera;
	real_vector2d across;
	real length;
	short layer;
	real const top = ground + 900.0f * scale;

	to_camera.i = render.camera.position.x - x;
	to_camera.j = render.camera.position.y - y;
	length = sqrtf(to_camera.i * to_camera.i + to_camera.j * to_camera.j);
	if (length < 0.01f)
		return;
	across.i = -to_camera.j / length;
	across.j = to_camera.i / length;
	for (layer = 0; layer < 3; layer++)
	{
		/* (glow, body, core) */
		static real const widths[3] = { 46.0f, 18.0f, 5.0f };
		static real const reds[3] = { 1.0f, 1.0f, 1.0f };
		static real const greens[3] = { 0.30f, 0.55f, 0.92f };
		static real const blues[3] = { 0.05f, 0.18f, 0.75f };
		static real const alphas[3] = { 0.45f, 0.8f, 1.0f };
		short step;
		short const steps = 12;
		real flicker = 0.85f + 0.15f * sinf(seconds * 23.0f + (real)layer * 2.1f + x * 0.01f);

		csmemset(&strip, 0, sizeof(strip));
		for (step = 0; step <= steps; step++)
		{
			/* (closer together near the ground, where the flare is) */
			real t = (real)step / (real)steps;
			real height = t * t;
			real z = ground - 2.0f + (top - ground) * height;
			/* flared at the foot, a little narrower up high */
			real width = widths[layer] * scale * (1.0f + 1.6f * expf(-t * 14.0f)) * (1.0f - 0.35f * t);
			real alpha = alphas[layer] * intensity * flicker * (1.0f - t * t * 0.85f);
			real_point3d p0, p1;
			pixel32 color = royale_beam_pixel(reds[layer], greens[layer], blues[layer], alpha);

			p0.x = x - across.i * width * 0.5f;
			p0.y = y - across.j * width * 0.5f;
			p0.z = z;
			p1.x = x + across.i * width * 0.5f;
			p1.y = y + across.j * width * 0.5f;
			p1.z = z;
			royale_beam_strip_add(&strip, &p0, &p1, height * 6.0f + seconds * 1.5f, color, color);
		}
		royale_beam_strip_draw(&strip);
	}
}

/* (Glassed's sealed doors) a column's floor and its wall's top, from the
structure: cast down from the box's top a step at a time (a column where
rock fills the box over a low ceiling starts inside it, and finds the floor
under it a few steps down) to the first floor, a front-facing surface, with
ROYALE_BEAM_DOOR_HEADROOM or more under the ceiling over it (cast up) or the
box's top, whichever is lower. FALSE if none within the box's height */
static boolean royale_beam_door_column(
	struct royale_bounds const *box,
	real x,
	real y,
	real *floor,
	real *top)
{
	unsigned long flags = FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit);
	real high;

	for (high = box->maximum.z; high > box->minimum.z; high -= ROYALE_BEAM_DOOR_STEP)
	{
		struct collision_result collision;
		real_point3d from;
		real_vector3d way;

		/* (each step's cast a little past the next's start, so a floor on
		the line between two is not missed) */
		from.x = x;
		from.y = y;
		from.z = high;
		way.i = 0.0f;
		way.j = 0.0f;
		way.k = MAX(high - ROYALE_BEAM_DOOR_STEP - 0.05f, box->minimum.z) - high;
		if (!collision_test_vector(flags, &from, &way, NONE, &collision))
			continue;
		*floor = collision.point.z;
		*top = box->maximum.z;
		from.z = *floor + 0.05f;
		way.k = box->maximum.z - from.z;
		if (way.k > 0.0f && collision_test_vector(flags, &from, &way, NONE, &collision))
			*top = collision.point.z;
		if (*top - *floor >= ROYALE_BEAM_DOOR_HEADROOM)
			return TRUE;
	}
	return FALSE;
}

/* (Glassed's sealed doors) a side's columns kept (kept[] set; how many) of
count, each with its floor and its wall's top (a column with no floor has
less than ROYALE_BEAM_DOOR_HEADROOM between them): those with a floor within
ROYALE_BEAM_DOOR_FLOOR_SLACK of the side's lowest, the passage's next to the
box. A pocket above it (b30's west side, a floor 0.27 over the passage's
under the hill's rock, which no player reaches) is left out */
static short royale_beam_door_keep(
	real const *floors,
	real const *tops,
	short count,
	boolean *kept)
{
	real lowest = 0.0f;
	boolean any = FALSE;
	short column;
	short total = 0;

	for (column = 0; column < count; column++)
	{
		if (tops[column] - floors[column] >= ROYALE_BEAM_DOOR_HEADROOM && (!any || floors[column] < lowest))
		{
			lowest = floors[column];
			any = TRUE;
		}
	}
	for (column = 0; column < count; column++)
	{
		kept[column] = tops[column] - floors[column] >= ROYALE_BEAM_DOOR_HEADROOM &&
			floors[column] <= lowest + ROYALE_BEAM_DOOR_FLOOR_SLACK;
		total += kept[column] ? 1 : 0;
	}
	return total;
}

/* (Glassed's sealed doors) two kept columns of a side apart, so its strip is
broken between them: further than one and a half of the side's spacing
along the side (a column left out between them). Measured along the side
alone: a column found further out from it is no break */
static boolean royale_beam_door_apart(
	short side,
	real_point2d const *a,
	real_point2d const *b,
	real spacing)
{
	real along = side == ROYALE_SIDE_NORTH || side == ROYALE_SIDE_SOUTH ? b->x - a->x : b->y - a->y;

	return fabsf(along) > 1.5f * spacing;
}

/* (Glassed's sealed doors) where each glowing side's wall stands, found once
a game from the structure: at each column just outside the side (or a step
or two further out, where the rock's face stands out from the side), its
floor and the wall's top (royale_beam_door_column), then those kept on the
passage's floor (royale_beam_door_keep): the rock, the solid parts of a side
and a pocket over the passage are left out */
static void royale_beam_find_doors(
	struct royale_map_config const *config,
	struct royale_glassed_config const *glassed)
{
	static real_point2d points[ROYALE_BEAM_SEAM_POINTS];
	static real floors[ROYALE_BEAM_SEAM_POINTS];
	static real tops[ROYALE_BEAM_SEAM_POINTS];
	static boolean kept_columns[ROYALE_BEAM_SEAM_POINTS];
	short door;
	short side;

	csmemset(&royale_beam_doors, 0, sizeof(royale_beam_doors));
	royale_beam_doors.found = TRUE;
	for (door = 0; door < glassed->door_count; door++)
	{
		struct royale_glassed_door const *marks = &glassed->doors[door];
		struct royale_bounds const *box;

		if (!VALID_INDEX(marks->box, config->blocked_entrance_count))
			continue;
		box = &config->blocked_entrances[marks->box].bounds;
		for (side = 0; side < NUMBER_OF_ROYALE_SIDES; side++)
		{
			/* (north and south run along x, east and west along y) */
			boolean along_x = side == ROYALE_SIDE_NORTH || side == ROYALE_SIDE_SOUTH;
			real start = along_x ? box->minimum.x : box->minimum.y;
			real length = along_x ? box->maximum.x - box->minimum.x : box->maximum.y - box->minimum.y;
			short count = (short)MIN(ROYALE_BEAM_SEAM_POINTS, (long)(length / ROYALE_BEAM_DOOR_SPACING) + 1);
			short kept = 0;
			short column;

			if (!TEST_FLAG(marks->sides, side) || count < 2)
				continue;
			for (column = 0; column < count; column++)
			{
				real along = start + length * (real)column / (real)(count - 1);
				real outside;
				boolean found = FALSE;

				for (outside = ROYALE_BEAM_DOOR_OUTSIDE; !found && outside <= ROYALE_BEAM_DOOR_OUTSIDE_MOST + 0.01f;
					outside += ROYALE_BEAM_DOOR_OUTSIDE_STEP)
				{
					points[column].x = side == ROYALE_SIDE_EAST ? box->maximum.x + outside :
						side == ROYALE_SIDE_WEST ? box->minimum.x - outside : along;
					points[column].y = side == ROYALE_SIDE_NORTH ? box->maximum.y + outside :
						side == ROYALE_SIDE_SOUTH ? box->minimum.y - outside : along;
					found = royale_beam_door_column(box, points[column].x, points[column].y, &floors[column],
						&tops[column]);
				}
				if (!found)
					floors[column] = tops[column] = box->minimum.z;
			}
			royale_beam_doors.spacing[door][side] = length / (real)(count - 1);
			royale_beam_door_keep(floors, tops, count, kept_columns);
			for (column = 0; column < count; column++)
			{
				if (!kept_columns[column])
					continue;
				royale_beam_doors.points[door][side][kept] = points[column];
				royale_beam_doors.floors[door][side][kept] = floors[column];
				royale_beam_doors.tops[door][side][kept] = tops[column];
				kept++;
			}
			royale_beam_doors.columns[door][side] = kept;
			platform_log("royale door: door %d's side %d: %d of %d columns walled, from (%.2f %.2f) to (%.2f %.2f)",
				(int)door, (int)side, (int)kept, (int)count, kept ? royale_beam_doors.points[door][side][0].x : 0.0f,
				kept ? royale_beam_doors.points[door][side][0].y : 0.0f,
				kept ? royale_beam_doors.points[door][side][kept - 1].x : 0.0f,
				kept ? royale_beam_doors.points[door][side][kept - 1].y : 0.0f);
			for (column = 0; column < kept; column++)
			{
				platform_log("royale door: door %d's side %d at (%.2f %.2f): floor %.2f, top %.2f", (int)door, (int)side,
					royale_beam_doors.points[door][side][column].x, royale_beam_doors.points[door][side][column].y,
					royale_beam_doors.floors[door][side][column], royale_beam_doors.tops[door][side][column]);
			}
		}
	}
}

/* (Glassed's sealed doors) the glow: on each side the island file names, a
wall from the floor outside it to its top, through the contrail's material
as the fire's strips are (its texture along the wall, drifting slowly),
faint Halo blue, pulsing once every two seconds (on the match's clock, which
runs from INSERTION on), a little brighter while this machine's player is
within ROYALE_BEAM_DOOR_NEAR of the box. Drawn while a player may stand on
the island and the boxes hold (INSERTION, PLAY, ENDGAME), in Glassed alone,
on its campaign level as the line is told (royale_map_mode): an island file
for another map with a glow draws no wall without its line */
static void royale_beam_render_doors(
	void)
{
	static struct royale_beam_strip strip;
	struct royale_map_config const *config = royale_map_config_get();
	struct royale_glassed_config const *glassed = royale_glassed_config_get();
	enum royale_phase phase = royale_phase();
	real seconds;
	real_point3d eye;
	boolean have_eye = FALSE;
	short door;
	short side;

	if (!royale_active() || !royale_map_mode() || !config || !glassed || glassed->door_count == 0 ||
		royale_beam.contrail == NONE || !(royale_beam.ticks_per_second > 0.0f) ||
		(phase != ROYALE_PHASE_INSERTION && phase != ROYALE_PHASE_PLAY && phase != ROYALE_PHASE_ENDGAME))
	{
		return;
	}
	if (!royale_beam_doors.found)
		royale_beam_find_doors(config, glassed);
	seconds = (real)royale_match_time() / royale_beam.ticks_per_second;
	{
		long player_index = local_player_get_player_index(render.local_player_index);
		struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;

		if (player && player->unit_index != NONE && object_header_try_and_get(player->unit_index))
		{
			object_get_origin(player->unit_index, &eye);
			have_eye = TRUE;
		}
	}
	for (door = 0; door < glassed->door_count; door++)
	{
		struct royale_bounds const *box;
		real strength = 0.27f + 0.08f * sinf(seconds * ROYALE_BEAM_PI);

		if (!VALID_INDEX(glassed->doors[door].box, config->blocked_entrance_count))
			continue;
		box = &config->blocked_entrances[glassed->doors[door].box].bounds;
		if (have_eye)
		{
			real dx = eye.x < box->minimum.x ? box->minimum.x - eye.x : eye.x > box->maximum.x ? eye.x - box->maximum.x : 0.0f;
			real dy = eye.y < box->minimum.y ? box->minimum.y - eye.y : eye.y > box->maximum.y ? eye.y - box->maximum.y : 0.0f;
			real dz = eye.z < box->minimum.z ? box->minimum.z - eye.z : eye.z > box->maximum.z ? eye.z - box->maximum.z : 0.0f;

			if (dx * dx + dy * dy + dz * dz <= ROYALE_BEAM_DOOR_NEAR * ROYALE_BEAM_DOOR_NEAR)
				strength += 0.12f;
		}
		for (side = 0; side < NUMBER_OF_ROYALE_SIDES; side++)
		{
			short columns = royale_beam_doors.columns[door][side];
			short column;

			csmemset(&strip, 0, sizeof(strip));
			for (column = 0; column <= columns; column++)
			{
				real_point2d const *point = &royale_beam_doors.points[door][side][column];
				real_point3d p0, p1;

				/* (a strip broken where columns were left out) */
				if (column == columns || (strip.pairs > 0 &&
					royale_beam_door_apart(side, &royale_beam_doors.points[door][side][column - 1], point,
						royale_beam_doors.spacing[door][side])))
				{
					royale_beam_strip_draw(&strip);
					csmemset(&strip, 0, sizeof(strip));
					if (column == columns)
						break;
				}
				p0.x = p1.x = point->x;
				p0.y = p1.y = point->y;
				p0.z = royale_beam_doors.floors[door][side][column] - 0.05f;
				p1.z = royale_beam_doors.tops[door][side][column];
				/* (the texture's length along the wall, a stretch every 3
				units, drifting) */
				royale_beam_strip_add(&strip, &p0, &p1, (point->x + point->y) / 3.0f + seconds * 0.12f,
					royale_beam_pixel(0.35f, 0.75f, 1.0f, strength), royale_beam_pixel(0.35f, 0.75f, 1.0f, strength * 0.7f));
			}
		}
	}
}

/* a ring's drawing (Glassed's): the beam itself, one huge column on its
point off the map from the drop on; and once the fire reaches the island, the
columns, the haze, the seam and the wall along its arc where it crosses the
bounds (a strip broken where the arc leaves them) */
static void royale_beam_render_ring(
	void)
{
	static struct royale_beam_strip strip;
	struct royale_beam_geometry const *geometry = &royale_beam.geometry;
	real seconds = (real)royale_beam.ticks / royale_beam.ticks_per_second;
	real camera_fallback = render.camera.position.z - 20.0f;
	real_point2d feet[ROYALE_BEAM_SEAM_POINTS];
	real grounds[ROYALE_BEAM_SEAM_POINTS];
	boolean inside[ROYALE_BEAM_SEAM_POINTS];
	short const points = ROYALE_BEAM_SEAM_POINTS;
	real reach;
	short column;
	short point;
	short layer;

	if (!royale_active() || royale_beam.contrail == NONE ||
		(royale_phase() != ROYALE_PHASE_INSERTION && !royale_beam_sweeping()))
	{
		return;
	}
	royale_beam_draw_column(geometry->point.x, geometry->point.y,
		royale_beam_ground(geometry->point.x, geometry->point.y, 0.0f), seconds, 1.0f, ROYALE_BEAM_PILLAR_SCALE);
	if (!royale_beam_sweeping() || royale_beam.status.front <= 0.0f)
		return;
	reach = royale_beam_ring_reach(geometry, royale_beam.status.front);
	for (column = 0; column < ROYALE_BEAM_COLUMNS; column++)
	{
		real_point2d foot;

		if (royale_beam_ring_front_point(geometry, reach, royale_beam_column_across(column, seconds), &foot))
		{
			royale_beam_draw_column(foot.x, foot.y, royale_beam_ground(foot.x, foot.y, camera_fallback), seconds,
				royale_beam.status.moving ? 1.0f : 0.8f, 1.0f);
		}
	}
	for (point = 0; point < points; point++)
	{
		inside[point] = royale_beam_ring_front_point(geometry, reach, (real)point / (real)(points - 1), &feet[point]);
		grounds[point] = inside[point] ? royale_beam_ground(feet[point].x, feet[point].y, camera_fallback) : 0.0f;
	}
	/* (the curtain over the glassed side, the seam on the ground, the wall
	standing on it: Royale's, along the arc; safe is away from the beam) */
	for (layer = 0; layer < 3; layer++)
	{
		csmemset(&strip, 0, sizeof(strip));
		for (point = 0; point <= points; point++)
		{
			real t = (real)point / (real)(points - 1);
			real_vector2d safe;
			real_point3d p0, p1;

			if (point == points || !inside[point])
			{
				royale_beam_strip_draw(&strip);
				csmemset(&strip, 0, sizeof(strip));
				continue;
			}
			royale_beam_safe_way_at(geometry, feet[point].x, feet[point].y, &safe);
			if (layer == 0)
			{
				real pulse = 0.8f + 0.2f * sinf(seconds * 2.0f + t * 19.0f);

				p0.x = p1.x = feet[point].x - safe.i * 1.0f;
				p0.y = p1.y = feet[point].y - safe.j * 1.0f;
				p0.z = grounds[point] - 1.0f;
				p1.z = grounds[point] + 140.0f;
				royale_beam_strip_add(&strip, &p0, &p1, t * 8.0f + seconds * 0.4f,
					royale_beam_pixel(1.0f, 0.38f, 0.08f, 0.55f * pulse), royale_beam_pixel(1.0f, 0.2f, 0.05f, 0.0f));
			}
			else if (layer == 1)
			{
				real pulse = 0.75f + 0.25f * sinf(seconds * 5.0f + t * 41.0f);
				pixel32 color = royale_beam_pixel(1.0f, 0.75f, 0.35f, pulse);

				p0.x = feet[point].x - safe.i * 3.0f;
				p0.y = feet[point].y - safe.j * 3.0f;
				p0.z = grounds[point] + 0.4f;
				p1.x = feet[point].x + safe.i * 3.0f;
				p1.y = feet[point].y + safe.j * 3.0f;
				p1.z = grounds[point] + 0.4f;
				royale_beam_strip_add(&strip, &p0, &p1, t * 30.0f - seconds * 2.0f, color, color);
			}
			else
			{
				p0.x = p1.x = feet[point].x;
				p0.y = p1.y = feet[point].y;
				p0.z = grounds[point] - 0.5f;
				p1.z = grounds[point] + 9.0f;
				royale_beam_strip_add(&strip, &p0, &p1, t * 20.0f + seconds * 3.0f,
					royale_beam_pixel(1.0f, 0.85f, 0.5f, 1.0f), royale_beam_pixel(1.0f, 0.35f, 0.05f, 0.0f));
			}
		}
	}
}

/* the fire's drawing, Royale's or a ring's */
static void royale_beam_render_fire(
	void)
{
	static struct royale_beam_strip strip;
	real_point2d a, b;
	real_vector2d safe;
	real seconds;
	real line_length;
	real camera_fallback = render.camera.position.z - 20.0f;
	short column;
	short point;

	/* (a ring's: its own, gated as this is) */
	if (royale_beam.running && royale_beam.geometry.shape == ROYALE_BEAM_RING)
	{
		royale_beam_render_ring();
		return;
	}
	/* (Royale's alone: the render calls it in every game) */
	if (!royale_active() || !royale_beam_sweeping() || royale_beam.contrail == NONE ||
		royale_beam.status.front <= 0.0f)
	{
		return;
	}
	seconds = (real)royale_beam.ticks / royale_beam.ticks_per_second;
	royale_beam_front_line(royale_beam.status.front, &a, &b, &safe);
	line_length = sqrtf((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y));
	if (line_length < 1.0f)
		return;

	/* the columns */
	for (column = 0; column < ROYALE_BEAM_COLUMNS; column++)
	{
		real across = royale_beam_column_across(column, seconds);
		real x = a.x + (b.x - a.x) * across;
		real y = a.y + (b.y - a.y) * across;
		real ground = royale_beam_ground(x, y, camera_fallback);

		royale_beam_draw_column(x, y, ground, seconds, royale_beam.status.moving ? 1.0f : 0.8f, 1.0f);
	}

	/* the seam and the haze: the front's line on the ground, a bright glow
	along it, and an orange curtain rising over the glassed side */
	{
		real grounds[ROYALE_BEAM_SEAM_POINTS];
		short const points = ROYALE_BEAM_SEAM_POINTS;

		for (point = 0; point < points; point++)
		{
			real t = (real)point / (real)(points - 1);

			grounds[point] = royale_beam_ground(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, camera_fallback);
		}
		/* the curtain: from the ground up, fading */
		csmemset(&strip, 0, sizeof(strip));
		for (point = 0; point < points; point++)
		{
			real t = (real)point / (real)(points - 1);
			real_point3d p0, p1;
			real pulse = 0.8f + 0.2f * sinf(seconds * 2.0f + t * 19.0f);

			p0.x = p1.x = a.x + (b.x - a.x) * t - safe.i * 1.0f;
			p0.y = p1.y = a.y + (b.y - a.y) * t - safe.j * 1.0f;
			p0.z = grounds[point] - 1.0f;
			p1.z = grounds[point] + 140.0f;
			royale_beam_strip_add(&strip, &p0, &p1, t * 8.0f + seconds * 0.4f,
				royale_beam_pixel(1.0f, 0.38f, 0.08f, 0.55f * pulse), royale_beam_pixel(1.0f, 0.2f, 0.05f, 0.0f));
		}
		royale_beam_strip_draw(&strip);
		/* the seam: a bright band lying on the ground across the front */
		csmemset(&strip, 0, sizeof(strip));
		for (point = 0; point < points; point++)
		{
			real t = (real)point / (real)(points - 1);
			real_point3d p0, p1;
			real pulse = 0.75f + 0.25f * sinf(seconds * 5.0f + t * 41.0f);
			pixel32 color = royale_beam_pixel(1.0f, 0.75f, 0.35f, pulse);

			p0.x = a.x + (b.x - a.x) * t - safe.i * 3.0f;
			p0.y = a.y + (b.y - a.y) * t - safe.j * 3.0f;
			p0.z = grounds[point] + 0.4f;
			p1.x = a.x + (b.x - a.x) * t + safe.i * 3.0f;
			p1.y = a.y + (b.y - a.y) * t + safe.j * 3.0f;
			p1.z = grounds[point] + 0.4f;
			royale_beam_strip_add(&strip, &p0, &p1, t * 30.0f - seconds * 2.0f, color, color);
		}
		royale_beam_strip_draw(&strip);
		/* and a low wall of light standing on it */
		csmemset(&strip, 0, sizeof(strip));
		for (point = 0; point < points; point++)
		{
			real t = (real)point / (real)(points - 1);
			real_point3d p0, p1;

			p0.x = p1.x = a.x + (b.x - a.x) * t;
			p0.y = p1.y = a.y + (b.y - a.y) * t;
			p0.z = grounds[point] - 0.5f;
			p1.z = grounds[point] + 9.0f;
			royale_beam_strip_add(&strip, &p0, &p1, t * 20.0f + seconds * 3.0f,
				royale_beam_pixel(1.0f, 0.85f, 0.5f, 1.0f), royale_beam_pixel(1.0f, 0.35f, 0.05f, 0.0f));
		}
		royale_beam_strip_draw(&strip);
	}
}

void royale_beam_render(
	void)
{
	/* (Royale's alone: the render calls it in every game) */
	if (!royale_active())
		return;
	royale_beam_render_fire();
	/* (Glassed's sealed doors: after the fire, so the two do not fight) */
	royale_beam_render_doors();
}

/* ---- the HUD */

static pixel32 royale_beam_hud_pixel(
	real red,
	real green,
	real blue,
	real alpha)
{
	return ((pixel32)(PIN(alpha, 0.0f, 1.0f) * 255.0f + 0.5f) << 24) |
		((pixel32)(PIN(red, 0.0f, 1.0f) * 255.0f + 0.5f) << 16) |
		((pixel32)(PIN(green, 0.0f, 1.0f) * 255.0f + 0.5f) << 8) |
		(pixel32)(PIN(blue, 0.0f, 1.0f) * 255.0f + 0.5f);
}

/* (the burning edges) a band of the glow, band strips in from the screen's
edges: its four strips (top, bottom, left, right), the top and bottom as
short at their ends as the sides are long, so each point of the edges is
under one band alone, its nearest edge's, and the bands' corners meet square
(a strip laid across another's end drew its corner twice, in steps) */
static void royale_beam_glow_band(
	rectangle2d const *screen,
	short band,
	short thickness,
	rectangle2d *strips)
{
	short inset = (short)(band * thickness);

	strips[0].x0 = (short)(screen->x0 + inset); strips[0].x1 = (short)(screen->x1 - inset);
	strips[0].y0 = (short)(screen->y0 + inset); strips[0].y1 = (short)(strips[0].y0 + thickness);
	strips[1].x0 = strips[0].x0; strips[1].x1 = strips[0].x1;
	strips[1].y1 = (short)(screen->y1 - inset); strips[1].y0 = (short)(strips[1].y1 - thickness);
	strips[2].y0 = (short)(screen->y0 + inset + thickness); strips[2].y1 = (short)(screen->y1 - inset - thickness);
	strips[2].x0 = (short)(screen->x0 + inset); strips[2].x1 = (short)(strips[2].x0 + thickness);
	strips[3].y0 = strips[2].y0; strips[3].y1 = strips[2].y1;
	strips[3].x1 = (short)(screen->x1 - inset); strips[3].x0 = (short)(strips[3].x1 - thickness);
}

/* how near the fire is, for the screen's burning edges (world units behind
its front; negative ahead of it). A ring's (Glassed's), at a point the fire
has not reached: by its front alone, since the map's edge is no fire and
gives no glow. Behind the front or out of the bounds, where a player burns,
and for a line (Royale's): the depth as it is */
static real royale_beam_glow_depth(
	struct royale_beam_geometry const *geometry,
	real fraction,
	real depth,
	real x,
	real y)
{
	if (depth > 0.0f || geometry->shape != ROYALE_BEAM_RING)
		return depth;
	return MIN(-royale_beam_margin_at(geometry, fraction, x, y), 0.0f);
}

void royale_beam_draw(
	void)
{
	rectangle2d bounds;
	rectangle2d screen;
	real_point3d eye;
	real depth;
	real glow = -1.0e9f;
	real seconds;
	real wash = 1.0f;
	short width, height;

	if (!royale_beam_sweeping())
		return;
	seconds = (real)royale_beam.ticks / royale_beam.ticks_per_second;
	/* the warnings are for a player standing in the world (alive or downed),
	from where their unit is; the countdown for everyone */
	{
		long player_index = local_player_get_player_index(render.local_player_index);
		struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;
		enum royale_player_state state = player_index != NONE ? royale_player_state(player_index) : ROYALE_PLAYER_NONE;

		depth = -1.0e9f;
		if (player && player->unit_index != NONE && object_header_try_and_get(player->unit_index) &&
			(state == ROYALE_PLAYER_ALIVE || state == ROYALE_PLAYER_DOWNED))
		{
			object_get_origin(player->unit_index, &eye);
			depth = royale_beam_depth(&eye);
			glow = royale_beam_glow_depth(&royale_beam.geometry, royale_beam.status.front, depth, eye.x, eye.y);
		}
		/* (their time in the fire, as this machine counts it: not the
		lighter fire of one just back, which the host alone ends) */
		if (depth > 0.0f && royale_beam_fire.on)
		{
			long slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);

			if (VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS) && royale_beam_burns[slot].holder == player_index)
			{
				wash = royale_beam_wash(royale_beam_build_share(&royale_beam_fire, royale_beam_burns[slot].inside),
					royale_beam_burn_flat(royale_beam.ticks, royale_beam_last_surge_start()));
			}
		}
	}
	/* (in the view's own coordinates: a split screen's lower window's too) */
	bounds = render.camera.window_bounds;
	offset_rectangle2d(&bounds, (short)-render.camera.viewport_bounds.x0, (short)-render.camera.viewport_bounds.y0);
	width = (short)(bounds.x1 - bounds.x0);
	height = (short)(bounds.y1 - bounds.y0);
	/* (the HUD's canvas is drawn inset from the window's edges, by about
	7.4% on each side: the screen's edge is that far out of its bounds) */
	screen.x0 = (short)(bounds.x0 - width * ROYALE_BEAM_HUD_EDGE);
	screen.x1 = (short)(bounds.x1 + width * ROYALE_BEAM_HUD_EDGE);
	screen.y0 = (short)(bounds.y0 - height * ROYALE_BEAM_HUD_EDGE);
	screen.y1 = (short)(bounds.y1 + height * ROYALE_BEAM_HUD_EDGE);

	/* behind the front: the world's light orange-red, the screen's edges
	burning; near it (royale_beam_glow_depth), the edges only, fainter */
	if (glow > -40.0f)
	{
		real pulse = 0.5f + 0.5f * sinf(seconds * 6.0f);
		real strength = glow > 0.0f ? 1.0f : 1.0f + glow / 40.0f;
		short band;
		short const bands = 8;
		short const thickness = (short)MAX(4, height / 50);

		if (depth > 0.0f)
		{
			rectangle2d whole = screen;

			draw_quad(&whole, royale_beam_hud_pixel(1.0f, 0.32f, 0.06f, wash * (0.11f + 0.05f * pulse)));
		}
		for (band = 0; band < bands; band++)
		{
			real alpha = strength * (0.5f + 0.25f * pulse) * (1.0f - (real)band / (real)bands);
			pixel32 color = royale_beam_hud_pixel(1.0f, 0.18f + 0.02f * band, 0.04f, wash * alpha * 0.55f);
			rectangle2d strips[4];
			short strip;

			royale_beam_glow_band(&screen, band, thickness, strips);
			for (strip = 0; strip < 4; strip++)
				draw_quad(&strips[strip], color);
		}
	}

	/* (the countdown, the warning and the way to safety are the HUD's:
	royale_hud.c, from royale_beam_hud_state) */
}

boolean royale_beam_hud_state(
	real_point3d const *point,
	struct royale_beam_hud_state *state)
{
	csmemset(state, 0, sizeof(*state));
	if (!royale_beam_sweeping())
		return FALSE;
	state->moving = royale_beam.status.moving;
	state->holding = !royale_beam.status.moving && royale_beam.status.stage < royale_beam.stage_count;
	state->ticks_to_move = royale_beam.status.ticks_to_move;
	state->ticks_per_second = royale_beam.ticks_per_second;
	state->depth = -1.0e9f;
	state->target_depth = -1.0e9f;
	state->gulag_closed_ticks = NONE;
	if (royale_beam.geometry.shape == ROYALE_BEAM_RING)
	{
		state->holding = !royale_beam.status.moving && royale_beam.status.surge > 0;
		state->surge = royale_beam.status.surge;
		state->surges = royale_beam.surge_count;
		state->gulag_closed_ticks = royale_beam_gulag_closed_ticks();
	}
	if (point)
	{
		state->depth = royale_beam_depth(point);
		state->target_depth = royale_beam_shape_depth(royale_beam.status.target, point->x, point->y);
	}
	state->away = royale_beam_hud_away(royale_beam.geometry.shape, state->depth, state->target_depth);
	state->warning_seconds = royale_beam.warning_seconds;
	royale_beam_safe_way(point, &state->safe);
	return TRUE;
}

/* (royale.h) not running, no play start, none of the last map's tags */
void royale_beam_reset(
	void)
{
	csmemset(&royale_beam, 0, sizeof(royale_beam));
	csmemset(&royale_beam_doors, 0, sizeof(royale_beam_doors));
	csmemset(&royale_beam_fire, 0, sizeof(royale_beam_fire));
	csmemset(royale_beam_burns, 0, sizeof(royale_beam_burns));
	royale_beam.play_start = NONE;
	royale_beam.contrail = NONE;
	royale_beam.fire_effect = NONE;
	royale_beam.blast_effect = NONE;
	royale_beam.blast_particles = NONE;
	royale_beam.blast_sound = NONE;
	royale_beam.hum = NONE;
	royale_beam.damage = NONE;
}
