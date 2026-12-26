/*
DUEL_RULES.C

Duel's rounds and line as a state machine of plain data (duel_rules.h):

- WAITING: fewer than two players. The champion (the last winner, or the
  first in line) and the challenger (the next in line) are taken as soon as
  there are two, and COUNTDOWN begins with the round's number one more.
- COUNTDOWN: timing->countdown_ticks; then FIGHT.
- FIGHT: the two fighters may spawn (duel_rules_fighter_may_spawn). The
  fight's clock starts on the first step at which both have a unit, not as
  FIGHT begins: a spawn can wait for its slot. If one still has none after
  timing->spawn_wait_ticks, the round is void. Once the clock has run
  timing->fight_ticks, time is up: the healthier fighter wins (shield plus
  health, the champion on a tie) and the round is over at once, so the
  loser's death that the host then causes scores nothing.
- ROUND_OVER: timing->round_over_ticks; then the next round's COUNTDOWN, or
  WAITING.

Every point is named in one place: the step's ROUND_OVER event. A death
(duel_rules_died) is only recorded, and only in FIGHT; the step after it
decides the round from what was recorded. Both fighters dead on the same
tick is no point, the champion staying; one dead, the other wins. That
holds from the moment FIGHT begins, before the clock starts: a fighter who
dies before the other has spawned gives the other the point, though the
other never had a unit. The loser
goes to the back of the line and the winner stays as the champion. A
fighter who leaves in FIGHT gives the one left the round, whatever else the
tick recorded (the one left's death too: there is nobody else to give it
to); in COUNTDOWN, before anyone has fought, the round is void. Either way
the one left stays as the champion. Both gone in one tick is no point. A
waiting player who leaves is taken out of the line, its order kept; a player
who joins goes to the back.

Nothing here reads a clock or a random of the game's: the same calls give
the same rounds on every run.
*/

#include "cseries.h"
#include "duel_rules.h"

static boolean duel_rules_valid_slot(
	long slot)
{
	return slot >= 0 && slot < DUEL_RULES_MAXIMUM_SLOTS;
}

static void duel_rules_line_remove(
	struct duel_rules *rules,
	short place)
{
	short index;

	for (index = place; index + 1 < rules->line_count; index++)
		rules->line[index] = rules->line[index + 1];
	rules->line_count--;
	rules->line[rules->line_count] = NONE;
}

static void duel_rules_line_append(
	struct duel_rules *rules,
	long slot)
{
	if (slot != NONE && rules->line_count < DUEL_RULES_MAXIMUM_SLOTS)
		rules->line[rules->line_count++] = slot;
}

/* the line's next, taken out of it; NONE for none */
static long duel_rules_line_take(
	struct duel_rules *rules)
{
	long slot;

	if (rules->line_count <= 0)
		return NONE;
	slot = rules->line[0];
	duel_rules_line_remove(rules, 0);
	return slot;
}

static void duel_rules_event_clear(
	struct duel_rules_event *event)
{
	event->type = DUEL_RULES_EVENT_NONE;
	event->cause = DUEL_RULES_CAUSE_NONE;
	event->round = 0;
	event->fighter[0] = NONE;
	event->fighter[1] = NONE;
	event->winner = NONE;
	event->loser = NONE;
	event->tie = FALSE;
}

static void duel_rules_enter(
	struct duel_rules *rules,
	short phase)
{
	rules->phase = phase;
	rules->phase_ticks = 0;
	rules->clock_started = FALSE;
	rules->clock_ticks = 0;
	rules->left = FALSE;
}

/* the champion and the challenger taken from the line; a round's COUNTDOWN
once there are both, else WAITING */
static void duel_rules_next_round(
	struct duel_rules *rules,
	struct duel_rules_event *event)
{
	if (rules->fighter[0] == NONE)
		rules->fighter[0] = duel_rules_line_take(rules);
	if (rules->fighter[1] == NONE)
		rules->fighter[1] = duel_rules_line_take(rules);
	/* (a lone challenger is the champion) */
	if (rules->fighter[0] == NONE && rules->fighter[1] != NONE)
	{
		rules->fighter[0] = rules->fighter[1];
		rules->fighter[1] = NONE;
	}
	if (rules->fighter[0] != NONE && rules->fighter[1] != NONE)
	{
		rules->round++;
		rules->round_fighter[0] = rules->fighter[0];
		rules->round_fighter[1] = rules->fighter[1];
		duel_rules_enter(rules, DUEL_RULES_PHASE_COUNTDOWN);
		event->type = DUEL_RULES_EVENT_COUNTDOWN;
	}
	else if (rules->phase != DUEL_RULES_PHASE_WAITING)
	{
		duel_rules_enter(rules, DUEL_RULES_PHASE_WAITING);
		event->type = DUEL_RULES_EVENT_WAITING;
	}
	event->round = rules->round;
	event->fighter[0] = rules->fighter[0];
	event->fighter[1] = rules->fighter[1];
}

/* the round over: winner the one who stays (NONE for no point), to_back the
fighter who goes to the back of the line (NONE for none) */
static void duel_rules_round_over(
	struct duel_rules *rules,
	long winner,
	long to_back,
	short cause,
	struct duel_rules_event *event)
{
	event->type = DUEL_RULES_EVENT_ROUND_OVER;
	event->cause = cause;
	event->round = rules->round;
	event->fighter[0] = rules->round_fighter[0];
	event->fighter[1] = rules->round_fighter[1];
	event->winner = winner;
	/* (the other of the round's two, not to_back: a fighter who left lost it
	too, and goes to no line) */
	event->loser = winner == NONE ? NONE :
		rules->round_fighter[0] == winner ? rules->round_fighter[1] : rules->round_fighter[0];
	rules->last_winner = winner;
	/* (the deaths recorded are spent here alone: one the step has not
	decided on never waits for another round) */
	rules->died[0] = FALSE;
	rules->died[1] = FALSE;
	if (to_back != NONE)
	{
		if (rules->fighter[0] == to_back)
		{
			rules->fighter[0] = rules->fighter[1];
			rules->fighter[1] = NONE;
		}
		else if (rules->fighter[1] == to_back)
			rules->fighter[1] = NONE;
		duel_rules_line_append(rules, to_back);
	}
	/* (the one who stays is the champion; the challenger comes from the line) */
	if (rules->fighter[0] == NONE)
	{
		rules->fighter[0] = rules->fighter[1];
		rules->fighter[1] = NONE;
	}
	else if (rules->fighter[1] != NONE)
	{
		duel_rules_line_append(rules, rules->fighter[1]);
		rules->fighter[1] = NONE;
	}
	duel_rules_enter(rules, DUEL_RULES_PHASE_ROUND_OVER);
}

void duel_rules_reset(
	struct duel_rules *rules)
{
	short index;

	for (index = 0; index < DUEL_RULES_MAXIMUM_SLOTS; index++)
		rules->line[index] = NONE;
	rules->line_count = 0;
	rules->fighter[0] = NONE;
	rules->fighter[1] = NONE;
	rules->round_fighter[0] = NONE;
	rules->round_fighter[1] = NONE;
	rules->last_winner = NONE;
	rules->round = 0;
	rules->died[0] = FALSE;
	rules->died[1] = FALSE;
	duel_rules_enter(rules, DUEL_RULES_PHASE_WAITING);
}

short duel_rules_waiting_place(
	struct duel_rules const *rules,
	long slot)
{
	short place;

	for (place = 0; place < rules->line_count; place++)
	{
		if (rules->line[place] == slot)
			return place;
	}
	return NONE;
}

short duel_rules_fighter_side(
	struct duel_rules const *rules,
	long slot)
{
	if (slot == NONE)
		return NONE;
	if (rules->fighter[0] == slot)
		return 0;
	if (rules->fighter[1] == slot)
		return 1;
	return NONE;
}

void duel_rules_join(
	struct duel_rules *rules,
	long slot)
{
	if (!duel_rules_valid_slot(slot) || duel_rules_fighter_side(rules, slot) != NONE ||
		duel_rules_waiting_place(rules, slot) != NONE)
	{
		return;
	}
	duel_rules_line_append(rules, slot);
}

void duel_rules_leave(
	struct duel_rules *rules,
	long slot)
{
	short place = duel_rules_waiting_place(rules, slot);
	short side = duel_rules_fighter_side(rules, slot);

	if (place != NONE)
		duel_rules_line_remove(rules, place);
	if (side == NONE)
		return;
	/* (a fighter: the step ends the round; the one left is the champion, in
	fighter[0], NONE once both have left. died[] stays by the old sides: the
	step looks at left before it) */
	if (rules->phase == DUEL_RULES_PHASE_COUNTDOWN || rules->phase == DUEL_RULES_PHASE_FIGHT)
		rules->left = TRUE;
	if (side == 0)
		rules->fighter[0] = rules->fighter[1];
	rules->fighter[1] = NONE;
}

void duel_rules_died(
	struct duel_rules *rules,
	long slot)
{
	short side = duel_rules_fighter_side(rules, slot);

	/* (a death outside the fight, as the round's survivor ended at its end,
	is nobody's point) */
	if (side == NONE || rules->phase != DUEL_RULES_PHASE_FIGHT)
		return;
	rules->died[side] = TRUE;
}

boolean duel_rules_fighter_may_spawn(
	struct duel_rules const *rules,
	long slot)
{
	short side = duel_rules_fighter_side(rules, slot);

	return side != NONE && rules->phase == DUEL_RULES_PHASE_FIGHT && !rules->clock_started && !rules->died[side] &&
		!rules->left;
}

void duel_rules_step(
	struct duel_rules *rules,
	struct duel_rules_timing const *timing,
	boolean const alive[2],
	real const health[2],
	struct duel_rules_event *event)
{
	duel_rules_event_clear(event);
	rules->phase_ticks++;
	switch (rules->phase)
	{
	case DUEL_RULES_PHASE_WAITING:
		duel_rules_next_round(rules, event);
		break;
	case DUEL_RULES_PHASE_COUNTDOWN:
		if (rules->left)
			duel_rules_round_over(rules, NONE, NONE, DUEL_RULES_CAUSE_LEFT, event);
		else if (rules->phase_ticks >= timing->countdown_ticks)
			duel_rules_enter(rules, DUEL_RULES_PHASE_FIGHT);
		break;
	case DUEL_RULES_PHASE_FIGHT:
		if (rules->left)
			duel_rules_round_over(rules, rules->fighter[0], NONE, DUEL_RULES_CAUSE_LEFT, event);
		else if (rules->died[0] && rules->died[1])
			duel_rules_round_over(rules, NONE, rules->fighter[1], DUEL_RULES_CAUSE_BOTH_DIED, event);
		else if (rules->died[0] || rules->died[1])
		{
			short loser = rules->died[0] ? 0 : 1;

			duel_rules_round_over(rules, rules->fighter[1 - loser], rules->fighter[loser], DUEL_RULES_CAUSE_KILL,
				event);
		}
		else if (!rules->clock_started)
		{
			if (alive[0] && alive[1])
			{
				rules->clock_started = TRUE;
				rules->clock_ticks = 0;
				event->type = DUEL_RULES_EVENT_FIGHT;
				event->round = rules->round;
				event->fighter[0] = rules->fighter[0];
				event->fighter[1] = rules->fighter[1];
			}
			else if (rules->phase_ticks >= timing->spawn_wait_ticks)
			{
				/* (void: the one with no unit to the back, the challenger if
				neither has one) */
				duel_rules_round_over(rules, NONE, !alive[1] || alive[0] ? rules->fighter[1] : rules->fighter[0],
					DUEL_RULES_CAUSE_NO_SPAWN, event);
			}
		}
		else if (++rules->clock_ticks >= timing->fight_ticks)
		{
			short winner = health[1] > health[0] ? 1 : 0;

			duel_rules_round_over(rules, rules->fighter[winner], rules->fighter[1 - winner], DUEL_RULES_CAUSE_TIME_UP,
				event);
			event->tie = health[0] == health[1];
		}
		break;
	case DUEL_RULES_PHASE_ROUND_OVER:
		if (rules->phase_ticks >= timing->round_over_ticks)
			duel_rules_next_round(rules, event);
		break;
	}
}

/* a square root by Newton's method, of a non-negative value (no maths
library: the same steps everywhere) */
static real duel_rules_root(
	real value)
{
	real root = value > 1.0f ? value : 1.0f;
	short step;

	if (value <= 0.0f)
		return 0.0f;
	for (step = 0; step < 40; step++)
		root = 0.5f * (root + value / root);
	return root;
}

boolean duel_rules_pick_starts(
	real const *points,
	short count,
	real band_low,
	real band_high,
	unsigned long seed,
	long round,
	short *out_a,
	short *out_b)
{
	real best_gap = -1.0f;
	long ties = 0;
	long pick;
	long tie;
	short a;
	short b;
	unsigned long state = (seed ^ ((unsigned long)round * 0x9E3779B9UL)) & 0xFFFFFFFFUL;

	*out_a = NONE;
	*out_b = NONE;
	if (!points || count < 2)
		return FALSE;
	/* (how far each pair is from the band: the nearest, and how many share it) */
	for (a = 0; a < count; a++)
	{
		for (b = a + 1; b < count; b++)
		{
			real dx = points[a * 3] - points[b * 3];
			real dy = points[a * 3 + 1] - points[b * 3 + 1];
			real dz = points[a * 3 + 2] - points[b * 3 + 2];
			real distance = duel_rules_root(dx * dx + dy * dy + dz * dz);
			real gap = distance < band_low ? band_low - distance : distance > band_high ? distance - band_high : 0.0f;

			if (best_gap < 0.0f || gap < best_gap)
			{
				best_gap = gap;
				ties = 1;
			}
			else if (gap == best_gap)
				ties++;
		}
	}
	/* (one of the nearest, drawn by a xorshift of the seed and the round) */
	if (!state)
		state = 0x9E3779B9UL;
	state ^= (state << 13) & 0xFFFFFFFFUL;
	state ^= state >> 17;
	state ^= (state << 5) & 0xFFFFFFFFUL;
	pick = (long)(state % (unsigned long)ties);
	tie = 0;
	for (a = 0; a < count; a++)
	{
		for (b = a + 1; b < count; b++)
		{
			real dx = points[a * 3] - points[b * 3];
			real dy = points[a * 3 + 1] - points[b * 3 + 1];
			real dz = points[a * 3 + 2] - points[b * 3 + 2];
			real distance = duel_rules_root(dx * dx + dy * dy + dz * dz);
			real gap = distance < band_low ? band_low - distance : distance > band_high ? distance - band_high : 0.0f;

			if (gap == best_gap && tie++ == pick)
			{
				/* (which of the two is the champion's, by the draw too) */
				*out_a = (state >> 8) & 1 ? b : a;
				*out_b = (state >> 8) & 1 ? a : b;
				return TRUE;
			}
		}
	}
	return FALSE;
}

/* ---- what the host sends its clients */

/* a player's slot in a byte, 0xFF for none */
static byte duel_rules_slot_byte(
	long slot)
{
	return duel_rules_valid_slot(slot) ? (byte)slot : 0xFF;
}

static boolean duel_rules_byte_slot(
	byte value,
	long *slot)
{
	*slot = value == 0xFF ? NONE : value;
	return value == 0xFF || value < DUEL_RULES_MAXIMUM_SLOTS;
}

static void duel_rules_put_word(
	byte *cursor,
	long value)
{
	value = value < 0 ? 0 : value > 0xFFFF ? 0xFFFF : value;
	cursor[0] = (byte)(value & 0xFF);
	cursor[1] = (byte)(value >> 8);
}

long duel_rules_write(
	struct duel_rules const *rules,
	struct duel_rules_event const *end,
	byte *buffer,
	long size)
{
	unsigned long round = (unsigned long)rules->round;
	short place;

	if (size < 13 + rules->line_count)
		return 0;
	buffer[0] = (byte)rules->phase;
	buffer[1] = rules->clock_started ? 1 : 0;
	buffer[2] = (byte)(round & 0xFF);
	buffer[3] = (byte)((round >> 8) & 0xFF);
	buffer[4] = (byte)((round >> 16) & 0xFF);
	buffer[5] = (byte)((round >> 24) & 0xFF);
	buffer[6] = duel_rules_slot_byte(rules->fighter[0]);
	buffer[7] = duel_rules_slot_byte(rules->fighter[1]);
	buffer[8] = (byte)end->cause;
	buffer[9] = end->tie ? 1 : 0;
	buffer[10] = duel_rules_slot_byte(end->winner);
	buffer[11] = duel_rules_slot_byte(end->loser);
	buffer[12] = (byte)rules->line_count;
	for (place = 0; place < rules->line_count; place++)
		buffer[13 + place] = duel_rules_slot_byte(rules->line[place]);
	return 13 + rules->line_count;
}

long duel_rules_read(
	byte const *buffer,
	long size,
	struct duel_rules *rules,
	struct duel_rules_event *end)
{
	boolean seen[DUEL_RULES_MAXIMUM_SLOTS];
	short place;
	short side;

	duel_rules_reset(rules);
	duel_rules_event_clear(end);
	if (size < 13 || buffer[0] > DUEL_RULES_PHASE_ROUND_OVER || buffer[1] > 1 || buffer[5] > 0x7F ||
		buffer[8] > DUEL_RULES_CAUSE_NO_SPAWN || buffer[9] > 1 || buffer[12] > DUEL_RULES_MAXIMUM_SLOTS ||
		size < 13 + buffer[12])
	{
		return NONE;
	}
	rules->phase = buffer[0];
	rules->clock_started = buffer[1] != 0;
	rules->round = (long)(buffer[2] | ((unsigned long)buffer[3] << 8) | ((unsigned long)buffer[4] << 16) |
		((unsigned long)buffer[5] << 24));
	end->cause = buffer[8];
	end->tie = buffer[9] != 0;
	if (!duel_rules_byte_slot(buffer[6], &rules->fighter[0]) || !duel_rules_byte_slot(buffer[7], &rules->fighter[1]) ||
		!duel_rules_byte_slot(buffer[10], &end->winner) || !duel_rules_byte_slot(buffer[11], &end->loser))
	{
		return NONE;
	}
	/* (a player is in one place: a fighter or once in the line) */
	for (place = 0; place < DUEL_RULES_MAXIMUM_SLOTS; place++)
		seen[place] = FALSE;
	for (side = 0; side < 2; side++)
	{
		if (rules->fighter[side] == NONE)
			continue;
		if (seen[rules->fighter[side]])
			return NONE;
		seen[rules->fighter[side]] = TRUE;
	}
	for (place = 0; place < buffer[12]; place++)
	{
		long slot;

		if (!duel_rules_byte_slot(buffer[13 + place], &slot) || slot == NONE || seen[slot])
			return NONE;
		seen[slot] = TRUE;
		rules->line[place] = slot;
	}
	rules->line_count = buffer[12];
	return 13 + rules->line_count;
}

long duel_rules_write_clock(
	struct duel_rules const *rules,
	byte *buffer,
	long size)
{
	if (size < DUEL_RULES_CLOCK_SIZE)
		return 0;
	duel_rules_put_word(buffer, rules->phase_ticks);
	duel_rules_put_word(buffer + 2, rules->clock_ticks);
	return DUEL_RULES_CLOCK_SIZE;
}

long duel_rules_read_clock(
	byte const *buffer,
	long size,
	struct duel_rules *rules)
{
	if (size < DUEL_RULES_CLOCK_SIZE)
		return NONE;
	rules->phase_ticks = buffer[0] | ((long)buffer[1] << 8);
	rules->clock_ticks = buffer[2] | ((long)buffer[3] << 8);
	return DUEL_RULES_CLOCK_SIZE;
}

/* a client's count, the host's if it is off by more than slack */
static long duel_rules_corrected(
	long local,
	long host,
	long slack)
{
	return local < host - slack || local > host + slack ? host : local;
}

void duel_rules_take(
	struct duel_rules *local,
	struct duel_rules const *host,
	long ahead,
	long slack)
{
	boolean same = local->phase == host->phase && local->round == host->round &&
		local->clock_started == host->clock_started;
	long phase_ticks = local->phase_ticks;
	long clock_ticks = local->clock_ticks;

	if (ahead < 0)
		ahead = 0;
	*local = *host;
	local->phase_ticks += ahead;
	if (local->clock_started)
		local->clock_ticks += ahead;
	if (same)
	{
		local->phase_ticks = duel_rules_corrected(phase_ticks, local->phase_ticks, slack);
		local->clock_ticks = duel_rules_corrected(clock_ticks, local->clock_ticks, slack);
	}
}

void duel_rules_advance(
	struct duel_rules *rules)
{
	rules->phase_ticks++;
	if (rules->clock_started)
		rules->clock_ticks++;
}
