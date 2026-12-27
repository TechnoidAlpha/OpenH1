/*
ROYALE_GULAG.C

Royale's gulag (royale_gulag.h): a player's first death for good, while the
phase has the gulag open (insertion and play; it closes for the endgame, a
Glassed game's at its third surge instead),
sends them to a 1v1 arena inside the map's own structure BSP (the engine
holds one BSP at a time, so the arena is a walled spot of the exterior, given
by the map config's gulag block). Gulag players fight in pairs in the order
they arrived, a pistol each and no grenades; the first kill wins, the winner
redeploys (royale_insertion_redeploy; a Glassed game's in play rides back by
Pelican, royale_insertion_ride) and the loser is eliminated. Waiting
players watch the fight.

The line and the pairing (royale_gulag_queue_*) are pure simulation: driven
only by the deaths core reports and the tick, in the order core reports
them, they come out the same on every machine and every run. Only the host
acts on objects (spawns, weapons, the arena's walls), as gun_game.c does:
objects go to clients through the network.
*/

#include "cseries.h"
#include "cseries/errors.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "game/players.h"
#include "interface/hud_messaging.h"
#include "items/weapons.h"
#include "items/weapon_definitions.h"
#include "networking/network_game_globals.h"
#include "objects/objects.h"
#include "rasterizer/rasterizer.h"
#include "render/render.h"
#include "text/draw_string.h"
#include "text/font_group.h"
#include "text/unicode.h"
#include "tag_files/tag_groups.h"
#include "units/units.h"
#include "glassed_events.h"
#include "royale.h"
#include "royale_beam.h"
#include "royale_gulag.h"
#include "royale_hud.h"
#include "royale_insertion.h"

#include <stdlib.h>

void platform_log(char const *format, ...);

/* ---- the line and the arena (pure: tools/harness/tests/test_royale_gulag_queue.py) */

void royale_gulag_queue_reset(
	struct royale_gulag_queue *queue)
{
	short index;

	for (index = 0; index < ROYALE_MAXIMUM_PLAYERS; index++)
	{
		queue->waiting[index] = NONE;
		queue->used[index] = FALSE;
		queue->squad[index] = 0xFF;
		queue->wait_end[index] = ROYALE_GULAG_NO_END;
		queue->wait_limit[index] = _royale_gulag_limit_long;
	}
	queue->waiting_count = 0;
	queue->fighter[0] = NONE;
	queue->fighter[1] = NONE;
	queue->fight_ticks = 0;
	queue->alone_ticks = 0;
}

boolean royale_gulag_queue_enter(
	struct royale_gulag_queue *queue,
	long player_index,
	boolean open)
{
	long slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);

	if (!open || player_index == NONE || !VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS) || queue->used[slot] ||
		queue->waiting_count >= ROYALE_MAXIMUM_PLAYERS)
	{
		return FALSE;
	}
	queue->used[slot] = TRUE;
	queue->wait_end[slot] = ROYALE_GULAG_NO_END;
	queue->waiting[queue->waiting_count++] = player_index;
	return TRUE;
}

/* the line's first, out of it */
static long royale_gulag_queue_pop(
	struct royale_gulag_queue *queue)
{
	long player_index = queue->waiting[0];
	short index;

	for (index = 1; index < queue->waiting_count; index++)
		queue->waiting[index - 1] = queue->waiting[index];
	queue->waiting[--queue->waiting_count] = NONE;
	return player_index;
}

/* the line's player at a place, out of it */
static long royale_gulag_queue_take(
	struct royale_gulag_queue *queue,
	short place)
{
	long player_index = queue->waiting[place];
	short index;

	for (index = place + 1; index < queue->waiting_count; index++)
		queue->waiting[index - 1] = queue->waiting[index];
	queue->waiting[--queue->waiting_count] = NONE;
	return player_index;
}

/* the place of the line's first one's opponent: the first after them who
is not their squadmate (with no squads, the second), NONE if none (they are
alone) */
static short royale_gulag_queue_opponent_place(
	struct royale_gulag_queue const *queue)
{
	byte squad;
	short index;

	if (queue->waiting_count < 2)
		return NONE;
	squad = queue->squad[DATUM_INDEX_TO_ABSOLUTE_INDEX(queue->waiting[0])];
	for (index = 1; index < queue->waiting_count; index++)
	{
		if (squad == 0xFF || queue->squad[DATUM_INDEX_TO_ABSOLUTE_INDEX(queue->waiting[index])] != squad)
			return index;
	}
	return NONE;
}

void royale_gulag_queue_plan(
	struct royale_gulag_queue const *queue,
	short *fights_before)
{
	short place;
	short other;
	short fights = 0;

	for (place = 0; place < ROYALE_MAXIMUM_PLAYERS; place++)
		fights_before[place] = NONE;
	for (place = 0; place < queue->waiting_count; place++)
	{
		byte squad;

		if (fights_before[place] != NONE)
			continue;
		squad = queue->squad[DATUM_INDEX_TO_ABSOLUTE_INDEX(queue->waiting[place])];
		for (other = place + 1; other < queue->waiting_count; other++)
		{
			if (fights_before[other] == NONE &&
				(squad == 0xFF || queue->squad[DATUM_INDEX_TO_ABSOLUTE_INDEX(queue->waiting[other])] != squad))
			{
				fights_before[place] = fights_before[other] = fights++;
				break;
			}
		}
	}
}

void royale_gulag_wait_limits(
	struct royale_glassed_config const *glassed,
	short surges_started,
	boolean closed,
	real *longest,
	real *empty)
{
	short surge = MAX(surges_started, 0);

	*longest = ROYALE_GULAG_WAIT_SECONDS;
	*empty = ROYALE_GULAG_ALONE_SECONDS;
	/* (the island file's lists, by the surges started; the last holds) */
	if (glassed && glassed->gulag_wait_count > 0)
		*longest = glassed->gulag_wait_seconds[MIN(surge, glassed->gulag_wait_count - 1)];
	if (glassed && glassed->gulag_alone_count > 0)
		*empty = glassed->gulag_alone_seconds[MIN(surge, glassed->gulag_alone_count - 1)];
	if (closed)
	{
		*longest = *empty = glassed && glassed->gulag_closed_wait_seconds > 0.0f ?
			glassed->gulag_closed_wait_seconds : ROYALE_GULAG_CLOSED_WAIT_SECONDS;
	}
}

/* (Glassed's) each one in line's end brought nearer: by the longest wait, and
while there is no fight on or to start, by the empty gulag's. This tick is the
first of the wait, as in Royale's count */
static void royale_gulag_queue_clock(
	struct royale_gulag_queue *queue,
	struct royale_gulag_clocks const *clocks)
{
	boolean empty = queue->fighter[0] == NONE && royale_gulag_queue_opponent_place(queue) == NONE;
	long from = clocks->now - 1;
	short place;

	for (place = 0; place < queue->waiting_count; place++)
	{
		long slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(queue->waiting[place]);
		long *end = &queue->wait_end[slot];
		long was = *end;

		*end = MIN(*end, from + clocks->longest);
		if (*end != was)
			queue->wait_limit[slot] = clocks->closed ? _royale_gulag_limit_closed : _royale_gulag_limit_long;
		was = *end;
		if (empty)
			*end = MIN(*end, from + clocks->empty);
		if (*end != was)
			queue->wait_limit[slot] = clocks->closed ? _royale_gulag_limit_closed : _royale_gulag_limit_empty;
	}
}

/* (Glassed's) the first in line with nobody to fight whose end has come goes
back */
static void royale_gulag_queue_let_out(
	struct royale_gulag_queue *queue,
	long now,
	struct royale_gulag_event *event)
{
	short fights_before[ROYALE_MAXIMUM_PLAYERS];
	short place;

	royale_gulag_queue_plan(queue, fights_before);
	for (place = 0; place < queue->waiting_count; place++)
	{
		if (fights_before[place] == NONE &&
			queue->wait_end[DATUM_INDEX_TO_ABSOLUTE_INDEX(queue->waiting[place])] <= now)
		{
			event->type = ROYALE_GULAG_EVENT_WIN_BY_DEFAULT;
			event->player[0] = royale_gulag_queue_take(queue, place);
			return;
		}
	}
}

void royale_gulag_queue_step(
	struct royale_gulag_queue *queue,
	long alone_limit_ticks,
	long fight_limit_ticks,
	struct royale_gulag_clocks const *clocks,
	struct royale_gulag_event *event)
{
	short opponent = royale_gulag_queue_opponent_place(queue);

	event->type = ROYALE_GULAG_EVENT_NONE;
	event->player[0] = NONE;
	event->player[1] = NONE;
	if (clocks)
		royale_gulag_queue_clock(queue, clocks);
	if (queue->fighter[0] != NONE)
	{
		queue->alone_ticks = 0;
		if (++queue->fight_ticks >= fight_limit_ticks && fight_limit_ticks > 0)
		{
			event->type = ROYALE_GULAG_EVENT_TIME_UP;
			event->player[0] = queue->fighter[0];
			event->player[1] = queue->fighter[1];
			queue->fighter[0] = NONE;
			queue->fighter[1] = NONE;
			queue->fight_ticks = 0;
		}
	}
	else if (opponent != NONE)
	{
		/* (the two who came first, first on side 0; in Glassed the second the
		first after them who is not their squadmate) */
		queue->fighter[1] = royale_gulag_queue_take(queue, opponent);
		queue->fighter[0] = royale_gulag_queue_pop(queue);
		queue->fight_ticks = 0;
		queue->alone_ticks = 0;
		event->type = ROYALE_GULAG_EVENT_FIGHT;
		event->player[0] = queue->fighter[0];
		event->player[1] = queue->fighter[1];
	}
	/* (alone in line: no one there, in Glassed, but their squadmate) */
	else if (queue->waiting_count >= 1)
	{
		/* (Royale's: one clock, the first's) */
		if (!clocks)
		{
			if (++queue->alone_ticks >= alone_limit_ticks)
			{
				event->type = ROYALE_GULAG_EVENT_WIN_BY_DEFAULT;
				event->player[0] = royale_gulag_queue_pop(queue);
				queue->alone_ticks = 0;
			}
		}
	}
	else
	{
		queue->alone_ticks = 0;
	}
	/* (Glassed's: nothing else this tick, so one whose time has come goes) */
	if (clocks && event->type == ROYALE_GULAG_EVENT_NONE)
		royale_gulag_queue_let_out(queue, clocks->now, event);
}

short royale_gulag_queue_side(
	struct royale_gulag_queue const *queue,
	long player_index)
{
	if (player_index == NONE)
		return NONE;
	if (queue->fighter[0] == player_index)
		return 0;
	if (queue->fighter[1] == player_index)
		return 1;
	return NONE;
}

long royale_gulag_queue_opponent(
	struct royale_gulag_queue const *queue,
	long player_index)
{
	short side = royale_gulag_queue_side(queue, player_index);

	return side == NONE ? NONE : queue->fighter[1 - side];
}

short royale_gulag_queue_place(
	struct royale_gulag_queue const *queue,
	long player_index)
{
	short index;

	for (index = 0; player_index != NONE && index < queue->waiting_count; index++)
	{
		if (queue->waiting[index] == player_index)
			return index;
	}
	return NONE;
}

long royale_gulag_queue_fighter_died(
	struct royale_gulag_queue *queue,
	long player_index)
{
	long winner = royale_gulag_queue_opponent(queue, player_index);

	if (winner == NONE)
		return NONE;
	queue->fighter[0] = NONE;
	queue->fighter[1] = NONE;
	queue->fight_ticks = 0;
	return winner;
}

long royale_gulag_queue_leave(
	struct royale_gulag_queue *queue,
	long player_index)
{
	short place = royale_gulag_queue_place(queue, player_index);
	short index;

	if (place != NONE)
	{
		for (index = place + 1; index < queue->waiting_count; index++)
			queue->waiting[index - 1] = queue->waiting[index];
		queue->waiting[--queue->waiting_count] = NONE;
		queue->alone_ticks = 0;
		return NONE;
	}
	return royale_gulag_queue_fighter_died(queue, player_index);
}

/* a player as a byte: their absolute index, 0xFF for none */
static byte royale_gulag_queue_slot_byte(
	long player_index)
{
	long slot = player_index == NONE ? NONE : DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);

	return VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS) ? (byte)slot : 0xFF;
}

long royale_gulag_queue_write(
	struct royale_gulag_queue const *queue,
	long now,
	byte *buffer,
	long size)
{
	unsigned long start = (unsigned long)(queue->fighter[0] != NONE ? now - queue->fight_ticks : 0);
	short index;

	if (size < 3 + queue->waiting_count + 4)
		return 0;
	*buffer++ = (byte)queue->waiting_count;
	for (index = 0; index < queue->waiting_count; index++)
		*buffer++ = royale_gulag_queue_slot_byte(queue->waiting[index]);
	*buffer++ = royale_gulag_queue_slot_byte(queue->fighter[0]);
	*buffer++ = royale_gulag_queue_slot_byte(queue->fighter[1]);
	buffer[0] = (byte)(start & 0xFF);
	buffer[1] = (byte)((start >> 8) & 0xFF);
	buffer[2] = (byte)((start >> 16) & 0xFF);
	buffer[3] = (byte)((start >> 24) & 0xFF);
	return 3 + queue->waiting_count + 4;
}

long royale_gulag_queue_read(
	byte const *buffer,
	long size,
	long (*player_of_slot)(long slot),
	struct royale_gulag_queue *queue,
	long *fight_start)
{
	short count;
	short index;
	short side;
	unsigned long start;

	if (size < 1)
		return NONE;
	count = buffer[0];
	if (count > ROYALE_MAXIMUM_PLAYERS || size < 3 + count + 4)
		return NONE;
	royale_gulag_queue_reset(queue);
	for (index = 0; index < count; index++)
	{
		byte slot = buffer[1 + index];
		long player_index;

		if (slot >= ROYALE_MAXIMUM_PLAYERS)
			return NONE;
		player_index = player_of_slot(slot);
		if (player_index != NONE)
			queue->waiting[queue->waiting_count++] = player_index;
	}
	for (side = 0; side < 2; side++)
	{
		byte slot = buffer[1 + count + side];

		if (slot != 0xFF && slot >= ROYALE_MAXIMUM_PLAYERS)
			return NONE;
		queue->fighter[side] = slot == 0xFF ? NONE : player_of_slot(slot);
	}
	/* (a fight is two, or none) */
	if ((queue->fighter[0] == NONE) != (queue->fighter[1] == NONE))
		queue->fighter[0] = queue->fighter[1] = NONE;
	start = (unsigned long)buffer[3 + count] | ((unsigned long)buffer[4 + count] << 8) |
		((unsigned long)buffer[5 + count] << 16) | ((unsigned long)buffer[6 + count] << 24);
	*fight_start = (long)(start & 0x7FFFFFFFUL);
	return 3 + count + 4;
}

short royale_gulag_waits_note(
	struct royale_gulag_queue const *queue,
	struct royale_gulag_waits *waits)
{
	short fights_before[ROYALE_MAXIMUM_PLAYERS];
	short place;
	short found = 0;

	csmemset(waits, 0, sizeof(*waits));
	royale_gulag_queue_plan(queue, fights_before);
	for (place = 0; place < queue->waiting_count; place++)
	{
		long end = queue->wait_end[DATUM_INDEX_TO_ABSOLUTE_INDEX(queue->waiting[place])];

		if (fights_before[place] != NONE || end == ROYALE_GULAG_NO_END)
			continue;
		if (found < ROYALE_GULAG_MAXIMUM_WAITS)
		{
			waits->player[found] = queue->waiting[place];
			waits->end[found] = end;
			waits->count++;
		}
		found++;
	}
	return found;
}

long royale_gulag_waits_write(
	struct royale_gulag_waits const *waits,
	byte *buffer,
	long size)
{
	short index;

	if (size < 1 + 5 * waits->count)
		return 0;
	*buffer++ = (byte)waits->count;
	for (index = 0; index < waits->count; index++)
	{
		unsigned long end = (unsigned long)waits->end[index];

		*buffer++ = royale_gulag_queue_slot_byte(waits->player[index]);
		*buffer++ = (byte)(end & 0xFF);
		*buffer++ = (byte)((end >> 8) & 0xFF);
		*buffer++ = (byte)((end >> 16) & 0xFF);
		*buffer++ = (byte)((end >> 24) & 0xFF);
	}
	return 1 + 5 * waits->count;
}

long royale_gulag_waits_read(
	byte const *buffer,
	long size,
	long (*player_of_slot)(long slot),
	struct royale_gulag_waits *waits)
{
	short count;
	short index;

	if (size < 1)
		return NONE;
	count = buffer[0];
	if (count > ROYALE_GULAG_MAXIMUM_WAITS || size < 1 + 5 * count)
		return NONE;
	csmemset(waits, 0, sizeof(*waits));
	for (index = 0; index < count; index++)
	{
		byte const *at = buffer + 1 + 5 * index;
		unsigned long end = (unsigned long)at[1] | ((unsigned long)at[2] << 8) | ((unsigned long)at[3] << 16) |
			((unsigned long)at[4] << 24);
		long player_index;

		if (at[0] >= ROYALE_MAXIMUM_PLAYERS)
			return NONE;
		player_index = player_of_slot(at[0]);
		if (player_index == NONE)
			continue;
		waits->player[waits->count] = player_index;
		waits->end[waits->count] = (long)(end & 0x7FFFFFFFUL);
		waits->count++;
	}
	return 1 + 5 * count;
}

/* ---- the game's side */

/* a fighter this far past the arena's bounds goes back to their spawn */
#define ROYALE_GULAG_BOUNDS_SLACK 0.25f

/* (debug) HALO_ROYALE_GULAG_KILL's most kills, and latest match second */
#define ROYALE_GULAG_MAXIMUM_TEST_KILLS 16
#define ROYALE_GULAG_TEST_MAXIMUM_SECOND 86400

struct royale_gulag_test_kill
{
	long second; /* the match second */
	long slot; /* the player's */
};

static char const *const royale_gulag_limit_names[] = { "long", "empty", "closed" };

static struct
{
	struct royale_gulag_queue queue;
	struct royale_gulag_arena arena;
	boolean have_arena;
	/* (by absolute index, the host's) a default win's player: spawned in the
	arena to have a unit, then redeployed (at once, in the host's
	postspawn: a client never sees that unit in the arena) */
	boolean redeploy_on_spawn[ROYALE_MAXIMUM_PLAYERS];
	/* (by absolute index, the host's) that player's body made this tick */
	boolean redeployed[ROYALE_MAXIMUM_PLAYERS];
	/* a client's: the fight's start (match time), and the host's line read
	but not yet taken (royale_gulag_take_network_state) */
	long fight_start;
	struct royale_gulag_queue received;
	long received_fight_start;
	boolean have_received;
	/* (Glassed's) who waits with nobody to fight and until when: the host's
	own, a client's from the host; a client's read and not yet taken; and the
	host's word of a third, said once */
	struct royale_gulag_waits waits;
	struct royale_gulag_waits received_waits;
	boolean third_wait_told;
	/* (by absolute index) each fighter's unit turned the arena's way */
	long faced_unit[ROYALE_MAXIMUM_PLAYERS];
	/* each side's unit given the kit (the host's) */
	long armed_unit[2];
	/* (debug) the match second the host kills its first local player, and
	again 3 s later (HALO_ROYALE_GULAG_KILL_LOCAL: a test's way into the
	gulag), 0 for never */
	long debug_kill_ticks;
	/* (debug) the match second the host kills its first local player and one
	living player of another squad at once, so the two meet in the gulag
	(HALO_ROYALE_GULAG_DUEL: a hand player's way to a fight where a death is
	not a down first), 0 for never */
	long debug_duel_ticks;
	/* (debug) the players the host kills, each at its match second
	(HALO_ROYALE_GULAG_KILL) */
	struct royale_gulag_test_kill debug_kills[ROYALE_GULAG_MAXIMUM_TEST_KILLS];
	short debug_kill_count;
} royale_gulag;

static void royale_gulag_arm_fighters(void);
static void royale_gulag_face_fighters(void);
static long royale_gulag_player_of_slot(long slot);
static void royale_gulag_check_redeployed(void);

/* whole digits at the cursor, no more than the most: FALSE for none or more */
static boolean royale_gulag_test_number(
	char const **cursor,
	long most,
	long *number)
{
	long read = 0;
	short digits = 0;

	while (**cursor >= '0' && **cursor <= '9' && digits < 9)
	{
		read = read * 10 + (**cursor - '0');
		(*cursor)++;
		digits++;
	}
	*number = read;
	return digits > 0 && read <= most;
}

/* (a test's: HALO_ROYALE_GULAG_KILL) "<second>:<slot>[,<second>:<slot>...]"
read strictly: each part whole digits and no more than its limit, at most
ROYALE_GULAG_MAXIMUM_TEST_KILLS kills. How many; 0 for anything else */
static short royale_gulag_test_kills_parse(
	char const *value,
	struct royale_gulag_test_kill *kills)
{
	char const *cursor = value;
	short count = 0;

	for (;;)
	{
		if (count >= ROYALE_GULAG_MAXIMUM_TEST_KILLS ||
			!royale_gulag_test_number(&cursor, ROYALE_GULAG_TEST_MAXIMUM_SECOND, &kills[count].second) ||
			*cursor++ != ':' ||
			!royale_gulag_test_number(&cursor, ROYALE_MAXIMUM_PLAYERS - 1, &kills[count].slot))
		{
			return 0;
		}
		count++;
		if (!*cursor)
			return count;
		if (*cursor++ != ',')
			return 0;
	}
}

static void royale_gulag_test_kills_read(
	void)
{
	char const *value = royale_test_setting("HALO_ROYALE_GULAG_KILL");

	royale_gulag.debug_kill_count = value ? royale_gulag_test_kills_parse(value, royale_gulag.debug_kills) : 0;
	if (value && !royale_gulag.debug_kill_count)
	{
		platform_log("royale gulag: HALO_ROYALE_GULAG_KILL=%s refused: not <second>:<slot>[,<second>:<slot>...] in whole "
			"numbers (a slot below %d, at most %d kills); no one is killed", value, ROYALE_MAXIMUM_PLAYERS,
			ROYALE_GULAG_MAXIMUM_TEST_KILLS);
	}
}

static boolean royale_gulag_host(
	void)
{
	return !network_game_distributed_client();
}

/* the gulag takes new players (royale_gulag.h): Royale's in insertion and
play, closing for the endgame; Glassed's from the drop until its closing
surge starts (royale_beam_gulag_closed), whatever the squads left (glassed:
a Glassed game whose fire is a ring with surges; a file with none plays
Royale's rule, or the gulag would never close). The line still plays out */
boolean royale_gulag_open_rule(
	boolean have_arena,
	enum royale_phase phase,
	boolean glassed,
	boolean surge_closed)
{
	if (glassed)
	{
		return have_arena && !surge_closed &&
			(phase == ROYALE_PHASE_INSERTION || phase == ROYALE_PHASE_PLAY || phase == ROYALE_PHASE_ENDGAME);
	}
	return have_arena && (phase == ROYALE_PHASE_INSERTION || phase == ROYALE_PHASE_PLAY);
}

static boolean royale_gulag_open(
	void)
{
	struct royale_glassed_config const *glassed = royale_glassed_config_get();

	return royale_gulag_open_rule(royale_gulag.have_arena, royale_phase(),
		glassed && glassed->beam_shape == ROYALE_BEAM_RING && glassed->surge_stages != 0, royale_beam_gulag_closed());
}

static long royale_gulag_living_unit(
	long player_index)
{
	struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;
	struct unit_datum *unit = player && player->unit_index != NONE ? unit_try_and_get(player->unit_index) : NULL;

	return unit && !TEST_FLAG(unit->object.damage_flags, _object_dead_bit) ? player->unit_index : NONE;
}

static boolean royale_gulag_inside(
	real_point3d const *point,
	real slack)
{
	struct royale_bounds const *bounds = &royale_gulag.arena.bounds;

	return point->x >= bounds->minimum.x - slack && point->x <= bounds->maximum.x + slack &&
		point->y >= bounds->minimum.y - slack && point->y <= bounds->maximum.y + slack &&
		point->z >= bounds->minimum.z - slack && point->z <= bounds->maximum.z + slack;
}

/* an arena's box, not an empty one */
static boolean royale_gulag_has_arena(
	struct royale_bounds const *bounds)
{
	return bounds->maximum.x > bounds->minimum.x && bounds->maximum.y > bounds->minimum.y &&
		bounds->maximum.z > bounds->minimum.z;
}

/* (from the map's file: royale_gulag_start keeps its own of it from the game's
first update alone) */
boolean royale_gulag_played(
	void)
{
	struct royale_map_config const *config = royale_map_config_get();

	return config && royale_gulag_has_arena(&config->gulag.bounds) && game_variant_options_get()->royale_gulag;
}

void royale_gulag_start(
	struct royale_map_config const *config)
{
	struct royale_bounds const *bounds = config ? &config->gulag.bounds : NULL;

	royale_gulag_queue_reset(&royale_gulag.queue);
	csmemset(royale_gulag.redeploy_on_spawn, 0, sizeof(royale_gulag.redeploy_on_spawn));
	csmemset(royale_gulag.redeployed, 0, sizeof(royale_gulag.redeployed));
	csmemset(royale_gulag.faced_unit, 0xFF, sizeof(royale_gulag.faced_unit));
	royale_gulag.fight_start = 0;
	royale_gulag.have_received = FALSE;
	csmemset(&royale_gulag.waits, 0, sizeof(royale_gulag.waits));
	csmemset(&royale_gulag.received_waits, 0, sizeof(royale_gulag.received_waits));
	royale_gulag.third_wait_told = FALSE;
	royale_gulag.armed_unit[0] = NONE;
	royale_gulag.armed_unit[1] = NONE;
	{
		char const *value = royale_test_setting("HALO_ROYALE_GULAG_KILL_LOCAL");

		royale_gulag.debug_kill_ticks = value ? royale_seconds_to_ticks((real)atol(value)) : 0;
		value = royale_test_setting("HALO_ROYALE_GULAG_DUEL");
		royale_gulag.debug_duel_ticks = value ? royale_seconds_to_ticks((real)atol(value)) : 0;
	}
	royale_gulag_test_kills_read();
	csmemset(&royale_gulag.arena, 0, sizeof(royale_gulag.arena));
	/* (no arena in the config, or an empty box: no gulag, deaths eliminate) */
	royale_gulag.have_arena = bounds && royale_gulag_has_arena(bounds);
	if (royale_gulag.have_arena)
		royale_gulag.arena = config->gulag;
}

/* a winner goes back to the island: in a Glassed game in play, by Pelican
(IN_PELICAN at once: the arena lies under land the fire takes, and the fire
burns only the living); in the drop, or Royale's, dropped from the sky */
static void royale_gulag_win(
	long player_index)
{
	enum royale_phase phase = royale_phase();

	/* (Glassed's: every way back is the same, the start kit and full health) */
	if (royale_glassed())
		royale_loot_owe_kit(player_index);
	if (royale_glassed() && (phase == ROYALE_PHASE_PLAY || phase == ROYALE_PHASE_ENDGAME))
	{
		royale_set_player_state(player_index, ROYALE_PLAYER_IN_PELICAN);
		if (royale_gulag_host())
			royale_insertion_ride(player_index, ROYALE_INSERTION_RIDE_GULAG, NONE);
		return;
	}
	royale_set_player_state(player_index, ROYALE_PLAYER_ALIVE);
	if (royale_gulag_host())
		royale_insertion_redeploy(player_index);
}

static void royale_gulag_spawn_fighter(
	long player_index)
{
	if (royale_gulag_host())
		royale_request_spawn(player_index);
}

/* time up: the healthier fighter wins (the first to arrive on a tie), the
other dies (core then eliminates them: no longer a fighter) */
static void royale_gulag_time_up(
	long first,
	long second)
{
	long units[2] = { royale_gulag_living_unit(first), royale_gulag_living_unit(second) };
	real health[2] = { -1.0f, -1.0f };
	long winner;
	long loser;
	short side;

	for (side = 0; side < 2; side++)
	{
		if (units[side] != NONE)
		{
			struct unit_datum *unit = unit_get(units[side]);

			health[side] = unit->object.body_vitality + unit->object.shield_vitality;
		}
	}
	winner = health[1] > health[0] ? second : first;
	loser = winner == first ? second : first;
	if (royale_gulag_host() && royale_gulag_living_unit(loser) != NONE)
		unit_kill(royale_gulag_living_unit(loser));
	else
		royale_set_player_state(loser, ROYALE_PLAYER_ELIMINATED);
	royale_gulag_win(winner);
}

/* the host keeps the fighters in: one past the bounds goes back to their spawn */
static void royale_gulag_walls(
	void)
{
	short side;

	for (side = 0; side < 2; side++)
	{
		long player_index = royale_gulag.queue.fighter[side];
		long unit_index = royale_gulag_living_unit(player_index);
		real_point3d origin;

		if (unit_index == NONE)
			continue;
		object_get_origin(unit_index, &origin);
		if (!royale_gulag_inside(&origin, ROYALE_GULAG_BOUNDS_SLACK))
			player_teleport(player_index, NONE, &royale_gulag.arena.spawn[side]);
	}
}

/* the seconds until a player with nobody to fight goes back, rounded up and
never under 1; NONE for anyone else */
static long royale_gulag_wait_seconds(
	long player_index)
{
	long second = MAX(royale_seconds_to_ticks(1.0f), 1);
	short index;

	for (index = 0; index < royale_gulag.waits.count; index++)
	{
		if (royale_gulag.waits.player[index] == player_index)
			return MAX((royale_gulag.waits.end[index] - royale_match_time() + second - 1) / second, 1L);
	}
	return NONE;
}

/* every machine: the waits as they change from those before */
static void royale_gulag_log_waits(
	struct royale_gulag_waits const *before)
{
	short index;
	boolean changed = before->count != royale_gulag.waits.count;

	for (index = 0; !changed && index < royale_gulag.waits.count; index++)
	{
		changed = before->player[index] != royale_gulag.waits.player[index] ||
			before->end[index] != royale_gulag.waits.end[index];
	}
	for (index = 0; changed && index < royale_gulag.waits.count; index++)
	{
		platform_log("royale gulag: slot %ld goes back at match tick %ld if still alone",
			(long)DATUM_INDEX_TO_ABSOLUTE_INDEX(royale_gulag.waits.player[index]), royale_gulag.waits.end[index]);
	}
}

/* every machine, once a second: what its own player with nobody to fight is
shown */
static void royale_gulag_log_shown(
	void)
{
	short local_player_index;

	if (royale_match_time() % MAX(royale_seconds_to_ticks(1.0f), 1))
		return;
	for (local_player_index = 0; local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		long player_index = local_player_get_player_index(local_player_index);
		long seconds = player_index != NONE ? royale_gulag_wait_seconds(player_index) : NONE;

		if (seconds != NONE)
		{
			platform_log("royale gulag: slot %ld shows %ld at match tick %ld",
				(long)DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), seconds, royale_match_time());
		}
	}
}

/* (Glassed's host) who now waits with nobody to fight; none in a Royale game,
or once the round is decided */
static void royale_gulag_note_waits(
	void)
{
	struct royale_gulag_waits before = royale_gulag.waits;

	csmemset(&royale_gulag.waits, 0, sizeof(royale_gulag.waits));
	if (royale_glassed() && royale_phase() != ROYALE_PHASE_RESULTS &&
		royale_gulag_waits_note(&royale_gulag.queue, &royale_gulag.waits) > ROYALE_GULAG_MAXIMUM_WAITS &&
		!royale_gulag.third_wait_told)
	{
		royale_gulag.third_wait_told = TRUE;
		platform_log("royale gulag: more than %d with nobody to fight, the rest not sent, match tick %ld",
			ROYALE_GULAG_MAXIMUM_WAITS, royale_match_time());
	}
	royale_gulag_log_waits(&before);
}

/* a default winner's new body, made this tick while others may be fighting,
is out of the arena (seated in their Pelican, or moved) before the objects
move: the log says so, or that it is not */
static void royale_gulag_check_redeployed(
	void)
{
	short slot;

	for (slot = 0; slot < ROYALE_MAXIMUM_PLAYERS; slot++)
	{
		long unit_index;
		real_point3d origin;

		if (!royale_gulag.redeployed[slot])
			continue;
		royale_gulag.redeployed[slot] = FALSE;
		unit_index = royale_gulag_living_unit(royale_gulag_player_of_slot(slot));
		if (unit_index == NONE)
			continue;
		object_get_origin(unit_index, &origin);
		platform_log("royale gulag: slot %d's new body %s the arena before the objects move, match tick %ld", slot,
			royale_gulag_inside(&origin, 0.0f) ? "still in" : "out of", royale_match_time());
	}
}

void royale_gulag_tick(
	void)
{
	struct royale_gulag_event event;
	struct royale_gulag_clocks clocks;
	boolean closed = FALSE;
	short side;

	if (!royale_active())
		return;
	/* (a client's line is the host's, the fight's clock its own match
	time's; a fighter's view turns the arena's way when their unit comes) */
	royale_gulag_face_fighters();
	if (!royale_gulag_host())
	{
		if (royale_gulag.queue.fighter[0] != NONE)
			royale_gulag.queue.fight_ticks = MAX(royale_match_time() - royale_gulag.fight_start, 0);
		royale_gulag_log_shown();
		return;
	}
	/* (players who quit leave the line; a fighter's opponent wins) */
	for (side = 0; side < 2; side++)
	{
		long player_index = royale_gulag.queue.fighter[side];
		struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;

		if (player_index != NONE && (!player || player->quit_out_of_game))
		{
			long winner = royale_gulag_queue_leave(&royale_gulag.queue, player_index);

			if (winner != NONE)
			{
				glassed_events_gulag_how(DATUM_INDEX_TO_ABSOLUTE_INDEX(winner), _glassed_events_how_quit,
					DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index));
				royale_gulag_win(winner);
			}
		}
	}
	for (side = royale_gulag.queue.waiting_count - 1; side >= 0; side--)
	{
		long player_index = royale_gulag.queue.waiting[side];
		struct player_datum *player = player_try_and_get(player_index);

		if (!player || player->quit_out_of_game)
			royale_gulag_queue_leave(&royale_gulag.queue, player_index);
	}

	/* (Glassed's: the round decided, the line stands still, so no default
	win spawns its player behind the results) */
	event.type = ROYALE_GULAG_EVENT_NONE;
	if (!royale_glassed() || royale_phase() != ROYALE_PHASE_RESULTS)
	{
		if (royale_glassed())
		{
			real longest;
			real empty;

			closed = royale_beam_gulag_closed();
			royale_gulag_wait_limits(royale_glassed_config_get(), royale_beam_surges_started(), closed, &longest,
				&empty);
			clocks.now = royale_match_time();
			clocks.longest = royale_seconds_to_ticks(longest);
			clocks.empty = royale_seconds_to_ticks(empty);
			clocks.closed = closed;
		}
		royale_gulag_queue_step(&royale_gulag.queue, royale_seconds_to_ticks(ROYALE_GULAG_ALONE_SECONDS),
			royale_seconds_to_ticks(ROYALE_GULAG_FIGHT_SECONDS), royale_glassed() ? &clocks : NULL, &event);
	}
	if (event.type != ROYALE_GULAG_EVENT_NONE)
	{
		error(_error_silent, "royale gulag: %s %ld %ld (%d waiting)", event.type == ROYALE_GULAG_EVENT_FIGHT ? "fight" :
			event.type == ROYALE_GULAG_EVENT_WIN_BY_DEFAULT ? "win by default" : "time up",
			DATUM_INDEX_TO_ABSOLUTE_INDEX(event.player[0]),
			event.player[1] == NONE ? -1L : DATUM_INDEX_TO_ABSOLUTE_INDEX(event.player[1]),
			royale_gulag.queue.waiting_count);
	}
	switch (event.type)
	{
	case ROYALE_GULAG_EVENT_FIGHT:
		glassed_events_gulag_fight(royale_rules_now(), DATUM_INDEX_TO_ABSOLUTE_INDEX(event.player[0]),
			DATUM_INDEX_TO_ABSOLUTE_INDEX(event.player[1]));
		royale_gulag_spawn_fighter(event.player[0]);
		royale_gulag_spawn_fighter(event.player[1]);
		break;
	case ROYALE_GULAG_EVENT_WIN_BY_DEFAULT:
	{
		long slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(event.player[0]);

		/* (no unit yet: spawned in the arena, then redeployed from there) */
		if (VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS))
			royale_gulag.redeploy_on_spawn[slot] = TRUE;
		royale_gulag_spawn_fighter(event.player[0]);
		if (royale_glassed() && VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS))
		{
			glassed_events_gulag_how(slot, _glassed_events_how_alone, NONE);
			glassed_events_gulag_limit(slot, royale_gulag_limit_names[royale_gulag.queue.wait_limit[slot]]);
		}
		break;
	}
	case ROYALE_GULAG_EVENT_TIME_UP:
	{
		long first = DATUM_INDEX_TO_ABSOLUTE_INDEX(event.player[0]);
		long second = DATUM_INDEX_TO_ABSOLUTE_INDEX(event.player[1]);

		glassed_events_gulag_how(first, _glassed_events_how_time, second);
		glassed_events_gulag_how(second, _glassed_events_how_time, first);
		royale_gulag_time_up(event.player[0], event.player[1]);
		break;
	}
	}
	/* (debug: the first local player killed twice, downed then out) */
	if (royale_gulag.debug_kill_ticks > 0 && royale_gulag_host() &&
		(royale_match_time() == royale_gulag.debug_kill_ticks ||
			royale_match_time() == royale_gulag.debug_kill_ticks + royale_seconds_to_ticks(3.0f)))
	{
		long unit_index = royale_gulag_living_unit(local_player_get_player_index(0));

		if (unit_index != NONE)
			unit_kill(unit_index);
	}
	/* (debug: the first local player and one living player of another squad
	killed on the same tick) */
	if (royale_gulag.debug_duel_ticks > 0 && royale_gulag_host() &&
		royale_match_time() == royale_gulag.debug_duel_ticks)
	{
		long local_index = local_player_get_player_index(0);
		long unit_index = royale_gulag_living_unit(local_index);

		if (unit_index != NONE)
		{
			struct data_iterator iterator;
			struct player_datum *player;

			data_iterator_new(&iterator, player_data);
			while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
			{
				long other_unit = royale_gulag_living_unit(iterator.datum_index);

				if (iterator.datum_index != local_index && other_unit != NONE &&
					royale_player_state(iterator.datum_index) == ROYALE_PLAYER_ALIVE &&
					royale_squad_of(iterator.datum_index) != royale_squad_of(local_index))
				{
					unit_kill(other_unit);
					break;
				}
			}
			unit_kill(unit_index);
		}
	}
	/* (debug: HALO_ROYALE_GULAG_KILL's players, each at its match second) */
	for (side = 0; side < royale_gulag.debug_kill_count && royale_gulag_host(); side++)
	{
		struct royale_gulag_test_kill const *kill = &royale_gulag.debug_kills[side];
		long unit_index;

		if (royale_match_time() != royale_seconds_to_ticks((real)kill->second))
			continue;
		unit_index = royale_gulag_living_unit(royale_gulag_player_of_slot(kill->slot));
		platform_log("royale gulag: test kill of slot %ld at match tick %ld%s", kill->slot, royale_match_time(),
			unit_index == NONE ? ": no living unit" : "");
		if (unit_index != NONE)
			unit_kill(unit_index);
	}
	if (royale_gulag_host())
	{
		royale_gulag_arm_fighters();
		royale_gulag_walls();
		royale_gulag_check_redeployed();
		royale_gulag_note_waits();
		royale_gulag_log_shown();
	}
}

/* (Glassed's line knows each one's squad: squadmates never fight) */
static void royale_gulag_note_squad(
	long player_index)
{
	if (royale_glassed() && VALID_INDEX(DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), ROYALE_MAXIMUM_PLAYERS))
	{
		short squad = royale_squad_of(player_index);

		royale_gulag.queue.squad[DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index)] = squad == NONE ? 0xFF : (byte)squad;
	}
}

boolean royale_gulag_player_died(
	long player_index,
	long killer_player_index)
{
	long winner;

	(void)killer_player_index;
	if (!royale_active())
		return FALSE;
	/* a fighter killed: the opponent wins, the fighter is eliminated */
	winner = royale_gulag_queue_fighter_died(&royale_gulag.queue, player_index);
	if (winner != NONE)
	{
		error(_error_silent, "royale gulag: %ld won, %ld out", DATUM_INDEX_TO_ABSOLUTE_INDEX(winner),
			DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index));
		glassed_events_gulag_how(DATUM_INDEX_TO_ABSOLUTE_INDEX(winner), _glassed_events_how_kill,
			DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index));
		glassed_events_gulag_how(DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index), _glassed_events_how_kill,
			DATUM_INDEX_TO_ABSOLUTE_INDEX(winner));
		royale_gulag_win(winner);
		return FALSE;
	}
	royale_gulag_note_squad(player_index);
	if (!royale_gulag_queue_enter(&royale_gulag.queue, player_index, royale_gulag_open()))
		return FALSE;
	{
		short fights_before[ROYALE_MAXIMUM_PLAYERS];

		royale_gulag_queue_plan(&royale_gulag.queue, fights_before);
		glassed_events_gulag_odd(DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index),
			fights_before[royale_gulag_queue_place(&royale_gulag.queue, player_index)] == NONE);
	}
	return TRUE;
}

boolean royale_gulag_spawn_point(
	long player_index,
	real_point3d *position,
	real_vector3d *facing)
{
	short side = royale_gulag_queue_side(&royale_gulag.queue, player_index);
	long slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);

	if (!royale_active() || !royale_gulag.have_arena)
		return FALSE;
	if (side == NONE && VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS) && royale_gulag.redeploy_on_spawn[slot])
		side = 0;
	if (side == NONE)
		return FALSE;
	*position = royale_gulag.arena.spawn[side];
	facing->i = cosf(royale_gulag.arena.spawn_facing[side]);
	facing->j = sinf(royale_gulag.arena.spawn_facing[side]);
	facing->k = 0.0f;
	return TRUE;
}

/* every weapon of a unit gone, the one in its hand too (which
unit_delete_all_weapons keeps), as gun_game.c's */
static void royale_gulag_delete_weapons(
	long unit_index)
{
	struct unit_datum *unit = unit_get(unit_index);
	short slot;
	short other;

	for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
	{
		long weapon_index = unit->unit.weapon_object_indices[slot];

		if (weapon_index == NONE)
			continue;
		for (other = slot; other < MAXIMUM_WEAPONS_PER_UNIT; other++)
		{
			if (unit->unit.weapon_object_indices[other] == weapon_index)
			{
				unit->unit.weapon_object_indices[other] = NONE;
				if (unit->unit.current_weapon_index == other)
					unit->unit.current_weapon_index = NONE;
				if (unit->unit.desired_weapon_index == other)
					unit->unit.desired_weapon_index = NONE;
			}
		}
		if (object_try_and_get(weapon_index))
			object_delete(weapon_index);
	}
}

/* the gulag's loadout: a pistol and nothing else */
static void royale_gulag_equip(
	long unit_index)
{
	struct unit_datum *unit = unit_get(unit_index);
	long definition_index = game_engine_loadout_weapon_definition(_loadout_weapon_pistol);
	struct object_placement_data placement;
	struct weapon_datum *weapon;
	struct weapon_definition *definition;
	long weapon_index;
	short index;

	royale_gulag_delete_weapons(unit_index);
	for (index = 0; index < NUMBER_OF_UNIT_GRENADE_TYPES; index++)
		unit->unit.grenade_counts[index] = 0;
	/* (a campaign level played as a map has no multiplayer loadout list:
	the pistol's tag, as the loot lane finds it) */
	if (definition_index == NONE)
		definition_index = tag_loaded('weap', "weapons\\pistol\\pistol");
	if (definition_index == NONE)
	{
		error(_error_silent, "royale gulag: no pistol on this map");
		return;
	}
	object_placement_data_new(&placement, definition_index, NONE);
	weapon_index = object_new(&placement);
	if (weapon_index == NONE)
		return;
	/* (a full magazine and a full reserve) */
	weapon = weapon_try_and_get(weapon_index);
	definition = weapon ? weapon_definition_get(weapon->definition_index) : NULL;
	for (index = 0; definition && index < MIN(definition->weapon.magazines.count, NUMBEROF(weapon->weapon.magazines));
		index++)
	{
		struct weapon_magazine_definition const *magazine =
			TAG_BLOCK_GET_ELEMENT(&definition->weapon.magazines, index, struct weapon_magazine_definition);

		weapon->weapon.magazines[index].rounds_loaded = magazine->rounds_loaded_maximum;
		weapon->weapon.magazines[index].rounds_total = magazine->rounds_total_maximum;
	}
	if (!unit_add_weapon_to_inventory(unit_index, weapon_index, 2))
	{
		error(_error_silent, "royale gulag: the pistol not taken");
		object_delete(weapon_index);
	}
}

/* a unit holds a weapon */
static boolean royale_gulag_armed(
	long unit_index)
{
	struct unit_datum *unit = unit_get(unit_index);
	short slot;

	for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
	{
		long weapon_index = unit->unit.weapon_object_indices[slot];

		if (weapon_index != NONE && object_try_and_get(weapon_index))
			return TRUE;
	}
	return FALSE;
}

/* the host keeps each fighter's unit armed: the kit once, again if it has
no weapon (none taken, or another lane's kit given over it) */
static void royale_gulag_arm_fighters(
	void)
{
	short side;

	for (side = 0; side < 2; side++)
	{
		long unit_index = royale_gulag_living_unit(royale_gulag.queue.fighter[side]);

		if (unit_index == NONE)
		{
			royale_gulag.armed_unit[side] = NONE;
			continue;
		}
		if (royale_gulag.armed_unit[side] == unit_index && royale_gulag_armed(unit_index))
			continue;
		royale_gulag_equip(unit_index);
		royale_gulag.armed_unit[side] = unit_index;
	}
}

void royale_gulag_postspawn(
	long player_index)
{
	long slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);
	boolean redeploy = VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS) && royale_gulag.redeploy_on_spawn[slot];
	struct player_datum *player;
	real_point3d position;
	real_vector3d facing;
	long unit_index;

	if (!royale_active() || (!redeploy && royale_gulag_queue_side(&royale_gulag.queue, player_index) == NONE))
		return;
	unit_index = royale_gulag_living_unit(player_index);
	if (unit_index != NONE && royale_gulag_host())
	{
		short side = royale_gulag_queue_side(&royale_gulag.queue, player_index);

		royale_gulag_equip(unit_index);
		if (side != NONE)
			royale_gulag.armed_unit[side] = unit_index;
	}
	/* (a local player's view faces the arena's way, as a spawn's does;
	object_set_position turns only the body) */
	player = player_try_and_get(player_index);
	if (unit_index != NONE && player && player->local_player_index != NONE &&
		royale_gulag_spawn_point(player_index, &position, &facing))
	{
		player_control_set_facing(player->local_player_index, &facing);
		if (VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS))
			royale_gulag.faced_unit[slot] = unit_index;
	}
	if (redeploy)
	{
		royale_gulag.redeploy_on_spawn[slot] = FALSE;
		royale_gulag.redeployed[slot] = royale_gulag_host();
		royale_gulag_win(player_index);
	}
}

/* every machine: a local fighter's view turned the arena's way once a unit
(the host's spawn does it in royale_gulag_postspawn; a client's unit comes
from the network, whenever the line has said who fights) */
static void royale_gulag_face_fighters(
	void)
{
	short side;

	for (side = 0; side < 2; side++)
	{
		long player_index = royale_gulag.queue.fighter[side];
		long slot = player_index != NONE ? DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index) : NONE;
		struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;
		long unit_index = royale_gulag_living_unit(player_index);
		real_vector3d facing;

		if (!player || player->local_player_index == NONE || unit_index == NONE ||
			!VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS) || royale_gulag.faced_unit[slot] == unit_index)
		{
			continue;
		}
		royale_gulag.faced_unit[slot] = unit_index;
		facing.i = cosf(royale_gulag.arena.spawn_facing[side]);
		facing.j = sinf(royale_gulag.arena.spawn_facing[side]);
		facing.k = 0.0f;
		player_control_set_facing(player->local_player_index, &facing);
	}
}

/* a player by their absolute index, NONE if none */
static long royale_gulag_player_of_slot(
	long slot)
{
	struct data_iterator iterator;

	data_iterator_new(&iterator, player_data);
	while (data_iterator_next(&iterator))
	{
		if (DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index) == slot)
			return iterator.datum_index;
	}
	return NONE;
}

long royale_gulag_write_network_state(
	byte *buffer,
	long size)
{
	return royale_gulag_queue_write(&royale_gulag.queue, royale_match_time(), buffer, size);
}

long royale_gulag_read_network_state(
	byte const *buffer,
	long size)
{
	long read = royale_gulag_queue_read(buffer, size, royale_gulag_player_of_slot, &royale_gulag.received,
		&royale_gulag.received_fight_start);

	royale_gulag.have_received = read != NONE;
	/* (none until the waits are read: a Royale state has none) */
	csmemset(&royale_gulag.received_waits, 0, sizeof(royale_gulag.received_waits));
	return read;
}

long royale_gulag_write_waits(
	byte *buffer,
	long size)
{
	return royale_gulag_waits_write(&royale_gulag.waits, buffer, size);
}

long royale_gulag_read_waits(
	byte const *buffer,
	long size)
{
	return royale_gulag_waits_read(buffer, size, royale_gulag_player_of_slot, &royale_gulag.received_waits);
}

void royale_gulag_take_network_state(
	void)
{
	short index;

	if (!royale_gulag.have_received || royale_gulag_host())
		return;
	royale_gulag.have_received = FALSE;
	if (royale_gulag.queue.fighter[0] != royale_gulag.received.fighter[0] ||
		royale_gulag.queue.fighter[1] != royale_gulag.received.fighter[1] ||
		royale_gulag.queue.waiting_count != royale_gulag.received.waiting_count)
	{
		error(_error_silent, "royale gulag: the host's line: %ld vs %ld, %d waiting",
			royale_gulag.received.fighter[0] == NONE ? -1L : DATUM_INDEX_TO_ABSOLUTE_INDEX(royale_gulag.received.fighter[0]),
			royale_gulag.received.fighter[1] == NONE ? -1L : DATUM_INDEX_TO_ABSOLUTE_INDEX(royale_gulag.received.fighter[1]),
			royale_gulag.received.waiting_count);
	}
	royale_gulag.queue = royale_gulag.received;
	/* (the squads are not sent with the line: the rules' state, taken just
	before, has them) */
	for (index = 0; index < royale_gulag.queue.waiting_count; index++)
		royale_gulag_note_squad(royale_gulag.queue.waiting[index]);
	royale_gulag.fight_start = royale_gulag.received_fight_start;
	if (royale_gulag.queue.fighter[0] != NONE)
		royale_gulag.queue.fight_ticks = MAX(royale_match_time() - royale_gulag.fight_start, 0);
	{
		struct royale_gulag_waits before = royale_gulag.waits;

		royale_gulag.waits = royale_gulag.received_waits;
		royale_gulag_log_waits(&before);
	}
}

long royale_gulag_spectate_unit(
	long player_index)
{
	short side;

	if (!royale_active() || royale_gulag_queue_place(&royale_gulag.queue, player_index) == NONE)
		return NONE;
	for (side = 0; side < 2; side++)
	{
		long unit_index = royale_gulag_living_unit(royale_gulag.queue.fighter[side]);

		if (unit_index != NONE)
			return unit_index;
	}
	return NONE;
}

long royale_gulag_opponent(
	long player_index)
{
	return royale_active() ? royale_gulag_queue_opponent(&royale_gulag.queue, player_index) : NONE;
}

/* a player's name, as wide text */
static void royale_gulag_name(
	long player_index,
	wchar_t *name,
	short count)
{
	struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;
	short index;

	for (index = 0; player && index < (short)NUMBEROF(player->name) && index < count - 1 && player->name[index]; index++)
		name[index] = player->name[index];
	name[index] = 0;
}

static void royale_gulag_text(
	short row,
	wchar_t const *text,
	real_argb_color const *color)
{
	long font_index = hud_get_font_index();
	rectangle2d bounds = render.camera.window_bounds;

	if (font_index == NONE)
		return;
	offset_rectangle2d(&bounds, (short)-render.camera.viewport_bounds.x0, (short)-render.camera.viewport_bounds.y0);
	royale_hud_row(row, &bounds.y0, &bounds.y1);
	/* (Glassed's: smaller where the view is too narrow for the line) */
	if (royale_glassed())
	{
		royale_hud_fitted_text(&bounds, text, color);
		return;
	}
	/* draw mode 2: centered */
	draw_string_set_draw_mode(font_index, NONE, 2, 0, color);
	rasterizer_draw_unicode_string(&bounds, NULL, NULL, 0, text);
}

/* the longest before a paired player's fight starts, in seconds: what is left
of the fight that is on, and a whole fight for each one between; NONE for one
with nobody to fight */
static long royale_gulag_fight_seconds(
	long player_index)
{
	short fights_before[ROYALE_MAXIMUM_PLAYERS];
	short place = royale_gulag_queue_place(&royale_gulag.queue, player_index);
	long second = MAX(royale_seconds_to_ticks(1.0f), 1);
	long fight = royale_seconds_to_ticks(ROYALE_GULAG_FIGHT_SECONDS);
	long ticks;

	royale_gulag_queue_plan(&royale_gulag.queue, fights_before);
	if (place == NONE || fights_before[place] == NONE)
		return NONE;
	ticks = fights_before[place] * fight;
	if (royale_gulag.queue.fighter[0] != NONE)
		ticks += MAX(fight - royale_gulag.queue.fight_ticks, 0);
	return MAX((ticks + second - 1) / second, 1L);
}

/* a wait's seconds as words: past 59, as minutes and seconds */
static void royale_gulag_time_words(
	long seconds,
	wchar_t *text,
	short count)
{
	if (seconds > 59)
		usnprintf(text, count - 1, L"%ld:%02ld", seconds / 60, seconds % 60);
	else
		usnprintf(text, count - 1, L"%ld", seconds);
	text[count - 1] = 0;
}

/* (Glassed's) for a few seconds from the surge that closes the gulag, under
its lines, flashing: what that means for this player */
static void royale_gulag_draw_closed(
	boolean goes_back)
{
	struct royale_beam_hud_state beam;
	real_argb_color color;

	if (!royale_gulag_played() || !royale_beam_hud_state(NULL, &beam) || beam.gulag_closed_ticks == NONE ||
		beam.gulag_closed_ticks >= (long)(ROYALE_HUD_GULAG_CLOSED_SECONDS * beam.ticks_per_second))
	{
		return;
	}
	color = royale_hud_alarm_color();
	royale_gulag_text(3, goes_back ? L"THE GULAG IS CLOSED  -  YOU STILL GO BACK" :
		L"THE GULAG IS CLOSED  -  YOU STILL FIGHT", &color);
}

/* a local gulag player's lines, in the HUD's top rows (all a gulag player
sees of Royale's HUD): the fight's clock and the opponent, or their place
in line and the fight they watch. Royale calls the gulag the Reclaimer;
Glassed calls it the gulag, as its map does, and says who wins at time up,
counts down to the way back or to the fight, and says what the gulag's
closing means */
void royale_gulag_draw(
	void)
{
	long player_index;
	short place;
	short side;
	wchar_t text[96];
	wchar_t name[16];
	real_argb_color gold = { 1.0f, 1.0f, 0.85f, 0.4f };
	real_argb_color white = { 1.0f, 1.0f, 1.0f, 1.0f };

	if (!royale_active() || render.local_player_index == NONE)
		return;
	player_index = local_player_get_player_index(render.local_player_index);
	side = royale_gulag_queue_side(&royale_gulag.queue, player_index);
	place = royale_gulag_queue_place(&royale_gulag.queue, player_index);
	if (side != NONE)
	{
		long seconds = (royale_seconds_to_ticks(ROYALE_GULAG_FIGHT_SECONDS) - royale_gulag.queue.fight_ticks) /
			MAX(royale_seconds_to_ticks(1.0f), 1);

		usnprintf(text, NUMBEROF(text) - 1, royale_glassed() ? L"GULAG: WIN TO GO BACK   %ld" :
			L"RECLAIMER: WIN TO REDEPLOY   %ld", MAX(seconds, 0L));
		text[NUMBEROF(text) - 1] = 0;
		royale_gulag_text(0, text, &gold);
		royale_gulag_name(royale_gulag.queue.fighter[1 - side], name, NUMBEROF(name));
		usnprintf(text, NUMBEROF(text) - 1, L"VS %s", name);
		text[NUMBEROF(text) - 1] = 0;
		royale_gulag_text(1, text, &white);
		if (royale_glassed())
			royale_gulag_text(2, L"AT TIME UP, MOST HEALTH AND SHIELDS WINS", &white);
		if (royale_glassed())
			royale_gulag_draw_closed(FALSE);
	}
	else if (place != NONE)
	{
		short opponent = royale_gulag_queue_opponent_place(&royale_gulag.queue);
		/* (Royale's: the first in line, or anyone with no one to fight) */
		boolean alone = royale_gulag.queue.fighter[0] == NONE && (place == 0 || opponent == NONE);
		boolean next = place == 0 || place == opponent;
		long wait = NONE;

		/* (Glassed's: the host says who has nobody to fight; the line paired to
		its end says who fights next) */
		if (royale_glassed())
		{
			short fights_before[ROYALE_MAXIMUM_PLAYERS];

			royale_gulag_queue_plan(&royale_gulag.queue, fights_before);
			wait = royale_gulag_wait_seconds(player_index);
			alone = wait != NONE || fights_before[place] == NONE;
			next = fights_before[place] == 0;
		}
		if (alone)
			usnprintf(text, NUMBEROF(text) - 1, royale_glassed() ? L"GULAG: WAITING FOR AN OPPONENT" :
				L"RECLAIMER: WAITING FOR AN OPPONENT");
		else
			usnprintf(text, NUMBEROF(text) - 1, royale_glassed() ? L"GULAG: YOU FIGHT %s" : L"RECLAIMER: YOU FIGHT %s",
				next ? L"NEXT" : L"SOON");
		text[NUMBEROF(text) - 1] = 0;
		royale_gulag_text(0, text, &gold);
		/* (nobody to fight, and the host's end of the wait not here yet: no
		more, and no number) */
		if (royale_glassed() && alone && wait == NONE)
			return;
		if (royale_glassed())
		{
			wchar_t time[16];

			royale_gulag_time_words(alone ? wait : royale_gulag_fight_seconds(player_index), time, NUMBEROF(time));
			if (!alone)
				usnprintf(text, NUMBEROF(text) - 1, L"YOUR FIGHT STARTS IN %s OR SOONER", time);
			else if (royale_beam_gulag_closed())
				usnprintf(text, NUMBEROF(text) - 1, L"YOU GO BACK IN %s", time);
			else
				usnprintf(text, NUMBEROF(text) - 1, L"IF NO ONE COMES, YOU GO BACK IN %s", time);
			text[NUMBEROF(text) - 1] = 0;
			royale_gulag_text(1, text, &white);
		}
		if (royale_gulag.queue.fighter[0] != NONE)
		{
			wchar_t other[16];

			royale_gulag_name(royale_gulag.queue.fighter[0], name, NUMBEROF(name));
			royale_gulag_name(royale_gulag.queue.fighter[1], other, NUMBEROF(other));
			usnprintf(text, NUMBEROF(text) - 1, L"WATCHING %s VS %s", name, other);
			text[NUMBEROF(text) - 1] = 0;
			royale_gulag_text(royale_glassed() ? 2 : 1, text, &white);
		}
		if (royale_glassed())
			royale_gulag_draw_closed(alone);
	}
}

/* (royale.h) no arena, an empty line, no fighters */
void royale_gulag_reset(
	void)
{
	csmemset(&royale_gulag, 0, sizeof(royale_gulag));
	royale_gulag_queue_reset(&royale_gulag.queue);
	royale_gulag.armed_unit[0] = NONE;
	royale_gulag.armed_unit[1] = NONE;
}
