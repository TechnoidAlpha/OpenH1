/*
BOTS_ROYALE.C

The bots in a Royale game (bots_royale.h). bots.c plays a standing bot as
in Slayer; here is what Royale changes, by the rules of bots_royale_rules.c:

- Insertion: each squad jumps at a point of its own along its Pelican's
  path (the squads aboard spread along it), drawn from the game's seed and
  its squad's number, so that both of a squad jump and land together; the
  fall is steered to the landing, beside the path and ahead of the beam.
- Play: a bot fights only another squad's player who stands on the island
  as it does (not one aboard, falling or in the gulag); it goes for better
  weapons, a higher loot tier worth more; it keeps ahead of the beam's front
  (out from behind it before all else, fighting or not, and inwards in time
  when the front is about to move on to it: a Glassed ring's, past where its
  next surge lands, as early as its run there takes, a loot spot it gets
  no nearer to given up for another); it revives its
  squadmate when no enemy has been about for a while; it goes back to a
  squadmate it has strayed from; and with nothing to do it roams the loot
  ahead of the beam.
- Gulag: its opponent is its one enemy, and its goal.
- Downed: it crawls to its squadmate (out of the beam first).

Only the host runs the bots (bots.c), from the game state and the game's
seed: the same game, the same bots. royale_bots_tick, which every machine
runs, only keeps the tally of halo.log's lines: each player out, by the
beam or in a fight (where they were as they went down), and the game's end.
*/

#include <math.h>
#include <stdio.h>

#include "cseries.h"
#include "math/real_math.h"
#include "game/game.h"
#include "game/players.h"
#include "objects/objects.h"
#include "units/units.h"
#include "networking/network_game_globals.h"
#include "tag_files/tag_groups.h"

#include "royale.h"
#include "bots.h"
#include "bots_royale.h"
#include "bots_royale_rules.h"

void platform_log(char const *format, ...);

/* (a landing this far, at most, to one side of the Pelican's path) */
#define BOTS_ROYALE_LANDING_SPREAD 40.0f
/* (squadmates land this far apart) */
#define BOTS_ROYALE_MATE_OFFSET 3.0f
/* (the squads aboard a Pelican jump in this many shares of its way) */
#define BOTS_ROYALE_JUMP_SHARES 4
/* (Glassed's ride back: a riding bot jumps within this of the ride's spot,
flat) */
#define BOTS_ROYALE_RIDE_JUMP_DISTANCE 2.5f
/* (the loot kinds whose tiers are kept) */
#define BOTS_ROYALE_TIER_KINDS 64
/* (a power-up within this is gone for; health when hurt) */
#define BOTS_ROYALE_PICKUP_DISTANCE 25.0f
/* (a roam spot reached within this) */
#define BOTS_ROYALE_ROAM_REACHED 3.0f
/* (a Glassed ring's: a bot running to a loot spot gives it up when it has
not got this much nearer in this many seconds, or stands in the sea this
long after taking it) */
#define BOTS_ROYALE_RING_PROGRESS 2.0f
#define BOTS_ROYALE_RING_PROGRESS_SECONDS 3.0f
#define BOTS_ROYALE_RING_WATER_SECONDS 1.0f
/* (the spots farthest ahead the bots with none past the next surge share
out, by bot) */
#define BOTS_ROYALE_RING_SHARE 3

struct bots_royale_bot
{
	unsigned long random;
	/* its squad's jump: the path, the fraction, the landing (planned) */
	boolean planned;
	real path_start_x, path_start_y, path_end_x, path_end_y;
	real jump_fraction;
	real landing_x, landing_y;
	/* the loot spot it roams to (NONE: none yet) */
	short roam_spot;
	/* (a Glassed ring's) the loot spot it runs to from the fire (NONE: none
	yet), the match tick it took it or last got nearer and how far it was
	then, the match tick it last ran; the spots it gave up, kept until the
	fire has reached where the surge then next landed */
	short refuge_spot;
	long refuge_tick, refuge_seen;
	real refuge_distance;
	short dropped_count;
	real dropped_target;
	unsigned char dropped[(ROYALE_MAXIMUM_LOOT_SPOTS + 7) / 8];
	/* (Glassed's beacons) what last kept it from a call for its mate out,
	or that it went to call: logged as it changes (NULL: no mate out) */
	char const *beacon_told;
};

static struct
{
	struct royale_map_config const *config;
	struct bots_royale_box box;
	/* (and debug.bot_player's, the first player's own bot: BOTS_MAXIMUM) */
	struct bots_royale_bot bots[BOTS_MAXIMUM + 1];
	/* the tally (every machine): each player's state last tick, and
	whether they went down in the beam */
	signed char last_state[ROYALE_MAXIMUM_PLAYERS * 2];
	boolean down_in_beam[ROYALE_MAXIMUM_PLAYERS * 2];
	/* (Glassed's) the match tick each stood up on the island last, its
	tally of who is out by fire taken from the fire's own deaths
	(royale_beam_fire_death_tick): a death by fire leaves no unit to see */
	long alive_since[ROYALE_MAXIMUM_PLAYERS * 2];
	/* each player's way out as counted (bots_royale_count_out: once each) */
	signed char out_way[ROYALE_MAXIMUM_PLAYERS * 2];
	long out_by_beam, out_by_combat;
	boolean reported;
	/* each loot kind's tier, as the ground's items told it (the loot lane
	tells only an item lying there: a weapon in hand is worth its kind's) */
	long tier_definitions[BOTS_ROYALE_TIER_KINDS];
	short tier_values[BOTS_ROYALE_TIER_KINDS];
	short tier_kind_count;
} bots_royale;

/* ---------- small helpers */

static unsigned long bots_royale_mix(unsigned long x)
{
	/* (xorshift32, never at 0) */
	x &= 0xFFFFFFFFUL;
	if (!x)
		x = 0x9E3779B9UL;
	x ^= x << 13;
	x &= 0xFFFFFFFFUL;
	x ^= x >> 17;
	x ^= x << 5;
	return x & 0xFFFFFFFFUL;
}

static real bots_royale_unit_random(unsigned long *state)
{
	*state = bots_royale_mix(*state);
	return (real)(*state & 0xFFFFFF) / (real)0x1000000;
}

static real bots_royale_seconds(long ticks)
{
	long second = royale_seconds_to_ticks(1.0f);

	return (real)ticks / (real)(second > 0 ? second : TICKS_PER_SECOND);
}

static boolean bots_royale_player_position(long player_index, real_point3d *position)
{
	struct player_datum *player;

	if (player_index == NONE)
		return FALSE;
	player = player_get(player_index);
	if (player->unit_index == NONE)
		return FALSE;
	/* (a seated unit's own position is its place in the vehicle) */
	object_get_origin(player->unit_index, position);
	return TRUE;
}

static real bots_royale_distance2d(real_point3d const *a, real_point3d const *b)
{
	real dx = a->x - b->x, dy = a->y - b->y;

	return (real)sqrt(dx * dx + dy * dy);
}

/* the beam's margins of a point: now, and at its target (the beam's
questions, whatever its shape) */
static real bots_royale_margin(real_point3d const *point, boolean target)
{
	if (!bots_royale.config)
		return BOTS_ROYALE_NO_BEAM;
	return royale_beam_margin(point, target);
}

static void bots_royale_refuge_point(real_point3d const *position, real_point3d *point);

static struct bots_royale_bot *bots_royale_bot(long bot_index)
{
	struct bots_royale_bot *bot;

	if (bot_index < 0 || bot_index > BOTS_MAXIMUM)
		return NULL;
	bot = &bots_royale.bots[bot_index];
	if (!bot->random)
	{
		bot->random = bots_royale_mix(0x51ED270BUL * (unsigned long)(bot_index + 1) ^
			(unsigned long)network_game_get_random_seed());
		bot->roam_spot = NONE;
		bot->refuge_spot = NONE;
	}
	return bot;
}

/* ---------- the lane's calls (core) */

void royale_bots_start(struct royale_map_config const *config)
{
	csmemset(&bots_royale, 0, sizeof(bots_royale));
	csmemset(bots_royale.last_state, ROYALE_PLAYER_NONE, sizeof(bots_royale.last_state));
	bots_royale.config = config;
	if (config)
	{
		bots_royale.box.minimum_x = config->bounds.minimum.x;
		bots_royale.box.minimum_y = config->bounds.minimum.y;
		bots_royale.box.maximum_x = config->bounds.maximum.x;
		bots_royale.box.maximum_y = config->bounds.maximum.y;
	}
}

void royale_bots_tick(void)
{
	struct data_iterator iterator;
	struct player_datum *player;

	if (!royale_active() || !bots_royale.config)
		return;
	/* (Glassed's, on the host, which runs the bots: the island's blocked
	boxes, which put a player out of their nearest side, closed to the bots'
	searches, so no path leads through one) */
	if (royale_glassed() && !network_game_distributed_client() && bots_royale.config->blocked_entrance_count > 0)
	{
		real_point3d minimums[ROYALE_MAXIMUM_BLOCKED_ENTRANCES], maximums[ROYALE_MAXIMUM_BLOCKED_ENTRANCES];
		short index;

		for (index = 0; index < bots_royale.config->blocked_entrance_count; index++)
		{
			minimums[index] = bots_royale.config->blocked_entrances[index].bounds.minimum;
			maximums[index] = bots_royale.config->blocked_entrances[index].bounds.maximum;
		}
		bots_paths_close_boxes(minimums, maximums, bots_royale.config->blocked_entrance_count);
	}
	/* the tally: who went down where, and who is out */
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		long slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);
		enum royale_player_state state;
		enum royale_player_state last;

		if (slot < 0 || slot >= (long)NUMBEROF(bots_royale.last_state))
			continue;
		state = royale_player_state(iterator.datum_index);
		last = (enum royale_player_state)bots_royale.last_state[slot];
		if (state != last)
		{
			if (last == ROYALE_PLAYER_ALIVE && state != ROYALE_PLAYER_ALIVE)
			{
				real_point3d position;

				/* (where they stood at their last tick standing: the unit
				may be gone) */
				bots_royale.down_in_beam[slot] = bots_royale_player_position(iterator.datum_index, &position) &&
					bots_royale_margin(&position, FALSE) < 0.0f;
			}
			if (royale_glassed())
			{
				long fire = royale_beam_fire_death_tick(iterator.datum_index);

				if (state == ROYALE_PLAYER_ALIVE)
					bots_royale.alive_since[slot] = royale_match_time();
				/* (out straight from the island: by fire if its last death
				there was the fire's) */
				if (last == ROYALE_PLAYER_ALIVE || last == ROYALE_PLAYER_DOWNED)
					bots_royale.down_in_beam[slot] = fire != NONE && fire >= bots_royale.alive_since[slot];
				else if (last == ROYALE_PLAYER_GULAG)
					bots_royale.down_in_beam[slot] = FALSE;
			}
			if ((state == ROYALE_PLAYER_SPECTATING || state == ROYALE_PLAYER_ELIMINATED) &&
				last != ROYALE_PLAYER_SPECTATING && last != ROYALE_PLAYER_ELIMINATED)
			{
				bots_royale_count_out(&bots_royale.out_way[slot], bots_royale.down_in_beam[slot],
					&bots_royale.out_by_beam, &bots_royale.out_by_combat);
				platform_log("royale bots: player %ld out (%s) at %.1fs, squads alive %d",
					slot, bots_royale.down_in_beam[slot] ? "beam" : "combat",
					bots_royale_seconds(royale_match_time()), (int)royale_squads_alive());
			}
			bots_royale.last_state[slot] = (signed char)state;
		}
	}
	if (royale_phase() == ROYALE_PHASE_RESULTS && !bots_royale.reported)
		bots_royale_report();
}

/* a player's slot (absolute index) for the log, NONE for none */
static long bots_royale_slot(long player_index)
{
	return player_index == NONE ? NONE : (long)DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);
}

void bots_royale_report(void)
{
	short winner = royale_winning_squad();
	char split[64];

	bots_royale.reported = TRUE;
	/* (who went out how: Glassed's deaths by fire are the host's alone, so a
	client leaves it out) */
	split[0] = 0;
	if (!royale_glassed() || !network_game_distributed_client())
	{
		snprintf(split, sizeof(split), ", out by the beam %ld, in combat %ld", bots_royale.out_by_beam,
			bots_royale.out_by_combat);
	}
	/* (Glassed's draw: the squads that shared the round) */
	if (royale_round_drawn())
	{
		char squads[64];
		short squad, length = 0;

		squads[0] = 0;
		for (squad = 0; squad < royale_squad_count() && length < (short)sizeof(squads) - 8; squad++)
		{
			if (royale_squad_drew(squad))
				length += (short)snprintf(squads + length, sizeof(squads) - length, length ? " %d" : "%d", (int)squad);
		}
		platform_log("royale bots: match over: a draw between squads %s, %.1fs%s, squads %d", squads,
			bots_royale_seconds(royale_match_time()), split, (int)royale_squad_count());
		return;
	}
	/* (Glassed's lone squad out: no one won) */
	if (royale_round_none_left())
	{
		platform_log("royale bots: match over: no squad left, the fire took the last, %.1fs%s, squads %d",
			bots_royale_seconds(royale_match_time()), split, (int)royale_squad_count());
		return;
	}
	platform_log("royale bots: match over: squad %d won (players %ld and %ld), %.1fs%s, squads %d",
		(int)winner, bots_royale_slot(winner != NONE ? royale_squad_member(winner, 0) : NONE),
		bots_royale_slot(winner != NONE ? royale_squad_member(winner, 1) : NONE),
		bots_royale_seconds(royale_match_time()), split, (int)royale_squad_count());
}

/* ---------- insertion */

/* its squad's jump: the path nearest its Pelican, its squad's share of
it, the landing beside it (ahead of the beam's first stage) */
static boolean bots_royale_plan_jump(struct bots_royale_bot *bot, long player_index, real_point3d const *pelican,
	real_vector3d const *velocity)
{
	short squad = royale_squad_of(player_index);
	unsigned long squad_random = bots_royale_mix(0xA511E9B3UL * (unsigned long)(squad + 2) ^
		(unsigned long)network_game_get_random_seed());
	real fraction_random, side_random;

	/* (its Pelican's way over the island: where its line crosses the
	bounds; not yet moving, or not crossing it: no plan yet) */
	if (!bots_royale_chord(&bots_royale.box, pelican->x, pelican->y, velocity->i, velocity->j,
		&bot->path_start_x, &bot->path_start_y, &bot->path_end_x, &bot->path_end_y))
	{
		return FALSE;
	}
	fraction_random = bots_royale_unit_random(&squad_random);
	side_random = bots_royale_unit_random(&squad_random) * 2.0f - 1.0f;
	/* (the squads aboard, numbered together, spread over its shares) */
	bot->jump_fraction = bots_royale_jump_fraction(squad < 0 ? (short)0 : (short)(squad % BOTS_ROYALE_JUMP_SHARES),
		BOTS_ROYALE_JUMP_SHARES, fraction_random);
	bots_royale_landing(bot->path_start_x, bot->path_start_y, bot->path_end_x, bot->path_end_y, bot->jump_fraction,
		side_random, BOTS_ROYALE_LANDING_SPREAD, &bots_royale.box, &bot->landing_x, &bot->landing_y);
	/* (squadmates a little apart: its seat's side) */
	if (royale_squadmate_of(player_index) != NONE && player_index > royale_squadmate_of(player_index))
		bot->landing_x += BOTS_ROYALE_MATE_OFFSET;
	bot->planned = TRUE;
	return TRUE;
}

/* the jump button pressed and let go in turn (a press, not a hold) */
static unsigned long bots_royale_press(unsigned long bit)
{
	return ((game_time_get() / 4) & 1) ? bit : 0;
}

boolean bots_royale_control(long bot_index, long player_index, struct bots_royale_control *control)
{
	struct bots_royale_bot *bot = bots_royale_bot(bot_index);
	enum royale_player_state state;
	real_point3d position;

	if (!royale_active() || !bots_royale.config || !bot)
		return FALSE;
	state = royale_player_state(player_index);
	switch (state)
	{
	case ROYALE_PLAYER_ALIVE:
	case ROYALE_PLAYER_GULAG:
	case ROYALE_PLAYER_NONE:
		/* (between drops: its next jump planned afresh) */
		if (state == ROYALE_PLAYER_ALIVE)
			bot->planned = FALSE;
		return FALSE;

	case ROYALE_PLAYER_IN_PELICAN:
	{
		real_vector3d velocity;
		real progress, spot_x, spot_y;

		if (!royale_insertion_pelican_position(player_index, &position, &velocity))
			return TRUE;
		/* (Glassed's ride back: no squad's share of the opening drop's way
		over, the jump over the ride's spot) */
		if (royale_insertion_ride_spot(player_index, &spot_x, &spot_y))
		{
			real dx = spot_x - position.x, dy = spot_y - position.y;

			control->yaw = (real)atan2(dy, dx);
			control->pitch = -0.6f;
			if (dx * dx + dy * dy <= BOTS_ROYALE_RIDE_JUMP_DISTANCE * BOTS_ROYALE_RIDE_JUMP_DISTANCE)
				control->flags |= bots_royale_press(FLAG(_unit_control_jump_bit));
			return TRUE;
		}
		if (!bot->planned && !bots_royale_plan_jump(bot, player_index, &position, &velocity))
			return TRUE;
		progress = bots_royale_path_progress(bot->path_start_x, bot->path_start_y, bot->path_end_x, bot->path_end_y,
			position.x, position.y);
		control->yaw = (real)atan2(bot->landing_y - position.y, bot->landing_x - position.x);
		control->pitch = -0.6f;
		/* (at its point over the island, or the island nearly passed) */
		if (bots_royale_should_jump(progress, bot->jump_fraction,
			position.x >= bots_royale.box.minimum_x && position.x <= bots_royale.box.maximum_x &&
			position.y >= bots_royale.box.minimum_y && position.y <= bots_royale.box.maximum_y))
		{
			control->flags |= bots_royale_press(FLAG(_unit_control_jump_bit));
		}
		return TRUE;
	}

	case ROYALE_PLAYER_FALLING:
	{
		real yaw, throttle, landing_x = bot->landing_x, landing_y = bot->landing_y;
		boolean ride;

		if (!bots_royale_player_position(player_index, &position))
			return TRUE;
		/* (Glassed's ride back: for the ride's spot, steady and ahead of the
		fire already, not a refuge of its own) */
		ride = royale_insertion_ride_spot(player_index, &landing_x, &landing_y);
		if (ride)
			bot->planned = TRUE;
		else if (!bot->planned)
		{
			/* (out without a plan: where it is, ahead of the beam) */
			bot->landing_x = position.x;
			bot->landing_y = position.y;
			bot->planned = TRUE;
			landing_x = position.x;
			landing_y = position.y;
		}
		if (!ride && royale_beam_shape() == ROYALE_BEAM_RING)
		{
			/* (a ring's: on the land, the loot spot nearest it ahead of the
			fire) */
			real_point3d landing = position, refuge;

			landing.x = landing_x;
			landing.y = landing_y;
			bots_royale_refuge_point(&landing, &refuge);
			landing_x = refuge.x;
			landing_y = refuge.y;
		}
		else if (!ride)
			royale_beam_refuge(TRUE, BOTS_ROYALE_REFUGE_MARGIN, &landing_x, &landing_y);
		bots_royale_fall_steer(position.x, position.y, landing_x, landing_y, &yaw, &throttle);
		control->yaw = yaw;
		control->pitch = -0.8f;
		control->moving = throttle > 0.05f;
		control->move_yaw = yaw;
		control->throttle = throttle;
		return TRUE;
	}

	case ROYALE_PLAYER_DOWNED:
	{
		real_point3d goal;
		long mate = royale_squadmate_of(player_index);

		if (!bots_royale_player_position(player_index, &position))
			return TRUE;
		goal = position;
		/* (out of the beam first, then to its squadmate) */
		if (bots_royale_margin(&position, FALSE) < BOTS_ROYALE_FLEE_MARGIN)
			royale_beam_refuge(FALSE, BOTS_ROYALE_REFUGE_MARGIN, &goal.x, &goal.y);
		else if (mate != NONE && royale_player_state(mate) == ROYALE_PLAYER_ALIVE)
			bots_royale_player_position(mate, &goal);
		if (bots_royale_distance2d(&goal, &position) > 0.4f)
		{
			control->yaw = (real)atan2(goal.y - position.y, goal.x - position.x);
			control->moving = TRUE;
			control->move_yaw = control->yaw;
			control->throttle = 1.0f;
		}
		return TRUE;
	}

	default:
		/* (spectating, out: nothing) */
		return TRUE;
	}
}

/* ---------- play */

/* (a ring's) the loot spot nearest it well ahead of where the next surge
lands, else the one farthest ahead: always land (the land outline's corners
are sea); FALSE with no spots */
static boolean bots_royale_ring_spot(real_point3d const *position, real_point3d *point)
{
	struct royale_map_config const *config = bots_royale.config;
	short index, best = NONE, farthest = NONE;
	real best_distance = REAL_MAX, farthest_margin = -REAL_MAX;

	for (index = 0; index < config->loot_spot_count; index++)
	{
		real_point3d const *spot = &config->loot_spots[index].position;
		real margin = bots_royale_margin(spot, TRUE);
		real distance = bots_royale_distance2d(spot, position);

		if (margin > farthest_margin)
		{
			farthest_margin = margin;
			farthest = index;
		}
		if (margin >= BOTS_ROYALE_REFUGE_MARGIN && distance < best_distance)
		{
			best_distance = distance;
			best = index;
		}
	}
	if (best == NONE)
		best = farthest;
	if (best == NONE)
		return FALSE;
	*point = config->loot_spots[best].position;
	return TRUE;
}

/* the point the beam's rule sends it to: the loot spot nearest it well
ahead of where the front stops (a place the paths reach), else straight in
(a ring's: always a loot spot, bots_royale_ring_spot) */
static void bots_royale_refuge_point(real_point3d const *position, real_point3d *point)
{
	struct royale_map_config const *config = bots_royale.config;
	short index, best = NONE;
	real best_distance = REAL_MAX;
	real_point3d straight = *position;

	if (royale_beam_shape() == ROYALE_BEAM_RING && bots_royale_ring_spot(position, point))
		return;

	for (index = 0; index < config->loot_spot_count; index++)
	{
		real_point3d const *spot = &config->loot_spots[index].position;
		real distance;

		if (bots_royale_margin(spot, TRUE) < BOTS_ROYALE_REFUGE_MARGIN)
			continue;
		distance = bots_royale_distance2d(spot, position);
		if (distance < best_distance)
		{
			best_distance = distance;
			best = index;
		}
	}
	royale_beam_refuge(TRUE, BOTS_ROYALE_REFUGE_MARGIN, &straight.x, &straight.y);
	/* (a spot no further than half again the straight way in) */
	if (best != NONE && best_distance < 1.5f * bots_royale_distance2d(position, &straight) + 10.0f)
	{
		*point = config->loot_spots[best].position;
		return;
	}
	*point = straight;
}

/* (a Glassed ring's) the loot spot a bot runs to, of those it has not given
up: the nearest well past where the next surge lands, else one of the few
farthest ahead of the front, shared out by bot, else the one farthest ahead;
every spot ahead of the front given up, all are taken back. NONE with no
spots */
static short bots_royale_ring_pick(struct bots_royale_bot *bot, long bot_index, real_point3d const *position)
{
	struct royale_map_config const *config = bots_royale.config;
	short index, best, farthest, ahead[BOTS_ROYALE_RING_SHARE];
	real best_distance, farthest_margin, ahead_margin[BOTS_ROYALE_RING_SHARE];
	short ahead_count, candidates;
	short pass;

	for (pass = 0; pass < 2; pass++)
	{
		best = NONE;
		farthest = NONE;
		best_distance = REAL_MAX;
		farthest_margin = -REAL_MAX;
		ahead_count = 0;
		candidates = 0;
		for (index = 0; index < config->loot_spot_count; index++)
		{
			real_point3d const *spot = &config->loot_spots[index].position;
			real margin = bots_royale_margin(spot, TRUE);
			boolean candidate = margin >= BOTS_ROYALE_REFUGE_MARGIN || bots_royale_margin(spot, FALSE) > 0.0f;
			short place;

			if (candidate)
				candidates++;
			if (bot->dropped[index >> 3] & (1 << (index & 7)))
				continue;
			if (margin > farthest_margin)
			{
				farthest_margin = margin;
				farthest = index;
			}
			if (margin >= BOTS_ROYALE_REFUGE_MARGIN)
			{
				real distance = bots_royale_distance2d(spot, position);

				if (distance < best_distance)
				{
					best_distance = distance;
					best = index;
				}
			}
			if (!candidate)
				continue;
			/* (the few farthest ahead, in order) */
			for (place = ahead_count; place > 0 && ahead_margin[place - 1] < margin; place--)
			{
				if (place < BOTS_ROYALE_RING_SHARE)
				{
					ahead[place] = ahead[place - 1];
					ahead_margin[place] = ahead_margin[place - 1];
				}
			}
			if (place < BOTS_ROYALE_RING_SHARE)
			{
				ahead[place] = index;
				ahead_margin[place] = margin;
				if (ahead_count < BOTS_ROYALE_RING_SHARE)
					ahead_count++;
			}
		}
		if (best != NONE)
			return best;
		if (ahead_count > 0)
			return ahead[bot_index % ahead_count];
		if (!candidates || !bot->dropped_count)
			return farthest;
		/* (every candidate given up: all taken back) */
		csmemset(bot->dropped, 0, sizeof(bot->dropped));
		bot->dropped_count = 0;
	}
	return farthest;
}

/* (a Glassed ring's) the loot spot a bot running from the fire runs to: the
one it runs to already, given up for the next (bots_royale_ring_pick) when
it has not got nearer to it in a while, or it stands in the sea, short of it */
static boolean bots_royale_ring_flee(struct bots_royale_bot *bot, long bot_index, long player_index,
	real_point3d const *position, real_point3d *point)
{
	struct royale_map_config const *config = bots_royale.config;
	long now = royale_match_time();
	long second = royale_seconds_to_ticks(1.0f);
	short spot;

	/* (the spots given up taken back once the fire has reached where the
	surge then next landed) */
	if (bot->dropped_count && royale_beam_front() >= bot->dropped_target)
	{
		csmemset(bot->dropped, 0, sizeof(bot->dropped));
		bot->dropped_count = 0;
	}
	spot = bots_royale_ring_pick(bot, bot_index, position);
	if (spot == NONE)
		return FALSE;
	if (spot == bot->refuge_spot && now - bot->refuge_seen <= second)
	{
		real distance = bots_royale_distance2d(&config->loot_spots[spot].position, position);
		long held = now - bot->refuge_tick;
		boolean water = position->z < 0.0f && held >= royale_seconds_to_ticks(BOTS_ROYALE_RING_WATER_SECONDS);
		boolean slow = held >= royale_seconds_to_ticks(BOTS_ROYALE_RING_PROGRESS_SECONDS) &&
			bot->refuge_distance - distance < BOTS_ROYALE_RING_PROGRESS;

		if (distance <= BOTS_ROYALE_ROAM_REACHED)
		{
			/* (there) */
			bot->refuge_tick = now;
			bot->refuge_distance = distance;
		}
		else if (water || slow)
		{
			platform_log("royale bots: player %ld gives up loot spot %d at (%.1f, %.1f, %.1f), %s, %.1f from it, "
				"match tick %ld", bots_royale_slot(player_index), (int)spot, position->x, position->y, position->z,
				water ? "in the sea" : "no nearer", distance, now);
			bot->dropped[spot >> 3] |= (unsigned char)(1 << (spot & 7));
			bot->dropped_count++;
			bot->dropped_target = royale_beam_target();
			spot = bots_royale_ring_pick(bot, bot_index, position);
			if (spot == NONE)
				return FALSE;
			bot->refuge_spot = NONE;
		}
		else if (held >= royale_seconds_to_ticks(BOTS_ROYALE_RING_PROGRESS_SECONDS))
		{
			bot->refuge_tick = now;
			bot->refuge_distance = distance;
		}
	}
	if (spot != bot->refuge_spot || now - bot->refuge_seen > second)
	{
		bot->refuge_spot = spot;
		bot->refuge_tick = now;
		bot->refuge_distance = bots_royale_distance2d(&config->loot_spots[spot].position, position);
	}
	bot->refuge_seen = now;
	*point = config->loot_spots[spot].position;
	return TRUE;
}

void bots_royale_goal(long bot_index, long player_index, real_point3d const *position, boolean fighting,
	long ticks_since_enemy, struct bots_royale_goal *goal)
{
	struct bots_royale_view view;
	long mate;
	real_point3d mate_position;
	boolean mate_found;
	long ticks_to_move;
	real_point3d refuge;
	real_point3d beacon;
	boolean have_refuge = FALSE;
	struct bots_royale_bot *bot = bots_royale_bot(bot_index);

	csmemset(goal, 0, sizeof(*goal));
	goal->decision = _bots_royale_decide_default;
	if (!royale_active() || !bots_royale.config || !bot)
		return;
	beacon = *position;
	csmemset(&view, 0, sizeof(view));
	view.in_gulag = royale_player_state(player_index) == ROYALE_PLAYER_GULAG;
	view.margin_now = bots_royale_margin(position, FALSE);
	view.margin_target = bots_royale_margin(position, TRUE);
	ticks_to_move = royale_beam_ticks_to_move();
	view.beam_moving = royale_beam_side() >= 0 && ticks_to_move <= 0;
	view.seconds_to_move = bots_royale_seconds(ticks_to_move);
	/* (a ring's surge outruns a bot: in as early as its run from here to the
	refuge it would run to takes) */
	if (royale_beam_shape() == ROYALE_BEAM_RING && view.margin_target < BOTS_ROYALE_MOVE_IN_MARGIN)
	{
		short spot = bots_royale_ring_pick(bot, bot_index, position);

		if (spot != NONE)
			refuge = bots_royale.config->loot_spots[spot].position;
		else
			bots_royale_refuge_point(position, &refuge);
		have_refuge = TRUE;
		view.move_in_seconds = bots_royale_ring_move_in_seconds(bots_royale_distance2d(position, &refuge));
	}
	mate = royale_squadmate_of(player_index);
	mate_found = mate != NONE && bots_royale_player_position(mate, &mate_position);
	if (mate_found)
	{
		enum royale_player_state mate_state = royale_player_state(mate);

		view.mate_standing = mate_state == ROYALE_PLAYER_ALIVE;
		view.mate_downed = mate_state == ROYALE_PLAYER_DOWNED;
		view.mate_distance = bots_royale_distance2d(&mate_position, position);
		view.mate_margin_now = bots_royale_margin(&mate_position, FALSE);
	}
	view.fighting = fighting;
	view.seconds_since_enemy = bots_royale_seconds(ticks_since_enemy);
	/* (Glassed's beacons: for any squadmate out, bot or person) */
	if (royale_beacon_may_call(player_index))
	{
		short index;
		real best = REAL_MAX;

		view.mate_out = TRUE;
		for (index = 0; index < royale_glassed_beacon_count(); index++)
		{
			real_point3d point;
			real margin;
			real distance;

			if (!royale_beacon_lit(index) || !royale_glassed_beacon(index, &point))
				continue;
			margin = bots_royale_margin(&point, FALSE);
			distance = bots_royale_distance2d(&point, position);
			if (margin < BOTS_ROYALE_FLEE_MARGIN || distance >= best)
				continue;
			best = distance;
			beacon = point;
			view.beacon_lit = TRUE;
			view.beacon_margin_now = margin;
		}
	}
	goal->decision = bots_royale_decide(&view);
	goal->in_fight = bots_royale_decision_in_fight(goal->decision);
	if (view.mate_out || bot->beacon_told)
	{
		char const *told = !view.mate_out ? NULL :
			goal->decision == _bots_royale_decide_beacon ? "goes to call at a beacon" :
			!view.beacon_lit ? "no lit beacon clear of the fire" :
			view.fighting ? "fighting" :
			view.seconds_since_enemy < BOTS_ROYALE_REVIVE_CALM_SECONDS ? "not calm" : "another rule first";

		if (told != bot->beacon_told)
		{
			bot->beacon_told = told;
			platform_log("royale bots: player %ld, its mate out: %s (decision %d), at %.1fs",
				bots_royale_slot(player_index), told ? told : "no longer", (int)goal->decision,
				bots_royale_seconds(royale_match_time()));
		}
	}
	switch (goal->decision)
	{
	case _bots_royale_decide_flee_beam:
	case _bots_royale_decide_move_in:
		/* (a ring's: a spot it cannot reach given up for another) */
		if (royale_beam_shape() == ROYALE_BEAM_RING &&
			bots_royale_ring_flee(bot, bot_index, player_index, position, &goal->point))
		{
			break;
		}
		if (have_refuge)
			goal->point = refuge;
		else
			bots_royale_refuge_point(position, &goal->point);
		break;
	case _bots_royale_decide_revive:
	{
		real distance = view.mate_distance;

		goal->point = mate_position;
		goal->direct = distance < 2.5f;
		goal->hold_action = distance <= ROYALE_REVIVE_RADIUS + 0.3f;
		break;
	}
	case _bots_royale_decide_beacon:
	{
		real distance = bots_royale_distance2d(&beacon, position);

		goal->point = beacon;
		goal->direct = distance < 2.5f;
		goal->hold_action = distance <= ROYALE_BEACON_REACH - 0.5f;
		break;
	}
	case _bots_royale_decide_regroup:
		goal->point = mate_position;
		break;
	case _bots_royale_decide_gulag:
	{
		long opponent = royale_gulag_opponent(player_index);

		/* (no opponent yet: it waits where it is, not roaming off to the
		island's loot) */
		if (opponent == NONE || !bots_royale_player_position(opponent, &goal->point))
			goal->point = *position;
		break;
	}
	default:
		break;
	}
}

boolean bots_royale_roam(long bot_index, real_point3d const *position, real_point3d *point)
{
	struct bots_royale_bot *bot = bots_royale_bot(bot_index);
	struct royale_map_config const *config = bots_royale.config;
	short tries, best = NONE;
	real best_score = REAL_MAX;

	if (!royale_active() || !config || !bot || config->loot_spot_count <= 0)
		return FALSE;
	/* (of eight spots drawn, the nearest well ahead of the beam's stop and
	not where it stands) */
	for (tries = 0; tries < 8; tries++)
	{
		short index = (short)((bots_royale_unit_random(&bot->random) * (real)config->loot_spot_count));
		real_point3d const *spot;
		real distance;

		if (index >= config->loot_spot_count)
			index = (short)(config->loot_spot_count - 1);
		spot = &config->loot_spots[index].position;
		distance = bots_royale_distance2d(spot, position);
		if (index == bot->roam_spot || distance < BOTS_ROYALE_ROAM_REACHED ||
			bots_royale_margin(spot, TRUE) < BOTS_ROYALE_REFUGE_MARGIN)
		{
			continue;
		}
		if (distance < best_score)
		{
			best_score = distance;
			best = index;
		}
	}
	if (best == NONE)
		return FALSE;
	bot->roam_spot = best;
	*point = config->loot_spots[best].position;
	return TRUE;
}

boolean bots_royale_is_enemy(long player_index, long other_index)
{
	enum royale_player_state state, other_state;
	short squad;

	if (player_index == other_index || other_index == NONE)
		return FALSE;
	state = royale_player_state(player_index);
	other_state = royale_player_state(other_index);
	/* (the gulag: its opponent only) */
	if (state == ROYALE_PLAYER_GULAG)
	{
		long opponent = royale_gulag_opponent(player_index);

		return opponent != NONE && DATUM_INDEX_TO_ABSOLUTE_INDEX(opponent) == DATUM_INDEX_TO_ABSOLUTE_INDEX(other_index);
	}
	if (state != ROYALE_PLAYER_ALIVE)
		return FALSE;
	squad = royale_squad_of(player_index);
	if (squad != NONE && squad == royale_squad_of(other_index))
		return FALSE;
	/* (another squad's, on the island: standing, or down and to finish) */
	return other_state == ROYALE_PLAYER_ALIVE || other_state == ROYALE_PLAYER_DOWNED;
}

short bots_royale_item_value(long object_index)
{
	struct object_datum *object;
	short tier, kind;

	if (!royale_active())
		return 0;
	object = (struct object_datum *)object_try_and_get_and_verify_type(object_index,
		_object_mask_weapon | _object_mask_equipment);
	if (!object)
		return 0;
	tier = royale_loot_item_tier(object_index);
	for (kind = 0; kind < bots_royale.tier_kind_count; kind++)
	{
		if (bots_royale.tier_definitions[kind] == object->definition_index)
		{
			if (tier == NONE)
				tier = bots_royale.tier_values[kind];
			break;
		}
	}
	if (tier != NONE && kind == bots_royale.tier_kind_count && kind < BOTS_ROYALE_TIER_KINDS)
	{
		bots_royale.tier_definitions[kind] = object->definition_index;
		bots_royale.tier_values[kind] = tier;
		bots_royale.tier_kind_count++;
	}
	return bots_royale_tier_value(tier);
}

long bots_royale_find_pickup(long player_index, real_point3d const *position, real body, boolean fighting)
{
	struct object_iterator iterator;
	long best_index = NONE;
	real best_distance = fighting ? 8.0f : BOTS_ROYALE_PICKUP_DISTANCE;

	if (!royale_active() || !bots_royale.config)
		return NONE;
	object_iterator_new(&iterator, _object_mask_equipment, 0);
	while (object_iterator_next(&iterator))
	{
		struct object_datum *object = object_get(iterator.index);
		char const *name = tag_get_name(object->definition_index);
		real distance;

		if (object->object.parent_object_index != NONE || !name ||
			!TEST_FLAG(object->object.flags, _object_connected_to_map_bit))
		{
			continue;
		}
		/* (health only hurt; the power-ups, camouflage and the overshield,
		always; nothing else: grenades are walked over) */
		if (strstr(name, "health"))
		{
			if (body >= 0.75f)
				continue;
		}
		else if (!strstr(name, "camo") && !strstr(name, "shield"))
			continue;
		if (!bots_royale_item_allowed(player_index, &object->object.position))
			continue;
		distance = bots_royale_distance2d(&object->object.position, position);
		if (distance < best_distance)
		{
			best_distance = distance;
			best_index = iterator.index;
		}
	}
	return best_index;
}

boolean bots_royale_item_allowed(long player_index, real_point3d const *point)
{
	struct royale_bounds const *arena;

	if (!royale_active() || !bots_royale.config)
		return TRUE;
	if (royale_player_state(player_index) != ROYALE_PLAYER_GULAG)
		return bots_royale_point_safe(point);
	arena = &bots_royale.config->gulag.bounds;
	if (!(point->x >= arena->minimum.x && point->x <= arena->maximum.x && point->y >= arena->minimum.y &&
		point->y <= arena->maximum.y))
	{
		return FALSE;
	}
	/* (Glassed's gulag is indoors: the roof's loot over it is not its floor's) */
	return !royale_glassed() || (point->z >= arena->minimum.z && point->z <= arena->maximum.z);
}

boolean bots_royale_point_safe(real_point3d const *point)
{
	if (!royale_active() || !bots_royale.config)
		return TRUE;
	return bots_royale_margin(point, FALSE) >= BOTS_ROYALE_FLEE_MARGIN + 2.0f &&
		bots_royale_margin(point, TRUE) >= 0.0f;
}

/* (royale.h) no config, no tally */
void royale_bots_reset(void)
{
	royale_bots_start(NULL);
}
