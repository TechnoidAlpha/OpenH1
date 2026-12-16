/*
GLASSED_AI.C

The level's own AI in a Glassed game (glassed_ai.h): the Covenant's squads
the gametype's COVENANT puts on the island, on by default, and a test on
one machine. A campaign level played as a multiplayer map has no AI:
game.c's gate keeps ai_update (the host) and network_actors_drive (a
client) off in the Royale map mode (royale_map.c). Here that gate,
royale_map_ai_off, opens for a Glassed game whose Covenant or test is on,
and only then. The level's scripts and its own placement (ai_place) stay
off in every game.

The Covenant (the gametype's COVENANT, glassed_left_out's Covenant flag
clear): every machine reads the gametype at the new map, so every machine
opens the gate and puts each player on team 10 + slot (below) alike, with
one line. At the drop (INSERTION's first tick) the host draws three of the
island file's [[covenant]] squads by the match's seed on a seed of their
own (glassed_ai_squads_draw), and places each as the test places its
encounter (below), each with its actors' lines. Every machine logs each
unit each match second (a client finds them as they reach it: bipeds no
player has on the Covenant's team), and counts them at second 60 and at
RESULTS; the host tells each unit's death, each player's death and each
hit as the test does. Bots fight the units (bots.c, glassed_ai_covenant_units).

Tests (a network test's run alone: royale_test_setting, read at the new
map in a Glassed game only, so a Royale game reads neither):
HALO_GLASSED_AI_TEST=off keeps the AI off whatever the gametype says, with
no line (a run with it logs as a Glassed game did before the Covenant; on
every machine of a run, or their teams differ).
HALO_GLASSED_AI_TEST=none|<encounter>[:<delay>] turns the test on in place
of the Covenant (none: the gate opens and nothing is placed);
HALO_GLASSED_AI_KILL=<seconds> has the host kill one placed unit that many
seconds after the placement (below). A value glassed_ai_rules.c refuses
logs one line and leaves the test off. The test is one machine's: a client
of a distributed game refuses its own switch, and so does a host with
another machine in its game, each with one line, and plays as the gametype
says (glassed_ai.h).

With an encounter named, the host places it once, <delay> seconds after
PLAY begins, as a script's ai_place would (encounter_create, which needs
only the AI initialized for the map, as it is with ai_place off), on the
Covenant's team (3) and only if it is on the loaded BSP. Its actors are
found in the actor array by their encounter, at most
GLASSED_AI_MAXIMUM_TRACKED units, and only those units are followed. A
client places nothing.

The players' teams: a free-for-all puts each player on their slot
(game_engine.c), so the player in slot 3 would be the Covenant's ally.
While the AI is on, game_engine.c takes each player's team from here
instead: 10 + slot (glassed_ai_rules.h), past the allegiance table's ten
teams, where a team is every other's enemy and its own friend, so each
player is still every other player's enemy, and every AI's. The gametype
and the test's switch are read at the new map, before the players are added and before
any of their units exists, so a unit takes the team when it is made and no
actor's knowledge of a team is left stale. Slots 118 and up (a game of
more than 118 players at once) keep their slot's team, told once.

The test's log, each line starting "glassed ai: ": the test at the new
map; the placement (encounter, BSP, team before and after, the difficulty that sets
the count, the count, the match and game ticks), each living player's place
and distance to the encounter's first starting location, and each actor
with its unit's tag; then each second each followed unit (place, body and
shield, team, and its actor's active, dormant, combat status and action),
their sum, and each player one of them hit in the second just gone; each
unit's death once, on its tick; each player's death once, with the object
that did the most damage and the last hit, and whether each is a placed
unit; the count alive and dead when RESULTS starts. With none, the
number of actors each second from PLAY's start, so a match with the gate
open and nothing placed shows it made none. Every line comes from the
game's ticks and state, nothing from a clock, so two runs of one seed log
the same.

The test kill: no bot shoots the test's AI (bots fight the Covenant's
units alone), so a death of one needs a push. From HALO_GLASSED_AI_KILL seconds after the placement,
once a second, the host calls unit_kill (as the gulag does) on the first
living followed unit whose actor is awake, until one is; unit_kill only
marks it, and the death comes in its object's damage update. The kill is
logged with the actor's state and the weapon held; a second later, whether
the body is still there and where the weapon is and who holds it; two
seconds after, once, if the unit has still not died. None holds a Royale
lane's own prefix, so the lines the Royale logs are compared by stay as
they are.
*/

#include "cseries.h"
#include "ai/actors.h"
#include "ai/ai_scenario_definitions.h"
#include "ai/encounters.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "game/players.h"
#include "math/real_math.h"
#include "memory/data.h"
#include "networking/network_game_globals.h"
#include "networking/network_server_manager.h"
#include "objects/objects.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "tag_files/tag_files.h"
#include "tag_files/tag_groups.h"
#include "units/units.h"
#include "royale.h"
#include "royale_map.h"
#include "glassed_ai_rules.h"
#include "glassed_ai.h"

#include <stdio.h>
#include <string.h>

void platform_log(char const *format, ...);

/* the most of a refused value a log line shows */
#define GLASSED_AI_SHOWN_MAXIMUM 40
/* the units of the placed encounters followed */
#define GLASSED_AI_MAXIMUM_TRACKED 32
/* the match second every machine counts its Covenant's units at */
#define GLASSED_AI_COUNT_SECOND 60

static struct
{
	/* the AI's gate open: the gametype's Covenant, or the test's switch
	taken at the new map */
	boolean on;
	/* (every machine's) the gametype's Covenant: the squads drawn and
	placed (the host's, at the drop), the match second last logged, the
	count at second 60 logged, and each followed unit's end shown by its
	second's line */
	boolean covenant;
	boolean squads_drawn;
	long last_second;
	boolean counted;
	boolean tracked_shown[GLASSED_AI_MAXIMUM_TRACKED];
	struct glassed_ai_test test;
	/* seconds from the placement to the test kill, 0 for none */
	long kill_seconds;
	/* the placement tried (once), and made (actors created) */
	boolean tried;
	boolean placed;
	long placed_time;
	long encounter_index;
	boolean results_logged;
	/* the placed encounter's units (datum indices, so a reused index is
	not taken for one), their death or loss logged */
	short tracked_count;
	long tracked_unit[GLASSED_AI_MAXIMUM_TRACKED];
	boolean tracked_ended[GLASSED_AI_MAXIMUM_TRACKED];
	/* the test kill: made (on kill_time), the unit and the weapon it held,
	the wait for an awake unit told, the late death told */
	boolean killed;
	long kill_time;
	long kill_unit;
	long kill_weapon;
	boolean kill_wait_told;
	boolean kill_late_told;
	/* a slot past the test's teams told */
	boolean team_slots_told;
	/* each player's living unit, by slot, until its death is logged */
	long player_unit[ROYALE_MAXIMUM_PLAYERS];
} glassed_ai;

static void glassed_ai_clear(
	void)
{
	short slot;

	csmemset(&glassed_ai, 0, sizeof(glassed_ai));
	glassed_ai.last_second = NONE;
	glassed_ai.kill_unit = NONE;
	glassed_ai.kill_weapon = NONE;
	for (slot = 0; slot < ROYALE_MAXIMUM_PLAYERS; slot++)
		glassed_ai.player_unit[slot] = NONE;
}

/* a refused value as a log line shows it: letters, digits, _ and : as they
are, anything else as ?, so no line can hold another lane's prefix; TRUE
when it was cut short */
static boolean glassed_ai_shown(
	char const *value,
	char *shown)
{
	short length;

	for (length = 0; value[length] && length < GLASSED_AI_SHOWN_MAXIMUM; length++)
	{
		char character = value[length];

		shown[length] = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
			(character >= '0' && character <= '9') || character == '_' || character == ':' ? character : '?';
	}
	shown[length] = 0;
	return value[length] != 0;
}

static long glassed_ai_absolute(
	long datum_index)
{
	return datum_index == NONE ? NONE : (long)DATUM_INDEX_TO_ABSOLUTE_INDEX(datum_index);
}

/* a followed unit, while it is still a biped: NULL once its index names
something else */
static struct unit_datum *glassed_ai_tracked_unit(
	short tracked)
{
	return (struct unit_datum *)object_try_and_get_and_verify_type(glassed_ai.tracked_unit[tracked],
		_object_mask_biped);
}

/* the object one of the followed units (whole handles, salt and all: an
object made later in a followed unit's freed slot is not one) */
static boolean glassed_ai_is_tracked(
	long object_index)
{
	short tracked;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		if (glassed_ai.tracked_unit[tracked] == object_index)
			return TRUE;
	}
	return FALSE;
}

/* a player's unit, if it lives */
static struct unit_datum *glassed_ai_living_player_unit(
	struct player_datum const *player)
{
	struct unit_datum *unit = player->unit_index != NONE ? unit_try_and_get(player->unit_index) : NULL;

	return unit && !TEST_FLAG(unit->object.damage_flags, _object_dead_bit) ? unit : NULL;
}

/* the nearest living player's distance to the point, -1 for none */
static real glassed_ai_nearest_player(
	real_point3d const *point)
{
	struct data_iterator iterator;
	struct player_datum *player;
	real nearest = -1.0f;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		real_point3d origin;
		real distance;

		if (!glassed_ai_living_player_unit(player))
			continue;
		object_get_origin(player->unit_index, &origin);
		distance = distance3d(&origin, point);
		if (nearest < 0.0f || distance < nearest)
			nearest = distance;
	}
	return nearest;
}

/* the encounter's first starting location (its first squad that has one) */
static boolean glassed_ai_encounter_point(
	struct encounter_definition *encounter,
	real_point3d *point)
{
	short squad_index;

	for (squad_index = 0; squad_index < encounter->squads.count; squad_index++)
	{
		struct squad_definition *squad = TAG_BLOCK_GET_ELEMENT(&encounter->squads, squad_index,
			struct squad_definition);

		if (squad->starting_locations.count > 0)
		{
			*point = TAG_BLOCK_GET_ELEMENT(&squad->starting_locations, 0, struct actor_starting_location)->position;
			return TRUE;
		}
	}
	return FALSE;
}

/* (the host's) an encounter placed by name as a script's ai_place would
(encounter_create) on the Covenant's team, if it is on the loaded BSP, and
its actors' units followed (up to GLASSED_AI_MAXIMUM_TRACKED in all): its
index, or NONE when it placed none (told). Its team before, the count of its
actors and their encounter index (a datum index) returned */
static long glassed_ai_create(
	char const *name,
	short *team_before,
	short *count,
	long *actors_encounter_index)
{
	struct scenario *scenario = global_scenario_get();
	long index = encounter_get_by_name(name);
	struct encounter_definition *encounter;
	struct encounter_datum *datum;
	struct data_iterator iterator;
	struct actor_datum *actor;

	*count = 0;
	*actors_encounter_index = NONE;
	if (index == NONE)
	{
		platform_log("glassed ai: encounter %s not found at match tick %ld: nothing placed", name, royale_match_time());
		return NONE;
	}
	encounter = TAG_BLOCK_GET_ELEMENT(&scenario->ai_encounters, index, struct encounter_definition);
	if (encounter->runtime_structure_bsp_reference_index != NONE &&
		encounter->runtime_structure_bsp_reference_index != global_structure_bsp_index)
	{
		platform_log("glassed ai: encounter %ld %s is on bsp %d, bsp %d is loaded: nothing placed", index,
			encounter->name, (int)encounter->runtime_structure_bsp_reference_index, (int)global_structure_bsp_index);
		return NONE;
	}
	datum = encounter_get(index);
	*team_before = datum->team_index;
	datum->team_index = GLASSED_AI_TEAM_COVENANT;
	encounter_create(index, NONE, NONE);
	data_iterator_new(&iterator, actor_data);
	while ((actor = (struct actor_datum *)data_iterator_next(&iterator)) != NULL)
	{
		if (actor->meta.encounter_index == NONE || glassed_ai_absolute(actor->meta.encounter_index) != index)
			continue;
		if (*actors_encounter_index == NONE)
			*actors_encounter_index = actor->meta.encounter_index;
		(*count)++;
		if (actor->meta.unit_index != NONE && glassed_ai.tracked_count < GLASSED_AI_MAXIMUM_TRACKED)
			glassed_ai.tracked_unit[glassed_ai.tracked_count++] = actor->meta.unit_index;
	}
	if (*count == 0)
	{
		platform_log("glassed ai: encounter %ld %s created no actors at match tick %ld (difficulty %d)", index,
			encounter->name, royale_match_time(), (int)game_difficulty_level_get());
		return NONE;
	}
	return index;
}

/* each actor of a placed encounter, with its unit's place, team and tag */
static void glassed_ai_log_actors(
	long index)
{
	struct data_iterator iterator;
	struct actor_datum *actor;

	data_iterator_new(&iterator, actor_data);
	while ((actor = (struct actor_datum *)data_iterator_next(&iterator)) != NULL)
	{
		real_point3d origin = { 0.0f, 0.0f, 0.0f };
		struct unit_datum *unit;

		if (actor->meta.encounter_index == NONE || glassed_ai_absolute(actor->meta.encounter_index) != index)
			continue;
		unit = actor->meta.unit_index != NONE ? unit_try_and_get(actor->meta.unit_index) : NULL;
		if (unit)
			object_get_origin(actor->meta.unit_index, &origin);
		platform_log("glassed ai: actor %ld unit %ld type %d team %d (unit team %d) squad %d at (%.2f %.2f %.2f), %s",
			glassed_ai_absolute(iterator.datum_index), glassed_ai_absolute(actor->meta.unit_index),
			(int)actor->meta.type, (int)actor->meta.team_index, unit ? (int)unit->object.owner_team_index : -1,
			(int)actor->meta.squad_index, origin.x, origin.y, origin.z,
			unit ? tag_get_name(unit->definition_index) : "(no unit)");
	}
}

/* the host's placement of the test's encounter (glassed_ai_create), and its
actors found and logged */
static void glassed_ai_place(
	void)
{
	struct scenario *scenario = global_scenario_get();
	struct encounter_definition *encounter;
	struct data_iterator iterator;
	struct player_datum *player;
	real_point3d point = { 0.0f, 0.0f, 0.0f };
	boolean located;
	short team_before;
	long actors_encounter_index;
	short count;
	long index = glassed_ai_create(glassed_ai.test.encounter, &team_before, &count, &actors_encounter_index);

	if (index == NONE)
		return;
	encounter = TAG_BLOCK_GET_ELEMENT(&scenario->ai_encounters, index, struct encounter_definition);
	glassed_ai.placed = TRUE;
	glassed_ai.placed_time = royale_match_time();
	glassed_ai.encounter_index = index;
	located = glassed_ai_encounter_point(encounter, &point);
	platform_log("glassed ai: placed encounter %ld %s, bsp %d, team %d then %d, difficulty %d, %d actors (%d units"
		" followed), at match tick %ld game tick %ld; the nearest living player %.1f from its first starting location"
		" (%.1f %.1f %.1f); the actors' encounter index 0x%lx, absolute %ld", index, encounter->name,
		(int)encounter->runtime_structure_bsp_reference_index, (int)team_before, (int)encounter_get(index)->team_index,
		(int)game_difficulty_level_get(), (int)count, (int)glassed_ai.tracked_count, royale_match_time(),
		(long)game_time_get(), located ? glassed_ai_nearest_player(&point) : -1.0f, point.x, point.y, point.z,
		(unsigned long)actors_encounter_index, glassed_ai_absolute(actors_encounter_index));
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		struct unit_datum *unit = glassed_ai_living_player_unit(player);
		real_point3d origin;

		if (!unit)
			continue;
		object_get_origin(player->unit_index, &origin);
		platform_log("glassed ai: player %ld team %ld (unit team %d) at (%.2f %.2f %.2f), %.1f from the encounter's"
			" point", glassed_ai_absolute(iterator.datum_index), player->team_index, (int)unit->object.owner_team_index,
			origin.x, origin.y, origin.z, located ? distance3d(&origin, &point) : -1.0f);
	}
	glassed_ai_log_actors(index);
}

/* each followed unit's death, or its loss as a biped, once, on its tick */
static void glassed_ai_deaths(
	void)
{
	short tracked;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit;
		short attacker;
		short most = NONE;

		if (glassed_ai.tracked_ended[tracked])
			continue;
		unit = glassed_ai_tracked_unit(tracked);
		if (!unit)
		{
			glassed_ai.tracked_ended[tracked] = TRUE;
			platform_log("glassed ai: unit %ld no longer a biped at match tick %ld",
				glassed_ai_absolute(glassed_ai.tracked_unit[tracked]), royale_match_time());
			continue;
		}
		if (!TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
			continue;
		glassed_ai.tracked_ended[tracked] = TRUE;
		for (attacker = 0; attacker < MAXIMUM_ATTACKERS_PER_UNIT; attacker++)
		{
			if (unit->unit.attackers[attacker].damage_inflicted > 0.0f && (most == NONE ||
				unit->unit.attackers[attacker].damage_inflicted > unit->unit.attackers[most].damage_inflicted))
			{
				most = attacker;
			}
		}
		platform_log("glassed ai: unit %ld died at match tick %ld game tick %ld, most damage by object %ld player %ld"
			" (%.2f)", glassed_ai_absolute(glassed_ai.tracked_unit[tracked]), royale_match_time(),
			(long)game_time_get(), most == NONE ? NONE : glassed_ai_absolute(unit->unit.attackers[most].object_index),
			most == NONE ? NONE : glassed_ai_absolute(unit->unit.attackers[most].player_index),
			most == NONE ? 0.0f : unit->unit.attackers[most].damage_inflicted);
	}
}

/* from the placement, each player's death once, on its tick or the next:
the object that did that unit the most damage and the one that hit it last,
each told as a placed unit or not. Royale's own line of a death to no
player says "to slot -1" and cannot name the unit. */
static void glassed_ai_player_deaths(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	short slot;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		long index = glassed_ai_absolute(iterator.datum_index);

		if (index >= 0 && index < ROYALE_MAXIMUM_PLAYERS && glassed_ai_living_player_unit(player))
			glassed_ai.player_unit[index] = player->unit_index;
	}
	for (slot = 0; slot < ROYALE_MAXIMUM_PLAYERS; slot++)
	{
		struct unit_datum *unit;
		short attacker;
		short most = NONE;
		short last = NONE;

		if (glassed_ai.player_unit[slot] == NONE)
			continue;
		unit = (struct unit_datum *)object_try_and_get_and_verify_type(glassed_ai.player_unit[slot],
			_object_mask_biped);
		if (unit && !TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
			continue;
		glassed_ai.player_unit[slot] = NONE;
		if (!unit)
			continue;
		for (attacker = 0; attacker < MAXIMUM_ATTACKERS_PER_UNIT; attacker++)
		{
			struct unit_attacker const *hit = &unit->unit.attackers[attacker];

			if (hit->object_index == NONE || hit->damage_inflicted <= 0.0f)
				continue;
			if (most == NONE || hit->damage_inflicted > unit->unit.attackers[most].damage_inflicted)
				most = attacker;
			if (last == NONE || hit->game_time_stamp > unit->unit.attackers[last].game_time_stamp)
				last = attacker;
		}
		platform_log("glassed ai: t%ld player %d team %d died: most damage by object %ld (%s, %.2f), last hit by"
			" object %ld (%s)", royale_match_time(), (int)slot, (int)unit->object.owner_team_index,
			most == NONE ? NONE : glassed_ai_absolute(unit->unit.attackers[most].object_index),
			most == NONE ? "none" : glassed_ai_is_tracked(unit->unit.attackers[most].object_index) ? "a placed unit" :
				"not a placed unit", most == NONE ? 0.0f : unit->unit.attackers[most].damage_inflicted,
			last == NONE ? NONE : glassed_ai_absolute(unit->unit.attackers[last].object_index),
			last == NONE ? "none" : glassed_ai_is_tracked(unit->unit.attackers[last].object_index) ? "a placed unit" :
				"not a placed unit");
	}
}

/* each player a followed unit hit in the second just gone */
static void glassed_ai_hits(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	long now = game_time_get();

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		struct unit_datum *target = player->unit_index != NONE ? unit_try_and_get(player->unit_index) : NULL;
		short attacker;

		if (!target)
			continue;
		for (attacker = 0; attacker < MAXIMUM_ATTACKERS_PER_UNIT; attacker++)
		{
			struct unit_attacker const *hit = &target->unit.attackers[attacker];

			if (hit->object_index == NONE || hit->damage_inflicted <= 0.0f ||
				now - (long)hit->game_time_stamp >= TICKS_PER_SECOND || !glassed_ai_is_tracked(hit->object_index))
			{
				continue;
			}
			platform_log("glassed ai: t%ld player %ld team %ld hit by unit %ld (%.2f so far), h%.2f/%.2f",
				royale_match_time(), glassed_ai_absolute(iterator.datum_index), player->team_index,
				glassed_ai_absolute(hit->object_index), hit->damage_inflicted, target->object.body_vitality,
				target->object.shield_vitality);
		}
	}
}

/* once a second from the placement: each living followed unit, the sum,
and each player a followed unit hit in the second just gone */
static void glassed_ai_second(
	void)
{
	short tracked;
	short alive = 0;
	real nearest = -1.0f;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit;
		struct actor_datum *actor;
		real_point3d origin;
		real distance;

		if (glassed_ai.tracked_ended[tracked] || (unit = glassed_ai_tracked_unit(tracked)) == NULL)
			continue;
		alive++;
		object_get_origin(glassed_ai.tracked_unit[tracked], &origin);
		distance = glassed_ai_nearest_player(&origin);
		if (distance >= 0.0f && (nearest < 0.0f || distance < nearest))
			nearest = distance;
		actor = unit->unit.actor_index != NONE ? actor_try_and_get(unit->unit.actor_index) : NULL;
		if (actor)
		{
			platform_log("glassed ai: t%ld unit %ld (%.2f %.2f %.2f) h%.2f/%.2f team %d | actor %ld active %d dormant %d"
				" combat %d action %d", royale_match_time(), glassed_ai_absolute(glassed_ai.tracked_unit[tracked]),
				origin.x, origin.y, origin.z, unit->object.body_vitality, unit->object.shield_vitality,
				(int)unit->object.owner_team_index, glassed_ai_absolute(unit->unit.actor_index), (int)actor->meta.active,
				(int)actor->meta.dormant, (int)actor->state.combat_status, (int)actor->state.action);
		}
		else
		{
			platform_log("glassed ai: t%ld unit %ld (%.2f %.2f %.2f) h%.2f/%.2f team %d | no actor", royale_match_time(),
				glassed_ai_absolute(glassed_ai.tracked_unit[tracked]), origin.x, origin.y, origin.z,
				unit->object.body_vitality, unit->object.shield_vitality, (int)unit->object.owner_team_index);
		}
	}
	platform_log("glassed ai: t%ld %d alive %d dead, the nearest living player %.1f from a living unit",
		royale_match_time(), (int)alive, (int)(glassed_ai.tracked_count - alive), nearest);
	glassed_ai_hits();
}

/* the test kill, tried once a second from its time: the first living
followed unit whose actor is awake */
static void glassed_ai_kill(
	void)
{
	short tracked;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit;
		struct actor_datum *actor;
		short weapon_slot;

		if (glassed_ai.tracked_ended[tracked] || (unit = glassed_ai_tracked_unit(tracked)) == NULL ||
			TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
		{
			continue;
		}
		actor = unit->unit.actor_index != NONE ? actor_try_and_get(unit->unit.actor_index) : NULL;
		if (!actor || actor->meta.dormant)
			continue;
		weapon_slot = unit->unit.current_weapon_index;
		glassed_ai.killed = TRUE;
		glassed_ai.kill_time = royale_match_time();
		glassed_ai.kill_unit = glassed_ai.tracked_unit[tracked];
		glassed_ai.kill_weapon = weapon_slot >= 0 && weapon_slot < MAXIMUM_WEAPONS_PER_UNIT ?
			unit->unit.weapon_object_indices[weapon_slot] : NONE;
		platform_log("glassed ai: test kill of unit %ld at match tick %ld: h%.2f/%.2f, actor %ld active %d dormant %d"
			" combat %d action %d, weapon %ld %s", glassed_ai_absolute(glassed_ai.kill_unit), glassed_ai.kill_time,
			unit->object.body_vitality, unit->object.shield_vitality, glassed_ai_absolute(unit->unit.actor_index),
			(int)actor->meta.active, (int)actor->meta.dormant, (int)actor->state.combat_status,
			(int)actor->state.action, glassed_ai_absolute(glassed_ai.kill_weapon),
			glassed_ai.kill_weapon != NONE && object_try_and_get(glassed_ai.kill_weapon) ?
				tag_get_name(object_try_and_get(glassed_ai.kill_weapon)->definition_index) : "(none held)");
		unit_kill(glassed_ai.kill_unit);
		return;
	}
	if (!glassed_ai.kill_wait_told)
	{
		glassed_ai.kill_wait_told = TRUE;
		platform_log("glassed ai: test kill due at match tick %ld: no living unit awake, trying each second",
			royale_match_time());
	}
}

/* a second after the test kill: the body and the weapon; two seconds
after, a unit not yet dead, once */
static void glassed_ai_kill_after(
	long time)
{
	struct unit_datum *unit = (struct unit_datum *)object_try_and_get_and_verify_type(glassed_ai.kill_unit,
		_object_mask_biped);

	if (time == glassed_ai.kill_time + TICKS_PER_SECOND)
	{
		struct object_datum *weapon = glassed_ai.kill_weapon != NONE ? object_try_and_get(glassed_ai.kill_weapon) : NULL;
		real_point3d origin = { 0.0f, 0.0f, 0.0f };

		if (weapon)
			object_get_origin(glassed_ai.kill_weapon, &origin);
		platform_log("glassed ai: a second after the test kill: unit %ld body %s (dead %d), weapon %ld %s at"
			" (%.2f %.2f %.2f), held by %ld%s", glassed_ai_absolute(glassed_ai.kill_unit), unit ? "still there" : "gone",
			unit ? (int)TEST_FLAG(unit->object.damage_flags, _object_dead_bit) : -1,
			glassed_ai_absolute(glassed_ai.kill_weapon), weapon ? "there" : "gone", origin.x, origin.y, origin.z,
			weapon ? glassed_ai_absolute(weapon->object.parent_object_index) : NONE,
			weapon && weapon->object.parent_object_index == NONE ? " (none held)" : "");
	}
	if (!glassed_ai.kill_late_told && time >= glassed_ai.kill_time + 2 * TICKS_PER_SECOND && unit &&
		!TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
	{
		glassed_ai.kill_late_told = TRUE;
		platform_log("glassed ai: unit %ld not dead 2 seconds after the test kill (match tick %ld)",
			glassed_ai_absolute(glassed_ai.kill_unit), time);
	}
}

/* with none: the actors in the actor array, once a second from PLAY */
static void glassed_ai_count_actors(
	void)
{
	struct data_iterator iterator;
	long count = 0;

	data_iterator_new(&iterator, actor_data);
	while (data_iterator_next(&iterator))
		count++;
	platform_log("glassed ai: t%ld %ld actors", royale_match_time(), count);
}

/* ---- the Covenant for real (the gametype's COVENANT) */

/* (the host's, at the drop) the match's squads drawn from the island
file's (glassed_ai_squads_draw) and each placed (glassed_ai_create) */
static void glassed_ai_squads_place(
	void)
{
	struct royale_glassed_config const *glassed = royale_glassed_config_get();
	short drawn[GLASSED_AI_SQUADS_LISTED_MAXIMUM];
	char text[GLASSED_AI_SQUADS_DRAWN * (ROYALE_GLASSED_ENCOUNTER_NAME_LENGTH + 8)];
	short length = 0;
	short count;
	short index;

	glassed_ai.squads_drawn = TRUE;
	if (!glassed || glassed->covenant_count == 0)
	{
		platform_log("glassed ai: the island file lists no Covenant squads: none placed");
		return;
	}
	count = glassed_ai_squads_draw(royale_match_seed(), glassed->covenant_count, GLASSED_AI_SQUADS_DRAWN, drawn);
	text[0] = 0;
	for (index = 0; index < count; index++)
	{
		snprintf(text + length, sizeof(text) - (size_t)length, " %s:%d", glassed->covenant[drawn[index]].encounter,
			drawn[index]);
		length = (short)strlen(text);
	}
	platform_log("glassed ai: drew %d of %d squads by the match's seed %08lx at match tick %ld:%s", count,
		glassed->covenant_count, royale_match_seed(), royale_match_time(), text);
	for (index = 0; index < count; index++)
	{
		struct royale_glassed_covenant const *squad = &glassed->covenant[drawn[index]];
		short team_before = NONE;
		short actors;
		long actors_encounter_index;
		short followed = glassed_ai.tracked_count;
		long encounter_index = glassed_ai_create(squad->encounter, &team_before, &actors, &actors_encounter_index);

		if (encounter_index == NONE)
			continue;
		glassed_ai.placed = TRUE;
		platform_log("glassed ai: placed squad %d %s (encounter %ld), team %d then %d, difficulty %d, %d actors (%d units"
			" followed), guarding the loot at (%.2f %.2f %.2f), at match tick %ld", drawn[index], squad->encounter,
			encounter_index, (int)team_before, GLASSED_AI_TEAM_COVENANT, (int)game_difficulty_level_get(), (int)actors,
			(int)(glassed_ai.tracked_count - followed), squad->loot.x, squad->loot.y, squad->loot.z,
			royale_match_time());
		glassed_ai_log_actors(encounter_index);
	}
}

/* (a client's) the Covenant's units it has not found yet: bipeds no player
has on the Covenant's team, in the order its objects are held */
static void glassed_ai_find(
	void)
{
	struct object_iterator iterator;

	object_iterator_new(&iterator, _object_mask_biped, 0);
	while (object_iterator_next(&iterator) && glassed_ai.tracked_count < GLASSED_AI_MAXIMUM_TRACKED)
	{
		struct unit_datum *unit = unit_get(iterator.index);

		if (unit->unit.player_index != NONE || unit->object.owner_team_index != GLASSED_AI_TEAM_COVENANT ||
			glassed_ai_is_tracked(iterator.index))
		{
			continue;
		}
		glassed_ai.tracked_unit[glassed_ai.tracked_count++] = iterator.index;
	}
}

/* each match second, every machine: each followed unit while it lives, and
on the second its death or its loss shows, once (an object's index is the
same on every machine, so two machines' lines can be set side by side) */
static void glassed_ai_units_second(
	long second)
{
	short tracked;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit;
		real_point3d origin;
		boolean dead;

		if (glassed_ai.tracked_shown[tracked])
			continue;
		unit = glassed_ai_tracked_unit(tracked);
		if (!unit)
		{
			glassed_ai.tracked_shown[tracked] = TRUE;
			platform_log("glassed ai: unit %ld second %ld gone", glassed_ai_absolute(glassed_ai.tracked_unit[tracked]),
				second);
			continue;
		}
		dead = TEST_FLAG(unit->object.damage_flags, _object_dead_bit);
		glassed_ai.tracked_shown[tracked] = dead;
		object_get_origin(glassed_ai.tracked_unit[tracked], &origin);
		platform_log("glassed ai: unit %ld second %ld at (%.2f, %.2f, %.2f) h%.2f/%.2f team %d dead %d",
			glassed_ai_absolute(glassed_ai.tracked_unit[tracked]), second, origin.x, origin.y, origin.z,
			unit->object.body_vitality, unit->object.shield_vitality, (int)unit->object.owner_team_index, (int)dead);
	}
}

/* every machine's count of the Covenant's units it follows */
static void glassed_ai_count_line(
	char const *when)
{
	short tracked;
	short alive = 0;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit = glassed_ai_tracked_unit(tracked);

		alive += unit && !TEST_FLAG(unit->object.damage_flags, _object_dead_bit);
	}
	platform_log("glassed ai: %s: this machine follows %d Covenant units, %d alive, %d dead or gone", when,
		(int)glassed_ai.tracked_count, (int)alive, (int)(glassed_ai.tracked_count - alive));
}

/* the gametype's Covenant, each tick from the drop: the host draws and
places the squads and tells each unit's death and each player's; every
machine (a client finding the units as they reach it) logs each unit each
second and counts them at second 60 and at RESULTS */
static void glassed_ai_covenant_tick(
	void)
{
	enum royale_phase phase = royale_phase();
	long second;

	if (phase < ROYALE_PHASE_INSERTION)
		return;
	second = royale_match_time() / TICKS_PER_SECOND;
	if (!network_game_distributed_client())
	{
		if (!glassed_ai.squads_drawn)
			glassed_ai_squads_place();
		if (glassed_ai.placed)
		{
			glassed_ai_deaths();
			glassed_ai_player_deaths();
		}
	}
	else if (second != glassed_ai.last_second)
		glassed_ai_find();
	if (second != glassed_ai.last_second)
	{
		glassed_ai_units_second(second);
		if (!network_game_distributed_client() && glassed_ai.placed)
			glassed_ai_hits();
		glassed_ai.last_second = second;
	}
	if (!glassed_ai.counted && second >= GLASSED_AI_COUNT_SECOND)
	{
		glassed_ai.counted = TRUE;
		glassed_ai_count_line("at second 60");
	}
	if (!glassed_ai.results_logged && phase == ROYALE_PHASE_RESULTS)
	{
		glassed_ai.results_logged = TRUE;
		glassed_ai_count_line("at results");
	}
}

short glassed_ai_covenant_units(
	long const **units)
{
	*units = glassed_ai.tracked_unit;
	return glassed_ai.covenant ? glassed_ai.tracked_count : 0;
}

boolean royale_map_ai_off(
	void)
{
	return royale_map_mode() && !(royale_glassed() && glassed_ai.on);
}

long glassed_ai_free_for_all_team(
	long slot)
{
	long team;

	if (!(royale_glassed() && glassed_ai.on))
		return slot;
	team = glassed_ai_player_team(slot);
	if (team != NONE)
		return team;
	if (!glassed_ai.team_slots_told)
	{
		glassed_ai.team_slots_told = TRUE;
		platform_log("glassed ai: slot %ld refused a team past the AI's: the test's teams (%d + slot) stop at slot %d,"
			" so it keeps team %ld, which slot %ld's may be too", slot, GLASSED_AI_PLAYER_TEAM_FIRST,
			GLASSED_AI_TEAM_SLOTS - 1, slot, slot - GLASSED_AI_PLAYER_TEAM_FIRST);
	}
	return slot;
}

/* the test's switches at the new map: TRUE when the test is taken (on, on
this one machine), FALSE when it is refused (told: then the gametype
decides) */
static boolean glassed_ai_test_take(
	char const *test_value,
	char const *kill_value,
	boolean covenant)
{
	struct glassed_ai_test test;
	long kill_seconds = 0;
	char shown[GLASSED_AI_SHOWN_MAXIMUM + 1];
	boolean cut;
	struct network_game_server *server;
	long remote;
	/* (what a refused test leaves: the gametype's) */
	char const *left = covenant ? "this machine plays the gametype's Covenant, as the other machines do" :
		"this machine keeps the AI off and each player on its slot's team";

	if (network_game_distributed_client())
	{
		platform_log("glassed ai: HALO_GLASSED_AI_TEST ignored on a client of a distributed game: the test is the host's"
			" alone; %s", left);
		return FALSE;
	}
	/* (and a host with a client: a client cannot learn the host's switch, so
	the host keeps the teams the client puts its players on) */
	server = global_network_game_server_get();
	remote = server ? network_game_server_port_remote_machine_count(server, FALSE) : 0;
	if (remote > 0)
	{
		platform_log("glassed ai: HALO_GLASSED_AI_TEST ignored: %ld other machine%s in this game, and the test is one"
			" machine's; %s", remote, remote == 1 ? "" : "s", covenant ? left :
			"the AI stays off and each player on its slot's team, as on the other machines");
		return FALSE;
	}
	if (!glassed_ai_test_parse(test_value, &test))
	{
		cut = glassed_ai_shown(test_value, shown);
		platform_log("glassed ai: HALO_GLASSED_AI_TEST refused (%s%s): off, none, or a name of 1 to %d letters, digits"
			" and _ with :<0 to %d seconds> if wanted; %s", shown, cut ? "..." : "", GLASSED_AI_TEST_NAME_MAXIMUM,
			GLASSED_AI_TEST_MAXIMUM_DELAY, covenant ? "the gametype's Covenant is played" : "the test is off");
		return FALSE;
	}
	if (kill_value && !glassed_ai_kill_parse(kill_value, &kill_seconds))
	{
		cut = glassed_ai_shown(kill_value, shown);
		platform_log("glassed ai: HALO_GLASSED_AI_KILL refused (%s%s): whole seconds %d to %d; %s", shown,
			cut ? "..." : "", GLASSED_AI_KILL_MINIMUM, GLASSED_AI_KILL_MAXIMUM,
			covenant ? "the gametype's Covenant is played" : "the test is off");
		return FALSE;
	}
	glassed_ai.on = TRUE;
	glassed_ai.test = test;
	glassed_ai.kill_seconds = kill_seconds;
	if (test.place && kill_seconds)
	{
		platform_log("glassed ai: test on: encounter %s %ld s into play, kill %ld s after the placement",
			test.encounter, test.delay_seconds, kill_seconds);
	}
	else if (test.place)
		platform_log("glassed ai: test on: encounter %s %ld s into play, kill off", test.encounter, test.delay_seconds);
	else
	{
		platform_log("glassed ai: test on: none (the gate open, nothing placed), kill %s",
			kill_seconds ? "set, unused" : "off");
	}
	return TRUE;
}

void glassed_ai_new_map(
	void)
{
	char const *test_value;
	char const *kill_value;
	struct glassed_ai_test test;
	boolean covenant;
	struct royale_glassed_config const *glassed;

	glassed_ai_clear();
	if (!royale_glassed())
		return;
	test_value = royale_test_setting("HALO_GLASSED_AI_TEST");
	kill_value = royale_test_setting("HALO_GLASSED_AI_KILL");
	covenant = !TEST_FLAG(game_variant_options_get()->glassed_left_out, _glassed_left_out_covenant_bit);
	/* (a test's off: no AI at all, whatever the gametype says, and not a
	line, so a game with it logs as a Glassed game did before the
	Covenant) */
	if (test_value && glassed_ai_test_parse(test_value, &test) && test.off)
		return;
	if (test_value && glassed_ai_test_take(test_value, kill_value, covenant))
		return;
	if (!covenant)
		return;
	glassed = royale_glassed_config_get();
	glassed_ai.on = TRUE;
	glassed_ai.covenant = TRUE;
	platform_log("glassed ai: the Covenant on (the gametype's COVENANT): the AI's gate open, each player on team %d +"
		" slot; %s %d of the island file's %d squads at the drop", GLASSED_AI_PLAYER_TEAM_FIRST,
		network_game_distributed_client() ? "the host draws and places" : "this machine draws and places",
		GLASSED_AI_SQUADS_DRAWN, glassed ? (int)glassed->covenant_count : 0);
}

void glassed_ai_reset(
	void)
{
	glassed_ai_clear();
}

void glassed_ai_tick(
	void)
{
	long time = royale_match_time();

	if (glassed_ai.covenant)
	{
		glassed_ai_covenant_tick();
		return;
	}
	if (!glassed_ai.on || network_game_distributed_client() || royale_phase() < ROYALE_PHASE_PLAY)
		return;
	if (!glassed_ai.test.place)
	{
		if ((time - royale_play_start_time()) % TICKS_PER_SECOND == 0)
			glassed_ai_count_actors();
		return;
	}
	if (!glassed_ai.tried && time >= royale_play_start_time() + glassed_ai.test.delay_seconds * TICKS_PER_SECOND)
	{
		glassed_ai.tried = TRUE;
		glassed_ai_place();
	}
	if (!glassed_ai.placed)
		return;
	glassed_ai_deaths();
	glassed_ai_player_deaths();
	if (glassed_ai.kill_seconds && !glassed_ai.killed &&
		time >= glassed_ai.placed_time + glassed_ai.kill_seconds * TICKS_PER_SECOND &&
		(time - glassed_ai.placed_time) % TICKS_PER_SECOND == 0)
	{
		glassed_ai_kill();
	}
	if (glassed_ai.killed)
		glassed_ai_kill_after(time);
	if (time > glassed_ai.placed_time && (time - glassed_ai.placed_time) % TICKS_PER_SECOND == 0)
		glassed_ai_second();
	if (!glassed_ai.results_logged && royale_phase() >= ROYALE_PHASE_RESULTS)
	{
		short tracked;
		short alive = 0;

		glassed_ai.results_logged = TRUE;
		for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
			alive += !glassed_ai.tracked_ended[tracked];
		platform_log("glassed ai: results at match tick %ld: %d alive %d dead", time, (int)alive,
			(int)(glassed_ai.tracked_count - alive));
	}
}
