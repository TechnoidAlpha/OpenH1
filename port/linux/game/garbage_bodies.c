/*
GARBAGE_BODIES.C

The dead bodies a multiplayer game keeps (game.max_bodies, 12 by default).

The game collects its garbage (the bodies, and in the campaign the weapons
dropped) only once 50 garbage objects per 16 players are active
(objects.c's active_garbage_limit), down to 30, and never one a player sees
(object_visible_to_any_player: in a player's view's clusters, within 45
degrees of their aim, or around them). In a game of 38 players, bots among
them, that was 118 bodies before any went, and as every bot's view counted
too, hardly any of them went: the ground filled with bodies, each drawn
(and, past the ragdolls' twelve, ragdolls.c's RAGDOLL_SLOTS, let go to be
drawn in the game's death pose again, popping).

A multiplayer game now keeps at most game.max_bodies dead bipeds. Past
that, the oldest a person does not see is collected, as the game collects
its garbage, each tick. A person sees a body as the game judges it, from
their unit's eyes; while they are dead, their own body (their death camera
watches it) too. A bot's view does not count: a bot sees nothing go. A body
someone sees stays until nobody does, so none vanishes in front of anyone.
Twelve is the ragdolls' budget: every body on the ground is then drawn as
it fell, and their cost is bounded with them.

The campaign keeps the game's own collection: its bodies are its levels'
(and its game, the Xbox's: tools/scorecard/campaign_identity.py).

Only the host collects (a client deletes the host's objects on its word
alone: network_objects.c): the host's setting, read as the map begins
(network_standard_max_bodies), decides, and a demo plays by its
recording's. 0: the game's own collection only.
*/

#include "cseries.h"
#include "math/real_math.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "game/players.h"
#include "objects/objects.h"
#include "units/units.h"

#include "bots.h"
#include "garbage_bodies.h"
#include "network_standard.h"

/* port_config.c's */
long config_integer(char const *name);

/* ---------- constants */

enum
{
	/* the most game.max_bodies may keep */
	GARBAGE_BODIES_MOST = 1024,
};

/* ---------- globals */

/* the bodies, newest first (a tick's scratch) */
static long garbage_bodies[MAXIMUM_OBJECTS_PER_MAP];

/* ---------- private code */

/* whether a person (not a bot) sees the body: the game's own judgement of
a player's view (objects.c's object_visible_to_any_player), or their own
body while they are dead */
static boolean garbage_bodies_seen(
	long object_index)
{
	struct object_header_datum *header = object_header_get(object_index);
	struct object_datum *object = object_get(object_index);
	unsigned long const *pvs;
	struct object_cluster_iterator iterator;
	short cluster_index;
	long player_index;
	boolean in_view = FALSE;

	/* (the game's: an object in no player's clusters is seen by nobody) */
	if (TEST_FLAG(header->flags, _object_header_active_bit) &&
		TEST_FLAG(object->object.flags, _object_connected_to_map_bit) &&
		!TEST_FLAG(object->object.flags, _object_outside_of_map_bit))
	{
		pvs = players_get_combined_pvs();
		for (cluster_index = object_get_first_cluster(&iterator, object_index);
			cluster_index != NONE && !BIT_VECTOR_TEST_FLAG(pvs, cluster_index);
			cluster_index = object_get_next_cluster(&iterator, object_index))
		{
			;
		}
		in_view = cluster_index != NONE;
	}
	for (player_index = data_next_index(player_data, NONE); player_index != NONE;
		player_index = data_next_index(player_data, player_index))
	{
		struct player_datum *player = player_get(player_index);
		real_point3d eye;
		real_vector3d eye_to_body;
		real distance;

		if (bots_player_is_bot(player_index))
			continue;
		if (player->unit_index == NONE)
		{
			if (player->dead_unit_index == object_index)
				return TRUE;
			continue;
		}
		if (!in_view)
			continue;
		unit_get_head_position(player->unit_index, &eye);
		distance = normalize3d(vector_from_points3d(&eye, &object->object.bounding_sphere_center, &eye_to_body));
		if (distance < object->object.bounding_sphere_radius ||
			dot_product3d(&unit_get(player->unit_index)->unit.desired_aiming_vector, &eye_to_body) >
			cosine(arctangent(object->object.bounding_sphere_radius, distance) + DEGREES_TO_RADIANS(45)))
		{
			return TRUE;
		}
	}
	return FALSE;
}

/* ---------- public code */

long garbage_bodies_setting(
	void)
{
	long bodies = config_integer("game.max_bodies");

	return PIN(bodies, 0, GARBAGE_BODIES_MOST);
}

void garbage_bodies_collect(
	void)
{
	long maximum = network_standard_max_bodies();
	long object_index;
	long count = 0;
	long index;

	if (maximum <= 0 || !game_engine_running())
		return;
	for (object_index = objects_first_garbage_object_index(); object_index != NONE;
		object_index = object_get(object_index)->object.next_garbage_object_index)
	{
		struct object_datum *object = object_get(object_index);

		if (object->object.type == _object_type_biped && TEST_FLAG(object->object.damage_flags, _object_dead_bit) &&
			count < MAXIMUM_OBJECTS_PER_MAP)
		{
			garbage_bodies[count++] = object_index;
		}
	}
	/* (the garbage is newest first: the oldest from the end) */
	for (index = count - 1; index >= 0 && count > maximum; index--)
	{
		if (!garbage_bodies_seen(garbage_bodies[index]))
		{
			object_garbage_collect(garbage_bodies[index]);
			count--;
		}
	}
}
