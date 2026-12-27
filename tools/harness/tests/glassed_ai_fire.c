/*
GLASSED_AI_FIRE.C (test)

The followed units of a Glassed game under the glassing beam: a front along
x, everything behind it burnt, and units with the bodies and shields of b30's
Covenant, Marines and Hunters. The real code (glassed_ai.c's glassed_ai_fire,
royale_beam.c's royale_beam_burn_unit and royale_beam_hit) runs over them a
tick at a time; the damage it deals is taken off a unit's shield and body
here, and the unit dies at none. Then the Hunters' fall, whoever ends the
last of them: the deaths read, the prize placed or not, the feed's line, and
the host's state sent to a client, which shows its own. test_glassed_ai_fire.py
takes the code (under_test.inc) and the lane's own state
(under_test_header.inc).
*/

#include "harness.h"
#include <math.h>
#include <wchar.h>

#define TICKS_PER_SECOND 30
enum { _object_dead_bit = 2 };
enum { MAXIMUM_ATTACKERS_PER_UNIT = 4, MAXIMUM_NUMBER_OF_LOCAL_PLAYERS = 4 };
#define _object_mask_biped 1
#define _object_mask_unit 3
#define NUMBEROF(a) (sizeof(a) / sizeof((a)[0]))
#define PIN(n, low, high) ((n) < (low) ? (low) : (n) > (high) ? (high) : (n))
#define csmemcpy memcpy

#include "under_test_header.inc"

/* a unit as far as the fire and the deaths read it */
struct unit_attacker { long game_time_stamp; real damage_inflicted; long object_index; long player_index; };
struct unit_datum
{
	struct { unsigned long damage_flags; real_point3d position; } object;
	struct
	{
		long player_index;
		long time_of_death;
		struct unit_attacker attackers[MAXIMUM_ATTACKERS_PER_UNIT];
	} unit;
	/* (the test's) its whole health, what is left of it, and the hits */
	real body, shield, left;
	int hits;
	long died;
	boolean gone;
};
struct damage_data
{
	long definition_index;
	real_point3d origin, epicenter;
	real_vector3d direction;
	real scale, multiplier;
	long location;
};

static struct unit_datum units[GLASSED_AI_MAXIMUM_TRACKED + 8];
static struct
{
	long damage;
	real damage_per_point;
	struct { real damage_per_second; real front; } status;
} royale_beam;
static enum royale_phase phase;
static long match_time;
static boolean client;
static real_vector3d const down = { 0.0f, 0.0f, -1.0f };
static real_vector3d const *global_down3d = &down;

static enum royale_phase royale_phase(void) { return phase; }
static long royale_match_time(void) { return match_time; }
static boolean network_game_distributed_client(void) { return client; }
/* every line written to the log, one after another */
static char logged[65536];
static void platform_log(char const *format, ...)
{
	size_t used = strlen(logged);
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(logged + used, sizeof(logged) - used, format, arguments);
	va_end(arguments);
	used = strlen(logged);
	snprintf(logged + used, sizeof(logged) - used, "\n");
}
static real royale_beam_depth(real_point3d const *point) { return royale_beam.status.front - point->x; }

static struct unit_datum *unit_try_and_get(long index) { return index == NONE || units[index].gone ? NULL : &units[index]; }
/* the prize's object, while it is on this machine */
#define PRIZE_OBJECT 0x00A3002BL
struct object_datum { long definition_index; struct { long parent_object_index; } object; };
static struct object_datum prize_object;
static boolean prize_here;
static struct object_datum *object_try_and_get(long index)
{
	return index == PRIZE_OBJECT && prize_here ? &prize_object : NULL;
}
static real_point3d *object_get_origin(long index, real_point3d *origin)
{
	if (index == PRIZE_OBJECT)
	{
		origin->x = 7.0f;
		origin->y = 8.0f;
		origin->z = 9.0f;
		return origin;
	}
	*origin = units[index].object.position;
	return origin;
}
static real object_get_maximum_body_vitality(long index, boolean ignore_difficulty) { return units[index].body; }
static real object_get_maximum_shield_vitality(long index, boolean ignore_difficulty) { return units[index].shield; }
static void scenario_location_from_point(long *location, real_point3d const *point) { *location = 0; }
static void damage_data_new(struct damage_data *damage, long definition_index)
{
	memset(damage, 0, sizeof(*damage));
	damage->definition_index = definition_index;
	damage->scale = damage->multiplier = 1.0f;
}

/* the damage's points off the unit; dead at none, on this tick */
static void object_cause_damage(struct damage_data *damage, long index, short node, short region, short material,
	real_vector3d const *normal)
{
	struct unit_datum *unit = &units[index];

	CHECK(!(unit->object.damage_flags & FLAG(_object_dead_bit)), "unit %ld hit dead", index);
	CHECK(damage->scale == ROYALE_BEAM_DAMAGE_SCALE, "the fire's damage at another scale, %f", damage->scale);
	unit->hits++;
	unit->left -= damage->multiplier * royale_beam.damage_per_point;
	if (unit->left < -0.001f)
	{
		unit->object.damage_flags |= FLAG(_object_dead_bit);
		unit->unit.time_of_death = match_time;
		unit->died = match_time;
	}
}

/* the players, two of them, the second this machine's; the feed's last line
on their screen; the prizes placed */
struct player_datum { wchar_t name[12]; long unit_index; };
struct data_iterator { long datum_index; };
static struct player_datum players[2] = { { L"ANNA" }, { L"BOB" } };
static void *player_data;
static wchar_t feed[64];
static int feeds;
static int prizes;
static char const *const glassed_ai_tier_names[] = { "common", "uncommon", "rare" };

static void data_iterator_new(struct data_iterator *iterator, void *data) { iterator->datum_index = NONE; }
static void *data_iterator_next(struct data_iterator *iterator)
{
	return ++iterator->datum_index < (long)NUMBEROF(players) ? &players[iterator->datum_index] : NULL;
}
static long local_player_get_player_index(short local_player_index) { return local_player_index == 0 ? 1 : NONE; }
static void hud_print_message(short local_player_index, wchar_t const *text)
{
	CHECK(local_player_index == 0, "a line on a screen nobody has");
	wcscpy(feed, text);
	feeds++;
}
/* (the one format the feed uses: a name, then words) */
static int usnprintf(wchar_t *buffer, size_t size, wchar_t const *format, ...)
{
	va_list arguments;

	buffer[0] = 0;
	va_start(arguments, format);
	if (format[0] == L'%' && format[1] == L's')
	{
		wcscpy(buffer, va_arg(arguments, wchar_t const *));
		format += 2;
	}
	va_end(arguments);
	CHECK(wcslen(buffer) + wcslen(format) < size, "a line too long for its buffer");
	wcscat(buffer, format);
	return (int)wcslen(buffer);
}
static long game_time_get(void) { return match_time; }
static unsigned long royale_match_seed(void) { return 3; }
static void *object_try_and_get_and_verify_type(long index, unsigned long mask) { return unit_try_and_get(index); }
static boolean glassed_ai_in_a_box(real_point3d const *point) { return FALSE; }
static short glassed_ai_out_of_boxes(real_point3d *point) { return 0; }
static boolean glassed_ai_ground(real x, real y, real z, real_point3d *ground) { return FALSE; }
/* the match log's calls, kept as words in the order made */
struct royale_rules;
static char told[4096];
static struct royale_rules const *royale_rules_now(void) { return NULL; }
/* (a broken copy's call that tells nothing) */
__attribute__((unused)) static void untold(struct royale_rules const *rules, ...) { }
static void glassed_events_hunter(struct royale_rules const *rules, short number, short of, char const *cause, long by,
	real_point3d const *position)
{
	snprintf(told + strlen(told), sizeof(told) - strlen(told), "hunter %d of %d %s %ld;", number, of, cause, by);
}
static void glassed_events_prize(struct royale_rules const *rules, char const *what, char const *item, long slot,
	long after, real_point3d const *position)
{
	snprintf(told + strlen(told), sizeof(told) - strlen(told), "prize %s %ld;", what, slot);
}
static char const *tag_get_name(long index) { return "a rocket launcher"; }
static real distance3d(real_point3d const *a, real_point3d const *b)
{
	return sqrtf((a->x - b->x) * (a->x - b->x) + (a->y - b->y) * (a->y - b->y) + (a->z - b->z) * (a->z - b->z));
}
static long royale_loot_place_prize(short tier, unsigned long seed, real_point3d const *position, char const **name)
{
	prizes++;
	*name = "a rocket launcher";
	return PRIZE_OBJECT;
}

#include "under_test.inc"

/* a unit followed, behind the front (x -10) or ahead of it (x 10) */
static long follow(real x, real body, real shield, char group)
{
	short tracked = glassed_ai.tracked_count++;
	long index = tracked;

	memset(&units[index], 0, sizeof(units[index]));
	units[index].object.position.x = x;
	units[index].unit.player_index = NONE;
	units[index].body = body;
	units[index].shield = shield;
	units[index].left = body + shield;
	units[index].died = NONE;
	glassed_ai.tracked_unit[tracked] = index;
	glassed_ai.tracked_group[tracked] = group;
	return index;
}

static void set_up(real rate)
{
	memset(&glassed_ai, 0, sizeof(glassed_ai));
	memset(units, 0, sizeof(units));
	royale_beam.damage = 7;
	royale_beam.damage_per_point = 5000.0f;
	royale_beam.status.damage_per_second = rate;
	royale_beam.status.front = 0.0f;
	phase = ROYALE_PHASE_PLAY;
	match_time = 1000;
	client = FALSE;
}

/* a tick of the fire, and the units it ended counted out */
static int tick(void)
{
	int deaths = 0;
	short tracked;

	glassed_ai_fire();
	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		if (!glassed_ai.tracked_ended[tracked] && (units[tracked].object.damage_flags & FLAG(_object_dead_bit)))
		{
			glassed_ai.tracked_ended[tracked] = TRUE;
			deaths++;
		}
	}
	match_time++;
	return deaths;
}

/* who ends a Hunter */
enum { BY_A_PLAYER, BY_THE_FIRE, BY_THE_FIRE_JUST_AFTER_A_PLAYER, BY_NOBODY };

static struct royale_glassed_boss const boss = { "hunters", 2 };

/* a tick of the host's: the fire, the deaths, the boss (glassed_ai_covenant_tick's order) */
static void host_tick(void)
{
	glassed_ai_fire();
	glassed_ai_deaths();
	glassed_ai_boss_tick();
	match_time++;
}

/* a player's shot on a unit, on this tick */
static void shot(long index, long player_index)
{
	units[index].unit.attackers[0].object_index = 60;
	units[index].unit.attackers[0].player_index = player_index;
	units[index].unit.attackers[0].damage_inflicted = 40.0f;
	units[index].unit.attackers[0].game_time_stamp = match_time;
}

static void end_hunter(long index, int by)
{
	int ticks = 0;

	units[index].object.position.x = 10.0f;
	if (by == BY_THE_FIRE || by == BY_THE_FIRE_JUST_AFTER_A_PLAYER)
	{
		/* (one more hit of the fire ends it) */
		units[index].left = 1.0f;
		units[index].object.position.x = -10.0f;
		if (by == BY_THE_FIRE_JUST_AFTER_A_PLAYER)
		{
			/* (its own tick of the second five from now) */
			while ((match_time + 5 + index) % TICKS_PER_SECOND != 0)
				match_time++;
			shot(index, 0);
		}
	}
	else
	{
		if (by == BY_A_PLAYER)
			shot(index, 0);
		units[index].object.damage_flags |= FLAG(_object_dead_bit);
		units[index].unit.time_of_death = match_time;
	}
	while (glassed_ai.boss_death[index] == NONE && ticks++ < 2 * TICKS_PER_SECOND)
		host_tick();
	CHECK(glassed_ai.boss_death[index] != NONE, "Hunter %ld alive", index);
}

/* the two Hunters ended, the first then the last: the host's killer, prize
and line, and the line a client shows once the host's state reaches it */
static void hunters_fall(char const *what, int first, int last, long killer, boolean prize, wchar_t const *line)
{
	byte buffer[1 + GLASSED_AI_PROVOKED_BYTES + GLASSED_AI_BOSS_STATE_BYTES];
	short index;
	long sent;

	set_up(0.03f);
	glassed_ai.boss_config = &boss;
	glassed_ai.boss_killer = glassed_ai.prize = NONE;
	for (index = 0; index < 2; index++)
	{
		glassed_ai.boss_unit[index] = follow(10.0f, 200.0f, 400.0f, _glassed_ai_group_boss);
		glassed_ai.boss_death[index] = NONE;
		glassed_ai.boss_count++;
	}
	feeds = prizes = 0;
	host_tick();
	end_hunter(0, first);
	host_tick();
	CHECK(feeds == 0 && prizes == 0 && !glassed_ai.boss_down, "%s: the boss down with one Hunter left", what);
	end_hunter(1, last);
	host_tick();
	host_tick();
	CHECK(glassed_ai.boss_down && glassed_ai.boss_killer == killer, "%s: killer %ld, not %ld", what,
		glassed_ai.boss_killer, killer);
	CHECK(prizes == (prize ? 1 : 0) && (glassed_ai.prize != NONE) == prize, "%s: %d prizes", what, prizes);
	CHECK(feeds == 1 && !wcscmp(feed, line), "%s: %d lines, the host's \"%ls\"", what, feeds, feed);
	/* (a client that has had a state before this one) */
	sent = glassed_ai_write_network_state(buffer, sizeof(buffer));
	memset(&glassed_ai, 0, sizeof(glassed_ai));
	glassed_ai.boss_killer = glassed_ai.prize = NONE;
	glassed_ai.boss_unit[0] = glassed_ai.boss_unit[1] = NONE;
	glassed_ai.boss_death[0] = glassed_ai.boss_death[1] = NONE;
	glassed_ai.state_boss_taken = TRUE;
	client = TRUE;
	feeds = 0;
	feed[0] = 0;
	CHECK(sent == sizeof(buffer) && glassed_ai_read_network_state(buffer, sent) == sent, "%s: the state refused", what);
	glassed_ai_boss_take();
	CHECK(feeds == 1 && !wcscmp(feed, line), "%s: %d lines, a client's \"%ls\"", what, feeds, feed);
	glassed_ai_boss_take();
	CHECK(feeds == 1, "%s: the line twice on a client", what);
}

/* the two Hunters ended by the player in slot 0 (or the last by the fire), the
prize lying where it was placed */
static void boss_fallen(int last)
{
	short index;

	set_up(0.03f);
	glassed_ai.boss_config = &boss;
	glassed_ai.boss_killer = glassed_ai.prize = glassed_ai.prize_since = NONE;
	for (index = 0; index < 2; index++)
	{
		glassed_ai.boss_unit[index] = follow(10.0f, 200.0f, 400.0f, _glassed_ai_group_boss);
		glassed_ai.boss_death[index] = NONE;
		glassed_ai.boss_count++;
	}
	prize_here = FALSE;
	prize_object.object.parent_object_index = NONE;
	feeds = prizes = 0;
	end_hunter(0, BY_A_PLAYER);
	end_hunter(1, last);
	host_tick();
	feeds = 0;
	feed[0] = 0;
}

/* this many ticks on, the mark and the line each tick */
static void marks(long ticks)
{
	long tick;

	for (tick = 0; tick < ticks; tick++)
	{
		match_time++;
		glassed_ai_prize_mark();
	}
}

/* (a client's) the host's state of a fallen boss taken, with or without a
state taken before it, and the prize's taking as the host has it */
static void client_takes(boolean before, boolean taken)
{
	byte buffer[1 + GLASSED_AI_PROVOKED_BYTES + GLASSED_AI_BOSS_STATE_BYTES];
	long sent;

	boss_fallen(BY_A_PLAYER);
	glassed_ai.prize_taken = taken;
	sent = glassed_ai_write_network_state(buffer, sizeof(buffer));
	memset(&glassed_ai, 0, sizeof(glassed_ai));
	glassed_ai.boss_killer = glassed_ai.prize = glassed_ai.prize_since = NONE;
	glassed_ai.boss_unit[0] = glassed_ai.boss_unit[1] = NONE;
	glassed_ai.boss_death[0] = glassed_ai.boss_death[1] = NONE;
	glassed_ai.state_boss_taken = before;
	client = TRUE;
	prize_here = TRUE;
	CHECK(glassed_ai_read_network_state(buffer, sent) == sent, "the state refused");
	glassed_ai_boss_take();
	feeds = 0;
	feed[0] = 0;
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	long index;

	CASE("unit-group")
	{
		long squad, fought, marine, boss;

		set_up(0.03f);
		squad = follow(-10.0f, 100.0f, 0.0f, _glassed_ai_group_squad);
		fought = follow(-10.0f, 100.0f, 0.0f, _glassed_ai_group_fought);
		marine = follow(-10.0f, 100.0f, 0.0f, _glassed_ai_group_marines);
		boss = follow(-10.0f, 100.0f, 0.0f, _glassed_ai_group_boss);
		CHECK(glassed_ai_unit_group(squad) == _glassed_ai_group_squad &&
			glassed_ai_unit_group(fought) == _glassed_ai_group_fought &&
			glassed_ai_unit_group(marine) == _glassed_ai_group_marines &&
			glassed_ai_unit_group(boss) == _glassed_ai_group_boss, "a followed unit's group read otherwise");
		units[marine].object.damage_flags |= FLAG(_object_dead_bit);
		CHECK(glassed_ai_unit_group(marine) == _glassed_ai_group_marines, "a dead unit's group lost");
		CHECK(glassed_ai_unit_group(boss + 1) == NONE && glassed_ai_unit_group(NONE) == NONE,
			"a group for an object not followed");
		return 0;
	}
	CASE("burns")
	{
		long hunter_ticks = (long)(TICKS_PER_SECOND / (0.03f * GLASSED_AI_BOSS_FIRE_SHARE));
		int seconds;

		/* (an Elite, a Marine and two Hunters behind the front, one of each
		ahead of it: 0.03 of a unit's whole health a second, as a player's,
		the Hunters the boss's share of it) */
		set_up(0.03f);
		follow(-10.0f, 100.0f, 100.0f, _glassed_ai_group_squad);
		follow(-10.0f, 80.0f, 0.0f, _glassed_ai_group_marines);
		follow(-10.0f, 200.0f, 400.0f, _glassed_ai_group_boss);
		follow(-10.0f, 200.0f, 400.0f, _glassed_ai_group_boss);
		follow(10.0f, 100.0f, 100.0f, _glassed_ai_group_squad);
		follow(10.0f, 80.0f, 0.0f, _glassed_ai_group_marines);
		follow(10.0f, 200.0f, 400.0f, _glassed_ai_group_boss);
		glassed_ai.boss_unit[0] = 2;
		glassed_ai.boss_unit[1] = 3;
		glassed_ai.boss_count = 2;
		for (seconds = 1; seconds <= 40; seconds++)
		{
			for (index = 0; index < TICKS_PER_SECOND; index++)
				tick();
			for (index = 2; index < 4; index++)
			{
				real fallen = (units[index].body + units[index].shield - units[index].left) /
					(units[index].body + units[index].shield);

				CHECK(fabs(fallen - seconds * 0.03f * GLASSED_AI_BOSS_FIRE_SHARE) < 0.0005f,
					"Hunter %ld has lost %f of its health after %d s", index, fallen, seconds);
			}
		}
		for (index = 0; index < 2; index++)
		{
			CHECK(units[index].died != NONE, "unit %ld behind the front alive after 40 s", index);
			CHECK(units[index].died - 1000 >= 33 * TICKS_PER_SECOND && units[index].died - 1000 <= 35 * TICKS_PER_SECOND,
				"unit %ld dead after %ld ticks, not 34 s", index, units[index].died - 1000);
		}
		for (index = 4; index < 7; index++)
			CHECK(units[index].hits == 0, "unit %ld ahead of the front hit %d times", index, units[index].hits);
		/* (the front reaches one: burnt from then on) */
		royale_beam.status.front = 20.0f;
		for (index = 0; index < TICKS_PER_SECOND; index++)
			tick();
		CHECK(units[4].hits == 1 && units[6].hits == 1, "the front over them, %d and %d hits in a second", units[4].hits,
			units[6].hits);
		/* (the Hunters end in the end, the share's reciprocal as long after) */
		while (match_time < 1000 + hunter_ticks + 3 * TICKS_PER_SECOND)
			tick();
		for (index = 2; index < 4; index++)
		{
			CHECK(units[index].died != NONE && units[index].died - 1000 >= hunter_ticks - 2 * TICKS_PER_SECOND,
				"Hunter %ld dead after %ld ticks, not about %ld", index, units[index].died - 1000, hunter_ticks);
		}
		return 0;
	}
	CASE("once-a-second")
	{
		int seen[GLASSED_AI_MAXIMUM_TRACKED];
		int second;

		set_up(0.05f);
		for (index = 0; index < 40; index++)
			follow(-10.0f, 100.0f, 0.0f, _glassed_ai_group_squad);
		for (second = 0; second < 5; second++)
		{
			for (index = 0; index < 40; index++)
				seen[index] = units[index].hits;
			for (index = 0; index < TICKS_PER_SECOND; index++)
				tick();
			for (index = 0; index < 40; index++)
				CHECK(units[index].hits == seen[index] + 1, "unit %ld hit %d times in a second", index,
					units[index].hits - seen[index]);
		}
		return 0;
	}
	CASE("spread")
	{
		int most = 0;
		int dead = 0;

		/* (as many as are ever followed, all behind the front at once, each
		ended by one hit: the last surge at its worst) */
		set_up(1.5f);
		for (index = 0; index < GLASSED_AI_MAXIMUM_TRACKED; index++)
			follow(-10.0f, 100.0f, 0.0f, _glassed_ai_group_squad);
		for (index = 0; index < TICKS_PER_SECOND; index++)
		{
			int deaths = tick();

			dead += deaths;
			most = deaths > most ? deaths : most;
		}
		CHECK(most <= 3, "%d units ended in one tick", most);
		CHECK(dead == GLASSED_AI_MAXIMUM_TRACKED, "%d of %d dead after a second", dead, GLASSED_AI_MAXIMUM_TRACKED);
		return 0;
	}
	CASE("players-safe")
	{
		/* (a player's unit, were one ever among them: the gulag's fighters stand
		under land the fire has passed) */
		set_up(1.5f);
		follow(-10.0f, 75.0f, 75.0f, _glassed_ai_group_squad);
		follow(-10.0f, 75.0f, 75.0f, _glassed_ai_group_squad);
		units[0].unit.player_index = 3;
		for (index = 0; index < 5 * TICKS_PER_SECOND; index++)
			tick();
		CHECK(units[0].hits == 0, "a player's unit hit %d times", units[0].hits);
		CHECK(units[1].died != NONE, "the unit beside it not burnt");
		return 0;
	}
	CASE("host-only")
	{
		static enum royale_phase const still[] = { ROYALE_PHASE_LOBBY, ROYALE_PHASE_INSERTION, ROYALE_PHASE_RESULTS };
		int which;

		set_up(0.3f);
		follow(-10.0f, 75.0f, 75.0f, _glassed_ai_group_squad);
		client = TRUE;
		for (index = 0; index < 2 * TICKS_PER_SECOND; index++)
			tick();
		CHECK(units[0].hits == 0, "a client burnt a unit");
		client = FALSE;
		for (which = 0; which < 3; which++)
		{
			phase = still[which];
			for (index = 0; index < 2 * TICKS_PER_SECOND; index++)
				tick();
			CHECK(units[0].hits == 0, "burnt in phase %d", (int)phase);
		}
		/* (no fire's damage in the map, or none at this point of the sweep) */
		phase = ROYALE_PHASE_PLAY;
		royale_beam.damage = NONE;
		for (index = 0; index < 2 * TICKS_PER_SECOND; index++)
			tick();
		royale_beam.damage = 7;
		royale_beam.status.damage_per_second = 0.0f;
		for (index = 0; index < 2 * TICKS_PER_SECOND; index++)
			tick();
		CHECK(units[0].hits == 0, "burnt by no fire");
		royale_beam.status.damage_per_second = 0.3f;
		phase = ROYALE_PHASE_ENDGAME;
		for (index = 0; index < TICKS_PER_SECOND; index++)
			tick();
		CHECK(units[0].hits == 1, "not burnt in ENDGAME");
		return 0;
	}
	CASE("flag")
	{
		/* (burnt a little, then dead by another's hand; and one gone) */
		set_up(0.3f);
		follow(-10.0f, 100.0f, 0.0f, _glassed_ai_group_squad);
		follow(-10.0f, 100.0f, 0.0f, _glassed_ai_group_squad);
		follow(-10.0f, 100.0f, 0.0f, _glassed_ai_group_squad);
		for (index = 0; index < 2 * TICKS_PER_SECOND; index++)
			tick();
		CHECK(units[0].hits == 2 && !glassed_ai.tracked_fire[0] && !glassed_ai.tracked_fire[1],
			"a unit the fire only hurt taken for one it ended");
		units[0].object.damage_flags |= FLAG(_object_dead_bit);
		units[2].gone = TRUE;
		for (index = 0; index < 4 * TICKS_PER_SECOND; index++)
			tick();
		CHECK(!glassed_ai.tracked_fire[0] && !glassed_ai.tracked_fire[2], "another's kill, or a unit gone, the fire's");
		CHECK(glassed_ai.tracked_fire[1] && units[1].died != NONE, "the fire's own kill not told");
		return 0;
	}
	CASE("last-hunter")
	{
		wchar_t const *anna = L"ANNA KILLED THE HUNTERS";
		wchar_t const *fire = L"THE FIRE TOOK THE HUNTERS";
		wchar_t const *none = L"The Hunters died";

		hunters_fall("a player, a player", BY_A_PLAYER, BY_A_PLAYER, 0, TRUE, anna);
		hunters_fall("the fire, a player", BY_THE_FIRE, BY_A_PLAYER, 0, TRUE, anna);
		hunters_fall("a player, the fire", BY_A_PLAYER, BY_THE_FIRE, NONE, FALSE, fire);
		hunters_fall("the fire, the fire", BY_THE_FIRE, BY_THE_FIRE, NONE, FALSE, fire);
		/* (shot five ticks before the fire's last blow: the fire's still) */
		hunters_fall("a player, the fire after a shot", BY_A_PLAYER, BY_THE_FIRE_JUST_AFTER_A_PLAYER, NONE, FALSE, fire);
		hunters_fall("a player, nobody", BY_A_PLAYER, BY_NOBODY, NONE, TRUE, none);
		hunters_fall("the fire, nobody", BY_THE_FIRE, BY_NOBODY, NONE, TRUE, none);
		/* (the screens name the player; the log their slot alone) */
		CHECK(strstr(logged, "slot 0 KILLED THE HUNTERS"), "the feed's line in the log");
		CHECK(!strstr(logged, "ANNA") && !strstr(logged, "BOB"), "a name in the log");
		return 0;
	}
	CASE("told")
	{
		static char const *const two = "hunter 1 of 2 player 0;hunter 2 of 2 player 0;prize placed -1;";
		long holder;

		/* both Hunters by a player, the prize placed, then held by their unit */
		set_up(0.03f);
		glassed_ai.boss_config = &boss;
		boss_fallen(BY_A_PLAYER);
		CHECK(!strcmp(told, two), "two Hunters by a player: %s", told);
		told[0] = 0;
		prize_here = TRUE;
		glassed_ai_prize_watch();
		CHECK(!told[0], "a prize lying told: %s", told);
		holder = follow(10.0f, 100.0f, 0.0f, _glassed_ai_group_squad);
		units[holder].unit.player_index = 1;
		prize_object.object.parent_object_index = holder;
		glassed_ai_prize_watch();
		glassed_ai_prize_watch();
		CHECK(!strcmp(told, "prize taken 1;"), "a prize picked up: %s", told);
		/* gone with no one near */
		set_up(0.03f);
		glassed_ai.boss_config = &boss;
		told[0] = 0;
		boss_fallen(BY_A_PLAYER);
		told[0] = 0;
		prize_here = TRUE;
		glassed_ai_prize_watch();
		prize_here = FALSE;
		glassed_ai_prize_watch();
		CHECK(!strcmp(told, "prize gone -1;"), "a prize gone: %s", told);
		/* used up, two living players within 2 of where it lay: the nearer
		one's */
		set_up(0.03f);
		glassed_ai.boss_config = &boss;
		boss_fallen(BY_A_PLAYER);
		for (index = 0; index < 2; index++)
		{
			holder = follow(10.0f, 100.0f, 0.0f, _glassed_ai_group_squad);
			units[holder].object.position = glassed_ai.prize_point;
			units[holder].object.position.x += index == 0 ? 1.5f : 0.5f;
			players[index].unit_index = holder;
		}
		told[0] = 0;
		prize_here = TRUE;
		glassed_ai_prize_watch();
		prize_here = FALSE;
		glassed_ai_prize_watch();
		CHECK(!strcmp(told, "prize taken 1;"), "a prize used up: %s", told);
		/* the fire takes the last: no prize */
		told[0] = 0;
		boss_fallen(BY_THE_FIRE);
		CHECK(strstr(told, "hunter 2 of 2 fire -1;prize none -1;") && !strstr(told, "placed"), "the fire's: %s", told);
		return 0;
	}
	CASE("prize")
	{
		wchar_t const *line = L"THE HUNTERS' PRIZE IS ON THE GROUND";
		real_point3d place;
		short index;

		/* (no prize while a Hunter lives) */
		set_up(0.03f);
		glassed_ai.boss_config = &boss;
		glassed_ai.boss_killer = glassed_ai.prize = glassed_ai.prize_since = NONE;
		for (index = 0; index < 2; index++)
		{
			glassed_ai.boss_unit[index] = follow(10.0f, 200.0f, 400.0f, _glassed_ai_group_boss);
			glassed_ai.boss_death[index] = NONE;
			glassed_ai.boss_count++;
		}
		prize_here = FALSE;
		end_hunter(0, BY_A_PLAYER);
		host_tick();
		CHECK(!glassed_ai_prize_place(&place), "a prize marked with a Hunter alive");
		/* (lying: marked where it lies, its line a second later, once) */
		boss_fallen(BY_A_PLAYER);
		prize_here = TRUE;
		CHECK(glassed_ai_prize_place(&place) && place.x == 7.0f && place.y == 8.0f, "a prize lying not marked");
		marks(glassed_ai.prize_since + 29 - match_time);
		CHECK(feeds == 0, "the line before its second");
		marks(1);
		CHECK(feeds == 1 && !wcscmp(feed, line), "%d lines, \"%ls\"", feeds, feed);
		marks(100);
		CHECK(feeds == 1, "the line twice");
		CHECK(glassed_ai.mark_on_told && !glassed_ai.mark_off_told, "the mark's on not told, or its off");
		/* (held, then taken for good, dropped again or not) */
		prize_object.object.parent_object_index = 3;
		marks(1);
		CHECK(!glassed_ai_prize_place(&place), "a prize marked while held");
		CHECK(glassed_ai.mark_off_told, "the mark's off not told");
		glassed_ai.prize_taken = TRUE;
		prize_object.object.parent_object_index = NONE;
		CHECK(!glassed_ai_prize_place(&place), "a prize marked after it was taken");
		/* (taken within the second: no line) */
		boss_fallen(BY_A_PLAYER);
		prize_here = TRUE;
		marks(10);
		glassed_ai.prize_taken = TRUE;
		marks(100);
		CHECK(feeds == 0, "a line for a prize taken within a second");
		/* (the object late: its line as it arrives) */
		boss_fallen(BY_A_PLAYER);
		marks(60);
		CHECK(feeds == 0 && !glassed_ai_prize_place(&place), "a line or a mark for a prize not here");
		prize_here = TRUE;
		marks(1);
		CHECK(feeds == 1, "no line as the prize arrives");
		/* (the fire took the last: no prize, whatever lies where) */
		boss_fallen(BY_THE_FIRE);
		prize_here = TRUE;
		marks(100);
		CHECK(prizes == 0 && feeds == 0 && !glassed_ai_prize_place(&place), "a prize marked for a fall by the fire");
		/* (a client: the host's taking is what counts; no line from a first
		state) */
		client_takes(TRUE, FALSE);
		marks(40);
		CHECK(feeds == 1 && !wcscmp(feed, line) && glassed_ai_prize_place(&place), "a client not told of the prize");
		client_takes(FALSE, FALSE);
		marks(40);
		CHECK(feeds == 0, "a late joiner told of the prize as news");
		CHECK(glassed_ai_prize_place(&place), "a late joiner with no mark on a prize lying");
		client_takes(FALSE, TRUE);
		marks(40);
		CHECK(feeds == 0 && !glassed_ai_prize_place(&place), "a late joiner's mark on a prize taken and dropped");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
