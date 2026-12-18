/*
ROYALE_MAP.C

A campaign level played as Royale's map (royale_map.h): Silent Cartographer's
island (b30) without its campaign, its interior closed, its players kept on
the island.

The level is loaded as shipped; what changes is changed in memory as it
loads (royale_map_prepare) and put back as it goes (royale_map_restore):

- the globals' multiplayer part, which a campaign level's lack (the game
  engine's unit, sounds and flags), stood in for with the campaign's own
  player unit and no sounds, vehicles or flags;
- the players' starts opened to every game type;
- the campaign's placed objects that are not the island's own taken out of
  the placement (its bipeds, the weapons and equipment lying about, the
  Pelicans, dropships, Banshees and the cutscene's falling boxes): the
  Warthogs, Ghosts and scenery stay.

In the mode (royale_map_mode) the game does not run the level's scripts
(game.c: so no cutscene, objective, AI placement or scripted BSP switch),
place or update its AI (game.c), or switch the BSP for a player walking
into a switch volume (main.c): the exterior structure BSP (0) stays.

Royale's map config (port/assets/royale/b30.toml) then gives the boxes of
the interior's entrances, which no player passes (pushed back out of the
nearest side), and the island's bounds: a player outside them or down in
the water (below the bounds' bottom) is put back where they last stood
inside. Players in a Pelican, falling, in the gulag or out of the game are
left to their own lanes. Every rule is simulation: the same on every
machine, from the game's state alone.

(Glassed's) A blocked box the island file draws as a sealed door
(royale_beam.c draws its glow) tells a player standing at one of its glowing
sides, or pushed out of it, its line on their own screen: each machine its
own players', from the same state; nothing is sent.

HALO_GLASSED_DOOR_TEST=<second> (a test's, each machine walking its own
players): from that match second, each player on the ground in turn (slot order, 15 seconds apart) is
walked into the first sealed door from outside its west side, a second at
each spot: 2 outside, 0.5 outside, 0.4 inside (pushed out), then left 2.5
outside (a player not on the ground at their turn: the walks wait a second). Each machine logs its own players' line as it shows and goes.
*/

#include "cseries.h"
#include "cseries/errors.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "game/game_globals.h"
#include "game/players.h"
#include "memory/data.h"
#include "objects/objects.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "tag_files/tag_groups.h"
#include "royale.h"
#include "royale_map.h"

#include <stdlib.h>
#include <string.h>

/* ---------- constants */

/* game_engine.c's _game_engine_all: a start for every game type */
#define ROYALE_MAP_GAME_TYPE_ALL 12

/* the scenario's placement blocks' element sizes (scenario_definitions.h's
scenario_biped_datum ...: a scenario_object_datum first, its placement
flags at 4) */
#define ROYALE_MAP_BIPED_SIZE 0x78
#define ROYALE_MAP_VEHICLE_SIZE 0x78
#define ROYALE_MAP_WEAPON_SIZE 0x5C
#define ROYALE_MAP_EQUIPMENT_SIZE 0x28
#define ROYALE_MAP_PALETTE_SIZE 0x30

#define ROYALE_MAP_MAXIMUM_CHANGES 1024
#define ROYALE_MAP_MAXIMUM_STARTS 64

/* how far past a blocked entrance's side a player is put, and how far below
the bounds' bottom a player still stands (wading at the water's edge) */
#define ROYALE_MAP_PUSH_MARGIN 0.25f

/* (Glassed's) how far outside a sealed door's glowing side a player is told
its line */
#define ROYALE_MAP_DOOR_REACH 0.75f

void platform_log(char const *format, ...);

/* the vehicles of the campaign's cutscenes and scripts, by their tags'
names' last part */
static char const *const royale_map_campaign_vehicles[] =
{
	"pelican",
	"c_dropship",
	"banshee",
	"b30_falling_box",
};

/* ---------- globals */

static struct
{
	boolean prepared;
	/* (the scenario it was prepared on: another's tags were loaded since,
	with nothing to put back) */
	struct scenario const *prepared_scenario;
	/* the globals' multiplayer part as the level had it, and the stand-in */
	struct tag_block *multiplayer_block;
	struct tag_block multiplayer_original;
	struct game_globals_multiplayer_information multiplayer_stand_in;
	/* placement flags changed: where, and what they were */
	short change_count;
	word *change_address[ROYALE_MAP_MAXIMUM_CHANGES];
	word change_original[ROYALE_MAP_MAXIMUM_CHANGES];
	/* the players' starts' game types as they were */
	short start_count;
	short start_original[ROYALE_MAP_MAXIMUM_STARTS][4];

	/* the game's: its config (NULL until royale_map_start), and where each
	player last stood inside */
	struct royale_map_config const *config;
	boolean safe_valid[ROYALE_MAXIMUM_PLAYERS];
	real_point3d safe_point[ROYALE_MAXIMUM_PLAYERS];
	/* (Glassed's) the match tick each player last stood at a sealed door
	(NONE: never) and which door, and whether a local player's line shows
	(logged as it shows and as it goes) */
	long door_tick[ROYALE_MAXIMUM_PLAYERS];
	short door_index[ROYALE_MAXIMUM_PLAYERS];
	boolean door_shown[ROYALE_MAXIMUM_PLAYERS];
	/* (the door test) its match second, NONE off; the players walked so far */
	long door_test_second;
	short door_test_walked;
} royale_map;

/* ---------- private code */

static void royale_map_change_flags(word *flags, word value)
{
	if (royale_map.change_count < ROYALE_MAP_MAXIMUM_CHANGES)
	{
		royale_map.change_address[royale_map.change_count] = flags;
		royale_map.change_original[royale_map.change_count] = *flags;
		royale_map.change_count++;
		*flags = value;
	}
}

/* each placement of the block not placed at the start of the game (its
placement's "not automatic" flag) */
static void royale_map_unplace_all(struct tag_block *block, long element_size)
{
	long index;

	for (index = 0; index < block->count && block->address; index++)
	{
		struct scenario_object_datum *object =
			(struct scenario_object_datum *)((char *)block->address + index * element_size);

		if (!TEST_FLAG(object->placement_flags, _scenario_object_placement_not_automatic_bit))
			royale_map_change_flags(&object->placement_flags,
				object->placement_flags | FLAG(_scenario_object_placement_not_automatic_bit));
	}
}

static boolean royale_map_campaign_vehicle(struct tag_reference const *reference)
{
	char const *name = reference->name;
	char const *last;
	short index;

	if (!name)
		return FALSE;
	last = strrchr(name, '\\');
	last = last ? last + 1 : name;
	for (index = 0; index < (short)NUMBEROF(royale_map_campaign_vehicles); index++)
	{
		if (!strcmp(last, royale_map_campaign_vehicles[index]))
			return TRUE;
	}
	return FALSE;
}

static void royale_map_unplace_campaign_vehicles(struct scenario *scenario)
{
	long index;

	for (index = 0; index < scenario->vehicles.count && scenario->vehicles.address; index++)
	{
		struct scenario_object_datum *object =
			(struct scenario_object_datum *)((char *)scenario->vehicles.address + index * ROYALE_MAP_VEHICLE_SIZE);
		short palette_index = object->palette_entry_index;
		struct tag_reference const *reference;

		if (palette_index < 0 || palette_index >= scenario->vehicle_palette.count || !scenario->vehicle_palette.address)
			continue;
		reference = (struct tag_reference const *)((char *)scenario->vehicle_palette.address +
			palette_index * ROYALE_MAP_PALETTE_SIZE);
		if (royale_map_campaign_vehicle(reference) &&
			!TEST_FLAG(object->placement_flags, _scenario_object_placement_not_automatic_bit))
		{
			royale_map_change_flags(&object->placement_flags,
				object->placement_flags | FLAG(_scenario_object_placement_not_automatic_bit));
		}
	}
}

/* the globals' multiplayer part, which a campaign level's lack: the
campaign's player unit, and no flag, ball, vehicles or sounds */
static void royale_map_stand_in_multiplayer(void)
{
	struct game_globals *game_globals = scenario_get_game_globals();
	struct game_globals_multiplayer_information *stand_in = &royale_map.multiplayer_stand_in;

	if (!game_globals || game_globals->multiplayer_information.count > 0)
		return;
	csmemset(stand_in, 0, sizeof(*stand_in));
	stand_in->flag.index = NONE;
	stand_in->unit.index = NONE;
	stand_in->hill_shader.index = NONE;
	stand_in->flag_shader.index = NONE;
	stand_in->ball.index = NONE;
	if (game_globals->player_information.count > 0 && game_globals->player_information.address)
	{
		struct game_globals_player_information const *player_information =
			(struct game_globals_player_information const *)game_globals->player_information.address;

		stand_in->unit = player_information->player_unit;
	}
	royale_map.multiplayer_block = &game_globals->multiplayer_information;
	royale_map.multiplayer_original = game_globals->multiplayer_information;
	game_globals->multiplayer_information.count = 1;
	game_globals->multiplayer_information.address = stand_in;
	game_globals->multiplayer_information.definition = NULL;
}

static void royale_map_open_starts(struct scenario *scenario)
{
	long index;

	royale_map.start_count = 0;
	for (index = 0; index < scenario->players.count && scenario->players.address &&
		index < ROYALE_MAP_MAXIMUM_STARTS; index++)
	{
		struct player_starting_location *start =
			(struct player_starting_location *)scenario->players.address + index;

		csmemcpy(royale_map.start_original[index], start->game_types, sizeof(start->game_types));
		start->game_types[0] = ROYALE_MAP_GAME_TYPE_ALL;
		royale_map.start_count = (short)(index + 1);
	}
}

static boolean royale_map_inside(struct royale_bounds const *bounds, real_point3d const *point, real margin)
{
	return point->x > bounds->minimum.x - margin && point->x < bounds->maximum.x + margin &&
		point->y > bounds->minimum.y - margin && point->y < bounds->maximum.y + margin &&
		point->z > bounds->minimum.z - margin && point->z < bounds->maximum.z + margin;
}

/* a point in a blocked entrance's box put just out of its nearest side (x or
y: the floor stays the floor) */
static void royale_map_push_out(struct royale_bounds const *bounds, real_point3d *point)
{
	real to_minimum_x = point->x - bounds->minimum.x;
	real to_maximum_x = bounds->maximum.x - point->x;
	real to_minimum_y = point->y - bounds->minimum.y;
	real to_maximum_y = bounds->maximum.y - point->y;
	real nearest = MIN(MIN(to_minimum_x, to_maximum_x), MIN(to_minimum_y, to_maximum_y));

	if (nearest == to_minimum_x)
		point->x = bounds->minimum.x - ROYALE_MAP_PUSH_MARGIN;
	else if (nearest == to_maximum_x)
		point->x = bounds->maximum.x + ROYALE_MAP_PUSH_MARGIN;
	else if (nearest == to_minimum_y)
		point->y = bounds->minimum.y - ROYALE_MAP_PUSH_MARGIN;
	else
		point->y = bounds->maximum.y + ROYALE_MAP_PUSH_MARGIN;
}

/* what royale_map_keep_point did */
enum
{
	_royale_map_kept_inside = 0, /* inside, out of every blocked box: now its last safe point */
	_royale_map_kept_pushed_out, /* in a blocked box: put out of its nearest side */
	_royale_map_kept_put_back, /* out of bounds: put back at its last safe point */
	_royale_map_kept_lost, /* out of bounds with no safe point yet: left */
};

/* a player's point kept on the island and out of the blocked boxes: moved
(and what was done) or, inside, remembered as its last safe point */
static short royale_map_keep_point(struct royale_map_config const *config, real_point3d *point,
	boolean *safe_valid, real_point3d *safe_point)
{
	short index;

	for (index = 0; index < config->blocked_entrance_count; index++)
	{
		struct royale_bounds const *box = &config->blocked_entrances[index].bounds;

		if (royale_map_inside(box, point, 0.0f))
		{
			royale_map_push_out(box, point);
			return _royale_map_kept_pushed_out;
		}
	}
	if (!royale_map_inside(&config->bounds, point, 0.0f))
	{
		if (!*safe_valid)
			return _royale_map_kept_lost;
		*point = *safe_point;
		return _royale_map_kept_put_back;
	}
	*safe_point = *point;
	*safe_valid = TRUE;
	return _royale_map_kept_inside;
}

/* (Glassed's) a player at a sealed door: standing in the world (ALIVE or
DOWNED), at a height inside the box, and inside it (about to be pushed out)
or within ROYALE_MAP_DOOR_REACH outside one of its glowing sides (flag per
enum royale_side), over that side's span */
static boolean royale_map_near_door(struct royale_bounds const *box, long sides, short state,
	real_point3d const *point)
{
	boolean along_x = point->x >= box->minimum.x && point->x <= box->maximum.x;
	boolean along_y = point->y >= box->minimum.y && point->y <= box->maximum.y;

	if ((state != ROYALE_PLAYER_ALIVE && state != ROYALE_PLAYER_DOWNED) || !sides ||
		point->z < box->minimum.z || point->z > box->maximum.z)
	{
		return FALSE;
	}
	if (along_x && along_y)
		return TRUE;
	return (along_x && TEST_FLAG(sides, ROYALE_SIDE_NORTH) && point->y > box->maximum.y &&
			point->y - box->maximum.y <= ROYALE_MAP_DOOR_REACH) ||
		(along_y && TEST_FLAG(sides, ROYALE_SIDE_EAST) && point->x > box->maximum.x &&
			point->x - box->maximum.x <= ROYALE_MAP_DOOR_REACH) ||
		(along_x && TEST_FLAG(sides, ROYALE_SIDE_SOUTH) && point->y < box->minimum.y &&
			box->minimum.y - point->y <= ROYALE_MAP_DOOR_REACH) ||
		(along_y && TEST_FLAG(sides, ROYALE_SIDE_WEST) && point->x < box->minimum.x &&
			box->minimum.x - point->x <= ROYALE_MAP_DOOR_REACH);
}

/* (Glassed's) a sealed door's line still shown to a player: standing in the
world (ALIVE or DOWNED: never in the gulag, watching, out or aboard) and at
the door (door_tick, NONE never) within hold_ticks of now */
static boolean royale_map_door_line_holds(short state, long door_tick, long now, long hold_ticks)
{
	return door_tick != NONE && (state == ROYALE_PLAYER_ALIVE || state == ROYALE_PLAYER_DOWNED) &&
		now - door_tick <= hold_ticks;
}

/* which of this machine's local players (their player indexes, count of
them) a player is, NONE for another machine's: a door's line is told only to
a machine's own players */
static short royale_map_local_player(long player_index, long const *local_players, short count)
{
	short local;

	for (local = 0; local < count; local++)
	{
		if (local_players[local] == player_index)
			return local;
	}
	return NONE;
}

/* (Glassed's) a player at a sealed door with a line, before they are kept
(so one inside its box, about to be pushed out, counts): the tick kept; a
local player's line logged as it shows and as it goes */
static void royale_map_door_player(long player_index, struct player_datum const *player)
{
	struct royale_glassed_config const *glassed = royale_glassed_config_get();
	struct royale_map_config const *config = royale_map.config;
	long slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);
	short state = (short)royale_player_state(player_index);
	real_point3d origin = { 0.0f, 0.0f, 0.0f };
	long local_players[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];
	short local;
	short index;
	boolean shown;

	if (!glassed || glassed->door_count == 0 || !VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS))
		return;
	if (player->unit_index != NONE && (state == ROYALE_PLAYER_ALIVE || state == ROYALE_PLAYER_DOWNED))
	{
		/* (a player in a vehicle: the vehicle, as they are kept) */
		object_get_origin(object_get_ultimate_parent(player->unit_index), &origin);
		for (index = 0; index < glassed->door_count; index++)
		{
			struct royale_glassed_door const *door = &glassed->doors[index];

			if (door->line[0] && VALID_INDEX(door->box, config->blocked_entrance_count) &&
				royale_map_near_door(&config->blocked_entrances[door->box].bounds, door->sides, state, &origin))
			{
				royale_map.door_tick[slot] = royale_match_time();
				royale_map.door_index[slot] = index;
				break;
			}
		}
	}
	for (local = 0; local < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local++)
		local_players[local] = local_player_get_player_index(local);
	local = royale_map_local_player(player_index, local_players, MAXIMUM_NUMBER_OF_LOCAL_PLAYERS);
	if (local == NONE)
		return;
	shown = royale_map_door_line(player_index) != NULL;
	if (shown != royale_map.door_shown[slot])
	{
		royale_map.door_shown[slot] = shown;
		if (shown)
		{
			platform_log("royale door: t%ld \"%s\" shown to local player %d (slot %ld) at (%.2f %.2f %.2f)",
				royale_match_time(), glassed->doors[royale_map.door_index[slot]].line, (int)local, slot,
				origin.x, origin.y, origin.z);
		}
		else
			platform_log("royale door: t%ld the line gone for local player %d (slot %ld)", royale_match_time(), (int)local, slot);
	}
}

static void royale_map_move(long object_index, real_point3d const *point)
{
	struct object_datum *object = object_get(object_index);

	object_set_position(object_index, point, NULL, NULL);
	object->object.translational_velocity = *global_zero_vector3d;
}

/* (the door test, each machine's for its own players: a client's own unit
moves where its machine puts it) the player in turn walked: 2 outside the first
door's west side, 0.5 outside, 0.4 inside, then left 2.5 outside, a second
at each, a unit above the box's foot (the passage's floor, b30's 12.75, is
1.25 above it: they drop onto it). The players stood so far are counted */
static void royale_map_door_test(void)
{
	struct royale_glassed_config const *glassed = royale_glassed_config_get();
	struct royale_bounds const *box;
	struct data_iterator iterator;
	struct player_datum *player;
	long elapsed;
	long second;
	short turn;
	short step;
	short local;

	if (royale_map.door_test_second == NONE || !glassed || glassed->door_count == 0 ||
		!VALID_INDEX(glassed->doors[0].box, royale_map.config->blocked_entrance_count))
	{
		return;
	}
	elapsed = royale_match_time() - royale_seconds_to_ticks((real)royale_map.door_test_second);
	second = royale_seconds_to_ticks(1.0f);
	if (elapsed < 0 || elapsed % second != 0)
		return;
	turn = (short)(elapsed / royale_seconds_to_ticks(15.0f));
	step = (short)((elapsed - turn * royale_seconds_to_ticks(15.0f)) / second);
	if (step > 3)
		return;
	box = &royale_map.config->blocked_entrances[glassed->doors[0].box].bounds;
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		static real const outside[4] = { 2.0f, 0.5f, -0.4f, 2.5f };
		real_point3d point;

		if ((short)DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index) != turn)
			continue;
		for (local = 0; local < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local++)
		{
			if (local_player_get_player_index(local) == iterator.datum_index)
				break;
		}
		if (local == MAXIMUM_NUMBER_OF_LOCAL_PLAYERS)
			return;
		/* (a player not on the ground at their turn's start: the walks wait a
		second, theirs and the later players') */
		if (player->unit_index == NONE || royale_player_state(iterator.datum_index) != ROYALE_PLAYER_ALIVE ||
			!royale_insertion_on_ground(iterator.datum_index))
		{
			if (step == 0)
			{
				royale_map.door_test_second++;
				platform_log("royale door test: t%ld player %d not on the ground: waits a second", royale_match_time(),
					(int)turn);
			}
			return;
		}
		point.x = box->minimum.x - outside[step];
		point.y = box->maximum.y - 1.0f;
		point.z = box->minimum.z + 1.0f + 1.25f;
		royale_map_move(object_get_ultimate_parent(player->unit_index), &point);
		royale_map.door_test_walked = (short)(turn + 1);
		platform_log("royale door test: t%ld player %d stood at (%.2f %.2f %.2f), %.1f %s the door's west side",
			royale_match_time(), (int)turn, point.x, point.y, point.z, outside[step] < 0.0f ? -outside[step] : outside[step],
			outside[step] < 0.0f ? "inside" : "outside");
		return;
	}
}

static void royale_map_keep_player(long player_index, struct player_datum const *player)
{
	struct royale_map_config const *config = royale_map.config;
	long slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);
	long object_index;
	real_point3d origin;
	short kept;

	if (!VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS))
		return;
	switch (royale_player_state(player_index))
	{
	case ROYALE_PLAYER_IN_PELICAN:
	case ROYALE_PLAYER_FALLING:
	case ROYALE_PLAYER_GULAG:
	case ROYALE_PLAYER_SPECTATING:
	case ROYALE_PLAYER_ELIMINATED:
		royale_map.safe_valid[slot] = FALSE;
		return;
	default:
		break;
	}
	if (player->unit_index == NONE)
	{
		royale_map.safe_valid[slot] = FALSE;
		return;
	}
	/* (a player in a vehicle: the vehicle) */
	object_index = object_get_ultimate_parent(player->unit_index);
	object_get_origin(object_index, &origin);

	kept = royale_map_keep_point(config, &origin, &royale_map.safe_valid[slot], &royale_map.safe_point[slot]);
	if (kept == _royale_map_kept_pushed_out || kept == _royale_map_kept_put_back)
		royale_map_move(object_index, &origin);
}

/* ---------- public code */

boolean royale_map_mode(void)
{
	/* (Royale's alone: any other game type on a campaign level keeps its
	AI, scripts and BSP switches) */
	return global_scenario && global_scenario->type == _scenario_type_solo && royale_active();
}

void royale_map_prepare(void)
{
	struct scenario *scenario = global_scenario;

	if (royale_map.prepared && royale_map.prepared_scenario != scenario)
		royale_map.prepared = FALSE;
	if (royale_map.prepared || !royale_map_mode())
		return;
	royale_map.prepared = TRUE;
	royale_map.prepared_scenario = scenario;
	royale_map.change_count = 0;
	royale_map.multiplayer_block = NULL;
	royale_map_stand_in_multiplayer();
	royale_map_open_starts(scenario);
	royale_map_unplace_all(&scenario->bipeds, ROYALE_MAP_BIPED_SIZE);
	royale_map_unplace_all(&scenario->weapons, ROYALE_MAP_WEAPON_SIZE);
	royale_map_unplace_all(&scenario->equipment, ROYALE_MAP_EQUIPMENT_SIZE);
	royale_map_unplace_campaign_vehicles(scenario);
	error(_error_silent, "royale map: %s played as a multiplayer map (%d placements taken out, %d starts opened)",
		scenario->type == _scenario_type_solo ? "a campaign level" : "a map",
		(int)royale_map.change_count, (int)royale_map.start_count);
}

void royale_map_restore(void)
{
	struct scenario *scenario = global_scenario;
	short index;

	if (!royale_map.prepared || royale_map.prepared_scenario != scenario)
	{
		royale_map.prepared = FALSE;
		return;
	}
	for (index = royale_map.change_count - 1; index >= 0; index--)
		*royale_map.change_address[index] = royale_map.change_original[index];
	if (scenario)
	{
		for (index = 0; index < royale_map.start_count && index < scenario->players.count; index++)
		{
			struct player_starting_location *start =
				(struct player_starting_location *)scenario->players.address + index;

			csmemcpy(start->game_types, royale_map.start_original[index], sizeof(start->game_types));
		}
	}
	if (royale_map.multiplayer_block)
		*royale_map.multiplayer_block = royale_map.multiplayer_original;
	royale_map.multiplayer_block = NULL;
	royale_map.change_count = 0;
	royale_map.start_count = 0;
	royale_map.prepared = FALSE;
	royale_map.config = NULL;
}

void royale_map_start(struct royale_map_config const *config)
{
	short slot;

	royale_map.config = config;
	csmemset(royale_map.safe_valid, 0, sizeof(royale_map.safe_valid));
	for (slot = 0; slot < ROYALE_MAXIMUM_PLAYERS; slot++)
		royale_map.door_tick[slot] = NONE;
	csmemset(royale_map.door_shown, 0, sizeof(royale_map.door_shown));
	royale_map.door_test_second = NONE;
	royale_map.door_test_walked = 0;
	if (royale_glassed())
	{
		char const *value = royale_test_setting("HALO_GLASSED_DOOR_TEST");
		char *end;
		long second = value && *value ? strtol(value, &end, 10) : NONE;

		if (value && *value)
		{
			if (*end || second < 0 || second > 3600)
				platform_log("royale door test: \"%s\" is not a match second (0 to 3600): off", value);
			else
			{
				royale_map.door_test_second = second;
				platform_log("royale door test: each player on the ground walked into the first door from match second %ld, "
					"15 s apart", second);
			}
		}
	}
}

void royale_map_tick(void)
{
	struct data_iterator iterator;
	struct player_datum *player;

	if (!royale_map.config || !royale_map_mode())
		return;
	data_iterator_new(&iterator, player_data);
	royale_map_door_test();
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		royale_map_door_player(iterator.datum_index, player);
		royale_map_keep_player(iterator.datum_index, player);
	}
}

char const *royale_map_door_line(long player_index)
{
	struct royale_glassed_config const *glassed = royale_glassed_config_get();
	long slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);

	if (!glassed || !royale_map.config || player_index == NONE || !VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS) ||
		!royale_map_door_line_holds((short)royale_player_state(player_index), royale_map.door_tick[slot],
			royale_match_time(), royale_seconds_to_ticks((real)ROYALE_MAP_DOOR_LINE_SECONDS)))
	{
		return NULL;
	}
	return glassed->doors[royale_map.door_index[slot]].line;
}

/* (royale.h) the game's part: no config, no safe points (the level's tags
are royale_map_restore's) */
void royale_map_reset(void)
{
	short slot;

	royale_map.config = NULL;
	csmemset(royale_map.safe_valid, 0, sizeof(royale_map.safe_valid));
	for (slot = 0; slot < ROYALE_MAXIMUM_PLAYERS; slot++)
		royale_map.door_tick[slot] = NONE;
	csmemset(royale_map.door_shown, 0, sizeof(royale_map.door_shown));
	royale_map.door_test_second = NONE;
}
