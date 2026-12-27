/*
GLASSED_AI_RULES.C

The AI's settings and rules as plain data (glassed_ai_rules.h), for
glassed_ai.c and bots.c:

- HALO_GLASSED_AI_TEST: "off" keeps the AI off whatever the gametype says;
  "none" opens the AI's gate and places nothing; a
  name of 1 to 31 letters, digits and _ (an encounter of the level, looked
  up only at the placement) places that encounter, 5 seconds into PLAY or
  ":<delay>" whole seconds, 0 to 120.
- HALO_GLASSED_AI_KILL: whole seconds, 1 to 300.
- A player's team while the AI is on: 10 + slot, for slots 0 to 117.
- The match's squads of the Covenant: three of the island file's (four past
  8 players, five past 12: the first three the same), drawn by
  the match's seed on the Covenant's own (as royale_vehicles.c draws its
  spots), so the game's shared random numbers do not move.
- A bot fights a living unit no player has on the Covenant's team, and
  only in a Glassed game whose Covenant is on; a Marine only once the
  Marines have turned on that bot.
- The Marines: with the Marines on, every match draws the squad they fight
  first; they and the Covenant are not enemies until their fight starts (a
  player on the ground near enough), they and a player not until that
  player hurts one; a hit by either side's AI on the other's does a share
  of its damage (the island file's ai_damage).
- HALO_GLASSED_MARINES_TEST: off, or <slot>:<watch>:<step>[:<provoke>].
- HALO_GLASSED_SIGHT_TEST: <slot>:<second>:open or <slot>:<second>:cover.
- The fire: the boss's units burn at a share of its rate, the other followed
  units at the whole of it.
- The Covenant's sight: a guard's squad is told of a player on the ground
  near the guard in its clear sight, whom it has not acknowledged.

Strict, so a slip in a test's start line is told and not guessed at: a
trailing colon, a delay or kill that is not all digits, out of its range or
empty, a space, an empty or overlong name are all refused. The checks are
written out by hand, with no call to the C library, so the harness and the
game read a value alike.
*/

#include "cseries.h"
#include "math/real_math.h"
#include "glassed_ai_rules.h"

static boolean glassed_ai_rules_name_character(
	char character)
{
	return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
		(character >= '0' && character <= '9') || character == '_';
}

/* text whole seconds, 0 to maximum: at least one digit and nothing else */
static boolean glassed_ai_rules_seconds(
	char const *text,
	long maximum,
	long *seconds)
{
	long value = 0;

	if (!*text)
		return FALSE;
	for (; *text; text++)
	{
		long digit;

		if (*text < '0' || *text > '9')
			return FALSE;
		digit = *text - '0';
		if (value > (maximum - digit) / 10)
			return FALSE;
		value = value * 10 + digit;
	}
	*seconds = value;
	return TRUE;
}

boolean glassed_ai_test_parse(
	char const *value,
	struct glassed_ai_test *out)
{
	struct glassed_ai_test test;
	long length = 0;

	if (!value)
		return FALSE;
	test.place = FALSE;
	test.encounter[0] = 0;
	test.delay_seconds = 0;
	test.off = FALSE;
	if (value[0] == 'n' && value[1] == 'o' && value[2] == 'n' && value[3] == 'e' && !value[4])
	{
		*out = test;
		return TRUE;
	}
	if (value[0] == 'o' && value[1] == 'f' && value[2] == 'f' && !value[3])
	{
		test.off = TRUE;
		*out = test;
		return TRUE;
	}
	for (; value[length] && value[length] != ':'; length++)
	{
		if (length >= GLASSED_AI_TEST_NAME_MAXIMUM || !glassed_ai_rules_name_character(value[length]))
			return FALSE;
		test.encounter[length] = value[length];
	}
	if (length == 0)
		return FALSE;
	test.encounter[length] = 0;
	test.place = TRUE;
	test.delay_seconds = GLASSED_AI_TEST_DEFAULT_DELAY;
	if (value[length] == ':')
	{
		if (!glassed_ai_rules_seconds(value + length + 1, GLASSED_AI_TEST_MAXIMUM_DELAY, &test.delay_seconds))
			return FALSE;
	}
	*out = test;
	return TRUE;
}

boolean glassed_ai_kill_parse(
	char const *value,
	long *seconds)
{
	long kill;

	if (!value || !glassed_ai_rules_seconds(value, GLASSED_AI_KILL_MAXIMUM, &kill) || kill < GLASSED_AI_KILL_MINIMUM)
		return FALSE;
	*seconds = kill;
	return TRUE;
}

long glassed_ai_player_team(
	long slot)
{
	if (slot < 0 || slot >= GLASSED_AI_TEAM_SLOTS)
		return NONE;
	return GLASSED_AI_PLAYER_TEAM_FIRST + slot;
}

short glassed_ai_squads_wanted(
	short players)
{
	return GLASSED_AI_SQUADS_DRAWN + (players > GLASSED_AI_SQUADS_PLAYERS_MORE ? 1 : 0) +
		(players > GLASSED_AI_SQUADS_PLAYERS_MOST ? 1 : 0);
}

short glassed_ai_squads_draw(
	unsigned long seed,
	short listed,
	short wanted,
	short forced,
	short *drawn)
{
	/* (the Covenant's own seed, from the match's: "covn") */
	unsigned long squads_seed = seed ^ 0x636F766EUL;
	short open[GLASSED_AI_SQUADS_LISTED_MAXIMUM];
	short open_count = 0;
	short count = 0;

	for (; open_count < listed && open_count < GLASSED_AI_SQUADS_LISTED_MAXIMUM; open_count++)
		open[open_count] = open_count;
	/* (the forced squad first, taken out of the others; nothing of the seed
	spent on it, so the rest come as the seed draws them) */
	if (forced >= 0 && forced < open_count && wanted > 0)
	{
		drawn[count++] = forced;
		open[forced] = open[--open_count];
	}
	for (; count < wanted && open_count > 0; count++)
	{
		short pick = seed_random_range(&squads_seed, 0, open_count);

		drawn[count] = open[pick];
		open[pick] = open[--open_count];
	}
	return count;
}

boolean glassed_ai_bot_may_fight(
	boolean covenant,
	boolean dead,
	long player_index,
	long team,
	boolean turned)
{
	return covenant && !dead && player_index == NONE &&
		(team == GLASSED_AI_TEAM_COVENANT || (turned && team == GLASSED_AI_TEAM_MARINES));
}

boolean glassed_ai_provoked(
	unsigned char const *provoked,
	long slot)
{
	return slot >= 0 && slot < GLASSED_AI_TEAM_SLOTS && (provoked[slot >> 3] & (1 << (slot & 7))) != 0;
}

short glassed_ai_marines_enemy(
	short our_team,
	short other_team,
	boolean fight,
	unsigned char const *provoked)
{
	short player_team;

	if ((our_team == GLASSED_AI_TEAM_MARINES && other_team == GLASSED_AI_TEAM_COVENANT) ||
		(our_team == GLASSED_AI_TEAM_COVENANT && other_team == GLASSED_AI_TEAM_MARINES))
	{
		return fight ? TRUE : FALSE;
	}
	if (our_team == GLASSED_AI_TEAM_MARINES)
		player_team = other_team;
	else if (other_team == GLASSED_AI_TEAM_MARINES)
		player_team = our_team;
	else
		return NONE;
	if (player_team < GLASSED_AI_PLAYER_TEAM_FIRST || player_team >= GLASSED_AI_PLAYER_TEAM_FIRST + GLASSED_AI_TEAM_SLOTS)
		return NONE;
	return glassed_ai_provoked(provoked, player_team - GLASSED_AI_PLAYER_TEAM_FIRST) ? TRUE : FALSE;
}

real glassed_ai_marines_damage(
	short attacker_team,
	short victim_team,
	short enemy,
	real ai_damage,
	boolean held)
{
	if (attacker_team == GLASSED_AI_TEAM_MARINES && enemy == FALSE)
		return 0.0f;
	if (held)
		return 0.0f;
	if ((attacker_team == GLASSED_AI_TEAM_MARINES && victim_team == GLASSED_AI_TEAM_COVENANT) ||
		(attacker_team == GLASSED_AI_TEAM_COVENANT && victim_team == GLASSED_AI_TEAM_MARINES))
	{
		return ai_damage;
	}
	return 1.0f;
}

boolean glassed_ai_marines_near(
	boolean on_ground,
	boolean person,
	boolean any_people,
	real distance,
	real radius)
{
	if (!person && any_people)
		return FALSE;
	return on_ground && distance >= 0.0f && distance <= radius;
}

boolean glassed_ai_marines_drop_start(
	boolean inserting,
	long phase_ticks,
	long start_ticks)
{
	return !inserting || phase_ticks >= start_ticks;
}

boolean glassed_ai_marines_held(
	long now,
	long near_time,
	long linger_ticks)
{
	return near_time == NONE || now - near_time > linger_ticks;
}

/* a team of the AI's, below the players' */
static boolean glassed_ai_rules_ai_team(
	short team)
{
	return team >= 0 && team < GLASSED_AI_PLAYER_TEAM_FIRST;
}

boolean glassed_ai_marines_hit_held(
	boolean held,
	short attacker_team,
	short victim_team,
	boolean victim_grouped)
{
	if (!held || !glassed_ai_rules_ai_team(attacker_team))
		return FALSE;
	return victim_grouped || (attacker_team == GLASSED_AI_TEAM_MARINES && glassed_ai_rules_ai_team(victim_team));
}

boolean glassed_ai_marines_retell(
	long quiet_ticks,
	long limit_ticks,
	boolean both_alive)
{
	return both_alive && quiet_ticks >= limit_ticks;
}

/* one field of the Marines' test: whole digits up to maximum, ended by a
colon or the value's end (where *text is left) */
static boolean glassed_ai_rules_field(
	char const **text,
	long maximum,
	long *number)
{
	char field[12];
	short length = 0;

	for (; (*text)[length] && (*text)[length] != ':'; length++)
	{
		if (length >= (short)sizeof(field) - 1)
			return FALSE;
		field[length] = (*text)[length];
	}
	field[length] = 0;
	*text += length;
	return glassed_ai_rules_seconds(field, maximum, number);
}

boolean glassed_ai_marines_test_parse(
	char const *value,
	struct glassed_ai_marines_test *out)
{
	struct glassed_ai_marines_test test;

	if (!value)
		return FALSE;
	test.off = FALSE;
	test.provoke_second = NONE;
	if (value[0] == 'o' && value[1] == 'f' && value[2] == 'f' && value[3] == 0)
	{
		test.off = TRUE;
		test.slot = test.watch_second = test.step_second = NONE;
		*out = test;
		return TRUE;
	}
	if (!glassed_ai_rules_field(&value, GLASSED_AI_TEAM_SLOTS - 1, &test.slot) || *value++ != ':' ||
		!glassed_ai_rules_field(&value, GLASSED_AI_MARINES_TEST_MAXIMUM_SECOND, &test.watch_second) || *value++ != ':' ||
		!glassed_ai_rules_field(&value, GLASSED_AI_MARINES_TEST_MAXIMUM_SECOND, &test.step_second))
	{
		return FALSE;
	}
	if (*value == ':')
	{
		value++;
		if (!glassed_ai_rules_field(&value, GLASSED_AI_MARINES_TEST_MAXIMUM_SECOND, &test.provoke_second))
			return FALSE;
	}
	if (*value || test.watch_second >= test.step_second ||
		(test.provoke_second != NONE && test.provoke_second < test.step_second))
	{
		return FALSE;
	}
	*out = test;
	return TRUE;
}

boolean glassed_ai_sight_tell(
	boolean enemy,
	boolean on_ground,
	real distance,
	real radius,
	boolean clear,
	boolean acknowledged,
	boolean in_front,
	real camouflage)
{
	return enemy && on_ground && distance >= 0.0f && distance <= radius && clear && !acknowledged && in_front &&
		camouflage <= GLASSED_AI_SIGHT_CAMOUFLAGE;
}

short glassed_ai_boxes_out(
	real const (*boxes)[6],
	short count,
	real *x,
	real *y,
	real z)
{
	short moves = 0;

	while (moves <= count)
	{
		short index;

		for (index = 0; index < count; index++)
		{
			real const *box = boxes[index];

			if (*x >= box[0] && *x <= box[3] && *y >= box[1] && *y <= box[4] && z >= box[2] && z <= box[5])
				break;
		}
		if (index >= count)
			return moves;
		if (moves == count)
			return NONE;
		{
			real const *box = boxes[index];
			real sides[4];
			short side;
			short nearest = 0;

			sides[0] = *x - box[0];
			sides[1] = box[3] - *x;
			sides[2] = *y - box[1];
			sides[3] = box[4] - *y;
			for (side = 1; side < 4; side++)
			{
				if (sides[side] < sides[nearest])
					nearest = side;
			}
			switch (nearest)
			{
				case 0: *x = box[0] - 1.0f; break;
				case 1: *x = box[3] + 1.0f; break;
				case 2: *y = box[1] - 1.0f; break;
				default: *y = box[4] + 1.0f; break;
			}
		}
		moves++;
	}
	return NONE;
}

boolean glassed_ai_sight_in_front(
	real look_i,
	real look_j,
	real to_i,
	real to_j)
{
	if ((look_i == 0.0f && look_j == 0.0f) || (to_i == 0.0f && to_j == 0.0f))
		return FALSE;
	return look_i * to_i + look_j * to_j > 0.0f;
}

boolean glassed_ai_boss_test_parse(
	char const *value,
	struct glassed_ai_boss_test *out)
{
	struct glassed_ai_boss_test test;

	if (!value || !glassed_ai_rules_field(&value, GLASSED_AI_TEAM_SLOTS - 1, &test.slot) || *value++ != ':' ||
		!glassed_ai_rules_field(&value, GLASSED_AI_BOSS_TEST_MAXIMUM_SECOND, &test.second) || *value ||
		test.second < 1)
	{
		return FALSE;
	}
	*out = test;
	return TRUE;
}

boolean glassed_ai_boss_prize_due(
	short count,
	short dead,
	boolean placed,
	boolean fire)
{
	return count > 0 && dead >= count && !placed && !fire;
}

boolean glassed_ai_prize_marked(
	boolean placed,
	boolean taken,
	boolean here,
	boolean held)
{
	return placed && !taken && here && !held;
}

boolean glassed_ai_prize_line_due(
	long now,
	long first_seen,
	boolean marked,
	boolean told)
{
	return !told && marked && first_seen != NONE && now - first_seen >= GLASSED_AI_PRIZE_LINE_TICKS;
}

boolean glassed_ai_boss_fire_took(
	boolean down,
	long killer,
	long prize)
{
	return down && killer == NONE && prize == NONE;
}

boolean glassed_ai_boss_feed_due(
	boolean boss,
	short count,
	short dead,
	boolean told)
{
	return boss && count > 0 && dead >= count && !told;
}

boolean glassed_ai_boss_feed_taken(
	boolean down,
	boolean told,
	boolean taken)
{
	return down && !told && taken;
}

real glassed_ai_fire_share(
	boolean boss)
{
	return boss ? GLASSED_AI_BOSS_FIRE_SHARE : 1.0f;
}

short glassed_ai_boss_killer(
	long const *player,
	long const *time,
	real const *damage,
	short count,
	long death_time)
{
	short killer = NONE;
	short index;

	for (index = 0; index < count; index++)
	{
		if (player[index] == NONE || damage[index] <= 0.0f || time[index] > death_time ||
			death_time - time[index] > GLASSED_AI_BOSS_KILLER_TICKS)
		{
			continue;
		}
		if (killer == NONE || time[index] > time[killer])
			killer = index;
	}
	return killer;
}

short glassed_ai_drop_rounds(
	short held,
	short loot)
{
	if (held <= 0)
		return 0;
	return held < loot ? held : loot;
}

real glassed_ai_drop_age(
	real age)
{
	if (age > 1.0f)
		return 1.0f;
	return age > GLASSED_AI_DROP_AGE ? age : GLASSED_AI_DROP_AGE;
}

short glassed_ai_drop_grenades(
	short held)
{
	if (held <= 0)
		return 0;
	return held < GLASSED_AI_DROP_GRENADES ? held : GLASSED_AI_DROP_GRENADES;
}

boolean glassed_ai_sight_test_parse(
	char const *value,
	struct glassed_ai_sight_test *out)
{
	struct glassed_ai_sight_test test;

	if (!value || !glassed_ai_rules_field(&value, GLASSED_AI_TEAM_SLOTS - 1, &test.slot) || *value++ != ':' ||
		!glassed_ai_rules_field(&value, GLASSED_AI_SIGHT_TEST_MAXIMUM_SECOND, &test.second) || *value++ != ':')
	{
		return FALSE;
	}
	if (value[0] == 'o' && value[1] == 'p' && value[2] == 'e' && value[3] == 'n' && !value[4])
		test.cover = FALSE;
	else if (value[0] == 'c' && value[1] == 'o' && value[2] == 'v' && value[3] == 'e' && value[4] == 'r' && !value[5])
		test.cover = TRUE;
	else
		return FALSE;
	*out = test;
	return TRUE;
}
