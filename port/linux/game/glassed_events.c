/*
GLASSED_EVENTS.C

One line in the log for each thing that happens in a Glassed match
(glassed_events.h). The lines come from the rules' slot states compared with
the last ones seen, so no way out of the fight is missed, whoever took it.
A death's cause is worked out from a note damage.c leaves of the blow that
killed, which is used only if it is for that slot on that tick.
*/

#include "cseries.h"
#include "game/game.h"
#include "game/players.h"
#include "objects/objects.h"
#include "objects/damage.h"
#include "networking/network_game_globals.h"
#include "tag_files/tag_groups.h"
#include "units/units.h"
#include "bots.h"
#include "demo.h"
#include "glassed_ai.h"
#include "glassed_events.h"
#include "pool_watch.h"
#include "royale.h"
#include "royale_beam.h"
#include "royale_rules.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void platform_log(char const *format, ...);

/* what a change of one slot's state is */
enum
{
	_glassed_events_land = 1 << 0,
	_glassed_events_gulag_in = 1 << 1,
	_glassed_events_gulag_won = 1 << 2,
	_glassed_events_gulag_lost = 1 << 3,
	_glassed_events_out = 1 << 4
};

/* a death's cause, the first that is true */
enum
{
	_glassed_events_cause_left = 0,
	_glassed_events_cause_fire,
	_glassed_events_cause_time,
	_glassed_events_cause_mode,
	_glassed_events_cause_self,
	_glassed_events_cause_mate,
	_glassed_events_cause_player,
	_glassed_events_cause_hunter,
	_glassed_events_cause_marine,
	_glassed_events_cause_covenant,
	_glassed_events_cause_fall,
	_glassed_events_cause_unknown,
	NUMBER_OF_GLASSED_EVENTS_CAUSES
};

static char const *const glassed_events_cause_names[NUMBER_OF_GLASSED_EVENTS_CAUSES] =
{
	"left", "fire", "time", "mode", "self", "mate", "player", "hunter", "marine", "covenant", "fall", "unknown"
};

static char const *const glassed_events_how_names[] = { "kill", "time", "alone", "quit" };

/* the way a player came to the landing to come */
enum
{
	_glassed_events_way_drop = 0,
	_glassed_events_way_gulag,
	_glassed_events_way_beacon
};

static char const *const glassed_events_way_names[] = { "drop", "gulag", "beacon" };

/* the facts of a death a cause is worked out from */
struct glassed_events_cause_facts
{
	boolean left;
	/* a killing blow was noted for this death; without it only left is known */
	boolean noted;
	boolean beam, outright, gulag, own, mate, other, falling;
	short group; /* glassed_ai.h's, NONE for none */
};

struct glassed_events_slot
{
	/* the rules' state last seen */
	byte state;
	/* a player line written for this holder, and their result */
	boolean in_match;
	boolean result;
	long holder;
	long player;
	/* what their result line says, as last seen while they were here */
	short squad;
	short rule_kills, screen_kills, deaths;
	short way;
	/* the match ticks a fall, a wait in the gulag and a fight began, NONE
	with none */
	long air_since, gulag_since, fight_since;
	short how;
	long versus;
	/* nobody to fight as they came into the gulag, and the wait limit that
	ended their wait there (NULL none) */
	boolean odd;
	char const *limit;
	/* the beacon's call they hold (NONE none), and its start */
	short beacon;
	long call_start;
};

static struct
{
	/* the match's facts are kept; its first lines written; its end written */
	boolean have_match, begun, ended;
	struct glassed_events_match match;
	char map[GLASSED_EVENTS_WORD];
	struct glassed_events_slot slots[ROYALE_RULES_MAXIMUM_SLOTS];
	boolean placed[ROYALE_RULES_MAXIMUM_SQUADS];
	/* the Marines' fight is held */
	boolean fight_held;
	/* the last killing blow: of whom and when, and what it was */
	struct
	{
		long slot, tick;
		long definition, attacker;
		boolean outright, falling, head;
		short group;
		real_point3d position;
	} note;
} glassed_events;

/* (kept from match to match: the program's count of them) */
static long glassed_events_round;

/* (the host's, in a Glassed game that is really being played) */
static boolean glassed_events_on(
	void)
{
	return royale_glassed() && !network_game_distributed_client() && !demo_playing();
}

/* lines may be written: on, and the match begun */
static boolean glassed_events_writing(
	void)
{
	return glassed_events.begun && glassed_events_on();
}

/* a tag's name or a reason as one word: spaces underscores, backslashes
slashes, no quotes; none for nothing */
static void glassed_events_word(
	char const *text,
	char *word,
	long size)
{
	long length = 0;

	for (; text && *text && length < size - 1; text++)
	{
		if (*text == '"' || *text == '\'')
			continue;
		word[length++] = *text == ' ' || *text == '\t' || *text == '\n' || *text == '\r' ? '_' :
			*text == '\\' ? '/' : *text;
	}
	word[length] = 0;
	if (!length)
		snprintf(word, size, "none");
}

static void glassed_events_write(
	struct royale_rules const *rules,
	char const *kind,
	char const *format,
	...)
{
	char line[GLASSED_EVENTS_LINE + 1];
	va_list arguments;
	int length;

	length = snprintf(line, sizeof(line), "glassed event: v=%d t=%ld p=%ld kind=%s", GLASSED_EVENTS_VERSION,
		rules->match_time, rules->play_start == NONE ? -1L : rules->match_time - rules->play_start, kind);
	va_start(arguments, format);
	vsnprintf(line + length, sizeof(line) - length, format, arguments);
	va_end(arguments);
	pool_watch_log(line);
}

static short glassed_events_cause(
	struct glassed_events_cause_facts const *facts)
{
	if (facts->left)
		return _glassed_events_cause_left;
	if (!facts->noted)
		return _glassed_events_cause_unknown;
	if (facts->beam)
		return _glassed_events_cause_fire;
	/* (the game's own kill uses the falling damage: asked before a fall) */
	if (facts->outright)
		return facts->gulag ? _glassed_events_cause_time : _glassed_events_cause_mode;
	if (facts->own)
		return _glassed_events_cause_self;
	if (facts->mate)
		return _glassed_events_cause_mate;
	if (facts->other)
		return _glassed_events_cause_player;
	if (facts->group == _glassed_ai_group_boss)
		return _glassed_events_cause_hunter;
	if (facts->group == _glassed_ai_group_marines)
		return _glassed_events_cause_marine;
	if (facts->group != NONE)
		return _glassed_events_cause_covenant;
	if (facts->falling)
		return _glassed_events_cause_fall;
	return _glassed_events_cause_unknown;
}

/* what a slot's state going from one to another is */
static long glassed_events_of(
	byte before,
	byte after)
{
	long events = 0;
	boolean aboard = before == ROYALE_RULES_IN_PELICAN || before == ROYALE_RULES_FALLING;

	if (before == after)
		return 0;
	if (after == ROYALE_RULES_GULAG)
		return _glassed_events_gulag_in;
	/* (out of the gulag: back in the fight won it, out of the game lost it) */
	if (before == ROYALE_RULES_GULAG)
	{
		if (after == ROYALE_RULES_IN_PELICAN || after == ROYALE_RULES_FALLING || after == ROYALE_RULES_ALIVE)
			events |= _glassed_events_gulag_won;
		else
			events |= _glassed_events_gulag_lost;
	}
	if (aboard && after == ROYALE_RULES_ALIVE)
		events |= _glassed_events_land;
	if (!royale_rules_out(before) && (after == ROYALE_RULES_SPECTATING || after == ROYALE_RULES_ELIMINATED))
		events |= _glassed_events_out;
	return events;
}

static struct player_datum *glassed_events_player(
	long player_index)
{
	return player_index != NONE ? player_try_and_get(player_index) : NULL;
}

/* the holder is no longer in the game */
static boolean glassed_events_gone(
	struct glassed_events_slot const *entry)
{
	struct player_datum *player = glassed_events_player(entry->player);

	return !player || player->quit_out_of_game;
}

/* what a holder's result will say, taken while they are still theirs */
static void glassed_events_keep(
	struct royale_rules const *rules,
	long slot)
{
	struct glassed_events_slot *entry = &glassed_events.slots[slot];
	struct player_datum *player = glassed_events_player(entry->player);

	/* (the slot's rules start over for another in it) */
	if (rules->slots[slot].state != ROYALE_RULES_NONE)
	{
		entry->squad = rules->slots[slot].squad == 0xFF ? NONE : rules->slots[slot].squad;
		entry->rule_kills = rules->slots[slot].kills;
	}
	if (player)
	{
		entry->screen_kills = player->statistics.kills[0];
		entry->deaths = player->statistics.deaths;
	}
}

static void glassed_events_result(
	struct royale_rules const *rules,
	long slot,
	boolean here)
{
	struct glassed_events_slot *entry = &glassed_events.slots[slot];
	short place = entry->squad >= 0 && entry->squad < ROYALE_RULES_MAXIMUM_SQUADS ? rules->placement[entry->squad] : 0;

	entry->result = TRUE;
	glassed_events_write(rules, "result", " slot=%ld holder=%ld squad=%d place=%d rule_kills=%d screen_kills=%d "
		"deaths=%d here=%d", slot, entry->holder, entry->squad, place ? place : -1, entry->rule_kills,
		entry->screen_kills, entry->deaths, here);
}

/* where a player's unit is: FALSE (and -1s) with none */
static boolean glassed_events_place(
	long player_index,
	real_point3d *position,
	boolean *seated)
{
	struct player_datum *player = glassed_events_player(player_index);
	struct unit_datum *unit = player && player->unit_index != NONE ? unit_try_and_get(player->unit_index) : NULL;

	position->x = position->y = position->z = -1.0f;
	*seated = FALSE;
	if (!unit)
		return FALSE;
	*seated = unit->object.parent_object_index != NONE;
	object_get_origin(player->unit_index, position);
	return TRUE;
}

/* a returner's kit, health and shields (-1s with no body) */
static void glassed_events_returned(
	long player_index,
	char *text,
	long size)
{
	struct player_datum *player = glassed_events_player(player_index);
	struct unit_datum *unit = player && player->unit_index != NONE ? unit_try_and_get(player->unit_index) : NULL;

	snprintf(text, size, " kit=%d health=%.2f shields=%.2f", unit ? royale_loot_has_kit(player_index) != 0 : 0,
		unit ? unit->object.body_vitality : -1.0f, unit ? unit->object.shield_vitality : -1.0f);
}

/* how far behind the fire's front a place is, -1 before play */
static real glassed_events_depth(
	struct royale_rules const *rules,
	real_point3d const *position)
{
	return rules->play_start == NONE ? -1.0f : royale_beam_depth(position);
}

/* one slot's state is now this: its lines written */
static void glassed_events_move(
	struct royale_rules const *rules,
	long slot,
	byte after,
	short by)
{
	struct glassed_events_slot *entry = &glassed_events.slots[slot];
	byte before = entry->state;
	long events = glassed_events_of(before, after);
	long now = rules->match_time;
	long other;

	entry->state = after;
	if (after == ROYALE_RULES_FALLING)
		entry->air_since = now;
	else if (after == ROYALE_RULES_IN_PELICAN)
		entry->air_since = NONE;
	if (before == ROYALE_RULES_SPECTATING && after == ROYALE_RULES_IN_PELICAN)
		entry->way = _glassed_events_way_beacon;
	if (!entry->in_match)
		return;
	if (events & _glassed_events_gulag_in)
	{
		long ahead = 0;

		for (other = 0; other < ROYALE_RULES_MAXIMUM_SLOTS; other++)
			ahead += other != slot && glassed_events.slots[other].state == ROYALE_RULES_GULAG ? 1 : 0;
		entry->gulag_since = now;
		entry->fight_since = NONE;
		entry->how = NONE;
		entry->versus = NONE;
		entry->limit = NULL;
		glassed_events_write(rules, "gulag_in", " slot=%ld holder=%ld squad=%d ahead=%ld odd=%d", slot, entry->holder,
			entry->squad, ahead, entry->odd);
		entry->odd = FALSE;
	}
	if (events & (_glassed_events_gulag_won | _glassed_events_gulag_lost))
	{
		boolean won = (events & _glassed_events_gulag_won) != 0;
		short how = by == _glassed_events_by_leaver && !won ? _glassed_events_how_quit : entry->how;
		long fought = entry->fight_since;

		glassed_events_write(rules, "gulag_out", " slot=%ld holder=%ld squad=%d result=%s how=%s vs=%ld wait=%ld fight=%ld "
			"limit=%s", slot, entry->holder, entry->squad, won ? "won" : "lost",
			how == NONE ? "unknown" : glassed_events_how_names[how], entry->versus,
			entry->gulag_since == NONE ? -1L : (fought != NONE ? fought : now) - entry->gulag_since,
			fought == NONE ? -1L : now - fought, how == _glassed_events_how_alone && entry->limit ? entry->limit : "none");
		if (won)
			entry->way = _glassed_events_way_gulag;
	}
	if (events & _glassed_events_land)
	{
		real_point3d position;
		boolean seated;
		boolean placed = glassed_events_place(entry->player, &position, &seated);
		char back[64];

		/* (a return's: what they came back with) */
		back[0] = 0;
		if (entry->way != _glassed_events_way_drop)
			glassed_events_returned(entry->player, back, sizeof(back));
		glassed_events_write(rules, "land", " slot=%ld holder=%ld squad=%d way=%s how=%s x=%.1f y=%.1f z=%.1f air=%ld "
			"depth=%.1f%s", slot, entry->holder, entry->squad, glassed_events_way_names[entry->way],
			by == _glassed_events_by_rules_tick ? "limit" : seated ? "seat" : "ground", position.x, position.y, position.z,
			entry->air_since == NONE ? -1L : now - entry->air_since,
			placed ? glassed_events_depth(rules, &position) : -1.0f, back);
		entry->way = _glassed_events_way_drop;
	}
	if (events & _glassed_events_out)
	{
		char const *why = by == _glassed_events_by_leaver || glassed_events_gone(entry) ? "left" :
			by == _glassed_events_by_no_unit ? "no_unit" : before == ROYALE_RULES_GULAG ? "gulag" : "death";

		glassed_events_write(rules, "out", " slot=%ld holder=%ld squad=%d why=%s", slot, entry->holder, entry->squad, why);
		entry->way = _glassed_events_way_drop;
	}
}

/* a holder gone for good: out if not already, and their result */
static void glassed_events_leave(
	struct royale_rules const *rules,
	long slot)
{
	struct glassed_events_slot *entry = &glassed_events.slots[slot];

	if (!royale_rules_out(entry->state))
		glassed_events_move(rules, slot, ROYALE_RULES_ELIMINATED, _glassed_events_by_leaver);
	if (entry->in_match && !entry->result)
		glassed_events_result(rules, slot, FALSE);
}

/* a list as one word, its numbers with commas between */
static void glassed_events_list(
	real const *values,
	short count,
	char *text,
	long size)
{
	long length = 0;
	short index;

	text[0] = 0;
	for (index = 0; index < count && length < size - 1; index++)
		length += snprintf(text + length, size - length, "%s%g", index ? "," : "", values[index]);
	if (!count)
		snprintf(text, size, "none");
}

static void glassed_events_settings(
	struct royale_rules const *rules)
{
	struct glassed_events_match const *match = &glassed_events.match;
	char fire[GLASSED_EVENTS_WORD];
	char waits[GLASSED_EVENTS_WORD];
	char alones[GLASSED_EVENTS_WORD];

	glassed_events_list(match->fire_table, match->fire ? 8 : 0, fire, sizeof(fire));
	glassed_events_list(match->waits, match->wait_count, waits, sizeof(waits));
	glassed_events_list(match->alones, match->alone_count, alones, sizeof(alones));
	glassed_events_write(rules, "settings", " fire=%s wait=%s alone=%s closed=%g last_surge=%ld", fire, waits, alones,
		match->closed_wait, match->last_surge);
}

/* the squads drawn: the match's first line, and one a player */
static void glassed_events_begin(
	struct royale_rules const *rules,
	long const *slot_player)
{
	struct glassed_events_match const *match = &glassed_events.match;
	long players = 0;
	long bots = 0;
	long slot;

	glassed_events.begun = TRUE;
	glassed_events_round++;
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		struct glassed_events_slot *entry = &glassed_events.slots[slot];

		entry->state = rules->slots[slot].state;
		if (rules->slots[slot].state == ROYALE_RULES_NONE || slot_player[slot] == NONE)
			continue;
		entry->in_match = TRUE;
		entry->holder = 1;
		entry->player = slot_player[slot];
		glassed_events_keep(rules, slot);
		players++;
		bots += bots_player_is_bot(entry->player) ? 1 : 0;
	}
	glassed_events_write(rules, "start", " match=%08lx round=%ld map=%s config=%08lx net=%ld players=%ld people=%ld "
		"bots=%ld squads=%d solos=%d gulag=%d vehicles=%d covenant=%d marines=%d ring_x=%.1f ring_y=%.1f reach_near=%.1f "
		"reach_far=%.1f dedicated=%d", match->seed, glassed_events_round, glassed_events.map, match->config_hash,
		match->network_version, players, players - bots, bots, rules->squad_count, match->solos, match->gulag,
		match->vehicles, match->covenant, match->marines, match->ring_x, match->ring_y, match->reach_near,
		match->reach_far, match->dedicated);
	glassed_events_settings(rules);
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		struct glassed_events_slot const *entry = &glassed_events.slots[slot];

		if (!entry->in_match)
			continue;
		glassed_events_write(rules, "player", " slot=%ld holder=%ld squad=%d bot=%d lobby_deaths=%d lobby_kills=%d", slot,
			entry->holder, entry->squad, bots_player_is_bot(entry->player) != 0, entry->deaths, entry->screen_kills);
	}
}

void glassed_events_start(
	struct glassed_events_match const *match)
{
	glassed_events_reset();
	if (!glassed_events_on())
		return;
	glassed_events.match = *match;
	glassed_events_word(match->map, glassed_events.map, sizeof(glassed_events.map));
	glassed_events.have_match = TRUE;
}

void glassed_events_reset(
	void)
{
	long slot;

	csmemset(&glassed_events, 0, sizeof(glassed_events));
	glassed_events.note.slot = NONE;
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		struct glassed_events_slot *entry = &glassed_events.slots[slot];

		entry->state = ROYALE_RULES_NONE;
		entry->player = NONE;
		entry->squad = NONE;
		entry->air_since = entry->gulag_since = entry->fight_since = NONE;
		entry->how = NONE;
		entry->versus = NONE;
		entry->beacon = NONE;
	}
}

void glassed_events_holder(
	struct royale_rules const *rules,
	long const *slot_player,
	long slot,
	long player_index)
{
	if (!glassed_events_writing() || slot_player[slot] == NONE || slot_player[slot] == player_index)
		return;
	glassed_events_leave(rules, slot);
}

void glassed_events_scan(
	struct royale_rules const *rules,
	long const *slot_player,
	short by)
{
	long slot;

	if (!glassed_events_on())
		return;
	if (!glassed_events.begun)
	{
		if (glassed_events.have_match && rules->phase != ROYALE_RULES_PHASE_LOBBY)
			glassed_events_begin(rules, slot_player);
		return;
	}
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		struct glassed_events_slot *entry = &glassed_events.slots[slot];
		byte state = rules->slots[slot].state;

		/* (another in the slot: nothing of theirs is written, as they never
		play in this match) */
		if (slot_player[slot] != NONE && slot_player[slot] != entry->player)
		{
			entry->holder++;
			entry->player = slot_player[slot];
			entry->in_match = FALSE;
			entry->result = FALSE;
			entry->state = state;
			continue;
		}
		if (entry->in_match && !entry->result)
			glassed_events_keep(rules, slot);
		if (state != entry->state)
			glassed_events_move(rules, slot, state, by);
		if (entry->in_match && !entry->result && royale_rules_out(entry->state) && glassed_events_gone(entry))
			glassed_events_result(rules, slot, FALSE);
	}
}

void glassed_events_tick(
	struct royale_rules const *rules,
	long const *slot_player)
{
	long slot;
	short squad;

	glassed_events_scan(rules, slot_player, _glassed_events_by_lane);
	if (!glassed_events_writing())
		return;
	for (squad = 0; squad < rules->squad_count && squad < ROYALE_RULES_MAXIMUM_SQUADS; squad++)
	{
		if (!rules->placement[squad] || glassed_events.placed[squad])
			continue;
		glassed_events.placed[squad] = TRUE;
		glassed_events_write(rules, "squad_out", " squad=%d place=%d left=%d", squad, rules->placement[squad],
			rules->squads_alive);
	}
	if (glassed_events.ended || rules->phase < ROYALE_RULES_PHASE_RESULTS)
		return;
	glassed_events.ended = TRUE;
	glassed_events_write(rules, "end", " match=%08lx round=%ld result=%s winner=%d squads=%d", glassed_events.match.seed,
		glassed_events_round, royale_rules_drawn(rules) > 0 ? "draw" : rules->winner != 0xFF ? "win" : "none",
		rules->winner != 0xFF ? rules->winner : -1, rules->squad_count);
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		if (glassed_events.slots[slot].in_match && !glassed_events.slots[slot].result)
			glassed_events_result(rules, slot, TRUE);
	}
}

/* the death of a unit the Marines' fight counts, one of the Marines or of
the Covenant they fight */
static void glassed_events_unit_death(
	long object_index,
	struct damage_data const *damage,
	boolean falling)
{
	struct glassed_events_cause_facts facts;
	real_point3d position;
	short group = glassed_ai_unit_group(object_index);
	long attacker = damage->owner_player_index == NONE ? NONE :
		DATUM_INDEX_TO_ABSOLUTE_INDEX(damage->owner_player_index);

	if (group != _glassed_ai_group_marines && group != _glassed_ai_group_fought)
		return;
	csmemset(&facts, 0, sizeof(facts));
	facts.noted = TRUE;
	facts.beam = damage->definition_index == royale_beam_damage_definition();
	facts.outright = TEST_FLAG(damage->flags, _damage_kill_instantly_bit) != 0;
	facts.other = attacker != NONE;
	facts.falling = falling;
	facts.group = damage->owner_object_index == NONE ? NONE : glassed_ai_unit_group(damage->owner_object_index);
	object_get_origin(object_index, &position);
	glassed_events_write(royale_rules_now(), "unit", " unit=%ld group=%s cause=%s by=%ld held=%d x=%.1f y=%.1f z=%.1f",
		(long)DATUM_INDEX_TO_ABSOLUTE_INDEX(object_index), group == _glassed_ai_group_marines ? "marines" : "covenant",
		glassed_events_cause_names[glassed_events_cause(&facts)], attacker, glassed_events.fight_held, position.x,
		position.y, position.z);
}

void glassed_events_killing_blow(
	long object_index,
	struct damage_data const *damage,
	boolean falling,
	boolean head_hit)
{
	struct unit_datum *unit;

	if (!glassed_events_writing())
		return;
	unit = unit_try_and_get(object_index);
	if (!unit)
		return;
	if (unit->unit.player_index == NONE)
	{
		glassed_events_unit_death(object_index, damage, falling);
		return;
	}
	glassed_events.note.slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(unit->unit.player_index);
	glassed_events.note.tick = game_time_get();
	glassed_events.note.definition = damage->definition_index;
	glassed_events.note.attacker = damage->owner_player_index == NONE ? NONE :
		DATUM_INDEX_TO_ABSOLUTE_INDEX(damage->owner_player_index);
	glassed_events.note.outright = TEST_FLAG(damage->flags, _damage_kill_instantly_bit) != 0;
	glassed_events.note.falling = falling;
	glassed_events.note.head = head_hit;
	glassed_events.note.group = damage->owner_object_index == NONE ? NONE :
		glassed_ai_unit_group(damage->owner_object_index);
	object_get_origin(object_index, &glassed_events.note.position);
}

void glassed_events_death(
	struct royale_rules const *rules,
	long slot,
	long killer_slot)
{
	struct glassed_events_slot *entry;
	struct glassed_events_cause_facts facts;
	struct player_datum *player;
	char weapon[GLASSED_EVENTS_WORD];
	char const *state;
	real_point3d position;
	boolean placed;
	boolean counted = FALSE;
	boolean swept = rules->play_start != NONE;
	long attacker;
	long heat, back;
	real share;

	if (!glassed_events_writing() || slot < 0 || slot >= ROYALE_RULES_MAXIMUM_SLOTS)
		return;
	entry = &glassed_events.slots[slot];
	player = glassed_events_player(entry->player);
	/* (the game's own count has moved by the time the mode hears of a death) */
	if (player)
	{
		counted = player->statistics.deaths > entry->deaths;
		entry->deaths = player->statistics.deaths;
	}
	csmemset(&facts, 0, sizeof(facts));
	facts.left = !player || player->quit_out_of_game;
	facts.noted = glassed_events.note.slot == slot && glassed_events.note.tick == game_time_get();
	facts.group = NONE;
	attacker = facts.noted ? glassed_events.note.attacker : NONE;
	if (facts.noted)
	{
		facts.beam = glassed_events.note.definition == royale_beam_damage_definition();
		facts.outright = glassed_events.note.outright;
		facts.gulag = rules->slots[slot].state == ROYALE_RULES_GULAG;
		facts.own = attacker == slot;
		facts.mate = attacker != NONE && attacker == royale_rules_squadmate(rules, slot);
		facts.other = attacker != NONE && !facts.own && !facts.mate;
		facts.falling = glassed_events.note.falling;
		facts.group = glassed_events.note.group;
		position = glassed_events.note.position;
		placed = TRUE;
		glassed_events_word(tag_get_name(glassed_events.note.definition), weapon, sizeof(weapon));
	}
	else
	{
		boolean seated;

		placed = glassed_events_place(entry->player, &position, &seated);
		glassed_events_word(NULL, weapon, sizeof(weapon));
	}
	switch (rules->slots[slot].state)
	{
	case ROYALE_RULES_IN_PELICAN: state = "aboard"; break;
	case ROYALE_RULES_FALLING: state = "falling"; break;
	case ROYALE_RULES_ALIVE:
	case ROYALE_RULES_DOWNED: state = "alive"; break;
	case ROYALE_RULES_GULAG: state = "gulag"; break;
	case ROYALE_RULES_NONE: state = "none"; break;
	default: state = "out"; break;
	}
	if (rules->phase >= ROYALE_RULES_PHASE_RESULTS)
		state = "results";
	/* (the fire's record as the hit that killed found it: the fire clears it
	on its next tick) */
	royale_beam_burn_record(entry->player, &heat, &share, &back);
	glassed_events_write(rules, "death", " slot=%ld holder=%ld squad=%d state=%s cause=%s weapon=%s head=%d by=%ld "
		"hit=%ld x=%.1f y=%.1f z=%.1f stage=%d surge=%d front=%.3f depth=%.1f counted=%d heat=%ld share=%.4f back=%ld",
		slot, entry->holder,
		entry->squad, state, glassed_events_cause_names[glassed_events_cause(&facts)], weapon,
		facts.noted && glassed_events.note.head, killer_slot, attacker, position.x, position.y, position.z,
		swept ? royale_beam_stage_now() : -1, swept ? royale_beam_surges_started() : -1,
		swept ? royale_beam_front() : -1.0f, placed ? glassed_events_depth(rules, &position) : -1.0f, counted, heat,
		share, back);
}

static void glassed_events_beacon(
	struct royale_rules const *rules,
	char const *what,
	long slot)
{
	struct glassed_events_slot const *entry = &glassed_events.slots[slot];

	glassed_events_write(rules, "beacon", " do=%s slot=%ld mate=%ld squad=%d beacon=%d held=%ld why=none", what, slot,
		royale_rules_squadmate(rules, slot), entry->squad, entry->beacon, rules->match_time - entry->call_start);
}

void glassed_events_beacon_call(
	struct royale_rules const *rules,
	long slot,
	short beacon)
{
	struct glassed_events_slot *entry;

	if (!glassed_events_writing())
		return;
	entry = &glassed_events.slots[slot];
	/* (one broken and another begun on the same tick) */
	if (entry->beacon != NONE)
		glassed_events_beacon(rules, "broken", slot);
	entry->beacon = beacon;
	entry->call_start = rules->match_time;
	glassed_events_beacon(rules, "call", slot);
}

void glassed_events_beacon_done(
	struct royale_rules const *rules,
	long slot)
{
	if (!glassed_events_writing() || glassed_events.slots[slot].beacon == NONE)
		return;
	glassed_events_beacon(rules, "done", slot);
	glassed_events.slots[slot].beacon = NONE;
}

void glassed_events_beacons_held(
	struct royale_rules const *rules,
	long const *slots,
	short count)
{
	long slot;
	short index;

	if (!glassed_events_writing())
		return;
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		if (glassed_events.slots[slot].beacon == NONE)
			continue;
		for (index = 0; index < count && slots[index] != slot; index++)
			;
		if (index < count)
			continue;
		glassed_events_beacon(rules, "broken", slot);
		glassed_events.slots[slot].beacon = NONE;
	}
}

void glassed_events_gulag_fight(
	struct royale_rules const *rules,
	long slot_a,
	long slot_b)
{
	struct glassed_events_slot *a;
	struct glassed_events_slot *b;
	long now = rules->match_time;

	if (!glassed_events_writing())
		return;
	a = &glassed_events.slots[slot_a];
	b = &glassed_events.slots[slot_b];
	a->fight_since = b->fight_since = now;
	a->versus = slot_b;
	b->versus = slot_a;
	glassed_events_write(rules, "gulag_fight", " a=%ld b=%ld wait_a=%ld wait_b=%ld", slot_a, slot_b,
		a->gulag_since == NONE ? -1L : now - a->gulag_since, b->gulag_since == NONE ? -1L : now - b->gulag_since);
}

void glassed_events_gulag_how(
	long slot,
	short how,
	long versus)
{
	if (!glassed_events_writing())
		return;
	glassed_events.slots[slot].how = how;
	if (versus != NONE)
		glassed_events.slots[slot].versus = versus;
}

void glassed_events_gulag_odd(
	long slot,
	boolean odd)
{
	if (glassed_events_writing())
		glassed_events.slots[slot].odd = odd;
}

void glassed_events_gulag_limit(
	long slot,
	char const *limit)
{
	if (glassed_events_writing())
		glassed_events.slots[slot].limit = limit;
}

void glassed_events_hunter(
	struct royale_rules const *rules,
	short number,
	short of,
	char const *cause,
	long by,
	real_point3d const *position)
{
	if (!glassed_events_writing())
		return;
	glassed_events_write(rules, "hunter", " n=%d of=%d cause=%s by=%ld x=%.1f y=%.1f z=%.1f", number, of, cause, by,
		position->x, position->y, position->z);
}

void glassed_events_fight(
	struct royale_rules const *rules,
	char const *what,
	long slot)
{
	if (!glassed_events_writing())
		return;
	glassed_events.fight_held = strcmp(what, "real") != 0;
	glassed_events_write(rules, "fight", " do=%s slot=%ld", what, slot);
}

void glassed_events_prize(
	struct royale_rules const *rules,
	char const *what,
	char const *item,
	long slot,
	long after,
	real_point3d const *position)
{
	char word[GLASSED_EVENTS_WORD];

	if (!glassed_events_writing())
		return;
	glassed_events_word(item, word, sizeof(word));
	glassed_events_write(rules, "prize", " do=%s item=%s slot=%ld after=%ld x=%.1f y=%.1f z=%.1f", what, word, slot,
		after, position->x, position->y, position->z);
}
