/*
GLASSED_EVENTS.C (test)

Glassed's log (port/linux/game/glassed_events.c) with the real rules
(royale_rules.c). The players, their units, the fire, the guards and the log
are stand-ins. test_glassed_events.py takes the code (rules.inc,
events.inc); test_glassed_log.py reads the lines the case every-kind prints.
*/

#include "harness.h"
#include <math.h>

#define csmemset memset
#define TICKS_PER_SECOND 30

struct damage_data { long definition_index; unsigned long flags; long owner_player_index, owner_object_index; };
enum { _damage_kill_instantly_bit = 1 };
struct player_datum
{
	long unit_index;
	boolean quit_out_of_game;
	struct { short kills[4]; short deaths; } statistics;
	char name[24];
};
struct unit_datum
{
	struct { long parent_object_index; real body_vitality, shield_vitality; } object;
	struct { long player_index; } unit;
};

#include "rules.inc"

/* ---------- the match */

#define PLAYERS 6
#define BEAM_DAMAGE 77

static struct royale_rules rules;
static struct royale_rules const *royale_rules_now(void) { return &rules; }
static long slot_player[ROYALE_RULES_MAXIMUM_SLOTS];
static struct player_datum fake_players[ROYALE_RULES_MAXIMUM_SLOTS];
static struct unit_datum fake_units[ROYALE_RULES_MAXIMUM_SLOTS];
static long fake_identifiers[ROYALE_RULES_MAXIMUM_SLOTS];
static boolean fake_client, fake_film, fake_glassed = TRUE;
static long fake_tick;
static short fake_group = NONE;

#define LINES 512
static char lines[LINES][1200];
static long line_count;
static boolean print_lines;

void platform_log(char const *format, ...)
{
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(lines[line_count % LINES], sizeof(lines[0]), format, arguments);
	va_end(arguments);
	if (print_lines)
		puts(lines[line_count % LINES]);
	line_count++;
}

static boolean royale_glassed(void) { return fake_glassed; }
static boolean network_game_distributed_client(void) { return fake_client; }
static boolean demo_playing(void) { return fake_film; }
static long game_time_get(void) { return fake_tick; }
static int bots_player_is_bot(long player_index) { return DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index) >= 2; }
/* a player's datum index: an identifier over their slot */
static long player(long slot) { return (fake_identifiers[slot] << 16) | slot; }
static struct player_datum *player_try_and_get(long player_index)
{
	long slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);

	return player_index == player(slot) ? &fake_players[slot] : NULL;
}
static struct unit_datum *unit_try_and_get(long unit_index) { return unit_index == NONE ? NULL : &fake_units[unit_index]; }
static void object_get_origin(long object_index, real_point3d *origin)
{
	origin->x = 10.0f + object_index;
	origin->y = 20.0f;
	origin->z = 3.0f;
}
static char const *fake_tag = "weapons\\pistol\\bullet";
static char const *tag_get_name(long index) { return index == BEAM_DAMAGE ? "effects\\glassing beam" : fake_tag; }
static real royale_beam_depth(real_point3d const *point) { return -31.4f; }
static long royale_beam_damage_definition(void) { return BEAM_DAMAGE; }
static short royale_beam_stage_now(void) { return 2; }
static short royale_beam_surges_started(void) { return 1; }
static real royale_beam_front(void) { return 0.25f; }
/* one unit's group apart from the rest's */
static long fake_followed = NONE;
static short fake_followed_group;
static short glassed_ai_unit_group(long object_index)
{
	return object_index == fake_followed ? fake_followed_group : fake_group;
}
static void pool_watch_log(char const *line) { platform_log("%s", line); }
static boolean fake_kit;
static boolean royale_loot_has_kit(long player_index) { return fake_kit; }
static long fake_heat, fake_back;
static real fake_share;
static void royale_beam_burn_record(long player_index, long *heat, real *share, long *back)
{
	*heat = fake_heat;
	*share = fake_share;
	*back = fake_back;
}

#include "fire.inc"

#include "events.inc"

/* ---------- helpers */

static struct glassed_events_match const match =
{
	0x1a2b3c4d, "b30", 0xee491833UL, 50, FALSE, TRUE, TRUE, TRUE, TRUE, FALSE, 120.0f, -30.0f, 40.0f, 230.0f,
	TRUE, { 0.5f, 4.0f, 10.0f, 20.0f, 2.0f, 6.0f, 10.0f, 0.5f }, 12150, 3, 1, { 45.0f, 30.0f, 20.0f }, { 20.0f }, 5.0f
};

/* count players in squads of two, everyone aboard, the lobby behind them */
static void start(long count)
{
	long slot;

	royale_rules_reset(&rules);
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
		slot_player[slot] = NONE;
	for (slot = 0; slot < count; slot++)
	{
		fake_identifiers[slot] = 0x101 + slot;
		slot_player[slot] = player(slot);
		fake_players[slot].unit_index = slot;
		fake_units[slot].object.parent_object_index = NONE;
		fake_units[slot].unit.player_index = player(slot);
		rules.slots[slot].state = ROYALE_RULES_IN_PELICAN;
		rules.slots[slot].squad = (byte)(slot / 2);
	}
	rules.squad_count = (byte)((count + 1) / 2);
	rules.squads_alive = rules.squad_count;
	glassed_events_start(&match);
	rules.phase = ROYALE_RULES_PHASE_INSERTION;
	glassed_events_scan(&rules, slot_player, _glassed_events_by_rules_tick);
}

/* play begun at this tick */
static void play(long time)
{
	rules.phase = ROYALE_RULES_PHASE_PLAY;
	rules.match_time = fake_tick = time;
	rules.play_start = time;
}

static void at(long time)
{
	rules.match_time = fake_tick = time;
}

static void set(long slot, byte state, short by)
{
	rules.slots[slot].state = state;
	glassed_events_scan(&rules, slot_player, by);
}

/* everyone down on the island */
static void land_all(long count)
{
	long slot;

	for (slot = 0; slot < count; slot++)
		set(slot, ROYALE_RULES_ALIVE, _glassed_events_by_lane);
}

static void kill(long slot, long killer, long attacker, long definition, unsigned long flags, boolean falling)
{
	struct damage_data damage;

	damage.definition_index = definition;
	damage.flags = flags;
	damage.owner_player_index = attacker == NONE ? NONE : player(attacker);
	damage.owner_object_index = attacker;
	glassed_events_killing_blow(slot, &damage, falling, FALSE);
	fake_players[slot].statistics.deaths++;
	glassed_events_death(&rules, slot, killer);
}

static long count_lines(char const *words)
{
	long found = 0;
	long index;

	for (index = 0; index < line_count && index < LINES; index++)
		found += strstr(lines[index], words) != NULL;
	return found;
}

/* the one line with these words, else the check's failure */
static char const *line_with(char const *words)
{
	long index;

	for (index = 0; index < line_count && index < LINES; index++)
	{
		if (strstr(lines[index], words))
			return lines[index];
	}
	return "";
}

#define SAYS(words, part) CHECK(strstr(line_with(words), part), "'%s' in the line '%s': %s", part, words, line_with(words))

static void clear(void)
{
	line_count = 0;
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";
	long slot;

	CASE("states")
	{
		start(4);
		CHECK(count_lines("kind=start ") == 1 && count_lines("kind=player ") == 4, "the draw: %ld lines", line_count);
		SAYS("kind=start", "t=0 p=-1 kind=start match=1a2b3c4d round=1 map=b30 config=ee491833 net=50 players=4 people=2 "
			"bots=2 squads=2 solos=0 gulag=1 vehicles=1 covenant=1 marines=1");
		SAYS("kind=settings", "fire=0.5,4,10,20,2,6,10,0.5 wait=45,30,20 alone=20 closed=5 last_surge=12150");
		SAYS("kind=player slot=2", "holder=1 squad=1 bot=1");
		/* aboard to falling, falling to alive: a landing */
		play(100);
		set(0, ROYALE_RULES_FALLING, _glassed_events_by_lane);
		CHECK(!count_lines("kind=land"), "a jump is no landing");
		at(160);
		set(0, ROYALE_RULES_ALIVE, _glassed_events_by_lane);
		SAYS("kind=land", "slot=0 holder=1 squad=0 way=drop how=ground x=10.0 y=20.0 z=3.0 air=60 depth=-31.4");
		/* aboard to alive: the time limit's, and a seat's */
		set(1, ROYALE_RULES_ALIVE, _glassed_events_by_rules_tick);
		SAYS("kind=land slot=1", "how=limit");
		fake_units[2].object.parent_object_index = 9;
		set(2, ROYALE_RULES_ALIVE, _glassed_events_by_lane);
		SAYS("kind=land slot=2", "how=seat");
		set(3, ROYALE_RULES_ALIVE, _glassed_events_by_lane);
		/* anything to the gulag */
		clear();
		set(0, ROYALE_RULES_GULAG, _glassed_events_by_death);
		SAYS("kind=gulag_in", "slot=0 holder=1 squad=0 ahead=0 odd=0");
		glassed_events_gulag_odd(2, TRUE);
		set(2, ROYALE_RULES_GULAG, _glassed_events_by_death);
		SAYS("kind=gulag_in slot=2", "ahead=1 odd=1");
		/* gulag to alive and then falling, on one tick: out once, no landing */
		clear();
		set(0, ROYALE_RULES_ALIVE, _glassed_events_by_lane);
		set(0, ROYALE_RULES_FALLING, _glassed_events_by_lane);
		CHECK(line_count == 1, "a default win: %ld lines", line_count);
		SAYS("kind=gulag_out", "slot=0 holder=1 squad=0 result=won how=unknown vs=-1");
		/* and its landing says it came from the gulag */
		set(0, ROYALE_RULES_ALIVE, _glassed_events_by_lane);
		SAYS("kind=land", "way=gulag");
		/* gulag to out: lost, then out */
		clear();
		rules.slots[3].state = ROYALE_RULES_ALIVE;
		set(2, ROYALE_RULES_SPECTATING, _glassed_events_by_death);
		CHECK(line_count == 2, "the gulag lost: %ld lines", line_count);
		SAYS("kind=gulag_out", "result=lost");
		SAYS("kind=out", "slot=2 holder=1 squad=1 why=gulag");
		/* watching to aboard: nothing, and the next landing is a beacon's */
		clear();
		set(2, ROYALE_RULES_IN_PELICAN, _glassed_events_by_lane);
		CHECK(!line_count, "a return said: %s", lines[0]);
		set(2, ROYALE_RULES_ALIVE, _glassed_events_by_lane);
		SAYS("kind=land", "way=beacon");
		/* not out to eliminated: out; out to out: nothing */
		clear();
		set(3, ROYALE_RULES_SPECTATING, _glassed_events_by_death);
		SAYS("kind=out", "why=death");
		set(3, ROYALE_RULES_ELIMINATED, _glassed_events_by_death);
		CHECK(line_count == 1, "out twice: %ld lines", line_count);
		return 0;
	}
	CASE("returns")
	{
		start(4);
		play(100);
		land_all(4);
		CHECK(!count_lines("kit="), "a drop's landing says what was kept: %s", line_with("kit="));
		/* out of the gulag hurt, then given the kit and healed, then down */
		fake_units[0].object.body_vitality = 0.2f;
		fake_units[0].object.shield_vitality = 0.0f;
		fake_kit = FALSE;
		set(0, ROYALE_RULES_GULAG, _glassed_events_by_death);
		set(0, ROYALE_RULES_IN_PELICAN, _glassed_events_by_lane);
		fake_units[0].object.body_vitality = 1.0f;
		fake_units[0].object.shield_vitality = 1.0f;
		fake_kit = TRUE;
		clear();
		set(0, ROYALE_RULES_ALIVE, _glassed_events_by_lane);
		SAYS("kind=land", "way=gulag");
		SAYS("kind=land", "kit=1 health=1.00 shields=1.00");
		/* and by a beacon */
		set(1, ROYALE_RULES_SPECTATING, _glassed_events_by_death);
		set(1, ROYALE_RULES_IN_PELICAN, _glassed_events_by_lane);
		clear();
		set(1, ROYALE_RULES_ALIVE, _glassed_events_by_lane);
		SAYS("kind=land", "way=beacon");
		SAYS("kind=land", "kit=1");
		return 0;
	}
	CASE("death-fire")
	{
		start(4);
		play(100);
		land_all(4);
		fake_heat = 137;
		fake_share = 1.25f;
		fake_back = 3;
		kill(0, NONE, NONE, BEAM_DAMAGE, 0, FALSE);
		SAYS("kind=death", "cause=fire");
		SAYS("kind=death", "counted=1 heat=137 share=1.2500 back=3");
		return 0;
	}
	CASE("returns-agree")
	{
		/* the log and the fire read the same states, and call the same ones a
		return */
		static byte const path[] =
		{
			ROYALE_RULES_IN_PELICAN, ROYALE_RULES_FALLING, ROYALE_RULES_ALIVE, ROYALE_RULES_DOWNED, ROYALE_RULES_ALIVE,
			ROYALE_RULES_GULAG, ROYALE_RULES_IN_PELICAN, ROYALE_RULES_FALLING, ROYALE_RULES_ALIVE, ROYALE_RULES_GULAG,
			ROYALE_RULES_ALIVE, ROYALE_RULES_FALLING, ROYALE_RULES_ALIVE, ROYALE_RULES_SPECTATING,
			ROYALE_RULES_IN_PELICAN, ROYALE_RULES_FALLING, ROYALE_RULES_ALIVE, ROYALE_RULES_GULAG, ROYALE_RULES_FALLING,
			ROYALE_RULES_ALIVE, ROYALE_RULES_GULAG, ROYALE_RULES_SPECTATING, ROYALE_RULES_ELIMINATED
		};
		struct royale_beam_fire fire = { TRUE, 1.0f, 1.0f, 1, 2, 3, 1, 0.5f, 100 };
		struct royale_beam_burn burn;
		long index;
		long returns = 0;

		memset(&burn, 0, sizeof(burn));
		burn.state = ROYALE_PLAYER_NONE;
		start(2);
		play(100);
		for (index = 0; index < (long)sizeof(path); index++)
		{
			boolean logged, burnt;

			glassed_events.slots[0].way = _glassed_events_way_drop;
			burn.back = 0;
			set(0, path[index], _glassed_events_by_lane);
			royale_beam_burn_step(&fire, &burn, (enum royale_player_state)path[index], FALSE, FALSE);
			logged = glassed_events.slots[0].way != _glassed_events_way_drop;
			burnt = burn.back > 0;
			returns += logged;
			CHECK(logged == burnt, "step %ld (to state %d): the log says %d, the fire %d", index, path[index], logged, burnt);
		}
		CHECK(returns == 4, "%ld returns on the path", returns);
		/* (two changes in one tick, the log told of each and the fire stepping
		once: one let out of the gulag in the drop, stood and at once dropped
		from the sky, as royale_gulag_win does it) */
		set(0, ROYALE_RULES_GULAG, _glassed_events_by_lane);
		royale_beam_burn_step(&fire, &burn, ROYALE_PLAYER_GULAG, FALSE, FALSE);
		glassed_events.slots[0].way = _glassed_events_way_drop;
		burn.back = 0;
		royale_rules_set_state(&rules, &(struct royale_rules_settings){ 0 }, 0, ROYALE_RULES_ALIVE);
		glassed_events_scan(&rules, slot_player, _glassed_events_by_lane);
		royale_rules_set_state(&rules, &(struct royale_rules_settings){ 0 }, 0, ROYALE_RULES_FALLING);
		glassed_events_scan(&rules, slot_player, _glassed_events_by_lane);
		royale_beam_burn_step(&fire, &burn, ROYALE_PLAYER_FALLING, FALSE, FALSE);
		CHECK(rules.slots[0].state == ROYALE_RULES_FALLING && glassed_events.slots[0].way == _glassed_events_way_gulag &&
			burn.back > 0, "two changes in a tick: state %d, the log's way %d, the fire %d", rules.slots[0].state,
			glassed_events.slots[0].way, burn.back > 0);
		/* (watching never comes straight back to falling or alive: the rules
		refuse it, and a beacon's return is aboard) */
		rules.slots[0].state = ROYALE_RULES_SPECTATING;
		royale_rules_set_state(&rules, &(struct royale_rules_settings){ 0 }, 0, ROYALE_RULES_FALLING);
		royale_rules_set_state(&rules, &(struct royale_rules_settings){ 0 }, 0, ROYALE_RULES_ALIVE);
		CHECK(rules.slots[0].state == ROYALE_RULES_SPECTATING, "one watching put back as %d", rules.slots[0].state);
		return 0;
	}
	CASE("landed-and-shot")
	{
		start(2);
		play(100);
		set(0, ROYALE_RULES_FALLING, _glassed_events_by_lane);
		clear();
		set(0, ROYALE_RULES_ALIVE, _glassed_events_by_lane);
		kill(0, 1, 1, 5, 0, FALSE);
		set(0, ROYALE_RULES_SPECTATING, _glassed_events_by_death);
		CHECK(line_count == 3, "a landing and a death on one tick: %ld lines", line_count);
		CHECK(strstr(lines[0], "kind=land") && strstr(lines[1], "kind=death") && strstr(lines[2], "kind=out"),
			"in order: %s / %s", lines[0], lines[1]);
		return 0;
	}
	CASE("gulag-times")
	{
		start(4);
		play(50);
		land_all(4);
		at(100);
		set(0, ROYALE_RULES_GULAG, _glassed_events_by_death);
		at(200);
		set(2, ROYALE_RULES_GULAG, _glassed_events_by_death);
		at(400);
		glassed_events_gulag_fight(&rules, 0, 2);
		SAYS("kind=gulag_fight", "a=0 b=2 wait_a=300 wait_b=200");
		/* (a limit is a default win's: not said of one out any other way) */
		glassed_events_gulag_limit(0, "long");
		at(900);
		set(0, ROYALE_RULES_IN_PELICAN, _glassed_events_by_lane);
		SAYS("kind=gulag_out", "vs=2 wait=300 fight=500 limit=none");
		/* a default win's, with the limit that ended the wait */
		clear();
		glassed_events_gulag_how(2, _glassed_events_how_alone, NONE);
		glassed_events_gulag_limit(2, "empty");
		set(2, ROYALE_RULES_IN_PELICAN, _glassed_events_by_lane);
		SAYS("kind=gulag_out", "how=alone vs=0");
		SAYS("kind=gulag_out", "limit=empty");
		return 0;
	}
	CASE("gulag-ways")
	{
		static short const ways[4] = { _glassed_events_how_kill, _glassed_events_how_time, _glassed_events_how_alone,
			_glassed_events_how_quit };
		static char const *const names[4] = { "how=kill", "how=time", "how=alone", "how=quit" };
		long way;

		for (way = 0; way < 4; way++)
		{
			start(4);
			play(50);
			land_all(4);
			set(0, ROYALE_RULES_GULAG, _glassed_events_by_death);
			set(2, ROYALE_RULES_GULAG, _glassed_events_by_death);
			clear();
			glassed_events_gulag_how(0, ways[way], 2);
			set(0, ROYALE_RULES_ALIVE, _glassed_events_by_lane);
			SAYS("kind=gulag_out", "result=won");
			SAYS("kind=gulag_out", names[way]);
			if (way != 2)
			{
				glassed_events_gulag_how(2, ways[way], 0);
				set(2, ROYALE_RULES_ELIMINATED, _glassed_events_by_death);
				SAYS("kind=gulag_out slot=2", "result=lost");
				SAYS("kind=gulag_out slot=2", names[way]);
			}
		}
		/* one who quits the game from the gulag lost it by quitting */
		start(4);
		play(50);
		land_all(4);
		set(2, ROYALE_RULES_GULAG, _glassed_events_by_death);
		clear();
		fake_players[2].quit_out_of_game = TRUE;
		set(2, ROYALE_RULES_ELIMINATED, _glassed_events_by_leaver);
		SAYS("kind=gulag_out", "result=lost how=quit");
		SAYS("kind=out", "why=left");
		return 0;
	}
	CASE("out-without-a-death")
	{
		start(6);
		play(50);
		land_all(6);
		clear();
		set(0, ROYALE_RULES_SPECTATING, _glassed_events_by_no_unit);
		SAYS("kind=out slot=0", "why=no_unit");
		fake_players[2].quit_out_of_game = TRUE;
		set(2, ROYALE_RULES_ELIMINATED, _glassed_events_by_leaver);
		SAYS("kind=out slot=2", "why=left");
		SAYS("kind=result slot=2", "place=-1");
		SAYS("kind=result slot=2", "here=0");
		/* time up with no body to kill */
		set(4, ROYALE_RULES_GULAG, _glassed_events_by_death);
		set(4, ROYALE_RULES_ELIMINATED, _glassed_events_by_lane);
		SAYS("kind=out slot=4", "why=gulag");
		CHECK(count_lines("kind=out ") == 3, "one out each: %ld", count_lines("kind=out "));
		return 0;
	}
	CASE("causes")
	{
		struct glassed_events_cause_facts facts;

#define FACTS(set, cause) \
	do \
	{ \
		memset(&facts, 0, sizeof(facts)); \
		facts.group = NONE; \
		facts.noted = TRUE; \
		set; \
		CHECK(glassed_events_cause(&facts) == cause, "%s gives %s, not %s", #set, \
			glassed_events_cause_names[glassed_events_cause(&facts)], glassed_events_cause_names[cause]); \
	} while (0)

		FACTS(facts.left = TRUE; facts.beam = TRUE, _glassed_events_cause_left);
		FACTS(facts.beam = TRUE; facts.other = TRUE; facts.outright = TRUE, _glassed_events_cause_fire);
		FACTS(facts.outright = TRUE; facts.gulag = TRUE; facts.falling = TRUE, _glassed_events_cause_time);
		FACTS(facts.outright = TRUE; facts.falling = TRUE, _glassed_events_cause_mode);
		FACTS(facts.own = TRUE; facts.falling = TRUE, _glassed_events_cause_self);
		FACTS(facts.mate = TRUE; facts.group = _glassed_ai_group_boss, _glassed_events_cause_mate);
		FACTS(facts.other = TRUE; facts.falling = TRUE, _glassed_events_cause_player);
		FACTS(facts.group = _glassed_ai_group_boss; facts.falling = TRUE, _glassed_events_cause_hunter);
		FACTS(facts.group = _glassed_ai_group_marines, _glassed_events_cause_marine);
		FACTS(facts.group = _glassed_ai_group_squad, _glassed_events_cause_covenant);
		FACTS(facts.group = _glassed_ai_group_fought, _glassed_events_cause_covenant);
		FACTS(facts.falling = TRUE, _glassed_events_cause_fall);
		FACTS((void)0, _glassed_events_cause_unknown);
		FACTS(facts.noted = FALSE; facts.other = TRUE, _glassed_events_cause_unknown);
		/* and as the death lines have them */
		start(4);
		play(100);
		land_all(4);
		kill(0, 1, 1, 5, 0, FALSE);
		SAYS("kind=death slot=0", "cause=mate weapon=weapons/pistol/bullet head=0 by=1 hit=1 x=10.0 y=20.0 z=3.0 stage=2 "
			"surge=1 front=0.250 depth=-31.4 counted=1");
		SAYS("kind=death slot=0", "state=alive");
		kill(2, 2, 2, 5, 0, FALSE);
		SAYS("kind=death slot=2", "cause=self");
		fake_group = _glassed_ai_group_marines;
		kill(3, NONE, NONE, 5, 0, FALSE);
		SAYS("kind=death slot=3", "cause=unknown");
		return 0;
	}
	CASE("hit-and-by")
	{
		start(4);
		play(100);
		land_all(4);
		kill(0, 2, NONE, BEAM_DAMAGE, 0, FALSE);
		SAYS("kind=death", "cause=fire");
		SAYS("kind=death", "by=2 hit=-1");
		return 0;
	}
	CASE("old-note")
	{
		struct damage_data damage = { 5, 0, 0, NONE };

		start(4);
		play(100);
		land_all(4);
		damage.owner_player_index = player(2);
		glassed_events_killing_blow(0, &damage, FALSE, FALSE);
		at(101);
		glassed_events_death(&rules, 0, 2);
		SAYS("kind=death slot=0", "cause=unknown weapon=none head=0 by=2 hit=-1");
		glassed_events_killing_blow(1, &damage, FALSE, FALSE);
		glassed_events_death(&rules, 3, 2);
		SAYS("kind=death slot=3", "cause=unknown weapon=none");
		return 0;
	}
	CASE("silent-kill")
	{
		start(4);
		play(100);
		land_all(4);
		/* (a kill with no score: the game's count stands) */
		glassed_events_death(&rules, 0, NONE);
		SAYS("kind=death slot=0", "counted=0");
		kill(2, NONE, NONE, 5, 0, FALSE);
		SAYS("kind=death slot=2", "counted=1");
		return 0;
	}
	CASE("new-holder")
	{
		start(4);
		play(100);
		land_all(4);
		rules.slots[2].kills = 3;
		fake_players[2].statistics.deaths = 1;
		fake_players[2].statistics.kills[0] = 4;
		glassed_events_scan(&rules, slot_player, _glassed_events_by_lane);
		clear();
		/* another takes the slot: the one before is gone */
		fake_identifiers[2] = 0x900;
		glassed_events_holder(&rules, slot_player, 2, player(2));
		CHECK(line_count == 2, "the leaver's lines while the slot is theirs: %ld", line_count);
		SAYS("kind=out", "slot=2 holder=1 squad=1 why=left");
		SAYS("kind=result", "slot=2 holder=1 squad=1 place=-1 rule_kills=3 screen_kills=4 deaths=1 here=0");
		memset(&fake_players[2].statistics, 0, sizeof(fake_players[2].statistics));
		royale_rules_new_player(&rules, &(struct royale_rules_settings){ 0 }, 2);
		slot_player[2] = player(2);
		clear();
		glassed_events_scan(&rules, slot_player, _glassed_events_by_leaver);
		CHECK(!line_count, "the new one has no line of their own: %s", lines[0]);
		glassed_events_death(&rules, 2, NONE);
		SAYS("kind=death", "slot=2 holder=2");
		return 0;
	}
	CASE("host-only")
	{
		for (slot = 0; slot < 3; slot++)
		{
			fake_client = slot == 0;
			fake_film = slot == 1;
			fake_glassed = slot != 2;
			clear();
			start(4);
			play(100);
			land_all(4);
			kill(0, NONE, NONE, 5, 0, FALSE);
			glassed_events_tick(&rules, slot_player);
			CHECK(!line_count, "%s writes: %s", slot == 0 ? "a client" : slot == 1 ? "a film" : "plain Royale", lines[0]);
		}
		return 0;
	}
	CASE("no-names")
	{
		long index;

		for (slot = 0; slot < 4; slot++)
			sprintf(fake_players[slot].name, "Zebedee%ld", slot);
		start(4);
		play(100);
		land_all(4);
		kill(0, 2, 2, 5, 0, FALSE);
		set(0, ROYALE_RULES_SPECTATING, _glassed_events_by_death);
		rules.phase = ROYALE_RULES_PHASE_RESULTS;
		rules.winner = 1;
		glassed_events_tick(&rules, slot_player);
		for (index = 0; index < line_count; index++)
			CHECK(!strstr(lines[index], "Zebedee"), "a name: %s", lines[index]);
		return 0;
	}
	CASE("one-word")
	{
		char word[GLASSED_EVENTS_WORD];
		char long_tag[600];
		long index;

		glassed_events_word("vehicles\\banshee\\fuel rod \"explosion\"", word, sizeof(word));
		CHECK(!strcmp(word, "vehicles/banshee/fuel_rod_explosion"), "one word: %s", word);
		glassed_events_word("", word, sizeof(word));
		CHECK(!strcmp(word, "none"), "nothing: %s", word);
		memset(long_tag, 'a', sizeof(long_tag) - 1);
		long_tag[sizeof(long_tag) - 1] = 0;
		glassed_events_word(long_tag, word, sizeof(word));
		CHECK(strlen(word) == GLASSED_EVENTS_WORD - 1, "a long tag: %ld", (long)strlen(word));
		start(4);
		play(100);
		land_all(4);
		fake_tag = long_tag;
		kill(0, 2, 2, 5, 0, FALSE);
		glassed_events_hunter(&rules, 1, 2, long_tag, 0, &(real_point3d){ 1.0f, 2.0f, 3.0f });
		for (index = 0; index < line_count; index++)
			CHECK(strlen(lines[index]) <= GLASSED_EVENTS_LINE, "a line of %ld", (long)strlen(lines[index]));
		return 0;
	}
	CASE("second-round")
	{
		start(4);
		play(100);
		land_all(4);
		SAYS("kind=start", "round=1");
		glassed_events_reset();
		clear();
		rules.phase = ROYALE_RULES_PHASE_PLAY;
		set(0, ROYALE_RULES_GULAG, _glassed_events_by_lane);
		glassed_events_tick(&rules, slot_player);
		CHECK(!line_count, "after the reset: %s", lines[0]);
		start(4);
		SAYS("kind=start", "round=2");
		CHECK(count_lines("kind=player ") == 4, "the players again");
		return 0;
	}
	CASE("end")
	{
		start(4);
		play(100);
		land_all(4);
		clear();
		rules.placement[1] = 2;
		rules.squads_alive = 1;
		glassed_events_tick(&rules, slot_player);
		glassed_events_tick(&rules, slot_player);
		CHECK(line_count == 1, "one line a squad out: %ld", line_count);
		SAYS("kind=squad_out", "squad=1 place=2 left=1");
		rules.placement[0] = 1;
		rules.winner = 0;
		rules.phase = ROYALE_RULES_PHASE_RESULTS;
		glassed_events_tick(&rules, slot_player);
		glassed_events_tick(&rules, slot_player);
		CHECK(count_lines("kind=end ") == 1 && count_lines("kind=result ") == 4, "the end once: %ld lines", line_count);
		SAYS("kind=end", "match=1a2b3c4d round=1 result=win winner=0 squads=2");
		SAYS("kind=result slot=2", "place=2");
		SAYS("kind=result slot=2", "here=1");
		/* one who leaves after the end has had their line */
		clear();
		fake_players[0].quit_out_of_game = TRUE;
		set(0, ROYALE_RULES_ELIMINATED, _glassed_events_by_leaver);
		CHECK(!count_lines("kind=result"), "a second result");
		/* a draw, and a lone squad taken by the fire */
		start(4);
		play(100);
		rules.placement[0] = rules.placement[1] = 1;
		rules.phase = ROYALE_RULES_PHASE_RESULTS;
		clear();
		glassed_events_tick(&rules, slot_player);
		SAYS("kind=end", "result=draw winner=-1");
		start(2);
		play(100);
		rules.placement[0] = 1;
		rules.phase = ROYALE_RULES_PHASE_RESULTS;
		clear();
		glassed_events_tick(&rules, slot_player);
		SAYS("kind=end", "result=none winner=-1");
		return 0;
	}
	CASE("beacons")
	{
		long held[2] = { NONE, NONE };

		start(4);
		play(100);
		land_all(4);
		set(1, ROYALE_RULES_SPECTATING, _glassed_events_by_death);
		clear();
		glassed_events_beacon_call(&rules, 0, 2);
		SAYS("kind=beacon", "do=call slot=0 mate=1 squad=0 beacon=2 held=0 why=none");
		held[0] = 0;
		at(160);
		glassed_events_beacons_held(&rules, held, 2);
		CHECK(line_count == 1, "a call held is not broken");
		held[0] = NONE;
		glassed_events_beacons_held(&rules, held, 2);
		SAYS("do=broken", "held=60");
		glassed_events_beacon_call(&rules, 0, 2);
		at(250);
		clear();
		glassed_events_beacon_done(&rules, 0);
		SAYS("kind=beacon", "do=done slot=0 mate=1 squad=0 beacon=2 held=90");
		glassed_events_beacons_held(&rules, held, 2);
		CHECK(line_count == 1, "a call done is not broken too");
		return 0;
	}
	CASE("followed")
	{
		struct damage_data damage = { 0 };

		start(4);
		play(100);
		land_all(4);
		/* slot 3's unit, no player's, followed; its killer's unit 0 */
		fake_followed = 3;
		fake_followed_group = _glassed_ai_group_marines;
		fake_units[3].unit.player_index = NONE;
		fake_group = _glassed_ai_group_squad;
		damage.definition_index = 5;
		damage.owner_player_index = NONE;
		damage.owner_object_index = 0;
		glassed_events_fight(&rules, "start", NONE);
		SAYS("kind=fight", "do=start slot=-1");
		clear();
		glassed_events_killing_blow(3, &damage, FALSE, FALSE);
		SAYS("kind=unit", "unit=3 group=marines cause=covenant by=-1 held=1");
		clear();
		glassed_events_fight(&rules, "real", 1);
		SAYS("kind=fight", "do=real slot=1");
		clear();
		fake_followed_group = _glassed_ai_group_fought;
		fake_group = _glassed_ai_group_marines;
		glassed_events_killing_blow(3, &damage, FALSE, FALSE);
		SAYS("kind=unit", "group=covenant cause=marine by=-1 held=0");
		clear();
		glassed_events_fight(&rules, "held", NONE);
		damage.owner_player_index = player(1);
		glassed_events_killing_blow(3, &damage, FALSE, FALSE);
		SAYS("kind=unit", "cause=player by=1 held=1");
		/* a unit of neither group */
		clear();
		fake_followed_group = _glassed_ai_group_boss;
		glassed_events_killing_blow(3, &damage, FALSE, FALSE);
		CHECK(!count_lines("kind=unit"), "a unit of neither side: %s", line_with("kind=unit"));
		return 0;
	}
	CASE("every-kind")
	{
		long held[1] = { NONE };

		print_lines = TRUE;
		start(4);
		play(100);
		land_all(4);
		kill(0, 2, 2, 5, 0, FALSE);
		set(0, ROYALE_RULES_GULAG, _glassed_events_by_death);
		set(2, ROYALE_RULES_GULAG, _glassed_events_by_death);
		glassed_events_gulag_fight(&rules, 0, 2);
		set(0, ROYALE_RULES_IN_PELICAN, _glassed_events_by_lane);
		set(0, ROYALE_RULES_ALIVE, _glassed_events_by_lane);
		set(1, ROYALE_RULES_SPECTATING, _glassed_events_by_death);
		glassed_events_beacon_call(&rules, 0, 1);
		glassed_events_beacons_held(&rules, held, 1);
		glassed_events_hunter(&rules, 1, 2, "player", 0, &(real_point3d){ 1.0f, 2.0f, 3.0f });
		glassed_events_prize(&rules, "taken", "weapons\\rocket launcher\\rocket launcher", 0, 180,
			&(real_point3d){ 1.0f, 2.0f, 3.0f });
		glassed_events_fight(&rules, "start", NONE);
		fake_followed = 3;
		fake_followed_group = _glassed_ai_group_marines;
		fake_units[3].unit.player_index = NONE;
		glassed_events_killing_blow(3, &(struct damage_data){ 0 }, FALSE, FALSE);
		rules.placement[1] = 2;
		rules.placement[0] = 1;
		rules.winner = 0;
		rules.phase = ROYALE_RULES_PHASE_RESULTS;
		glassed_events_tick(&rules, slot_player);
		return 0;
	}
	fprintf(stderr, "no case '%s'\n", case_name);
	return 2;
}
