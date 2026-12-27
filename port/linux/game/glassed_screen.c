/* glassed_screen.c: Glassed's screen, its data: the map's markers, the supply pods' call-out, the squad's tags and pings

The map model (glassed_screen_model_build): for a local player's view, the
markers a map would draw, in map coordinates over Glassed's land box (the
island file's land_minimum and land_maximum, else the play bounds): the
viewer and their facing; every other member of their squad with a living
unit (any squad's size, by royale_squad_member; for a viewer in the fight
or watching, never one in the gulag, out or not in the game:
glassed_screen_squad_shown); the fire's ring point and
its reach now and at its target (a ring's alone; its sweep done, all of
the land); each beacon (for a viewer with a squad-mate to bring back:
glassed_screen_has_squadmate; for any other, one a call is held at), whether the fire took it, whether a call is held
at it, and whether the viewer's squad's call is spent; the gulag's centre
and whether it is closed (none with the gametype's GULAG off:
royale_gulag_played); the pods with their state and seconds to their
fall; the boss's units while they live. The map screen
(glassed_map_screen.c) draws it, and its log line (every
GLASSED_SCREEN_LOG_SECONDS, the first local player's) tells it.

The pods' call-out: each pod's fall is the loot's (royale_loot_pod_fall_start,
the same function, the same match clock), so every machine's lines come on
the tick its own crate starts to fall. GLASSED_SCREEN_POD_WARNING_SECONDS
before a planned fall a warning line; at the fall a line with the distance
in metres and the way (eight) from the local player's unit to the pod's
spot, flat on the map; and the waypoint arrow on the spot from the warning
until GLASSED_SCREEN_POD_ARROW_AFTER_SECONDS after it lands (royale_hud.c
draws it). ENDGAME drops every waiting pod at once (a game of 2 or 3 squads
at PLAY's start): then the warning line comes as they start to fall, once
for them all, before the falls' lines. Told to a local
player alive or down, on the island or riding to it; never to a gulag
fighter, a spectator or one out (they see the crate fall in the view they
watch, and no line). The words are glassed_screen_pod_words' alone.

The beacon calls: while a call is held, a tone at its beacon (one run of
tones a beacon, however many call there), and after half a second a line to
each local player alive or down, in the Pelican or falling, whose squad is not
the caller's. Every machine works these out from the calls it has (the
caller, the beacon and the start tick, sent already); nothing more is sent. A
call held when this machine first reaches PLAY gives neither.

The squad's tags (royale_hud.c, Glassed's): every member but the viewer.
With squads of two that is the one squadmate Royale tags. For a viewer in
the fight or watching (a dead mate keeps them); none for one out or not in
the game, as a late joiner in a leaver's slot (that squad's, out).

Pings (network_markers.c, Glassed's): a game with no teams has none, but a
Glassed game's are played, each seen by the pinger's squad alone, while
both are in the fight (in the Pelican, falling, alive or down):
glassed_screen_ping_seen; never one in the gulag, watching, out or not in
the game, nor a late joiner in a leaver's slot (that squad's, out). One
not in the fight may not ping: glassed_screen_ping_refused. The host sends a
ping once, as it is made, so to the machines of the squad's players watching
or in the gulag too, who may be back in the fight while it is up:
glassed_screen_ping_kept.

Presentation only: everything read here is state every machine has, never
changed here. Off in every other game. The rules are plain functions of
plain values: tools/harness/tests/test_glassed_screen.py. */
#include "cseries.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "game/players.h"
#include "interface/hud_messaging.h"
#include "math/real_math.h"
#include "memory/data.h"
#include "objects/objects.h"
#include "text/unicode.h"
#include "units/units.h"
#include "bots_royale_rules.h"
#include "glassed_ai.h"
#include "glassed_screen.h"
#include "royale.h"
#include "royale_audio.h"
#include "royale_beam.h"
#include "royale_loot.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

void platform_log(char const *format, ...);
/* royale.c's: a call held at a beacon, by its index */
boolean royale_beacon_call_get(short index, long *slot, short *beacon, long *start);

/* (every pod of the loot's plan and every beacon of the island's has its
place in the model) */
_Static_assert(GLASSED_SCREEN_MAXIMUM_PODS >= ROYALE_LOOT_POD_COUNT, "the model's pods are fewer than the loot's");
_Static_assert(GLASSED_SCREEN_MAXIMUM_BEACONS >= ROYALE_GLASSED_MAXIMUM_BEACONS,
	"the model's beacons are fewer than the island's");

/* the model's log line, this often (match seconds), the first local player's */
#define GLASSED_SCREEN_LOG_SECONDS 30
/* the arrow over the pod's spot (world units) */
#define GLASSED_SCREEN_POD_ARROW_HEIGHT 1.0f
/* world units to metres (a world unit is ten feet) */
#define GLASSED_SCREEN_METRES_PER_UNIT 3.048f

/* the call-out's words, in the HUD's voice: the warning,
the fall's (the metres, the way), the fall's within a few metres, and the
eight ways from the east counterclockwise */
static wchar_t const *const glassed_screen_pod_words[] =
{
	L"SUPPLY POD INCOMING",
	L"SUPPLY POD %dM %s",
	L"SUPPLY POD OVERHEAD"
};
static wchar_t const *const glassed_screen_ways[8] =
{
	L"EAST", L"NORTH-EAST", L"NORTH", L"NORTH-WEST", L"WEST", L"SOUTH-WEST", L"SOUTH", L"SOUTH-EAST"
};
static char const *const glassed_screen_way_names[8] =
{
	"east", "north-east", "north", "north-west", "west", "south-west", "south", "south-east"
};

static struct
{
	struct glassed_screen_callout callout;
	struct glassed_screen_calls calls;
	long logged_at;
} glassed_screen;

/* ---------- the rules (pure) */

boolean glassed_screen_map_point(
	real const *land_minimum,
	real const *land_maximum,
	real x,
	real y,
	real *u,
	real *v)
{
	real width = land_maximum[0] - land_minimum[0];
	real height = land_maximum[1] - land_minimum[1];

	if (width <= 0.0f || height <= 0.0f)
		return FALSE;
	/* (the north up: v from the box's north edge) */
	*u = (x - land_minimum[0]) / width;
	*v = (land_maximum[1] - y) / height;
	return TRUE;
}

short glassed_screen_fire(
	boolean running,
	boolean ring,
	boolean done,
	real margin,
	real target_margin,
	real *radius,
	real *target_radius)
{
	*radius = 0.0f;
	*target_radius = 0.0f;
	/* (no beam: its margin is BOTS_ROYALE_NO_BEAM everywhere; a line's
	front is no ring) */
	if (!running || !ring)
		return GLASSED_SCREEN_FIRE_NONE;
	/* (the sweep done: everything taken, the sea past the land's last
	corner too, though the margin still gives the last reach) */
	if (done)
		return GLASSED_SCREEN_FIRE_ALL;
	/* (the margin is the distance less the reach: at the ring's point the
	distance is 0) */
	*radius = MAX(-margin, 0.0f);
	*target_radius = MAX(-target_margin, 0.0f);
	return GLASSED_SCREEN_FIRE_RING;
}

short glassed_screen_pod_state(
	long now,
	long fall_start,
	long fall_ticks,
	long ticks_per_second,
	short *seconds)
{
	*seconds = NONE;
	if (fall_start == NONE)
		return GLASSED_SCREEN_POD_WAITING;
	if (now < fall_start)
	{
		/* (whole seconds, rounded up: 0.1 s to go is 1) */
		*seconds = (short)MIN((fall_start - now + ticks_per_second - 1) / MAX(ticks_per_second, 1), 32767);
		return GLASSED_SCREEN_POD_WAITING;
	}
	if (now < fall_start + fall_ticks)
		return GLASSED_SCREEN_POD_FALLING;
	return GLASSED_SCREEN_POD_LANDED;
}

static void glassed_screen_add(
	struct glassed_screen_model *model,
	struct glassed_screen_input const *input,
	short kind,
	short index,
	real x,
	real y)
{
	struct glassed_screen_marker *marker;

	if (model->count >= GLASSED_SCREEN_MAXIMUM_MARKERS)
		return;
	marker = &model->markers[model->count];
	memset(marker, 0, sizeof(*marker));
	marker->kind = kind;
	marker->index = index;
	marker->seconds = NONE;
	if (!glassed_screen_map_point(input->land_minimum, input->land_maximum, x, y, &marker->u, &marker->v))
		return;
	model->count++;
}

boolean glassed_screen_has_squadmate(
	boolean drawn,
	boolean solos,
	boolean mate)
{
	return drawn ? mate : !solos;
}

void glassed_screen_model_make(
	struct glassed_screen_input const *input,
	struct glassed_screen_model *model)
{
	short index;

	memset(model, 0, sizeof(*model));
	model->have_gulag = input->have_gulag;
	model->have_squadmate = input->have_squadmate;
	model->have_hunters = input->have_hunters;
	model->have_prize = input->have_prize;
	/* you and your facing */
	if (input->viewer_living)
	{
		glassed_screen_add(model, input, GLASSED_SCREEN_MARKER_YOU, 0, input->viewer_x, input->viewer_y);
		if (model->count)
			model->markers[model->count - 1].facing = input->viewer_facing;
	}
	/* every squad member but you, with a living unit */
	for (index = 0; index < input->squad_count && index < GLASSED_SCREEN_MAXIMUM_SQUAD; index++)
	{
		short before = model->count;

		if (input->squad_slot[index] == input->viewer_slot || !input->squad_living[index])
			continue;
		glassed_screen_add(model, input, GLASSED_SCREEN_MARKER_SQUAD, (short)input->squad_slot[index],
			input->squad_x[index], input->squad_y[index]);
		if (model->count > before && input->squad_downed[index])
			model->markers[before].flags |= FLAG(GLASSED_SCREEN_SQUAD_DOWNED_BIT);
	}
	/* the fire: its ring's point, its reach now and at its target */
	model->fire = glassed_screen_fire(input->fire_running, input->fire_ring, input->fire_done, input->ring_margin,
		input->ring_target_margin, &model->radius, &model->target_radius);
	if (model->fire == GLASSED_SCREEN_FIRE_RING &&
		!glassed_screen_map_point(input->land_minimum, input->land_maximum, input->ring_x, input->ring_y,
			&model->ring_u, &model->ring_v))
	{
		model->fire = GLASSED_SCREEN_FIRE_NONE;
		model->radius = 0.0f;
		model->target_radius = 0.0f;
	}
	/* the beacons: taken by the fire, a call held at one, the squad's call
	spent; for a viewer with no squad-mate, who can do nothing at one, only
	those a call is held at (where the call's line points) */
	for (index = 0; index < input->beacon_count && index < GLASSED_SCREEN_MAXIMUM_BEACONS; index++)
	{
		short before = model->count;

		if (!input->have_squadmate && !input->beacon_called[index])
			continue;
		glassed_screen_add(model, input, GLASSED_SCREEN_MARKER_BEACON, index, input->beacon_x[index],
			input->beacon_y[index]);
		if (model->count == before)
			continue;
		if (input->beacon_taken[index])
			model->markers[before].flags |= FLAG(GLASSED_SCREEN_BEACON_TAKEN_BIT);
		if (input->beacon_called[index])
			model->markers[before].flags |= FLAG(GLASSED_SCREEN_BEACON_CALLED_BIT);
		if (input->squad_call_spent)
			model->markers[before].flags |= FLAG(GLASSED_SCREEN_BEACON_SPENT_BIT);
	}
	/* the gulag: its centre, closed or not */
	if (input->have_gulag)
	{
		short before = model->count;

		glassed_screen_add(model, input, GLASSED_SCREEN_MARKER_GULAG, 0, input->gulag_x, input->gulag_y);
		if (model->count > before && input->gulag_closed)
			model->markers[before].flags |= FLAG(GLASSED_SCREEN_GULAG_CLOSED_BIT);
	}
	/* the pods: their state, and the seconds to a fall */
	for (index = 0; index < input->pod_count && index < GLASSED_SCREEN_MAXIMUM_PODS; index++)
	{
		short before = model->count;
		short seconds;
		short state = glassed_screen_pod_state(input->now, input->pod_fall_start[index], input->fall_ticks,
			input->ticks_per_second, &seconds);

		glassed_screen_add(model, input, GLASSED_SCREEN_MARKER_POD, index, input->pod_x[index], input->pod_y[index]);
		if (model->count == before)
			continue;
		model->markers[before].state = state;
		model->markers[before].seconds = seconds;
	}
	/* the boss's units while they live */
	for (index = 0; index < input->hunter_count && index < GLASSED_SCREEN_MAXIMUM_HUNTERS; index++)
	{
		if (input->hunter_living[index])
			glassed_screen_add(model, input, GLASSED_SCREEN_MARKER_HUNTERS, index, input->hunter_x[index],
				input->hunter_y[index]);
	}
	/* their prize, while it lies there */
	if (input->have_prize)
		glassed_screen_add(model, input, GLASSED_SCREEN_MARKER_PRIZE, 0, input->prize_x, input->prize_y);
}

short glassed_screen_pod_line(
	long now,
	long fall_start,
	long planned,
	long warning_ticks,
	boolean warned,
	boolean called)
{
	if (called || fall_start == NONE)
		return GLASSED_SCREEN_POD_LINE_NONE;
	/* (the first tick the clock reaches the fall: the loot's crate's) */
	if (now >= fall_start)
		return GLASSED_SCREEN_POD_LINE_FALL;
	if (!warned && planned != NONE && now >= planned - warning_ticks)
		return GLASSED_SCREEN_POD_LINE_WARNING;
	return GLASSED_SCREEN_POD_LINE_NONE;
}

void glassed_screen_pod_fall(
	long now,
	short phase,
	long phase_time,
	long play_start,
	long drop_ticks,
	long *fall_start,
	long *planned)
{
	*fall_start = NONE;
	*planned = NONE;
	if (phase != ROYALE_PHASE_PLAY && phase != ROYALE_PHASE_ENDGAME)
		return;
	/* (ENDGAME's start from its ticks so far, as the loot's) */
	*fall_start = royale_loot_pod_fall_start(play_start, phase == ROYALE_PHASE_ENDGAME ? now - phase_time : NONE,
		drop_ticks);
	*planned = play_start != NONE ? play_start + drop_ticks : NONE;
}

void glassed_screen_callout_step(
	struct glassed_screen_callout *callout,
	long now,
	short phase,
	long phase_time,
	long play_start,
	long const *drop_ticks,
	short pod_count,
	long warning_ticks,
	long fall_ticks,
	long *fall_start,
	short *lines)
{
	boolean playing = phase == ROYALE_PHASE_PLAY || phase == ROYALE_PHASE_ENDGAME;
	boolean first = playing && !callout->seen;
	short index;

	callout->seen = callout->seen || playing;
	for (index = 0; index < pod_count && index < GLASSED_SCREEN_MAXIMUM_PODS; index++)
	{
		long planned;

		glassed_screen_pod_fall(now, phase, phase_time, play_start, drop_ticks[index], &fall_start[index], &planned);
		/* (a pod already landed at this machine's first tick in PLAY or
		ENDGAME, as for a machine that joins late: not called; one still
		falling is, as is one a client's late ENDGAME drops) */
		if (first && fall_start[index] != NONE && now >= fall_start[index] + fall_ticks)
		{
			callout->warned[index] = TRUE;
			callout->called[index] = TRUE;
		}
		lines[index] = glassed_screen_pod_line(now, fall_start[index], planned, warning_ticks, callout->warned[index],
			callout->called[index]);
		if (lines[index] != GLASSED_SCREEN_POD_LINE_NONE)
			callout->warned[index] = TRUE;
		if (lines[index] == GLASSED_SCREEN_POD_LINE_FALL)
			callout->called[index] = TRUE;
	}
}

short glassed_screen_pods_unwarned(
	boolean const *warned,
	short const *lines,
	short count)
{
	short index;

	for (index = 0; index < count; index++)
	{
		if (lines[index] == GLASSED_SCREEN_POD_LINE_FALL && !warned[index])
			return index;
	}
	return NONE;
}

boolean glassed_screen_pod_arrow(
	long now,
	long fall_start,
	long planned,
	long warning_ticks,
	long fall_ticks,
	long after_ticks)
{
	long from;

	if (fall_start == NONE)
		return FALSE;
	from = planned != NONE ? MIN(planned - warning_ticks, fall_start) : fall_start;
	return now >= from && now < fall_start + fall_ticks + after_ticks;
}

boolean glassed_screen_pod_told(
	short state)
{
	return state == ROYALE_PLAYER_ALIVE || state == ROYALE_PLAYER_DOWNED || state == ROYALE_PLAYER_IN_PELICAN ||
		state == ROYALE_PLAYER_FALLING;
}

void glassed_screen_calls_reset(
	struct glassed_screen_calls *calls)
{
	short index;

	memset(calls, 0, sizeof(*calls));
	for (index = 0; index < GLASSED_SCREEN_MAXIMUM_SQUADS; index++)
		calls->squad_line[index] = NONE;
	for (index = 0; index < GLASSED_SCREEN_MAXIMUM_BEACONS; index++)
		calls->beacon_tone[index] = NONE;
}

void glassed_screen_call_step(
	struct glassed_screen_calls *calls,
	long now,
	boolean playing,
	long hold_ticks,
	struct glassed_screen_call const *held,
	short count,
	struct glassed_screen_call_due *due)
{
	struct glassed_screen_calls before;
	boolean first;
	short index;
	short other;

	memset(due, 0, sizeof(*due));
	if (!playing)
		return;
	first = !calls->seen;
	calls->seen = TRUE;
	before = *calls;
	calls->count = 0;
	for (index = 0; index < count && index < GLASSED_SCREEN_MAXIMUM_CALLS; index++)
	{
		struct glassed_screen_call const *call = &held[index];
		boolean stale = now - call->start > hold_ticks + GLASSED_SCREEN_CALL_SLACK_TICKS;
		boolean quiet = first;
		boolean line_done = first;
		short beacon = call->beacon;

		for (other = 0; other < before.count; other++)
		{
			if (before.held[other].slot == call->slot && before.held[other].start == call->start)
			{
				quiet = before.held[other].quiet;
				line_done = before.held[other].line_done;
				break;
			}
		}
		if (!line_done && now - call->start >= GLASSED_SCREEN_CALL_LINE_TICKS)
		{
			line_done = TRUE;
			if (!stale && call->squad >= 0 && call->squad < GLASSED_SCREEN_MAXIMUM_SQUADS &&
				(calls->squad_line[call->squad] == NONE ||
					now - calls->squad_line[call->squad] >= GLASSED_SCREEN_CALL_AGAIN_TICKS))
			{
				calls->squad_line[call->squad] = now;
				due->line[due->line_count++] = *call;
			}
		}
		if (!quiet && !stale && beacon >= 0 && beacon < GLASSED_SCREEN_MAXIMUM_BEACONS &&
			(calls->beacon_tone[beacon] == NONE || now - calls->beacon_tone[beacon] >= GLASSED_SCREEN_CALL_PULSE_TICKS))
		{
			calls->beacon_tone[beacon] = now;
			due->tone_beacon[due->tone_count++] = beacon;
		}
		calls->held[calls->count].slot = call->slot;
		calls->held[calls->count].start = call->start;
		calls->held[calls->count].quiet = quiet;
		calls->held[calls->count].line_done = line_done;
		calls->count++;
	}
}

boolean glassed_screen_call_told(
	short viewer_state,
	short viewer_squad,
	short caller_squad)
{
	return glassed_screen_pod_told(viewer_state) && viewer_squad != caller_squad;
}

short glassed_screen_pod_word(
	short line,
	real metres)
{
	if (line == GLASSED_SCREEN_POD_LINE_WARNING)
		return 0;
	return metres < GLASSED_SCREEN_POD_OVERHEAD_METRES ? 2 : 1;
}

short glassed_screen_way(
	real dx,
	real dy)
{
	real turn = atan2f(dy, dx) / (0.25f * _pi);
	long way = (long)floorf(turn + 0.5f);

	return (short)(((way % 8) + 8) % 8);
}

short glassed_screen_tag_slots(
	long viewer_slot,
	long const *members,
	short member_count,
	long *others)
{
	short count = 0;
	short index;

	for (index = 0; index < member_count; index++)
	{
		if (members[index] == NONE || members[index] == viewer_slot)
			continue;
		others[count++] = members[index];
	}
	return count;
}

/* a player in this state is in the fight: on the island or riding to it,
alive or down (not in the gulag, watching, out, or not in the game) */
static boolean glassed_screen_in_fight(
	short state)
{
	return state == ROYALE_PLAYER_IN_PELICAN || state == ROYALE_PLAYER_FALLING || state == ROYALE_PLAYER_ALIVE ||
		state == ROYALE_PLAYER_DOWNED;
}

/* a viewer in this state is shown the squad (its tags, its map markers): one
in the fight, or one watching (a dead mate keeps them); never one out or
not in the game (a late joiner in a leaver's slot is that squad's, out) */
static boolean glassed_screen_squad_shown(
	short viewer_state)
{
	return glassed_screen_in_fight(viewer_state) || viewer_state == ROYALE_PLAYER_SPECTATING;
}

boolean glassed_screen_ping_seen(
	boolean same_player,
	short pinger_squad,
	short pinger_state,
	short viewer_squad,
	short viewer_state)
{
	if (same_player)
		return TRUE;
	if (pinger_squad == NONE || viewer_squad == NONE || pinger_squad != viewer_squad)
		return FALSE;
	/* (both in the fight: a player out, a spectator, a gulag fighter or one
	who joined late in a leaver's slot is not shown them) */
	if (!glassed_screen_in_fight(pinger_state))
		return FALSE;
	return glassed_screen_in_fight(viewer_state);
}

boolean glassed_screen_ping_kept(
	short pinger_squad,
	short viewer_squad,
	short viewer_state)
{
	/* (one out for good, or late in a leaver's slot, never comes back) */
	return pinger_squad != NONE && pinger_squad == viewer_squad &&
		(glassed_screen_squad_shown(viewer_state) || viewer_state == ROYALE_PLAYER_GULAG);
}

/* ---------- the game's */

static boolean glassed_screen_on(
	void)
{
	return royale_active() && royale_glassed();
}

static long glassed_screen_slot(
	long player_index)
{
	return player_index == NONE ? NONE : (long)DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);
}

/* the player's unit if living, else NONE */
static long glassed_screen_living_unit(
	long player_index)
{
	struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;
	struct unit_datum *unit;

	if (!player || player->unit_index == NONE)
		return NONE;
	unit = unit_try_and_get(player->unit_index);
	if (!unit || TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
		return NONE;
	return player->unit_index;
}

/* the squad's players in seat order, an empty seat (its player gone)
passed over; how many */
static short glassed_screen_squad_members(
	short squad,
	long *members)
{
	short count = 0;
	short seat;

	for (seat = 0; squad != NONE && seat < GLASSED_SCREEN_MAXIMUM_SQUAD; seat++)
	{
		long member = royale_squad_member(squad, seat);

		if (member == NONE)
			continue;
		members[count++] = member;
	}
	return count;
}

/* the island's land box: Glassed's, else the play bounds */
static void glassed_screen_land(
	real *minimum,
	real *maximum)
{
	struct royale_glassed_config const *glassed = royale_glassed_config_get();
	struct royale_map_config const *config = royale_map_config_get();

	minimum[0] = minimum[1] = maximum[0] = maximum[1] = 0.0f;
	if (glassed && (glassed->land_minimum[0] != 0.0f || glassed->land_minimum[1] != 0.0f ||
		glassed->land_maximum[0] != 0.0f || glassed->land_maximum[1] != 0.0f))
	{
		minimum[0] = glassed->land_minimum[0];
		minimum[1] = glassed->land_minimum[1];
		maximum[0] = glassed->land_maximum[0];
		maximum[1] = glassed->land_maximum[1];
	}
	else if (config)
	{
		minimum[0] = config->bounds.minimum.x;
		minimum[1] = config->bounds.minimum.y;
		maximum[0] = config->bounds.maximum.x;
		maximum[1] = config->bounds.maximum.y;
	}
}

/* each pod's fall's start as the loot works it out, and the start it was
planned for (both NONE before PLAY) */
static void glassed_screen_pod_falls(
	struct royale_loot_plan const *plan,
	long *fall_start,
	long *planned)
{
	short index;

	for (index = 0; index < GLASSED_SCREEN_MAXIMUM_PODS; index++)
	{
		fall_start[index] = NONE;
		planned[index] = NONE;
		if (!plan || index >= plan->pod_count)
			continue;
		glassed_screen_pod_fall(royale_match_time(), (short)royale_phase(), royale_phase_time(),
			royale_play_start_time(), royale_seconds_to_ticks((real)plan->pods[index].drop_second), &fall_start[index],
			&planned[index]);
	}
}

boolean glassed_screen_model_build(
	short local_player_index,
	struct glassed_screen_model *model)
{
	struct glassed_screen_input input;
	struct royale_map_config const *config = royale_map_config_get();
	struct royale_loot_plan const *plan = royale_loot_plan_get();
	long viewer = local_player_index != NONE ? local_player_get_player_index(local_player_index) : NONE;
	long fall_start[GLASSED_SCREEN_MAXIMUM_PODS];
	long planned[GLASSED_SCREEN_MAXIMUM_PODS];
	long members[GLASSED_SCREEN_MAXIMUM_SQUAD];
	long unit_index;
	long mate;
	short member_count;
	short squad;
	short index;
	real_point2d ring;
	real_point3d point;

	memset(model, 0, sizeof(*model));
	if (!glassed_screen_on() || !config || viewer == NONE)
		return FALSE;
	memset(&input, 0, sizeof(input));
	glassed_screen_land(input.land_minimum, input.land_maximum);
	input.viewer_slot = glassed_screen_slot(viewer);
	unit_index = glassed_screen_living_unit(viewer);
	if (unit_index != NONE)
	{
		real_vector3d looking;

		object_get_origin(unit_index, &point);
		unit_get_looking_vector(unit_index, &looking);
		input.viewer_living = TRUE;
		input.viewer_x = point.x;
		input.viewer_y = point.y;
		input.viewer_facing = atan2f(looking.j, looking.i);
	}
	squad = royale_squad_of(viewer);
	member_count = glassed_screen_squad_shown((short)royale_player_state(viewer)) ?
		glassed_screen_squad_members(squad, members) : 0;
	for (index = 0; index < member_count; index++)
	{
		long member = members[index];

		input.squad_slot[input.squad_count] = glassed_screen_slot(member);
		unit_index = glassed_screen_living_unit(member);
		if (unit_index != NONE)
		{
			object_get_origin(unit_index, &point);
			input.squad_living[input.squad_count] = TRUE;
			input.squad_x[input.squad_count] = point.x;
			input.squad_y[input.squad_count] = point.y;
		}
		input.squad_downed[input.squad_count] = royale_player_state(member) == ROYALE_PLAYER_DOWNED;
		input.squad_count++;
	}
	input.fire_ring = royale_beam_ring_point(&ring);
	input.fire_running = input.fire_ring;
	if (input.fire_ring)
	{
		point.x = ring.x;
		point.y = ring.y;
		point.z = 0.0f;
		input.ring_x = ring.x;
		input.ring_y = ring.y;
		input.ring_margin = royale_beam_margin(&point, FALSE);
		input.ring_target_margin = royale_beam_margin(&point, TRUE);
		input.fire_running = input.ring_margin < BOTS_ROYALE_NO_BEAM;
		input.fire_done = royale_beam_depth(&point) >= BOTS_ROYALE_NO_BEAM;
	}
	/* (a mate who left, or one late in a leaver's slot, is out for good: no beacon brings them back) */
	mate = royale_squadmate_of(viewer);
	input.have_squadmate = glassed_screen_has_squadmate(royale_phase() > ROYALE_PHASE_LOBBY, royale_solos(),
		mate != NONE && royale_player_state(mate) != ROYALE_PLAYER_ELIMINATED);
	for (index = 0; index < royale_glassed_beacon_count() && index < GLASSED_SCREEN_MAXIMUM_BEACONS; index++)
	{
		if (!royale_glassed_beacon(index, &point))
			continue;
		input.beacon_x[input.beacon_count] = point.x;
		input.beacon_y[input.beacon_count] = point.y;
		input.beacon_taken[input.beacon_count] = !royale_beacon_lit(index);
		input.beacon_called[input.beacon_count] = royale_beacon_called(index);
		input.beacon_count++;
	}
	input.squad_call_spent = royale_beacon_call_spent(squad);
	input.have_gulag = royale_gulag_played();
	input.gulag_x = 0.5f * (config->gulag.bounds.minimum.x + config->gulag.bounds.maximum.x);
	input.gulag_y = 0.5f * (config->gulag.bounds.minimum.y + config->gulag.bounds.maximum.y);
	input.gulag_closed = royale_beam_gulag_closed();
	glassed_screen_pod_falls(plan, fall_start, planned);
	for (index = 0; plan && index < plan->pod_count && index < GLASSED_SCREEN_MAXIMUM_PODS; index++)
	{
		short spot = plan->pods[index].spot;

		if (spot < 0 || spot >= config->pod_spot_count)
			break;
		input.pod_x[index] = config->pod_spots[spot].x;
		input.pod_y[index] = config->pod_spots[spot].y;
		input.pod_fall_start[index] = fall_start[index];
		input.pod_count = (short)(index + 1);
	}
	input.now = royale_match_time();
	input.fall_ticks = MAX(royale_seconds_to_ticks(ROYALE_LOOT_POD_FALL_SECONDS), 1);
	input.ticks_per_second = TICKS_PER_SECOND;
	input.have_hunters = !TEST_FLAG(game_variant_options_get()->glassed_left_out, _glassed_left_out_covenant_bit);
	{
		real_point3d places[GLASSED_SCREEN_MAXIMUM_HUNTERS];
		boolean living[GLASSED_SCREEN_MAXIMUM_HUNTERS];

		input.hunter_count = glassed_ai_boss_places(places, living, GLASSED_SCREEN_MAXIMUM_HUNTERS);
		for (index = 0; index < input.hunter_count; index++)
		{
			input.hunter_x[index] = places[index].x;
			input.hunter_y[index] = places[index].y;
			input.hunter_living[index] = living[index];
		}
	}
	{
		real_point3d place;

		input.have_prize = glassed_ai_prize_place(&place);
		if (input.have_prize)
		{
			input.prize_x = place.x;
			input.prize_y = place.y;
		}
	}
	glassed_screen_model_make(&input, model);
	return TRUE;
}

short glassed_screen_squad_others(
	long viewer_player_index,
	long *others,
	short maximum)
{
	long members[GLASSED_SCREEN_MAXIMUM_SQUAD];
	long member_slots[GLASSED_SCREEN_MAXIMUM_SQUAD];
	long slots[GLASSED_SCREEN_MAXIMUM_SQUAD];
	short squad = glassed_screen_on() ? royale_squad_of(viewer_player_index) : NONE;
	short member_count;
	short count = 0;
	short found;
	short index;
	short seat;

	if (squad == NONE || !glassed_screen_squad_shown((short)royale_player_state(viewer_player_index)))
		return 0;
	member_count = glassed_screen_squad_members(squad, members);
	for (seat = 0; seat < member_count; seat++)
		member_slots[seat] = glassed_screen_slot(members[seat]);
	found = glassed_screen_tag_slots(glassed_screen_slot(viewer_player_index), member_slots, member_count, slots);
	/* (each slot's player again, in seat order) */
	for (index = 0; index < found && count < maximum; index++)
	{
		for (seat = 0; seat < member_count; seat++)
		{
			if (member_slots[seat] == slots[index])
			{
				others[count++] = members[seat];
				break;
			}
		}
	}
	return count;
}

boolean glassed_screen_pings(
	void)
{
	return glassed_screen_on();
}

boolean glassed_screen_ping_refused(
	long player_index)
{
	short state;

	if (!glassed_screen_on() || player_index == NONE)
		return FALSE;
	state = (short)royale_player_state(player_index);
	/* (the same rule on the state as who sees a ping, glassed_screen_ping_seen, which asks for one squad too: a
	player without a mate pings for themselves, as a team of one does) */
	return !glassed_screen_in_fight(state);
}

boolean glassed_screen_ping_sees(
	long pinger_player_index,
	long viewer_player_index)
{
	if (!glassed_screen_on() || pinger_player_index == NONE || viewer_player_index == NONE)
		return FALSE;
	return glassed_screen_ping_seen(glassed_screen_slot(pinger_player_index) == glassed_screen_slot(viewer_player_index),
		royale_squad_of(pinger_player_index), (short)royale_player_state(pinger_player_index),
		royale_squad_of(viewer_player_index), (short)royale_player_state(viewer_player_index));
}

boolean glassed_screen_ping_sent(
	long pinger_player_index,
	long viewer_player_index)
{
	if (!glassed_screen_on() || pinger_player_index == NONE || viewer_player_index == NONE)
		return FALSE;
	return glassed_screen_ping_kept(royale_squad_of(pinger_player_index), royale_squad_of(viewer_player_index),
		(short)royale_player_state(viewer_player_index));
}

boolean glassed_screen_ping_squadmate(
	long viewer_player_index,
	long unit_index)
{
	struct unit_datum *unit;
	long player_index;
	short squad;

	if (!glassed_screen_on() || viewer_player_index == NONE || unit_index == NONE)
		return FALSE;
	/* (a vehicle: its gunner's, else its driver's, as the pings read its
	team) */
	unit = unit_try_and_get(unit_index);
	if (unit && object_try_and_get_and_verify_type(unit_index, FLAG(_object_type_vehicle)))
		unit_index = unit->unit.gunner_object_index != NONE ? unit->unit.gunner_object_index : unit->unit.driver_object_index;
	if (unit_index == NONE)
		return FALSE;
	player_index = player_index_from_unit_index(unit_index);
	squad = royale_squad_of(viewer_player_index);
	return player_index != NONE && squad != NONE && royale_squad_of(player_index) == squad;
}

boolean glassed_screen_pod_arrow_shown(
	short local_player_index,
	short pod,
	real_point3d *position)
{
	struct royale_map_config const *config = royale_map_config_get();
	struct royale_loot_plan const *plan = royale_loot_plan_get();
	long viewer = local_player_get_player_index(local_player_index);
	long fall_start[GLASSED_SCREEN_MAXIMUM_PODS];
	long planned[GLASSED_SCREEN_MAXIMUM_PODS];
	short spot;

	if (!glassed_screen_on() || !config || !plan || viewer == NONE || pod < 0 || pod >= plan->pod_count ||
		pod >= GLASSED_SCREEN_MAXIMUM_PODS || !glassed_screen_pod_told((short)royale_player_state(viewer)) ||
		glassed_screen_living_unit(viewer) == NONE)
	{
		return FALSE;
	}
	spot = plan->pods[pod].spot;
	if (spot < 0 || spot >= config->pod_spot_count)
		return FALSE;
	glassed_screen_pod_falls(plan, fall_start, planned);
	if (!glassed_screen_pod_arrow(royale_match_time(), fall_start[pod], planned[pod],
		royale_seconds_to_ticks((real)GLASSED_SCREEN_POD_WARNING_SECONDS),
		MAX(royale_seconds_to_ticks(ROYALE_LOOT_POD_FALL_SECONDS), 1),
		royale_seconds_to_ticks((real)GLASSED_SCREEN_POD_ARROW_AFTER_SECONDS)))
	{
		return FALSE;
	}
	*position = config->pod_spots[spot];
	position->z += GLASSED_SCREEN_POD_ARROW_HEIGHT;
	return TRUE;
}

/* ---------- the call-out */

/* a line told to every local player it is for, and logged */
static void glassed_screen_pod_tell(
	short pod,
	short line,
	long fall_start,
	real_point3d const *spot)
{
	short local_player_index;
	long now = royale_match_time();

	platform_log("glassed screen: t%ld pod %d %s line due (fall tick %ld, spot at %.1f %.1f)", now, pod,
		line == GLASSED_SCREEN_POD_LINE_FALL ? "fall" : "warning", fall_start, spot->x, spot->y);
	for (local_player_index = 0; local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		long player_index = local_player_get_player_index(local_player_index);
		short state;
		long unit_index;
		real_point3d origin;
		real dx, dy;
		real distance;
		short metres;
		short word;
		short way;
		wchar_t text[64];
		char shown[64];
		short index;

		if (player_index == NONE)
			continue;
		state = (short)royale_player_state(player_index);
		unit_index = glassed_screen_living_unit(player_index);
		if (!glassed_screen_pod_told(state) || unit_index == NONE)
		{
			platform_log("glassed screen: t%ld pod %d not told to local player %d (player %d, state %d%s)", now, pod,
				local_player_index, (int)glassed_screen_slot(player_index), state,
				unit_index == NONE ? ", no living unit" : "");
			continue;
		}
		object_get_origin(unit_index, &origin);
		dx = spot->x - origin.x;
		dy = spot->y - origin.y;
		distance = sqrtf(dx * dx + dy * dy) * GLASSED_SCREEN_METRES_PER_UNIT;
		metres = (short)MIN(distance + 0.5f, 9999.0f);
		word = glassed_screen_pod_word(line, distance);
		way = glassed_screen_way(dx, dy);
		if (word == 1)
			usnprintf(text, NUMBEROF(text) - 1, glassed_screen_pod_words[1], metres, glassed_screen_ways[way]);
		else
			usnprintf(text, NUMBEROF(text) - 1, L"%s", glassed_screen_pod_words[word]);
		text[NUMBEROF(text) - 1] = 0;
		hud_print_message(local_player_index, text);
		for (index = 0; index < (short)sizeof(shown) - 1 && text[index]; index++)
			shown[index] = text[index] >= 32 && text[index] < 127 ? (char)text[index] : '?';
		shown[index] = 0;
		platform_log("glassed screen: t%ld pod %d %s line to local player %d (player %d): \"%s\" (%d m %s)", now, pod,
			line == GLASSED_SCREEN_POD_LINE_FALL ? "fall" : "warning", local_player_index,
			(int)glassed_screen_slot(player_index), shown, metres, glassed_screen_way_names[way]);
	}
}

static void glassed_screen_pods_tick(
	void)
{
	struct royale_map_config const *config = royale_map_config_get();
	struct royale_loot_plan const *plan = royale_loot_plan_get();
	long drop_ticks[GLASSED_SCREEN_MAXIMUM_PODS];
	long fall_start[GLASSED_SCREEN_MAXIMUM_PODS];
	boolean warned[GLASSED_SCREEN_MAXIMUM_PODS];
	short lines[GLASSED_SCREEN_MAXIMUM_PODS];
	short count;
	short unwarned;
	short index;

	if (!config || !plan)
		return;
	count = (short)MIN(plan->pod_count, GLASSED_SCREEN_MAXIMUM_PODS);
	for (index = 0; index < count; index++)
		drop_ticks[index] = royale_seconds_to_ticks((real)plan->pods[index].drop_second);
	memcpy(warned, glassed_screen.callout.warned, sizeof(warned));
	glassed_screen_callout_step(&glassed_screen.callout, royale_match_time(), (short)royale_phase(), royale_phase_time(),
		royale_play_start_time(), drop_ticks, count, royale_seconds_to_ticks((real)GLASSED_SCREEN_POD_WARNING_SECONDS),
		MAX(royale_seconds_to_ticks(ROYALE_LOOT_POD_FALL_SECONDS), 1), fall_start, lines);
	/* (pods sent early: their warning now, the fall itself as it is) */
	unwarned = glassed_screen_pods_unwarned(warned, lines, count);
	if (unwarned != NONE && plan->pods[unwarned].spot >= 0 && plan->pods[unwarned].spot < config->pod_spot_count)
	{
		glassed_screen_pod_tell(unwarned, GLASSED_SCREEN_POD_LINE_WARNING, fall_start[unwarned],
			&config->pod_spots[plan->pods[unwarned].spot]);
	}
	for (index = 0; index < count; index++)
	{
		short spot = plan->pods[index].spot;

		if (lines[index] == GLASSED_SCREEN_POD_LINE_NONE || spot < 0 || spot >= config->pod_spot_count)
			continue;
		glassed_screen_pod_tell(index, lines[index], fall_start[index], &config->pod_spots[spot]);
	}
}

/* the calls held, this tick: each new one's line to the local players it is
for, and the tones at their beacons */
static void glassed_screen_calls_tick(
	void)
{
	struct glassed_screen_call held[GLASSED_SCREEN_MAXIMUM_CALLS];
	struct glassed_screen_call_due due;
	long now = royale_match_time();
	short phase = (short)royale_phase();
	short count = 0;
	short local_player_index;
	short index;

	for (index = 0; index < GLASSED_SCREEN_MAXIMUM_CALLS; index++)
	{
		struct data_iterator iterator;

		if (!royale_beacon_call_get(index, &held[count].slot, &held[count].beacon, &held[count].start))
			continue;
		held[count].squad = NONE;
		data_iterator_new(&iterator, player_data);
		while (data_iterator_next(&iterator))
		{
			if (glassed_screen_slot(iterator.datum_index) == held[count].slot)
				held[count].squad = royale_squad_of(iterator.datum_index);
		}
		count++;
	}
	glassed_screen_call_step(&glassed_screen.calls, now, phase == ROYALE_PHASE_PLAY || phase == ROYALE_PHASE_ENDGAME,
		royale_seconds_to_ticks(ROYALE_BEACON_CALL_SECONDS), held, count, &due);
	for (index = 0; index < due.tone_count; index++)
	{
		real_point3d position;

		if (!royale_glassed_beacon(due.tone_beacon[index], &position))
			continue;
		position.z += 0.5f;
		royale_audio_beacon_tone(&position);
		platform_log("glassed screen: t%ld call tone at beacon %d (%.1f, %.1f, %.1f)", now, due.tone_beacon[index],
			position.x, position.y, position.z);
	}
	for (index = 0; index < due.line_count; index++)
	{
		struct glassed_screen_call const *call = &due.line[index];

		platform_log("glassed screen: t%ld call line: slot %ld at beacon %d (squad %d), since tick %ld", now, call->slot,
			call->beacon, call->squad, call->start);
		for (local_player_index = 0; local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
		{
			long player_index = local_player_get_player_index(local_player_index);

			if (player_index == NONE || !glassed_screen_call_told((short)royale_player_state(player_index),
				royale_squad_of(player_index), call->squad))
			{
				continue;
			}
			hud_print_message(local_player_index, L"A SQUAD IS CALLING A PELICAN");
			platform_log("glassed screen: t%ld call line told to local player %d (player %d)", now, local_player_index,
				(int)glassed_screen_slot(player_index));
		}
	}
}

/* the model's line: the first local player's, every GLASSED_SCREEN_LOG_SECONDS */
static void glassed_screen_log_model(
	void)
{
	struct glassed_screen_model model;
	long now = royale_match_time();
	char text[480];
	int length;
	short index;

	if (now - glassed_screen.logged_at < GLASSED_SCREEN_LOG_SECONDS * TICKS_PER_SECOND &&
		glassed_screen.logged_at != NONE)
	{
		return;
	}
	if (royale_phase() != ROYALE_PHASE_PLAY && royale_phase() != ROYALE_PHASE_ENDGAME)
		return;
	glassed_screen.logged_at = now;
	if (!glassed_screen_model_build(0, &model))
		return;
	/* (each write's length kept inside the text: snprintf gives what it
	would have written) */
	length = snprintf(text, sizeof(text), "fire %d", model.fire);
	length = PIN(length, 0, (int)sizeof(text) - 1);
	if (model.fire == GLASSED_SCREEN_FIRE_RING)
	{
		length += snprintf(text + length, sizeof(text) - (size_t)length, " at %.3f %.3f reach %.1f to %.1f", model.ring_u,
			model.ring_v, model.radius, model.target_radius);
		length = PIN(length, 0, (int)sizeof(text) - 1);
	}
	for (index = 0; index < model.count && length > 0 && length < (int)sizeof(text) - 40; index++)
	{
		struct glassed_screen_marker const *marker = &model.markers[index];
		static char const *const kinds[NUMBER_OF_GLASSED_SCREEN_MARKER_KINDS] =
			{ "you", "squad", "beacon", "gulag", "pod", "hunter", "prize" };

		length += snprintf(text + length, sizeof(text) - (size_t)length, "; %s %d %.3f %.3f",
			kinds[marker->kind], marker->index, marker->u, marker->v);
		length = PIN(length, 0, (int)sizeof(text) - 1);
		if (marker->kind == GLASSED_SCREEN_MARKER_YOU)
			length += snprintf(text + length, sizeof(text) - (size_t)length, " facing %.2f", marker->facing);
		else if (marker->kind == GLASSED_SCREEN_MARKER_POD)
			length += snprintf(text + length, sizeof(text) - (size_t)length, " state %d in %d", marker->state, marker->seconds);
		else if (marker->flags)
			length += snprintf(text + length, sizeof(text) - (size_t)length, " flags %d", marker->flags);
		length = PIN(length, 0, (int)sizeof(text) - 1);
	}
	platform_log("glassed screen: t%ld map: %d markers: %s", now, model.count, text);
}

/* ---------- the module */

void glassed_screen_start(
	struct royale_map_config const *config)
{
	(void)config;
	glassed_screen_reset();
}

void glassed_screen_reset(
	void)
{
	memset(&glassed_screen, 0, sizeof(glassed_screen));
	glassed_screen_calls_reset(&glassed_screen.calls);
	glassed_screen.logged_at = NONE;
}

void glassed_screen_tick(
	void)
{
	if (!glassed_screen_on())
		return;
	glassed_screen_pods_tick();
	glassed_screen_calls_tick();
	glassed_screen_log_model();
}
