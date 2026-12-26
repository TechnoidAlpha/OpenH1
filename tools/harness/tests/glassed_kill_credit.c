/*
GLASSED_KILL_CREDIT.C (test)

Who has the kill when no player dealt the last hit (the fire, the Covenant, a
fall): the real game_statistics_record_kill (source/game/game_statistics.c),
over the real teams of a Glassed game with its Covenant on (10 + slot,
port/linux/game/glassed_ai.c) and the real game_team_is_enemy
(source/game/game_allegiance.c). test_glassed_kill_credit.py takes the code
(rules.inc, generated.inc).
*/

#include "harness.h"

#define REAL_MIN -3.4028235e38f
#define VALID_INDEX(index, count) ((index) >= 0 && (index) < (count))
#define BIT_VECTOR_TEST_FLAG(bits, bit) (((bits)[(bit) >> 5] >> ((bit) & 31)) & 1)

#include "rules.inc"

struct player_datum
{
	long unit_index;
	long team_index;
	struct
	{
		short kills[1], assists[1];
		short kills_in_a_row, multiple_kills, last_kill_time, friendly_fire_kills, suicides, deaths;
	} statistics;
};
struct unit_datum { struct { struct unit_attacker attackers[MAXIMUM_ATTACKERS_PER_UNIT]; } unit; };

/* ---------- the match */
#define PLAYERS 32
#define NOW 1000
static struct player_datum fake_players[PLAYERS];
static struct unit_datum fake_units[PLAYERS];
static boolean fake_glassed;
static long fake_logged;
/* (who the game was told has the kill: -2, not told) */
static long fake_credited;

static boolean game_statistics_active = TRUE;
static struct { unsigned long friendly_bitvector[4]; } fake_allegiance, *game_allegiance_globals = &fake_allegiance;
static struct
{
	boolean on, marines, fight, team_slots_told;
	unsigned char provoked[GLASSED_AI_PROVOKED_BYTES];
} glassed_ai;

/* a player's datum index: an identifier over their slot */
static long player(long slot) { return (long)((0x101 + slot) << 16 | slot); }
static boolean royale_glassed(void) { return fake_glassed; }
static void platform_log(char const *format, ...) { fake_logged++; }
static long game_time_get(void) { return NOW; }
static struct player_datum *player_get(long player_index) { return &fake_players[DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index)]; }
static struct player_datum *player_try_and_get(long player_index) { return player_index == NONE ? NULL : player_get(player_index); }
/* (a player's unit is their slot) */
static long player_index_from_unit_index(long unit_index) { return player(unit_index); }
static struct unit_datum *unit_get(long unit_index) { return &fake_units[unit_index]; }
static void game_engine_player_killed(long killing_player_index, long killing_object_index, long dead_player_index,
	boolean friendly_fire) { fake_credited = killing_player_index; }

#include "generated.inc"

/* a match begun: free for all's teams, as game_engine.c gives them: outside
Glassed a team is a slot, whatever the code under test says */
static void match(boolean glassed, boolean marines)
{
	long slot;

	memset(fake_players, 0, sizeof(fake_players));
	memset(&glassed_ai, 0, sizeof(glassed_ai));
	memset(&fake_allegiance, 0, sizeof(fake_allegiance));
	/* (each of the table's teams its own friend alone) */
	for (slot = 0; slot < NUMBER_OF_GAME_TEAMS; slot++)
		fake_allegiance.friendly_bitvector[(slot * (NUMBER_OF_GAME_TEAMS + 1)) >> 5] |=
			1UL << ((slot * (NUMBER_OF_GAME_TEAMS + 1)) & 31);
	fake_glassed = glassed;
	glassed_ai.on = glassed;
	glassed_ai.marines = marines;
	for (slot = 0; slot < PLAYERS; slot++)
		fake_players[slot].team_index = glassed ? glassed_ai_free_for_all_team(slot) : slot;
	fake_logged = 0;
}

/* a victim with no one's damage */
static void unhurt(long victim)
{
	short index;

	for (index = 0; index < MAXIMUM_ATTACKERS_PER_UNIT; index++)
	{
		struct unit_attacker none = { 0, 0.0f, NONE, NONE };

		fake_units[victim].unit.attackers[index] = none;
	}
}

/* a second ago an attacker (NONE: no player) did a victim damage */
static void hurt(long victim, short entry, long attacker, real damage)
{
	struct unit_attacker *hit = &fake_units[victim].unit.attackers[entry];

	hit->game_time_stamp = NOW - 30;
	hit->damage_inflicted = damage;
	hit->player_index = attacker == NONE ? NONE : player(attacker);
}

/* the victim finished by no player: who has the kill */
static long finished(long victim)
{
	fake_credited = -2;
	game_statistics_record_kill(victim, NONE, NONE, NONE);
	CHECK(fake_credited != -2, "the game not told of the death of slot %ld", victim);
	return fake_credited == NONE ? NONE : (long)DATUM_INDEX_TO_ABSOLUTE_INDEX(fake_credited);
}

/* every attacker has the kill of every victim they hurt most */
static void every_slot(long slots)
{
	long victim, attacker, credited;

	for (victim = 0; victim < slots; victim++)
	{
		for (attacker = 0; attacker < slots; attacker++)
		{
			short kills = fake_players[attacker].statistics.kills[0];

			if (attacker == victim)
				continue;
			unhurt(victim);
			hurt(victim, 0, attacker, 60.0f);
			hurt(victim, 1, NONE, 10.0f);
			credited = finished(victim);
			CHECK(credited == attacker, "slot %ld hurt slot %ld most: the kill is slot %ld's", attacker, victim, credited);
			CHECK(fake_players[attacker].statistics.kills[0] == kills + 1, "slot %ld's kills went from %d to %d", attacker,
				kills, fake_players[attacker].statistics.kills[0]);
		}
	}
}

/* the enemy has the kill of one who hurt themselves more */
static void own_damage(long slots)
{
	long victim, credited;

	for (victim = 0; victim < slots; victim++)
	{
		long enemy = (victim + 1) % slots;

		unhurt(victim);
		hurt(victim, 0, victim, 80.0f);
		hurt(victim, 1, enemy, 50.0f);
		credited = finished(victim);
		CHECK(credited == enemy, "slot %ld hurt by slot %ld and more by themself: the kill is slot %ld's", victim, enemy,
			credited);
	}
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	long credited;

	CASE("every-slot")
	{
		/* (slot 2's number is the Marines' team, and slot v + 10's is slot
		v's team) */
		match(TRUE, TRUE);
		every_slot(PLAYERS);
		return 0;
	}
	CASE("marines-off")
	{
		match(TRUE, FALSE);
		every_slot(PLAYERS);
		return 0;
	}
	CASE("own-damage")
	{
		match(TRUE, TRUE);
		own_damage(PLAYERS);
		return 0;
	}
	CASE("ai-most")
	{
		/* (one with no player who did the most damage has the kill, as in
		every game: no player does) */
		match(TRUE, TRUE);
		unhurt(4);
		hurt(4, 0, 5, 30.0f);
		hurt(4, 1, NONE, 70.0f);
		credited = finished(4);
		CHECK(credited == NONE, "the Covenant did the most: the kill is slot %ld's", credited);
		return 0;
	}
	CASE("no-player")
	{
		match(TRUE, TRUE);
		unhurt(4);
		credited = finished(4);
		CHECK(credited == NONE, "no one hurt them: the kill is slot %ld's", credited);
		CHECK(!fake_logged, "a line logged of a team asked for no player");
		return 0;
	}
	CASE("other-games")
	{
		/* (free for all elsewhere: a team is a slot) */
		match(FALSE, FALSE);
		every_slot(16);
		own_damage(16);
		CHECK(!fake_logged, "a line logged outside Glassed");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
