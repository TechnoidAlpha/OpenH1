/*
ALLY_WEAPON_SWAP.C

Halo 2's weapon swap with an ally, in the campaign (game.ally_weapon_swap,
on by default; network_standard_ally_weapon_swap). A player on foot beside
an armed ally (an AI on the player's side: game_team_is_ally, a marine, the
crew, Sergeant Johnson, whoever the level's scripts make one), facing it, is
offered "Hold <action> to swap weapons" (hud.c), and the hold that swaps a
weapon on the ground (player_control.c's minimum_weapon_swap_ticks, so a tap
never does it) trades the weapons in their hands: the player takes the
ally's, rounds and all, and the ally the player's.

Neither weapon may be one that does not count toward the two (a flag, a
ball, a bomb) or one that cannot be fired (an empty one, which a drop
deletes), and the two must differ; an unarmed ally, one riding or driving,
or a player in a vehicle is offered none. As a weapon on the ground is,
the swap is the host's to decide (players.c's players_decide_pickups): its
weapons and inventories reach the clients as a pickup's do.

As in Halo 2, an ally takes any weapon the player gives it, though its
animations have none for it where it is (a marine has none for the plasma
pistol, nor crouching for the plasma rifle): it holds and fires the weapon
with a stand-in's, the first weapon of the like class its graph has there
(ally_weapon_swap_stand_in: a pistol's for a pistol, a rifle's, the
assault rifle's, for any other), whose hand and grip markers hold it. Only
a weapon the swap gave (_weapon_ally_swap_given_bit, which the host's
inventories carry to its clients: network_objects.c): every other way into
a unit's hands (an actor's or a unit's starting weapon, a pickup, a script)
still asks for the weapon's own animations (unit_can_use_weapon). The
stand-in's label is the weapon's wherever units.c asks it of a seat
(ally_weapon_swap_weapon_label), and every machine chooses it alike, from
the tags.
*/

#include "cseries.h"
#include "cseries/errors.h"
#include "game/game.h"
#include "game/game_allegiance.h"
#include "game/game_engine.h"
#include "game/players.h"
#include "items/weapons.h"
#include "items/weapon_definitions.h"
#include "items/weapon_datum_flags.h"
#include "objects/objects.h"
#include "units/units.h"
#include "units/unit_definitions.h"
#include "models/model_animation_definitions.h"
#include "tag_files/tag_groups.h"
#include "cache/cache_files.h"
#include "network_standard.h"
#include "ally_weapon_swap.h"

#include <stdio.h>
#include <string.h>

void platform_log(const char *format, ...);

/* ---------- constants */

/* how squarely the player faces the ally: the cosine of the most the
direction to it may be off the way they look (60 degrees) */
#define ALLY_WEAPON_SWAP_FACING 0.5f

/* ---------- globals */

/* the swap's weapon on its way into the ally's hands (its offer's test of
it, and the hold): the one weapon not yet in the ally's inventory that may
take a stand-in's animations */
static long ally_weapon_swap_adding = NONE;

/* ---------- private code */

/* the unit's animation graph, NULL if none */
static struct animation_graph *ally_weapon_swap_graph(
	long unit_index)
{
	long graph_index = unit_definition_get(unit_get(unit_index)->definition_index)->object.animation_graph.index;

	return graph_index != NONE ? animation_graph_definition_get(graph_index) : NULL;
}

/* the weapon class of the seat (NULL: any seat) that has the weapon label,
NULL if none has */
static struct animation_graph_weapon_class *ally_weapon_swap_class_of_label(
	struct animation_graph *graph,
	char const *seat_label,
	char const *label)
{
	short seat_index;

	for (seat_index = 0; seat_index < graph->unit_seats.count; seat_index++)
	{
		struct animation_graph_unit_seat *seat =
			TAG_BLOCK_GET_ELEMENT(&graph->unit_seats, seat_index, struct animation_graph_unit_seat);
		short class_index;

		if (seat_label && _stricmp(seat_label, seat->label))
			continue;
		for (class_index = 0; class_index < seat->weapon_classes.count; class_index++)
		{
			struct animation_graph_weapon_class *weapon_class =
				TAG_BLOCK_GET_ELEMENT(&seat->weapon_classes, class_index, struct animation_graph_weapon_class);
			short type_index;

			for (type_index = 0; type_index < weapon_class->weapon_types.count; type_index++)
			{
				if (!_stricmp(label, TAG_BLOCK_GET_ELEMENT(&weapon_class->weapon_types, type_index,
					struct animation_graph_weapon_type)->label))
				{
					return weapon_class;
				}
			}
		}
	}
	return NULL;
}

/* the first weapon of the seat's class of that name (NULL: any seat's),
its label; NULL if none (never no weapon's: an empty label) */
static char const *ally_weapon_swap_first_of_class(
	struct animation_graph *graph,
	char const *seat_label,
	char const *class_label)
{
	short seat_index;

	for (seat_index = 0; seat_index < graph->unit_seats.count; seat_index++)
	{
		struct animation_graph_unit_seat *seat =
			TAG_BLOCK_GET_ELEMENT(&graph->unit_seats, seat_index, struct animation_graph_unit_seat);
		short class_index;

		if (seat_label && _stricmp(seat_label, seat->label))
			continue;
		for (class_index = 0; class_index < seat->weapon_classes.count; class_index++)
		{
			struct animation_graph_weapon_class *weapon_class =
				TAG_BLOCK_GET_ELEMENT(&seat->weapon_classes, class_index, struct animation_graph_weapon_class);
			char const *label;

			if (_stricmp(class_label, weapon_class->label) || weapon_class->weapon_types.count <= 0)
				continue;
			label = TAG_BLOCK_GET_ELEMENT(&weapon_class->weapon_types, 0, struct animation_graph_weapon_type)->label;
			if (label[0])
				return label;
		}
	}
	return NULL;
}

/* the label whose animations hold, in the seat, a weapon the seat has none
for: the first weapon of the weapon's class there (the class the graph
puts it in elsewhere; else a pistol's for the plasma pistol, a rifle's for
any other: the plasma rifle, the needler, the fuel rod), else of the other
of the two; NULL if the seat has neither */
static char const *ally_weapon_swap_stand_in(
	long unit_index,
	long weapon_index,
	char const *seat_label)
{
	struct animation_graph *graph = ally_weapon_swap_graph(unit_index);
	struct weapon_definition *definition = weapon_definition_get(weapon_get(weapon_index)->definition_index);
	struct animation_graph_weapon_class *own_class;
	char const *kind;
	char const *label;

	if (!graph)
		return NULL;
	own_class = ally_weapon_swap_class_of_label(graph, NULL, definition->weapon.label);
	kind = own_class ? own_class->label : definition->weapon.weapon_type == _weapon_type_plasma_pistol ? "pistol" : "rifle";
	if ((label = ally_weapon_swap_first_of_class(graph, seat_label, kind)) != NULL)
		return label;
	if ((label = ally_weapon_swap_first_of_class(graph, seat_label, _stricmp(kind, "rifle") ? "rifle" : "pistol")) != NULL)
		return label;
	return ally_weapon_swap_first_of_class(graph, seat_label, "pistol");
}

/* the label of the seat the unit's animations are in, NULL if none */
static char const *ally_weapon_swap_seat_label(
	long unit_index)
{
	struct unit_datum *unit = unit_get(unit_index);
	struct animation_graph *graph = ally_weapon_swap_graph(unit_index);

	if (!graph || unit->unit.animation.seat_index < 0 || unit->unit.animation.seat_index >= graph->unit_seats.count)
		return NULL;
	return TAG_BLOCK_GET_ELEMENT(&graph->unit_seats, unit->unit.animation.seat_index,
		struct animation_graph_unit_seat)->label;
}

/* whether the ally can take the weapon into its hands: as the swap's
unit_add_weapon_to_inventory asks */
static boolean ally_weapon_swap_can_take(
	long unit_index,
	long weapon_index)
{
	boolean result;

	ally_weapon_swap_adding = weapon_index;
	result = unit_can_use_weapon(unit_index, weapon_index);
	ally_weapon_swap_adding = NONE;
	return result;
}

static long ally_weapon_swap_weapon_in_hand(
	struct unit_datum const *unit,
	long unit_index)
{
	if (unit->unit.current_weapon_index < 0 || unit->unit.current_weapon_index >= MAXIMUM_WEAPONS_PER_UNIT)
		return NONE;
	return unit_inventory_get_weapon(unit_index, unit->unit.current_weapon_index);
}

/* a weapon that may change hands: one that counts toward the two and can be
fired */
static boolean ally_weapon_swap_tradeable(
	long weapon_index)
{
	struct weapon_datum *weapon;

	if (weapon_index == NONE)
		return FALSE;
	weapon = weapon_get(weapon_index);
	if (TEST_FLAG(weapon_definition_get(weapon->definition_index)->weapon.flags,
		_weapon_doesnt_count_toward_maximum_bit))
	{
		return FALSE;
	}
	return weapon_can_be_fired(weapon_index);
}

/* ---------- public code */

boolean ally_weapon_swap_offered(
	long player_index,
	long unit_index)
{
	struct player_datum *player = player_get(player_index);
	struct unit_datum *unit;
	struct unit_datum *ally;
	long given, taken;
	real_vector3d toward;
	real distance;

	if (!network_standard_ally_weapon_swap() || game_engine_running() || player->unit_index == NONE ||
		unit_index == NONE || unit_index == player->unit_index)
	{
		return FALSE;
	}
	unit = unit_get(player->unit_index);
	ally = unit_get(unit_index);
	if (ally->object.type != _object_type_biped || TEST_FLAG(ally->object.damage_flags, _object_dead_bit) ||
		TEST_FLAG(unit->object.damage_flags, _object_dead_bit) || ally->unit.player_index != NONE ||
		ally->unit.actor_index == NONE || ally->object.parent_object_index != NONE ||
		unit->object.parent_object_index != NONE ||
		!game_team_is_ally(unit->object.owner_team_index, ally->object.owner_team_index))
	{
		return FALSE;
	}
	given = ally_weapon_swap_weapon_in_hand(unit, player->unit_index);
	taken = ally_weapon_swap_weapon_in_hand(ally, unit_index);
	if (!ally_weapon_swap_tradeable(given) || !ally_weapon_swap_tradeable(taken) ||
		weapon_get(given)->definition_index == weapon_get(taken)->definition_index)
	{
		return FALSE;
	}
	/* (each can hold the other's: the ally the player's with a stand-in's
	animations, if need be) */
	if (!ally_weapon_swap_can_take(unit_index, given) || !unit_can_use_weapon(player->unit_index, taken))
		return FALSE;
	/* (facing it) */
	vector_from_points3d(&unit->object.bounding_sphere_center, &ally->object.bounding_sphere_center, &toward);
	distance = magnitude3d(&toward);
	if (distance < 1e-4f)
		return TRUE;
	return dot_product3d(&toward, &unit->unit.looking_vector) >= ALLY_WEAPON_SWAP_FACING * distance;
}

long ally_weapon_swap_held(
	long player_index,
	long unit_index)
{
	struct player_datum *player = player_get(player_index);
	long given, taken;

	if (!ally_weapon_swap_offered(player_index, unit_index))
	{
		error(_error_log, "ally weapon swap: player %lx: ally %lx no longer offered", player_index, unit_index);
		return NONE;
	}
	given = ally_weapon_swap_weapon_in_hand(unit_get(player->unit_index), player->unit_index);
	taken = ally_weapon_swap_weapon_in_hand(unit_get(unit_index), unit_index);
	/* (the ally lets go of its weapon, then the player of theirs; each takes
	the other's. A player whose weapon will not leave their hands gets the
	ally's back to it) */
	if (!unit_drop_current_weapon(unit_index, TRUE))
	{
		error(_error_log, "ally weapon swap: ally %lx would not let go of weapon %lx", unit_index, taken);
		return NONE;
	}
	if (!unit_drop_selected_weapon(player->unit_index))
	{
		error(_error_log, "ally weapon swap: player %lx would not let go of weapon %lx", player_index, given);
		unit_add_weapon_to_inventory(unit_index, taken, TRUE);
		return NONE;
	}
	/* (the player's own again; the ally's the swap's, which its animations
	may hold as a stand-in's) */
	if (object_try_and_get(taken))
		SET_FLAG(weapon_get(taken)->weapon.flags, _weapon_ally_swap_given_bit, FALSE);
	if (!object_try_and_get(taken) || !unit_add_weapon_to_inventory(player->unit_index, taken, TRUE))
		error(_error_log, "ally weapon swap: player %lx could not take weapon %lx", player_index, taken);
	ally_weapon_swap_adding = given;
	if (!object_try_and_get(given) || !unit_add_weapon_to_inventory(unit_index, given, TRUE))
	{
		error(_error_log, "ally weapon swap: ally %lx could not take weapon %lx", unit_index, given);
	}
	else
	{
		SET_FLAG(weapon_get(given)->weapon.flags, _weapon_ally_swap_given_bit, TRUE);
	}
	ally_weapon_swap_adding = NONE;
	error(_error_log, "ally weapon swap: player %lx's unit %lx takes weapon %lx from ally %lx, which takes weapon %lx (%s)",
		player_index, player->unit_index, taken, unit_index, given, object_try_and_get(given) ?
		ally_weapon_swap_weapon_label(unit_index, given, weapon_get_label(given), ally_weapon_swap_seat_label(unit_index)) : "gone");
	return taken;
}

char const *ally_weapon_swap_weapon_label(
	long unit_index,
	long weapon_index,
	char const *label,
	char const *seat_label)
{
	struct animation_graph *graph;
	char const *stand_in;

	if (weapon_index == NONE || unit_get(unit_index)->unit.player_index != NONE ||
		(weapon_index != ally_weapon_swap_adding &&
			!TEST_FLAG(weapon_get(weapon_index)->weapon.flags, _weapon_ally_swap_given_bit)) ||
		!network_standard_ally_weapon_swap() || (graph = ally_weapon_swap_graph(unit_index)) == NULL ||
		ally_weapon_swap_class_of_label(graph, seat_label, label))
	{
		return label;
	}
	stand_in = ally_weapon_swap_stand_in(unit_index, weapon_index, seat_label);
	return stand_in ? stand_in : label;
}

/* (the test's) a weapon whose tag's name has the text in it, made and put
in the player's hands in place of every other */
static void ally_weapon_swap_test_give(
	long unit_index,
	char const *name)
{
	struct tag_iterator iterator;
	long tag_index;

	tag_iterator_new(&iterator, WEAPON_DEFINITION_TAG);
	while ((tag_index = tag_iterator_next(&iterator)) != NONE)
	{
		struct object_placement_data placement;
		long weapon_index;

		if (!strstr(tag_get_name(tag_index), name))
			continue;
		/* (the weapon in hand gone too, which a replacing add keeps) */
		weapon_index = ally_weapon_swap_weapon_in_hand(unit_get(unit_index), unit_index);
		if (weapon_index != NONE && unit_drop_current_weapon(unit_index, TRUE) && object_try_and_get(weapon_index))
			object_delete(weapon_index);
		unit_delete_all_weapons(unit_index);
		object_placement_data_new(&placement, tag_index, NONE);
		weapon_index = object_new(&placement);
		if (weapon_index != NONE && !unit_add_weapon_to_inventory(unit_index, weapon_index, _unit_add_weapon_starting))
			object_delete(weapon_index);
		platform_log("ally weapon swap test: the player given %s (%08lx)", tag_get_name(tag_index),
			(unsigned long)weapon_index);
		return;
	}
	platform_log("ally weapon swap test: no weapon '%s' on this map", name);
}

/* (the test's) the weapon labels of the unit's animations in its seat */
static void ally_weapon_swap_test_log_labels(
	long unit_index)
{
	struct unit_datum *unit = unit_get(unit_index);
	struct animation_graph *graph;
	struct animation_graph_unit_seat *seat;
	char text[1024];
	short class_index;

	text[0] = 0;
	if (unit_definition_get(unit->definition_index)->object.animation_graph.index == NONE)
		return;
	graph = animation_graph_definition_get(unit_definition_get(unit->definition_index)->object.animation_graph.index);
	if (unit->unit.animation.seat_index < 0 || unit->unit.animation.seat_index >= graph->unit_seats.count)
		return;
	seat = TAG_BLOCK_GET_ELEMENT(&graph->unit_seats, unit->unit.animation.seat_index, struct animation_graph_unit_seat);
	for (class_index = 0; class_index < seat->weapon_classes.count; class_index++)
	{
		struct animation_graph_weapon_class *weapon_class =
			TAG_BLOCK_GET_ELEMENT(&seat->weapon_classes, class_index, struct animation_graph_weapon_class);
		short type_index;

		for (type_index = 0; type_index < weapon_class->weapon_types.count; type_index++)
		{
			size_t length = strlen(text);

			snprintf(text + length, sizeof(text) - length, "%s%d.%d '%s' '%s' (%s, %s)", length ? "; " : "",
				(int)class_index, (int)type_index, weapon_class->label,
				TAG_BLOCK_GET_ELEMENT(&weapon_class->weapon_types, type_index, struct animation_graph_weapon_type)->label,
				weapon_class->hand_marker_name, weapon_class->grip_marker_name);
		}
	}
	platform_log("ally weapon swap check: %08lx's seat '%s' has %s", (unsigned long)unit_index, seat->label, text);
}

/* (the test's) a unit's weapon in hand, its rounds, and its others */
static void ally_weapon_swap_test_log_weapons(
	char const *who,
	long unit_index)
{
	struct unit_datum *unit = unit_get(unit_index);
	long weapon_index = ally_weapon_swap_weapon_in_hand(unit, unit_index);
	short slot;

	if (weapon_index == NONE)
	{
		platform_log("ally weapon swap check: %s %08lx holds nothing", who, (unsigned long)unit_index);
	}
	else
	{
		struct weapon_datum *weapon = weapon_get(weapon_index);

		platform_log("ally weapon swap check: %s %08lx holds %s (%08lx, label '%s', held as '%s', the animations' "
			"seat %d class %d type %d%s), %d loaded, %d more, %.2f heat, fired at tick %ld (now %ld)",
			who, (unsigned long)unit_index, tag_get_name(weapon->definition_index), (unsigned long)weapon_index,
			weapon_get_label(weapon_index), ally_weapon_swap_weapon_label(unit_index, weapon_index, weapon_get_label(weapon_index),
				ally_weapon_swap_seat_label(unit_index)),
			(int)unit->unit.animation.seat_index, (int)unit->unit.animation.weapon_index,
			(int)unit->unit.animation.weapon_type_index,
			TEST_FLAG(weapon->weapon.flags, _weapon_ally_swap_given_bit) ? ", the swap's" : "",
			(int)weapon->weapon.magazines[0].rounds_loaded, (int)weapon->weapon.magazines[0].rounds_total,
			(double)weapon->weapon.heat, (long)weapon->weapon.game_time_last_fired, (long)game_time_get());
	}
	for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
	{
		long other = unit->unit.weapon_object_indices[slot];

		if (other != NONE && other != weapon_index)
		{
			platform_log("ally weapon swap check: %s %08lx carries %s (%08lx) too", who, (unsigned long)unit_index,
				tag_get_name(weapon_get(other)->definition_index), (unsigned long)other);
		}
	}
}

static long ally_weapon_swap_test_ally = NONE;

boolean ally_weapon_swap_test(
	char const *arguments)
{
	long player_index = local_player_get_player_index(0);
	struct player_datum *player = player_index != NONE ? player_get(player_index) : NULL;
	struct unit_datum *unit;
	struct object_iterator iterator;
	struct unit_datum *ally;
	long nearest = NONE;
	real nearest_distance = 1e9f;
	real_vector3d toward;
	real_point3d position;
	real distance;
	real away = 0.5f;

	if (game_connection() != _game_connection_local || !player || player->unit_index == NONE)
	{
		platform_log("ally weapon swap test: a game of this computer's, its first player alive");
		return TRUE;
	}
	unit = unit_get(player->unit_index);
	while (arguments && (*arguments == ' ' || *arguments == '\t'))
		arguments++;
	/* ("give <name>": the player's weapons one, made from the weapon tag
	whose name has the text in it) */
	if (arguments && strncmp(arguments, "give ", 5) == 0)
	{
		ally_weapon_swap_test_give(player->unit_index, arguments + 5);
		return TRUE;
	}
	if (arguments && (strstr(arguments, "check") || strstr(arguments, "swap")) &&
		(ally_weapon_swap_test_ally == NONE || !object_try_and_get(ally_weapon_swap_test_ally)))
	{
		platform_log("ally weapon swap check: no ally placed");
		return TRUE;
	}
	/* ("swap": the action button held out on the placed ally, as the
	host's players.c has it) */
	if (arguments && strstr(arguments, "swap"))
	{
		platform_log("ally weapon swap test: swapped, the player taking %08lx",
			(unsigned long)ally_weapon_swap_held(player_index, ally_weapon_swap_test_ally));
		return TRUE;
	}
	/* ("check": what the player is offered, and why the ally is or is not;
	what each holds) */
	if (arguments && strstr(arguments, "check"))
	{
		ally_weapon_swap_test_log_weapons("player", player->unit_index);
		ally_weapon_swap_test_log_weapons("ally", ally_weapon_swap_test_ally);
		ally_weapon_swap_test_log_labels(ally_weapon_swap_test_ally);
		ally = unit_get(ally_weapon_swap_test_ally);
		vector_from_points3d(&unit->object.bounding_sphere_center, &ally->object.bounding_sphere_center, &toward);
		distance = magnitude3d(&toward);
		platform_log("ally weapon swap check: action %d on %08lx; ally %08lx %.2f away (spheres %.2f + %.2f), facing %.2f, "
			"offered %d, in hand %s, the ally's %s",
			(int)player->action_result, (unsigned long)player->action_object_index,
			(unsigned long)ally_weapon_swap_test_ally, (double)distance, (double)unit->object.bounding_sphere_radius,
			(double)ally->object.bounding_sphere_radius,
			distance > 1e-4f ? (double)(dot_product3d(&toward, &unit->unit.looking_vector) / distance) : 1.0,
			(int)ally_weapon_swap_offered(player_index, ally_weapon_swap_test_ally),
			ally_weapon_swap_weapon_in_hand(unit, player->unit_index) != NONE ?
			tag_get_name(weapon_get(ally_weapon_swap_weapon_in_hand(unit, player->unit_index))->definition_index) : "none",
			ally_weapon_swap_weapon_in_hand(ally, ally_weapon_swap_test_ally) != NONE ?
			tag_get_name(weapon_get(ally_weapon_swap_weapon_in_hand(ally, ally_weapon_swap_test_ally))->definition_index) :
			"none");
		return TRUE;
	}
	/* ("look": the player a little way before the ally placed before,
	facing it, to see what it holds) */
	if (arguments && strstr(arguments, "look") && ally_weapon_swap_test_ally != NONE &&
		object_try_and_get(ally_weapon_swap_test_ally))
	{
		nearest = ally_weapon_swap_test_ally;
		nearest_distance = distance3d(&unit->object.position, &unit_get(nearest)->object.position);
		away = 1.8f;
	}
	object_iterator_new(&iterator, _object_mask_biped, 0);
	while (nearest == NONE && (ally = (struct unit_datum *)object_iterator_next(&iterator)) != NULL)
	{
		long weapon_index = ally_weapon_swap_weapon_in_hand(ally, iterator.index);

		if (iterator.index == player->unit_index || ally->unit.player_index != NONE || ally->unit.actor_index == NONE ||
			ally->object.parent_object_index != NONE || TEST_FLAG(ally->object.damage_flags, _object_dead_bit) ||
			!game_team_is_ally(unit->object.owner_team_index, ally->object.owner_team_index) ||
			!ally_weapon_swap_tradeable(weapon_index))
		{
			continue;
		}
		distance = distance3d(&unit->object.position, &ally->object.position);
		if (distance < nearest_distance)
		{
			nearest_distance = distance;
			nearest = iterator.index;
		}
	}
	if (nearest == NONE)
	{
		platform_log("ally weapon swap test: no armed ally");
		return TRUE;
	}
	ally = unit_get(nearest);
	ally_weapon_swap_test_ally = nearest;
	/* (half a world unit from it, on the way from the player, facing it) */
	vector_from_points3d(&ally->object.position, &unit->object.position, &toward);
	/* ("look": before it, where its face and hands are seen) */
	if (away > 0.5f)
		toward = ally->object.forward;
	toward.k = 0.f;
	if (normalize3d(&toward) < 1e-4f)
		toward = *global_forward3d;
	position = ally->object.position;
	position.x += toward.i * away;
	position.y += toward.j * away;
	toward.i = -toward.i;
	toward.j = -toward.j;
	object_set_position(player->unit_index, &position, &toward, global_up3d);
	player_control_set_facing(0, &toward);
	platform_log("ally weapon swap test: the player at ally %08lx (%s), %.1f away before; its weapon %s, the player's %s",
		(unsigned long)nearest, tag_get_name(ally->definition_index), (double)nearest_distance,
		tag_get_name(weapon_get(ally_weapon_swap_weapon_in_hand(ally, nearest))->definition_index),
		ally_weapon_swap_weapon_in_hand(unit, player->unit_index) != NONE ?
		tag_get_name(weapon_get(ally_weapon_swap_weapon_in_hand(unit, player->unit_index))->definition_index) : "none");
	return TRUE;
}
