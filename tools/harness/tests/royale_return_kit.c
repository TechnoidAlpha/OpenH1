/*
ROYALE_RETURN_KIT.C (test)

The kit a player comes back to a match with (port/linux/game/royale_loot.c):
the start kit owed to them, full health and shields, by a beacon's call, a
gulag fight won or a gulag win by default (royale_gulag.c's
royale_gulag_win). The players, their units and their weapons are stand-ins.
test_royale_return_kit.py takes the code (rules.inc, generated.inc).
*/

#include "harness.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define VALID_INDEX(index, count) ((index) >= 0 && (index) < (count))
#define NUMBEROF(array) ((long)(sizeof(array) / sizeof((array)[0])))
#define SET_FLAG(flags, bit, value) ((value) ? ((flags) |= FLAG(bit)) : ((flags) &= ~FLAG(bit)))
#define HALO_PORT_MAXIMUM_NETWORK_PLAYERS 8
#define MAXIMUM_WEAPONS_PER_UNIT 4
#define NUMBER_OF_UNIT_GRENADE_TYPES 2
#define ROYALE_LOOT_MAXIMUM_KITS 32

#include "rules.inc"

enum { _object_dead_bit = 2, _object_shield_depleted_bit = 3, _object_shield_charging_bit = 4 };
struct player_datum { long unit_index; boolean quit_out_of_game; };
struct unit_datum
{
	struct
	{
		unsigned long damage_flags;
		real body_vitality, shield_vitality, maximum_shield_vitality;
		short shield_stun_ticks;
	} object;
	struct
	{
		long weapon_object_indices[MAXIMUM_WEAPONS_PER_UNIT];
		short current_weapon_index, desired_weapon_index;
		byte grenade_counts[NUMBER_OF_UNIT_GRENADE_TYPES];
	} unit;
};
struct weapon_magazine_definition { short rounds_loaded_maximum, rounds_total_maximum; };
struct weapon_definition { struct { struct { long count; struct weapon_magazine_definition element[1]; } magazines; } weapon; };
struct weapon_datum
{
	long definition_index;
	struct { struct { short rounds_loaded, rounds_total; } magazines[2]; real age; } weapon;
};
struct object_placement_data { long definition_index; };
struct data_iterator { long datum_index, next; };
#define TAG_BLOCK_GET_ELEMENT(block, index, type) (&(block)->element[index])

/* ---------- the match */
#define PLAYERS 8
#define UNITS 16
#define WEAPONS 64
static struct player_datum fake_players[PLAYERS];
static enum royale_player_state fake_states[PLAYERS];
static struct unit_datum fake_units[UNITS];
static struct weapon_datum fake_weapons[WEAPONS];
static short fake_weapon_count, fake_unit_count;
static boolean fake_glassed = TRUE;
static enum royale_phase fake_phase = ROYALE_PHASE_PLAY;
static struct weapon_definition fake_pistol = { { { 1, { { 12, 120 } } } } };
static struct data_array *player_data;

static struct
{
	boolean started;
	long definitions[NUMBER_OF_ROYALE_LOOT_KINDS];
	long kitted_unit[PLAYERS];
	boolean kit_owed[PLAYERS];
	long kit_items[ROYALE_LOOT_MAXIMUM_KITS];
	short kit_count;
} royale_loot;
static short const royale_loot_start_rounds[2] = { 8, 8 };

static long player(long slot) { return (long)((0x101 + slot) << 16 | slot); }
static long slot_of(long player_index) { return DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index); }
static boolean network_game_distributed_client(void) { return FALSE; }
static boolean royale_glassed(void) { return fake_glassed; }
static enum royale_phase royale_phase(void) { return fake_phase; }
static long royale_match_time(void) { return 900; }
static enum royale_player_state royale_player_state(long player_index) { return fake_states[slot_of(player_index)]; }
static void royale_set_player_state(long player_index, enum royale_player_state state) { fake_states[slot_of(player_index)] = state; }
static boolean royale_gulag_host(void) { return TRUE; }
static void royale_insertion_ride(long player_index, short reason, long at) { }
static void royale_insertion_redeploy(long player_index) { }
static void platform_log(char const *format, ...) { }
static struct player_datum *player_try_and_get(long player_index)
{
	return player_index == NONE ? NULL : &fake_players[slot_of(player_index)];
}
static void data_iterator_new(struct data_iterator *iterator, struct data_array *data) { iterator->next = 0; }
static void *data_iterator_next(struct data_iterator *iterator)
{
	if (iterator->next >= PLAYERS)
		return NULL;
	iterator->datum_index = player(iterator->next);
	return &fake_players[iterator->next++];
}
static struct unit_datum *unit_try_and_get(long unit_index) { return unit_index == NONE ? NULL : &fake_units[unit_index]; }
static struct unit_datum *unit_get(long unit_index) { return &fake_units[unit_index]; }
static struct weapon_datum *weapon_try_and_get(long weapon_index)
{
	return weapon_index == NONE || fake_weapons[weapon_index].definition_index == NONE ? NULL : &fake_weapons[weapon_index];
}
static struct weapon_definition *weapon_definition_get(long definition_index) { return &fake_pistol; }
static void *object_try_and_get(long object_index) { return weapon_try_and_get(object_index); }
static void object_delete(long object_index) { fake_weapons[object_index].definition_index = NONE; }
static void object_placement_data_new(struct object_placement_data *placement, long definition_index, long owner)
{
	placement->definition_index = definition_index;
}
static long object_new(struct object_placement_data *placement)
{
	long index = fake_weapon_count++;

	CHECK(index < WEAPONS, "too many weapons");
	memset(&fake_weapons[index], 0, sizeof(fake_weapons[index]));
	fake_weapons[index].definition_index = placement->definition_index;
	fake_weapons[index].weapon.magazines[0].rounds_loaded = 12;
	fake_weapons[index].weapon.magazines[0].rounds_total = 120;
	return index;
}
static boolean unit_add_weapon_to_inventory(long unit_index, long weapon_index, short method)
{
	short slot;

	for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
	{
		if (fake_units[unit_index].unit.weapon_object_indices[slot] == NONE)
		{
			fake_units[unit_index].unit.weapon_object_indices[slot] = weapon_index;
			return TRUE;
		}
	}
	return FALSE;
}

#include "generated.inc"

/* a new body for a player: full, with the spawn's weapon of so many rounds
and grenades */
static struct unit_datum *body(long slot, short loaded, short total)
{
	struct object_placement_data placement = { 1 };
	struct unit_datum *unit;
	long weapon;
	short index;

	CHECK(fake_unit_count < UNITS, "too many units");
	fake_players[slot].unit_index = fake_unit_count;
	unit = &fake_units[fake_unit_count++];
	memset(unit, 0, sizeof(*unit));
	for (index = 0; index < MAXIMUM_WEAPONS_PER_UNIT; index++)
		unit->unit.weapon_object_indices[index] = NONE;
	unit->object.body_vitality = unit->object.shield_vitality = unit->object.maximum_shield_vitality = 1.0f;
	unit->unit.grenade_counts[0] = 2;
	unit->unit.grenade_counts[1] = 1;
	weapon = object_new(&placement);
	fake_weapons[weapon].weapon.magazines[0].rounds_loaded = loaded;
	fake_weapons[weapon].weapon.magazines[0].rounds_total = total;
	unit_add_weapon_to_inventory(fake_players[slot].unit_index, weapon, 2);
	return unit;
}

/* what a fight leaves */
static void hurt(struct unit_datum *unit)
{
	unit->object.body_vitality = 0.3f;
	unit->object.shield_vitality = 0.1f;
	unit->object.shield_stun_ticks = 40;
	unit->object.damage_flags |= FLAG(_object_shield_depleted_bit) | FLAG(_object_shield_charging_bit);
}

/* the unit's one weapon, its rounds */
static void holds(struct unit_datum *unit, short loaded, short total, char const *who)
{
	long held = NONE;
	short count = 0;
	short index;

	for (index = 0; index < MAXIMUM_WEAPONS_PER_UNIT; index++)
	{
		if (unit->unit.weapon_object_indices[index] != NONE)
		{
			held = unit->unit.weapon_object_indices[index];
			count++;
		}
	}
	CHECK(count == 1, "%s: %d weapons", who, count);
	CHECK(fake_weapons[held].weapon.magazines[0].rounds_loaded == loaded &&
		fake_weapons[held].weapon.magazines[0].rounds_total == total, "%s: %d and %d rounds", who,
		fake_weapons[held].weapon.magazines[0].rounds_loaded, fake_weapons[held].weapon.magazines[0].rounds_total);
}

static void the_kit(struct unit_datum *unit, char const *who)
{
	holds(unit, 8, 8, who);
	CHECK(!unit->unit.grenade_counts[0] && !unit->unit.grenade_counts[1], "%s: grenades kept", who);
	CHECK(unit->object.body_vitality == 1.0f && unit->object.shield_vitality == 1.0f, "%s: health %.2f, shields %.2f",
		who, unit->object.body_vitality, unit->object.shield_vitality);
	CHECK(!unit->object.shield_stun_ticks && !unit->object.damage_flags, "%s: the shields' stun or flags left", who);
}

/* a gulag fighter's unit, the host's loot look at it done, hurt, its pistol
part used */
static struct unit_datum *fighter(long slot)
{
	struct unit_datum *unit;

	fake_states[slot] = ROYALE_PLAYER_GULAG;
	unit = body(slot, 5, 90);
	royale_loot_give_kit(player(slot));
	hurt(unit);
	return unit;
}

/* the way back by a gulag win */
static struct unit_datum *won(long slot)
{
	struct unit_datum *unit = fighter(slot);

	royale_gulag_win(player(slot));
	royale_loot_give_owed();
	return unit;
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	struct unit_datum *unit;
	long slot;

	royale_loot.started = TRUE;
	royale_loot.definitions[ROYALE_LOOT_PISTOL] = 7;
	for (slot = 0; slot < PLAYERS; slot++)
	{
		fake_players[slot].unit_index = NONE;
		fake_states[slot] = ROYALE_PLAYER_ALIVE;
		royale_loot.kitted_unit[slot] = NONE;
	}
	CASE("three-ways")
	{
		/* a beacon's call: owed with no body yet, given as the body comes */
		fake_states[0] = ROYALE_PLAYER_IN_PELICAN;
		royale_loot_owe_kit(player(0));
		royale_loot_give_owed();
		unit = body(0, 60, 240);
		royale_loot_give_kit(player(0));
		the_kit(unit, "a beacon's return");
		/* a fight won: the same body, hurt, the gulag's pistol in its hand */
		unit = won(1);
		the_kit(unit, "a fight won");
		/* a win by default: a new body in the arena, the gulag's full pistol */
		fake_states[2] = ROYALE_PLAYER_GULAG;
		unit = body(2, 12, 120);
		royale_loot_give_kit(player(2));
		royale_gulag_win(player(2));
		royale_loot_give_owed();
		the_kit(unit, "a win by default");
		return 0;
	}
	CASE("once")
	{
		unit = won(1);
		the_kit(unit, "a fight won");
		unit->object.body_vitality = 0.5f;
		unit->object.shield_vitality = 0.2f;
		royale_loot_give_owed();
		royale_loot_give_kit(player(1));
		CHECK(unit->object.body_vitality == 0.5f && unit->object.shield_vitality == 0.2f,
			"healed again a tick later: health %.2f, shields %.2f", unit->object.body_vitality,
			unit->object.shield_vitality);
		return 0;
	}
	CASE("no-shields")
	{
		unit = fighter(1);
		unit->object.maximum_shield_vitality = 0.0f;
		unit->object.shield_vitality = 0.0f;
		royale_gulag_win(player(1));
		royale_loot_give_owed();
		CHECK(unit->object.body_vitality == 1.0f, "not healed");
		CHECK(unit->object.shield_vitality == 0.0f, "shields given with SHIELDS off");
		return 0;
	}
	CASE("not-owed-when-out")
	{
		/* (their body dead, out of the round, gone from the game: nothing
		then, and nothing kept for a body that comes later) */
		for (slot = 0; slot < 3; slot++)
		{
			unit = fighter(slot);
			royale_gulag_win(player(slot));
			if (slot == 0)
				unit->object.damage_flags |= FLAG(_object_dead_bit);
			else if (slot == 1)
				fake_states[slot] = ROYALE_PLAYER_ELIMINATED;
			else
				fake_players[slot].quit_out_of_game = TRUE;
			royale_loot_give_owed();
			fake_players[slot].quit_out_of_game = FALSE;
			fake_states[slot] = ROYALE_PLAYER_ALIVE;
			unit = body(slot, 60, 240);
			royale_loot_give_owed();
			royale_loot_give_kit(player(slot));
			holds(unit, 60, 240, "owed when out");
		}
		/* (no body yet, still in the round: kept) */
		fake_states[3] = ROYALE_PLAYER_IN_PELICAN;
		royale_loot_owe_kit(player(3));
		royale_loot_give_owed();
		unit = body(3, 60, 240);
		royale_loot_give_owed();
		the_kit(unit, "a body come late");
		return 0;
	}
	CASE("royale")
	{
		fake_glassed = FALSE;
		unit = won(1);
		royale_loot_give_kit(player(1));
		holds(unit, 5, 90, "Royale's winner");
		CHECK(unit->object.body_vitality == 0.3f, "Royale's winner healed");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
