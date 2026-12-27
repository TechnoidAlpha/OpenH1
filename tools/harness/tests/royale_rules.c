/*
ROYALE_RULES.C (test)

The real Royale rules (port/linux/game/royale_rules.c): squads drawn at the
lobby's end, downs, revives, bleed-outs, the gulag, eliminations, placements,
kills and the phases to the results. test_royale_rules.py takes the code
(royale_rules.inc, its header and its body).
*/

#include "harness.h"

#include "royale_rules.inc"

static struct royale_rules_settings settings =
{
	10, /* lobby_ticks */
	100, /* insertion_ticks */
	30, /* bleed_out_ticks */
	5, /* revive_ticks */
	20, /* results_ticks */
	2, /* endgame_squads */
	TRUE, /* skip_insertion */
};

static struct royale_rules rules;
static long revivers[ROYALE_RULES_MAXIMUM_SLOTS];
static byte events[ROYALE_RULES_MAXIMUM_SLOTS];
static int gulag_takes;
static int gulag_calls;

static boolean gulag(long slot, long killer)
{
	(void)slot;
	(void)killer;
	gulag_calls++;
	if (gulag_takes > 0)
	{
		gulag_takes--;
		return TRUE;
	}
	return FALSE;
}

static void tick(void)
{
	royale_rules_tick(&rules, &settings, revivers, events, 1234, gulag);
}

/* a game of count players, past the lobby: in PLAY */
static void start(long count, unsigned long seed)
{
	long slot;

	royale_rules_reset(&rules);
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
		revivers[slot] = NONE;
	gulag_takes = 0;
	gulag_calls = 0;
	for (slot = 0; slot < count; slot++)
		royale_rules_join(&rules, slot);
	while (rules.phase == ROYALE_RULES_PHASE_LOBBY)
		royale_rules_tick(&rules, &settings, revivers, events, seed, gulag);
	tick();
	CHECK(rules.phase == ROYALE_RULES_PHASE_PLAY || rules.phase == ROYALE_RULES_PHASE_ENDGAME,
		"phase %d after the lobby", rules.phase);
}

/* a slot downed by attacker, its unit then killed by the rules' word */
static void bleed_out(long slot)
{
	int guard = 0;

	while (!(events[slot] & ROYALE_RULES_EVENT_BLED_OUT) && guard++ < 1000)
		tick();
	CHECK(events[slot] & ROYALE_RULES_EVENT_BLED_OUT, "slot %ld never bled out", slot);
	royale_rules_died(&rules, &settings, slot, NONE, gulag);
}

static long enemy_of(long slot)
{
	long other;

	for (other = 0; other < ROYALE_RULES_MAXIMUM_SLOTS; other++)
	{
		if (rules.slots[other].state != ROYALE_RULES_NONE && other != slot &&
			rules.slots[other].squad != rules.slots[slot].squad)
		{
			return other;
		}
	}
	return NONE;
}

static void case_squads(void)
{
	long slot;
	int count[ROYALE_RULES_MAXIMUM_SQUADS] = { 0 };
	byte first[6];

	start(6, 77);
	CHECK(rules.squad_count == 3, "%d squads of 6 players", rules.squad_count);
	CHECK(rules.squads_alive == 3, "%d squads alive", rules.squads_alive);
	for (slot = 0; slot < 6; slot++)
	{
		CHECK(rules.slots[slot].squad < 3, "slot %ld squad %d", slot, rules.slots[slot].squad);
		CHECK(rules.slots[slot].state == ROYALE_RULES_ALIVE, "slot %ld state %d", slot, rules.slots[slot].state);
		count[rules.slots[slot].squad]++;
		first[slot] = rules.slots[slot].squad;
	}
	CHECK(count[0] == 2 && count[1] == 2 && count[2] == 2, "squads of %d %d %d", count[0], count[1], count[2]);
	/* (the same seed, the same squads) */
	start(6, 77);
	for (slot = 0; slot < 6; slot++)
		CHECK(rules.slots[slot].squad == first[slot], "slot %ld drew another squad", slot);
}

static void case_revive(void)
{
	long a = 0;
	long mate;
	long enemy;
	int index;

	start(4, 5);
	mate = royale_rules_squadmate(&rules, a);
	enemy = enemy_of(a);
	CHECK(mate != NONE && enemy != NONE, "no squadmate or enemy");
	CHECK(royale_rules_lethal(&rules, &settings, a, enemy), "an ALIVE slot with a squadmate is not downed");
	CHECK(rules.slots[a].state == ROYALE_RULES_DOWNED, "state %d", rules.slots[a].state);
	/* (a downed slot hit again dies) */
	CHECK(!royale_rules_lethal(&rules, &settings, a, enemy), "a downed slot was downed again");
	/* (an enemy's hold revives nothing) */
	revivers[a] = enemy;
	for (index = 0; index < 10; index++)
		tick();
	CHECK(rules.slots[a].state == ROYALE_RULES_DOWNED, "an enemy revived them");
	/* (a revive let go starts over) */
	revivers[a] = mate;
	for (index = 0; index < (int)settings.revive_ticks - 1; index++)
		tick();
	revivers[a] = NONE;
	tick();
	revivers[a] = mate;
	for (index = 0; index < (int)settings.revive_ticks - 1; index++)
		tick();
	CHECK(rules.slots[a].state == ROYALE_RULES_DOWNED, "a revive let go went on");
	tick();
	CHECK(rules.slots[a].state == ROYALE_RULES_ALIVE, "not revived: state %d", rules.slots[a].state);
	CHECK(events[a] & ROYALE_RULES_EVENT_REVIVED, "no revive event");
}

static void case_bleed_out(void)
{
	long a = 0;
	long mate;
	long enemy;

	start(4, 5);
	mate = royale_rules_squadmate(&rules, a);
	enemy = enemy_of(a);
	CHECK(royale_rules_lethal(&rules, &settings, a, enemy), "not downed");
	bleed_out(a);
	CHECK(rules.slots[a].state == ROYALE_RULES_SPECTATING, "state %d with a squadmate in", rules.slots[a].state);
	CHECK(rules.slots[enemy].kills == 1, "the downer has %d kills", rules.slots[enemy].kills);
	/* (the last of a squad is not downed: they die) */
	CHECK(!royale_rules_lethal(&rules, &settings, mate, enemy), "the squad's last was downed");
	royale_rules_died(&rules, &settings, mate, enemy, gulag);
	CHECK(rules.slots[mate].state == ROYALE_RULES_ELIMINATED && rules.slots[a].state == ROYALE_RULES_ELIMINATED,
		"states %d %d with the squad out", rules.slots[a].state, rules.slots[mate].state);
	CHECK(rules.slots[enemy].kills == 2, "the killer has %d kills", rules.slots[enemy].kills);
	CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS, "phase %d with one squad left", rules.phase);
	CHECK(rules.winner == rules.slots[enemy].squad, "winner %d", rules.winner);
	CHECK(rules.placement[rules.slots[a].squad] == 2, "the squad out placed %d", rules.placement[rules.slots[a].squad]);
	CHECK(rules.placement[rules.winner] == 1, "the winner placed %d", rules.placement[rules.winner]);
}

static void case_gulag(void)
{
	long a = 0;
	long enemy;

	start(4, 9);
	enemy = enemy_of(a);
	gulag_takes = 1;
	CHECK(royale_rules_lethal(&rules, &settings, a, enemy), "not downed");
	bleed_out(a);
	CHECK(rules.slots[a].state == ROYALE_RULES_GULAG, "state %d after the gulag took them", rules.slots[a].state);
	CHECK(gulag_calls == 1, "the gulag was asked %d times", gulag_calls);
	/* (a death in the gulag: asked again, and out) */
	royale_rules_died(&rules, &settings, a, enemy, gulag);
	CHECK(gulag_calls == 2, "the gulag was asked %d times", gulag_calls);
	CHECK(rules.slots[a].state == ROYALE_RULES_SPECTATING, "state %d after losing the gulag", rules.slots[a].state);
	CHECK(rules.slots[a].reclaimer == ROYALE_RULES_RECLAIMER_LOST, "the Reclaimer lost reads %d",
		rules.slots[a].reclaimer);
	/* (a gulag winner back in) */
	royale_rules_reset(&rules);
	start(4, 9);
	gulag_takes = 1;
	royale_rules_died(&rules, &settings, a, enemy_of(a), gulag);
	CHECK(rules.slots[a].reclaimer == ROYALE_RULES_RECLAIMER_NONE, "the Reclaimer decided while in it");
	royale_rules_set_state(&rules, &settings, a, ROYALE_RULES_ALIVE);
	CHECK(rules.slots[a].state == ROYALE_RULES_ALIVE, "state %d after winning the gulag", rules.slots[a].state);
	CHECK(rules.slots[a].reclaimer == ROYALE_RULES_RECLAIMER_WON, "the Reclaimer won reads %d",
		rules.slots[a].reclaimer);
}

static void case_results(void)
{
	long slot;
	int index;

	start(6, 3);
	/* (one squad out: two left, the endgame) */
	for (slot = 0; slot < 6; slot++)
	{
		if (rules.slots[slot].squad == 0)
			royale_rules_died(&rules, &settings, slot, NONE, gulag);
	}
	CHECK(rules.phase == ROYALE_RULES_PHASE_ENDGAME, "phase %d with two squads left", rules.phase);
	CHECK(rules.placement[0] == 3, "the first out placed %d", rules.placement[0]);
	for (slot = 0; slot < 6; slot++)
	{
		if (rules.slots[slot].squad == 1)
			royale_rules_died(&rules, &settings, slot, NONE, gulag);
	}
	CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == 2, "phase %d winner %d", rules.phase,
		rules.winner);
	for (index = 0; index < (int)settings.results_ticks; index++)
		tick();
	CHECK(rules.phase == ROYALE_RULES_PHASE_OVER, "phase %d after the results", rules.phase);
}

/* the host's rule for a down, and the lethal hit it decides */
static void case_downed_rule(void)
{
	static byte const mate_states[] = { ROYALE_RULES_ALIVE, ROYALE_RULES_FALLING, ROYALE_RULES_IN_PELICAN,
		ROYALE_RULES_GULAG, ROYALE_RULES_DOWNED, ROYALE_RULES_SPECTATING, ROYALE_RULES_ELIMINATED };
	static boolean const downs[] = { TRUE, TRUE, TRUE, FALSE, FALSE, FALSE, FALSE };
	long a = 0;
	long mate;
	unsigned index;

	start(6, 3);
	mate = royale_rules_squadmate(&rules, a);
	for (index = 0; index < sizeof(mate_states); index++)
	{
		struct royale_rules copy;

		rules.slots[mate].state = mate_states[index];
		copy = rules;
		CHECK(royale_rules_can_be_downed(&rules, a) == downs[index], "squadmate in state %d: downed %d",
			mate_states[index], royale_rules_can_be_downed(&rules, a));
		CHECK(royale_rules_lethal(&copy, &settings, a, enemy_of(a)) == downs[index],
			"the lethal hit disagrees with the rule (squadmate in state %d)", mate_states[index]);
	}
}

/* Glassed's no downs: a lethal hit never downs, whatever the squadmate's
state, and the death goes on to the gulag, else out */
static void case_no_downs(void)
{
	static byte const mate_states[] = { ROYALE_RULES_ALIVE, ROYALE_RULES_FALLING, ROYALE_RULES_IN_PELICAN,
		ROYALE_RULES_GULAG, ROYALE_RULES_DOWNED, ROYALE_RULES_SPECTATING, ROYALE_RULES_ELIMINATED };
	struct royale_rules_settings glassed = settings;
	long a = 0;
	long mate;
	long enemy;
	unsigned index;

	glassed.no_downs = TRUE;
	start(6, 3);
	mate = royale_rules_squadmate(&rules, a);
	enemy = enemy_of(a);
	CHECK(mate != NONE && enemy != NONE, "no squadmate or enemy");
	for (index = 0; index < sizeof(mate_states); index++)
	{
		struct royale_rules copy;

		rules.slots[mate].state = mate_states[index];
		copy = rules;
		CHECK(!royale_rules_lethal(&copy, &glassed, a, enemy), "downed with no downs (squadmate in state %d)",
			mate_states[index]);
		CHECK(copy.slots[a].state == ROYALE_RULES_ALIVE, "state %d after a lethal hit with no downs",
			copy.slots[a].state);
	}
	/* (the death: the gulag's, else out watching the squadmate) */
	start(6, 3);
	mate = royale_rules_squadmate(&rules, a);
	enemy = enemy_of(a);
	gulag_takes = 1;
	CHECK(!royale_rules_lethal(&rules, &glassed, a, enemy), "downed with no downs");
	royale_rules_died(&rules, &glassed, a, enemy, gulag);
	CHECK(rules.slots[a].state == ROYALE_RULES_GULAG && gulag_calls == 1, "state %d after the death (gulag asked %d)",
		rules.slots[a].state, gulag_calls);
	CHECK(rules.slots[enemy].kills == 1, "the killer has %d kills", rules.slots[enemy].kills);
	CHECK(!royale_rules_lethal(&rules, &glassed, mate, enemy), "the squadmate downed with no downs");
	royale_rules_died(&rules, &glassed, mate, enemy, gulag);
	CHECK(rules.slots[mate].state == ROYALE_RULES_ELIMINATED || rules.slots[mate].state == ROYALE_RULES_SPECTATING,
		"the squadmate's state %d", rules.slots[mate].state);
	/* (Royale's rule, the same squads: downed) */
	start(6, 3);
	CHECK(royale_rules_lethal(&rules, &settings, a, enemy_of(a)), "Royale's settings did not down");
}

/* Glassed's squads of one: every player drawn alone, none with a squadmate
to down them for; a squad size of 2 draws Royale's pairs */
static void case_solos(void)
{
	struct royale_rules_settings glassed = settings;
	byte royale_squads[6];
	long slot;
	int seen[ROYALE_RULES_MAXIMUM_SQUADS] = { 0 };

	start(6, 77);
	for (slot = 0; slot < 6; slot++)
		royale_squads[slot] = rules.slots[slot].squad;
	glassed.squad_size = 1;
	royale_rules_reset(&rules);
	for (slot = 0; slot < 6; slot++)
		royale_rules_join(&rules, slot);
	while (rules.phase == ROYALE_RULES_PHASE_LOBBY)
		royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.squad_count == 6 && rules.squads_alive == 6, "%d squads (%d alive) of 6 solos", rules.squad_count,
		rules.squads_alive);
	for (slot = 0; slot < 6; slot++)
	{
		CHECK(rules.slots[slot].squad < 6, "slot %ld squad %d", slot, rules.slots[slot].squad);
		CHECK(!seen[rules.slots[slot].squad]++, "slot %ld shares squad %d", slot, rules.slots[slot].squad);
		CHECK(royale_rules_squadmate(&rules, slot) == NONE, "slot %ld has a squadmate", slot);
	}
	CHECK(!royale_rules_lethal(&rules, &glassed, 0, 1), "a solo downed");
	/* (2: Royale's pairs, the same seed the same squads) */
	glassed.squad_size = 2;
	royale_rules_reset(&rules);
	for (slot = 0; slot < 6; slot++)
		royale_rules_join(&rules, slot);
	while (rules.phase == ROYALE_RULES_PHASE_LOBBY)
		royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	for (slot = 0; slot < 6; slot++)
		CHECK(rules.slots[slot].squad == royale_squads[slot], "slot %ld drew another squad of two", slot);
}

/* a game of count Glassed players (squads of size, its draws on), past the
lobby */
static void start_glassed(struct royale_rules_settings *glassed, long count, short size)
{
	long slot;

	*glassed = settings;
	glassed->no_downs = TRUE;
	glassed->squad_size = size;
	glassed->draws = TRUE;
	royale_rules_reset(&rules);
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
		revivers[slot] = NONE;
	gulag_takes = 0;
	for (slot = 0; slot < count; slot++)
		royale_rules_join(&rules, slot);
	while (rules.phase == ROYALE_RULES_PHASE_LOBBY)
		royale_rules_tick(&rules, glassed, revivers, events, 77, gulag);
	royale_rules_tick(&rules, glassed, revivers, events, 77, gulag);
}

/* every slot of a squad dies now (no killer: the fire's) */
static void squad_dies(struct royale_rules_settings const *glassed, short squad)
{
	long slot;

	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		if (rules.slots[slot].squad == squad && !royale_rules_out(rules.slots[slot].state))
			royale_rules_died(&rules, glassed, slot, NONE, gulag);
	}
}

/* Glassed's draw, two squads: the last two out on the same tick share the
round (results, no winner, both placed first, each told so), the second
death heard, not ignored; out on two ticks, the later wins as ever. Royale's
rule, the same deaths, a winner (the first death decides it) */
static void case_draw_two(void)
{
	struct royale_rules_settings glassed;
	struct royale_rules_settings royale;

	start_glassed(&glassed, 4, 1);
	squad_dies(&glassed, 0);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	squad_dies(&glassed, 1);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.placement[0] == 4 && rules.placement[1] == 3 && rules.phase == ROYALE_RULES_PHASE_ENDGAME,
		"two out on their own ticks placed %d and %d, phase %d", rules.placement[0], rules.placement[1], rules.phase);
	squad_dies(&glassed, 2);
	squad_dies(&glassed, 3);
	CHECK(rules.phase != ROYALE_RULES_PHASE_RESULTS, "the round decided before the tick's deaths were all heard");
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == SLOT_NONE, "the last two out together: phase "
		"%d, winner %d", rules.phase, rules.winner);
	CHECK(rules.placement[2] == 1 && rules.placement[3] == 1, "the last two placed %d and %d", rules.placement[2],
		rules.placement[3]);
	CHECK(royale_rules_drawn(&rules) == 2, "%d squads drew, not 2", royale_rules_drawn(&rules));
	/* (out on two ticks: the later wins) */
	start_glassed(&glassed, 4, 1);
	squad_dies(&glassed, 0);
	squad_dies(&glassed, 1);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.placement[0] == 3 && rules.placement[1] == 3, "two out on one tick placed %d and %d",
		rules.placement[0], rules.placement[1]);
	squad_dies(&glassed, 2);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	squad_dies(&glassed, 3);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == 3 && royale_rules_drawn(&rules) == 0,
		"the last out a tick later: phase %d, winner %d, drawn %d", rules.phase, rules.winner, royale_rules_drawn(&rules));
	/* (Royale's rule: decided at the first of the two deaths, the other the
	winner, no draw) */
	start_glassed(&glassed, 4, 1);
	royale = glassed;
	royale.draws = FALSE;
	squad_dies(&royale, 0);
	squad_dies(&royale, 1);
	squad_dies(&royale, 2);
	CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == 3 && royale_rules_drawn(&rules) == 0,
		"Royale's rule: phase %d, winner %d, drawn %d", rules.phase, rules.winner, royale_rules_drawn(&rules));
	squad_dies(&royale, 3);
	CHECK(rules.winner == 3 && royale_rules_squad_alive(&rules, 3), "Royale's rule changed: winner %d, alive %d",
		rules.winner, royale_rules_squad_alive(&rules, 3));
}

/* three squads of two out on the same tick share the round; the squad out
before them placed after them */
static void case_draw_three(void)
{
	struct royale_rules_settings glassed;
	short squad;

	start_glassed(&glassed, 8, 2);
	CHECK(rules.squad_count == 4, "%d squads of eight in twos", rules.squad_count);
	squad_dies(&glassed, 1);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	squad_dies(&glassed, 0);
	squad_dies(&glassed, 2);
	squad_dies(&glassed, 3);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == SLOT_NONE && royale_rules_drawn(&rules) == 3,
		"three out together: phase %d, winner %d, drawn %d", rules.phase, rules.winner, royale_rules_drawn(&rules));
	for (squad = 0; squad < 4; squad++)
	{
		CHECK(rules.placement[squad] == (squad == 1 ? 4 : 1), "squad %d placed %d", squad, rules.placement[squad]);
	}
}

/* a squad's first slot, NONE for none */
static long slot_of_squad(short squad)
{
	long slot;

	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		if (rules.slots[slot].squad == squad)
			return slot;
	}
	return NONE;
}

/* four Glassed solos down to the last two, squads 2 and 3, out on their own
ticks (the endgame) */
static void last_two(struct royale_rules_settings *glassed)
{
	start_glassed(glassed, 4, 1);
	squad_dies(glassed, 0);
	royale_rules_tick(&rules, glassed, revivers, events, 77, gulag);
	squad_dies(glassed, 1);
	royale_rules_tick(&rules, glassed, revivers, events, 77, gulag);
	CHECK(rules.phase == ROYALE_RULES_PHASE_ENDGAME, "the last two in phase %d", rules.phase);
}

/* a leave in a draws game: one who quits after the last deaths, at the next
tick (royale.c's order: the settlement, then the leaves, then the tick), does
not turn the lone survivor's win into a draw (heard before the settlement,
it would); two who leave in the same tick share the round */
static void case_draw_leave(void)
{
	struct royale_rules_settings glassed;

	last_two(&glassed);
	squad_dies(&glassed, 2);
	royale_rules_settle(&rules, &glassed);
	royale_rules_leave(&rules, &glassed, slot_of_squad(3), gulag);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == 3 && royale_rules_drawn(&rules) == 0,
		"a leave after the last deaths: phase %d, winner %d, drawn %d", rules.phase, rules.winner,
		royale_rules_drawn(&rules));
	CHECK(rules.placement[3] == 1 && rules.placement[2] == 2, "placed %d and %d", rules.placement[2],
		rules.placement[3]);
	/* (the leave heard before the settlement: the draw royale.c's order
	keeps out) */
	last_two(&glassed);
	squad_dies(&glassed, 2);
	royale_rules_leave(&rules, &glassed, slot_of_squad(3), gulag);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(royale_rules_drawn(&rules) == 2, "a leave before the settlement: drawn %d", royale_rules_drawn(&rules));
	/* (both leave in one tick: a draw) */
	last_two(&glassed);
	royale_rules_settle(&rules, &glassed);
	royale_rules_leave(&rules, &glassed, slot_of_squad(2), gulag);
	royale_rules_leave(&rules, &glassed, slot_of_squad(3), gulag);
	CHECK(rules.phase == ROYALE_RULES_PHASE_ENDGAME, "decided at the first leave: phase %d", rules.phase);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == SLOT_NONE && royale_rules_drawn(&rules) == 2,
		"two leaves in one tick: phase %d, winner %d, drawn %d", rules.phase, rules.winner, royale_rules_drawn(&rules));
}

/* a death in the gulag in the settlement's window: the gulag's player's
squad out with the island's last, the three share the round */
static void case_draw_gulag(void)
{
	struct royale_rules_settings glassed;
	short squad;

	start_glassed(&glassed, 4, 1);
	squad_dies(&glassed, 0);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	gulag_takes = 1;
	squad_dies(&glassed, 1);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.slots[slot_of_squad(1)].state == ROYALE_RULES_GULAG && rules.phase == ROYALE_RULES_PHASE_PLAY,
		"squad 1 in the gulag: state %d, phase %d", rules.slots[slot_of_squad(1)].state, rules.phase);
	squad_dies(&glassed, 1);
	squad_dies(&glassed, 2);
	squad_dies(&glassed, 3);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == SLOT_NONE && royale_rules_drawn(&rules) == 3,
		"a gulag death with the last: phase %d, winner %d, drawn %d", rules.phase, rules.winner,
		royale_rules_drawn(&rules));
	for (squad = 1; squad < 4; squad++)
		CHECK(rules.placement[squad] == 1, "squad %d placed %d", squad, rules.placement[squad]);
	CHECK(rules.slots[slot_of_squad(1)].reclaimer == ROYALE_RULES_RECLAIMER_LOST, "the gulag's loss not kept");
}

/* a lane's word (set_state: out) in the settlement's window counts with the
tick's deaths */
static void case_draw_set_state(void)
{
	struct royale_rules_settings glassed;

	last_two(&glassed);
	royale_rules_set_state(&rules, &glassed, slot_of_squad(2), ROYALE_RULES_ELIMINATED);
	squad_dies(&glassed, 3);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == SLOT_NONE && royale_rules_drawn(&rules) == 2,
		"set_state with a death: phase %d, winner %d, drawn %d", rules.phase, rules.winner, royale_rules_drawn(&rules));
}

/* with draws the endgame starts at the event that leaves its squads, not a
tick later at the settlement; the event that ends the round starts none */
static void case_draw_endgame(void)
{
	struct royale_rules_settings glassed;
	long at;

	start_glassed(&glassed, 4, 1);
	squad_dies(&glassed, 0);
	CHECK(rules.phase == ROYALE_RULES_PHASE_PLAY, "three left in phase %d", rules.phase);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	at = rules.match_time;
	squad_dies(&glassed, 1);
	CHECK(rules.phase == ROYALE_RULES_PHASE_ENDGAME && rules.phase_start == at,
		"two left: phase %d from %ld, the event at %ld", rules.phase, rules.phase_start, at);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.phase == ROYALE_RULES_PHASE_ENDGAME && rules.phase_start == at, "settled: phase %d from %ld",
		rules.phase, rules.phase_start);
	/* (two of three out on one tick: the round the survivor's at the
	settlement) */
	start_glassed(&glassed, 4, 1);
	squad_dies(&glassed, 0);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	squad_dies(&glassed, 1);
	squad_dies(&glassed, 2);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == 3, "two of three out: phase %d, winner %d",
		rules.phase, rules.winner);
}

/* as many solos as there are squads play alone; one more and they play in
twos (the odd one alone), as does a full game: nobody is left out, no squad
past the arrays */
static void case_solos_limit(void)
{
	static long const counts[] = { ROYALE_RULES_MAXIMUM_SQUADS, ROYALE_RULES_MAXIMUM_SQUADS + 1,
		ROYALE_RULES_MAXIMUM_SLOTS };
	struct royale_rules_settings glassed = settings;
	unsigned index;

	glassed.squad_size = 1;
	for (index = 0; index < sizeof(counts) / sizeof(counts[0]); index++)
	{
		int seen[ROYALE_RULES_MAXIMUM_SQUADS] = { 0 };
		long count = counts[index];
		long size = count > ROYALE_RULES_MAXIMUM_SQUADS ? 2 : 1;
		long squads = (count + size - 1) / size;
		long slot;

		royale_rules_reset(&rules);
		for (slot = 0; slot < count; slot++)
			royale_rules_join(&rules, slot);
		while (rules.phase == ROYALE_RULES_PHASE_LOBBY)
			royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
		CHECK(rules.squad_count == squads && rules.squads_alive == squads, "%d squads (%d alive) of %ld solos",
			rules.squad_count, rules.squads_alive, count);
		for (slot = 0; slot < count; slot++)
		{
			struct royale_rules_slot const *entry = &rules.slots[slot];

			CHECK(entry->squad < squads, "slot %ld of %ld in squad %d", slot, count, entry->squad);
			CHECK(++seen[entry->squad] <= size, "slot %ld of %ld one too many in squad %d", slot, count, entry->squad);
			CHECK(entry->state == ROYALE_RULES_ALIVE, "slot %ld of %ld in state %d", slot, count, entry->state);
		}
	}
}

/* (Glassed's) one out watching who leaves is out for good, so the squadmate
is asked to call nobody back; Royale's is left as it was */
static void case_leave_watching(void)
{
	struct royale_rules_settings glassed = settings;
	long a = 0;
	int draws;

	glassed.no_downs = TRUE;
	glassed.bring_back = TRUE;
	for (draws = 0; draws < 2; draws++)
	{
		struct royale_rules before;
		long mate;

		glassed.draws = draws != 0;
		start(6, 3);
		mate = royale_rules_squadmate(&rules, a);
		royale_rules_died(&rules, &glassed, a, enemy_of(a), gulag);
		royale_rules_settle(&rules, &glassed);
		CHECK(rules.slots[a].state == ROYALE_RULES_SPECTATING, "after the death: state %d", rules.slots[a].state);
		before = rules;
		royale_rules_leave(&rules, &glassed, a, gulag);
		CHECK(rules.slots[a].state == (draws ? ROYALE_RULES_ELIMINATED : ROYALE_RULES_SPECTATING),
			"a watcher who left: state %d, draws %d", rules.slots[a].state, draws);
		CHECK(royale_rules_bring_back(&rules, &glassed, a) == !draws, "draws %d: one who left brought back", draws);
		CHECK(rules.slots[mate].state == before.slots[mate].state && rules.squads_alive == before.squads_alive &&
			rules.phase == before.phase, "the squadmate's game changed by the leave");
	}
}

/* two squads: a's kills one of the other, then leaves; another player (or
nobody) takes a's slot; the rest of the other squad dies to a's mate */
static void leaver_replaced(struct royale_rules_settings const *with, boolean joined, long *a, long *mate)
{
	long enemy;
	long enemy_mate;

	start(4, 3);
	*a = 0;
	*mate = royale_rules_squadmate(&rules, *a);
	enemy = enemy_of(*a);
	enemy_mate = royale_rules_squadmate(&rules, enemy);
	royale_rules_died(&rules, with, enemy, *a, gulag);
	royale_rules_tick(&rules, with, revivers, events, 1234, gulag);
	CHECK(rules.slots[*a].kills == 1, "%d kills for the leaver", rules.slots[*a].kills);
	rules.slots[*a].reclaimer = ROYALE_RULES_RECLAIMER_WON;
	royale_rules_leave(&rules, with, *a, gulag);
	royale_rules_tick(&rules, with, revivers, events, 1234, gulag);
	if (joined)
		royale_rules_new_player(&rules, with, *a);
	royale_rules_tick(&rules, with, revivers, events, 1234, gulag);
	CHECK(rules.phase < ROYALE_RULES_PHASE_RESULTS, "over before the other squad was out: phase %d", rules.phase);
	royale_rules_died(&rules, with, enemy_mate, *mate, gulag);
	royale_rules_tick(&rules, with, revivers, events, 1234, gulag);
}

/* a player who joins in a leaver's slot has nothing of theirs: no squad, no
kills, no gulag; the round goes on as with nobody there, and its winner is
the mate's squad, which the new player is not in; a client is not told of the
slot, as of one never used; in the lobby nothing is cleared */
static void case_new_player(void)
{
	struct royale_rules_settings with = settings;
	int draws;

	for (draws = 0; draws < 2; draws++)
	{
		static byte state[4096];
		struct royale_rules without;
		struct royale_rules read;
		long size;
		long a;
		long mate;
		short squad;

		with.draws = draws != 0;
		leaver_replaced(&with, FALSE, &a, &mate);
		without = rules;
		leaver_replaced(&with, TRUE, &a, &mate);
		CHECK(rules.slots[a].state == ROYALE_RULES_NONE, "the new player's state %d", rules.slots[a].state);
		CHECK(rules.slots[a].squad == SLOT_NONE, "the new player in the leaver's squad %d", rules.slots[a].squad);
		CHECK(rules.slots[a].kills == 0, "the new player has the leaver's %d kills", rules.slots[a].kills);
		CHECK(rules.slots[a].reclaimer == ROYALE_RULES_RECLAIMER_NONE, "the new player has the leaver's gulag");
		CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == rules.slots[mate].squad,
			"draws %d: phase %d, winner %d, the mate's squad %d", draws, rules.phase, rules.winner,
			rules.slots[mate].squad);
		CHECK(rules.phase == without.phase && rules.winner == without.winner &&
			rules.squads_alive == without.squads_alive && rules.match_time == without.match_time,
			"draws %d: the round went otherwise for the joiner", draws);
		for (squad = 0; squad < rules.squad_count; squad++)
			CHECK(rules.placement[squad] == without.placement[squad], "draws %d: squad %d placed %d, not %d", draws,
				squad, rules.placement[squad], without.placement[squad]);
		CHECK(rules.slots[mate].kills == without.slots[mate].kills && royale_rules_squadmate(&rules, mate) == NONE,
			"the mate's kills changed, or the new player is their squadmate");
		size = royale_rules_write_discrete(&rules, state, sizeof(state));
		CHECK(size > 0 && royale_rules_read_discrete(state, size, &read) == size, "the state not read");
		CHECK(read.slots[a].state == ROYALE_RULES_NONE && read.slots[a].squad == SLOT_NONE && !read.slots[a].kills,
			"a client told of the new player's slot");
		CHECK(read.winner == rules.winner, "a client's winner %d", read.winner);
	}
	/* (the lobby: a player who takes a slot there joins as any does) */
	royale_rules_reset(&rules);
	royale_rules_join(&rules, 0);
	royale_rules_new_player(&rules, &settings, 0);
	CHECK(rules.slots[0].state == ROYALE_RULES_IN_PELICAN, "a player put out in the lobby: state %d",
		rules.slots[0].state);
}

/* the slot filled again before its leaver was heard to go: they leave first,
so their squad is placed and the round goes as if they had; one the leaver
downed is nobody's kill */
static void case_new_player_in_fight(void)
{
	struct royale_rules_settings with = settings;
	int draws;

	for (draws = 0; draws < 2; draws++)
	{
		long a = 0;
		long mate;
		byte squad;

		with.draws = draws != 0;
		start(4, 3);
		mate = royale_rules_squadmate(&rules, a);
		squad = rules.slots[a].squad;
		royale_rules_died(&rules, &with, mate, NONE, gulag);
		royale_rules_tick(&rules, &with, revivers, events, 1234, gulag);
		CHECK(rules.slots[mate].state == ROYALE_RULES_SPECTATING, "the mate's state %d", rules.slots[mate].state);
		royale_rules_new_player(&rules, &with, a);
		royale_rules_tick(&rules, &with, revivers, events, 1234, gulag);
		CHECK(rules.slots[a].state == ROYALE_RULES_NONE, "the new player's state %d", rules.slots[a].state);
		CHECK(rules.slots[mate].state == ROYALE_RULES_ELIMINATED, "draws %d: the mate waits for good: state %d", draws,
			rules.slots[mate].state);
		CHECK(rules.placement[squad] == 2, "draws %d: the leaver's squad placed %d", draws, rules.placement[squad]);
		CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == !squad, "draws %d: phase %d, winner %d", draws,
			rules.phase, rules.winner);
	}
	{
		long a = 0;
		long downed;
		long slot;

		start(6, 3);
		downed = enemy_of(a);
		CHECK(royale_rules_lethal(&rules, &settings, downed, a), "not downed");
		royale_rules_new_player(&rules, &settings, a);
		bleed_out(downed);
		for (slot = 0; slot < 6; slot++)
			CHECK(!rules.slots[slot].kills, "the leaver's down is slot %ld's kill", slot);
	}
}

/* the lanes move only what they may: a landing never stands the downed nor
brings back one out */
static void case_lane_states(void)
{
	long a = 0;
	long other;

	start(6, 3);
	other = enemy_of(a);
	CHECK(royale_rules_lethal(&rules, &settings, a, other), "not downed");
	royale_rules_set_state(&rules, &settings, a, ROYALE_RULES_ALIVE);
	CHECK(rules.slots[a].state == ROYALE_RULES_DOWNED, "a lane stood a downed slot: state %d", rules.slots[a].state);
	royale_rules_set_state(&rules, &settings, a, ROYALE_RULES_FALLING);
	CHECK(rules.slots[a].state == ROYALE_RULES_DOWNED, "a lane made a downed slot fall: state %d", rules.slots[a].state);
	royale_rules_set_state(&rules, &settings, a, ROYALE_RULES_ELIMINATED);
	CHECK(rules.slots[a].state == ROYALE_RULES_SPECTATING, "state %d once out", rules.slots[a].state);
	royale_rules_set_state(&rules, &settings, a, ROYALE_RULES_ALIVE);
	CHECK(rules.slots[a].state == ROYALE_RULES_SPECTATING, "a lane brought one out back: state %d",
		rules.slots[a].state);
	/* (the falling land) */
	royale_rules_set_state(&rules, &settings, other, ROYALE_RULES_FALLING);
	royale_rules_set_state(&rules, &settings, other, ROYALE_RULES_ALIVE);
	CHECK(rules.slots[other].state == ROYALE_RULES_ALIVE, "a landing did not stand: state %d", rules.slots[other].state);
}

/* a client's clock, advanced alone, keeps step with the host's */
static void case_clock(void)
{
	struct royale_rules client;
	long a = 0;
	long mate;
	long play;
	long slot;
	int index;

	/* (two squads, the endgame's count: PLAY and ENDGAME on one tick) */
	start(4, 3);
	CHECK(rules.phase == ROYALE_RULES_PHASE_ENDGAME, "phase %d", rules.phase);
	CHECK(rules.play_start != NONE && rules.play_start == rules.phase_start, "PLAY began %ld, ENDGAME %ld",
		rules.play_start, rules.phase_start);

	start(6, 3);
	CHECK(rules.phase == ROYALE_RULES_PHASE_PLAY && rules.play_start == rules.phase_start, "phase %d", rules.phase);
	play = rules.play_start;
	mate = royale_rules_squadmate(&rules, a);
	CHECK(royale_rules_lethal(&rules, &settings, a, enemy_of(a)), "not downed");
	client = rules;
	for (index = 0; index < 10; index++)
	{
		tick();
		royale_rules_advance(&client, &settings);
	}
	CHECK(client.match_time == rules.match_time && client.phase_time == rules.phase_time,
		"client at %ld/%ld, host at %ld/%ld", client.match_time, client.phase_time, rules.match_time, rules.phase_time);
	CHECK(client.slots[a].downed_ticks == rules.slots[a].downed_ticks, "bleeding out: client %d host %d",
		client.slots[a].downed_ticks, rules.slots[a].downed_ticks);
	/* (a revive: the host's change, then each its own count) */
	revivers[a] = mate;
	tick();
	royale_rules_take(&client, &rules, 0, 0, FALSE);
	for (index = 0; index < (int)settings.revive_ticks - 2; index++)
	{
		tick();
		royale_rules_advance(&client, &settings);
	}
	CHECK(client.slots[a].revive_ticks == rules.slots[a].revive_ticks &&
		client.slots[a].downed_ticks == rules.slots[a].downed_ticks, "reviving: client %d/%d host %d/%d",
		client.slots[a].revive_ticks, client.slots[a].downed_ticks, rules.slots[a].revive_ticks,
		rules.slots[a].downed_ticks);
	revivers[a] = NONE;
	/* (later the endgame: PLAY's start stays) */
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		if (rules.slots[slot].squad != SLOT_NONE && rules.slots[slot].squad != rules.slots[a].squad &&
			rules.slots[slot].squad == rules.slots[enemy_of(a)].squad)
		{
			royale_rules_died(&rules, &settings, slot, NONE, gulag);
		}
	}
	CHECK(rules.phase == ROYALE_RULES_PHASE_ENDGAME, "phase %d", rules.phase);
	CHECK(rules.play_start == play && rules.phase_start == rules.match_time, "PLAY began %ld (was %ld), ENDGAME %ld",
		rules.play_start, play, rules.phase_start);
}

/* the network state: the discrete part still while only the clock goes on,
read back whole, and a broken one refused */
static void case_network(void)
{
	static byte first[4096];
	static byte second[4096];
	static byte clock[1024];
	struct royale_rules read;
	long size;
	long again;
	long clock_size;
	long slot;
	short squad;
	int index;

	start(6, 3);
	CHECK(royale_rules_lethal(&rules, &settings, 0, enemy_of(0)), "not downed");
	rules.slots[5].reclaimer = ROYALE_RULES_RECLAIMER_WON;
	size = royale_rules_write_discrete(&rules, first, sizeof(first));
	CHECK(size > 0 && size <= 13 + 7 * 6 + rules.squad_count, "the discrete part takes %ld bytes", size);
	for (index = 0; index < 5; index++)
		tick();
	again = royale_rules_write_discrete(&rules, second, sizeof(second));
	CHECK(again == size && !memcmp(first, second, (size_t)size), "the discrete part changed with the clock alone");
	clock_size = royale_rules_write_clock(&rules, clock, sizeof(clock));
	CHECK(clock_size == 4 + 4, "the clock takes %ld bytes with one downed", clock_size);
	CHECK(royale_rules_write_discrete(&rules, second, size - 1) == 0, "written past its room");
	CHECK(royale_rules_read_discrete(second, again, &read) == again, "the discrete part not read");
	CHECK(royale_rules_read_clock(clock, clock_size, &read) == clock_size, "the clock not read");
	CHECK(read.phase == rules.phase && read.squad_count == rules.squad_count &&
		read.squads_alive == rules.squads_alive && read.winner == rules.winner && read.match_time == rules.match_time &&
		read.phase_time == rules.phase_time && read.phase_start == rules.phase_start &&
		read.play_start == rules.play_start, "the head read otherwise");
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		struct royale_rules_slot const *a = &read.slots[slot];
		struct royale_rules_slot const *b = &rules.slots[slot];

		CHECK(a->state == b->state && a->squad == b->squad && a->kills == b->kills && a->downed_by == b->downed_by &&
			a->reviver == b->reviver && a->downed_ticks == b->downed_ticks && a->revive_ticks == b->revive_ticks &&
			a->reclaimer == b->reclaimer,
			"slot %ld read otherwise", slot);
	}
	for (squad = 0; squad < rules.squad_count; squad++)
		CHECK(read.placement[squad] == rules.placement[squad], "squad %d placed otherwise", squad);
	/* (refused: one short, a state that is none, a squad past the count) */
	CHECK(royale_rules_read_discrete(second, again - 1, &read) == NONE, "a short state read");
	second[13 + 1] = 9;
	CHECK(royale_rules_read_discrete(second, again, &read) == NONE, "a state 9 read");
	second[13 + 1] = ROYALE_RULES_ALIVE;
	second[13 + 2] = (byte)rules.squad_count;
	CHECK(royale_rules_read_discrete(second, again, &read) == NONE, "a squad past the count read");
}

/* a client takes the host's clock only when its own is off by more than the
slack (the message's age added) */
static void case_take(void)
{
	struct royale_rules host;
	struct royale_rules client;
	long a = 0;

	start(6, 3);
	CHECK(royale_rules_lethal(&rules, &settings, a, enemy_of(a)), "not downed");
	host = rules;
	client = rules;
	client.match_time = host.match_time + 2;
	royale_rules_take(&client, &host, 0, 4, FALSE);
	CHECK(client.match_time == host.match_time + 2, "a clock within the slack put right: %ld", client.match_time);
	client.match_time = host.match_time + 20;
	royale_rules_take(&client, &host, 0, 4, FALSE);
	CHECK(client.match_time == host.match_time, "a clock 20 ticks off kept: %ld", client.match_time);
	royale_rules_take(&client, &host, 3, 4, TRUE);
	CHECK(client.match_time == host.match_time + 3, "the first state's clock not taken: %ld", client.match_time);
	CHECK(client.phase_time == client.match_time - client.phase_start, "the phase's time %ld", client.phase_time);
	/* (a down's count: kept near, taken new) */
	client.slots[a].downed_ticks = (short)(host.slots[a].downed_ticks - 3 - 2);
	royale_rules_take(&client, &host, 3, 4, FALSE);
	CHECK(client.slots[a].downed_ticks == host.slots[a].downed_ticks - 3 - 2, "a near bleed-out put right");
	client.slots[a].state = ROYALE_RULES_ALIVE;
	client.slots[a].downed_ticks = 0;
	royale_rules_take(&client, &host, 3, 4, FALSE);
	CHECK(client.slots[a].downed_ticks == host.slots[a].downed_ticks - 3, "a new down's bleed-out %d, the host's %d",
		client.slots[a].downed_ticks, host.slots[a].downed_ticks);
}

/* (Glassed's) a game of one squad: it goes on while the squad stands, and
ends once the fire takes it, no winner, solo or a pair; Royale's rule, the
same game, goes on */
static void case_lone_squad(void)
{
	struct royale_rules_settings glassed;
	struct royale_rules_settings royale;
	short size;

	for (size = 1; size <= 2; size++)
	{
		start_glassed(&glassed, size, size);
		CHECK(rules.squad_count == 1, "%d squads of %d players, not one", rules.squad_count, size);
		royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
		CHECK(rules.phase != ROYALE_RULES_PHASE_RESULTS, "a lone squad of %d standing: the round over", size);
		squad_dies(&glassed, 0);
		royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
		CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == SLOT_NONE,
			"a lone squad of %d out: phase %d, winner %d", size, rules.phase, rules.winner);
	}
	/* (Royale's rule: the same lone squad out, the game goes on) */
	start_glassed(&glassed, 1, 1);
	royale = glassed;
	royale.draws = FALSE;
	squad_dies(&royale, 0);
	royale_rules_tick(&rules, &royale, revivers, events, 77, gulag);
	CHECK(rules.phase != ROYALE_RULES_PHASE_RESULTS, "Royale's lone squad out: the round over");
	/* (a lobby nobody joined: Glassed's holds, its clock and start moved
	together; the first player in starts it; Royale's runs out) */
	{
		long tick;

		long before;

		start_glassed(&glassed, 1, 1);
		royale_rules_reset(&rules);
		before = rules.match_time;
		for (tick = 0; tick < 3 * glassed.lobby_ticks; tick++)
			royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
		CHECK(rules.phase == ROYALE_RULES_PHASE_LOBBY && rules.phase_time == 0 &&
			rules.phase_start == rules.match_time, "an empty Glassed lobby: phase %d, its time %ld, start %ld of %ld",
			rules.phase, rules.phase_time, rules.phase_start, rules.match_time);
		CHECK(rules.match_time == before, "an empty Glassed lobby's match clock ran: %ld from %ld", rules.match_time,
			before);
		royale_rules_join(&rules, 0);
		for (tick = 0; tick < glassed.lobby_ticks + 1 && rules.phase == ROYALE_RULES_PHASE_LOBBY; tick++)
			royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
		CHECK(rules.phase != ROYALE_RULES_PHASE_LOBBY && tick >= glassed.lobby_ticks,
			"the first player in: phase %d after %ld ticks", rules.phase, tick);
		/* (the last player out of a lobby part run: held again from that
		tick, its start moved up to the clock) */
		royale_rules_reset(&rules);
		royale_rules_join(&rules, 0);
		for (tick = 0; tick < glassed.lobby_ticks / 2; tick++)
			royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
		royale_rules_leave(&rules, &glassed, 0, gulag);
		before = rules.match_time;
		for (tick = 0; tick < 3; tick++)
			royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
		CHECK(rules.phase == ROYALE_RULES_PHASE_LOBBY && rules.phase_time == 0 && rules.match_time == before &&
			rules.phase_start == rules.match_time && before > 0,
			"the lobby left empty: phase %d, its time %ld, start %ld of %ld (from %ld)", rules.phase, rules.phase_time,
			rules.phase_start, rules.match_time, before);
		royale = glassed;
		royale.draws = FALSE;
		royale_rules_reset(&rules);
		for (tick = 0; tick < glassed.lobby_ticks + 1; tick++)
			royale_rules_tick(&rules, &royale, revivers, events, 77, gulag);
		CHECK(rules.phase != ROYALE_RULES_PHASE_LOBBY, "an empty Royale lobby held: phase %d", rules.phase);
	}
	/* (a game of no squads all the same: it goes on, no empty rounds
	cycled) */
	start_glassed(&glassed, 1, 1);
	royale_rules_reset(&rules);
	rules.phase = ROYALE_RULES_PHASE_INSERTION;
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.squad_count == 0 && rules.phase == ROYALE_RULES_PHASE_PLAY, "a game of no squads: %d squads, phase %d",
		rules.squad_count, rules.phase);
	/* (the lone squad's player taken to the gulag: not out, the round goes
	on) */
	start_glassed(&glassed, 1, 1);
	gulag_takes = 1;
	squad_dies(&glassed, 0);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.slots[0].state == ROYALE_RULES_GULAG && rules.phase != ROYALE_RULES_PHASE_RESULTS &&
		rules.phase != ROYALE_RULES_PHASE_OVER, "the lone squad's player in the gulag: state %d, phase %d",
		rules.slots[0].state, rules.phase);
}

/* (Glassed's) the lone squad's end, no one left (its own screens and log
line): only once the fire took a game's only squad; not while it stands, not
a draw of two squads, not a round with a winner */
static void case_none_left(void)
{
	struct royale_rules_settings glassed;
	short size;

	/* (the lobby just over: the lone squad drawn, no winner yet) */
	start_glassed(&glassed, 1, 1);
	royale_rules_reset(&rules);
	royale_rules_join(&rules, 0);
	while (rules.phase == ROYALE_RULES_PHASE_LOBBY)
		royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.squad_count == 1 && rules.winner == SLOT_NONE && !royale_rules_none_left(&rules),
		"the lone squad just drawn: %d squads, winner %d, none left %d", rules.squad_count, rules.winner,
		royale_rules_none_left(&rules));
	for (size = 1; size <= 2; size++)
	{
		start_glassed(&glassed, size, size);
		royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
		CHECK(!royale_rules_none_left(&rules), "a lone squad of %d standing: none left", size);
		squad_dies(&glassed, 0);
		royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
		CHECK(royale_rules_none_left(&rules), "a lone squad of %d out: phase %d, winner %d, not none left", size,
			rules.phase, rules.winner);
	}
	/* (two squads out together: a draw, no winner, not the lone end) */
	start_glassed(&glassed, 2, 1);
	squad_dies(&glassed, 0);
	squad_dies(&glassed, 1);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == SLOT_NONE && royale_rules_drawn(&rules) == 2,
		"two squads out together: phase %d, winner %d, drawn %d", rules.phase, rules.winner, royale_rules_drawn(&rules));
	CHECK(!royale_rules_none_left(&rules), "%s", "a draw of two squads read as none left");
	/* (a squad of four left: it won) */
	start_glassed(&glassed, 4, 1);
	squad_dies(&glassed, 0);
	squad_dies(&glassed, 1);
	squad_dies(&glassed, 2);
	royale_rules_tick(&rules, &glassed, revivers, events, 77, gulag);
	CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.winner == 3, "the last of four: phase %d, winner %d",
		rules.phase, rules.winner);
	CHECK(!royale_rules_none_left(&rules), "%s", "a round with a winner read as none left");
}

/* (Glassed's) a slot out watching its squadmate brought back aboard: only
SPECTATING, only with its squad in the fight, only in PLAY or ENDGAME, only
with the setting; the squads' count, the endgame and the places right after
(the squad was never placed, so nothing moves back), with and without
Glassed's draws */
static void case_bring_back(void)
{
	static byte const others[] = { ROYALE_RULES_IN_PELICAN, ROYALE_RULES_FALLING, ROYALE_RULES_ALIVE,
		ROYALE_RULES_DOWNED, ROYALE_RULES_GULAG, ROYALE_RULES_ELIMINATED, ROYALE_RULES_NONE };
	static byte const phases[] = { ROYALE_RULES_PHASE_LOBBY, ROYALE_RULES_PHASE_INSERTION,
		ROYALE_RULES_PHASE_RESULTS, ROYALE_RULES_PHASE_OVER };
	struct royale_rules_settings glassed = settings;
	struct royale_rules copy;
	long a = 0;
	long mate;
	long slot;
	unsigned index;
	int draws;

	glassed.no_downs = TRUE;
	glassed.bring_back = TRUE;
	for (draws = 0; draws < 2; draws++)
	{
		short squad;
		short other;

		glassed.draws = draws != 0;
		start(6, 3);
		mate = royale_rules_squadmate(&rules, a);
		squad = rules.slots[a].squad;
		royale_rules_died(&rules, &glassed, a, enemy_of(a), gulag);
		royale_rules_settle(&rules, &glassed);
		CHECK(rules.slots[a].state == ROYALE_RULES_SPECTATING && rules.squads_alive == 3 && !rules.placement[squad],
			"after the death: state %d, %d squads alive, placed %d", rules.slots[a].state, rules.squads_alive,
			rules.placement[squad]);
		/* (Royale's settings never bring anyone back) */
		copy = rules;
		CHECK(!royale_rules_bring_back(&copy, &settings, a) && copy.slots[a].state == ROYALE_RULES_SPECTATING,
			"brought back with Royale's settings");
		/* (only SPECTATING) */
		for (index = 0; index < sizeof(others); index++)
		{
			copy = rules;
			copy.slots[a].state = others[index];
			CHECK(!royale_rules_bring_back(&copy, &glassed, a) && copy.slots[a].state == others[index],
				"a slot in state %d brought back", others[index]);
		}
		/* (only in PLAY or ENDGAME) */
		for (index = 0; index < sizeof(phases); index++)
		{
			copy = rules;
			copy.phase = phases[index];
			CHECK(!royale_rules_bring_back(&copy, &glassed, a) && copy.slots[a].state == ROYALE_RULES_SPECTATING,
				"brought back in phase %d", phases[index]);
		}
		copy = rules;
		CHECK(!royale_rules_bring_back(&copy, &glassed, NONE) &&
			!royale_rules_bring_back(&copy, &glassed, ROYALE_RULES_MAXIMUM_SLOTS), "a slot of none brought back");
		/* (only with someone of the squad in the fight: the squadmate out too,
		as no rule leaves it, refused) */
		copy = rules;
		copy.slots[mate].state = ROYALE_RULES_SPECTATING;
		CHECK(!royale_rules_bring_back(&copy, &glassed, a), "brought back with no one of the squad in the fight");
		/* (back aboard; the squads, the phase and the places as they were) */
		CHECK(royale_rules_bring_back(&rules, &glassed, a), "a SPECTATING slot not brought back");
		royale_rules_settle(&rules, &glassed);
		CHECK(rules.slots[a].state == ROYALE_RULES_IN_PELICAN, "state %d after coming back", rules.slots[a].state);
		CHECK(rules.squads_alive == 3 && rules.phase == ROYALE_RULES_PHASE_PLAY, "%d squads alive, phase %d after it",
			rules.squads_alive, rules.phase);
		for (other = 0; other < rules.squad_count; other++)
			CHECK(!rules.placement[other], "squad %d placed %d after it", other, rules.placement[other]);
		/* (a second time: refused, they are in the fight) */
		CHECK(!royale_rules_bring_back(&rules, &glassed, a), "brought back twice");
		/* (in ENDGAME: another squad out; the one brought back plays on, and
		the round ends right) */
		royale_rules_set_state(&rules, &glassed, a, ROYALE_RULES_ALIVE);
		for (slot = 0; slot < 6; slot++)
		{
			if (rules.slots[slot].squad != squad && rules.slots[slot].squad == rules.slots[enemy_of(a)].squad)
				royale_rules_died(&rules, &glassed, slot, NONE, gulag);
		}
		royale_rules_settle(&rules, &glassed);
		CHECK(rules.phase == ROYALE_RULES_PHASE_ENDGAME && rules.squads_alive == 2, "phase %d, %d squads alive",
			rules.phase, rules.squads_alive);
		royale_rules_died(&rules, &glassed, a, NONE, gulag);
		royale_rules_settle(&rules, &glassed);
		CHECK(rules.slots[a].state == ROYALE_RULES_SPECTATING, "state %d after a second death", rules.slots[a].state);
		CHECK(royale_rules_bring_back(&rules, &glassed, a) && rules.slots[a].state == ROYALE_RULES_IN_PELICAN &&
			rules.phase == ROYALE_RULES_PHASE_ENDGAME && rules.squads_alive == 2, "not brought back in ENDGAME");
		/* (the squad then out: placed second, the other wins) */
		royale_rules_died(&rules, &glassed, mate, NONE, gulag);
		royale_rules_died(&rules, &glassed, a, NONE, gulag);
		royale_rules_settle(&rules, &glassed);
		CHECK(rules.phase == ROYALE_RULES_PHASE_RESULTS && rules.placement[squad] == 2 && rules.winner != squad &&
			rules.winner != 0xFF && rules.placement[rules.winner] == 1, "phase %d, placed %d, winner %d",
			rules.phase, rules.placement[squad], rules.winner);
		/* (the squad wiped before a return: its watcher ELIMINATED, refused) */
		start(6, 3);
		mate = royale_rules_squadmate(&rules, a);
		royale_rules_died(&rules, &glassed, a, NONE, gulag);
		royale_rules_died(&rules, &glassed, mate, NONE, gulag);
		royale_rules_settle(&rules, &glassed);
		CHECK(rules.slots[a].state == ROYALE_RULES_ELIMINATED && rules.placement[squad] == 3,
			"the squad wiped: state %d, placed %d", rules.slots[a].state, rules.placement[squad]);
		CHECK(!royale_rules_bring_back(&rules, &glassed, a) && rules.slots[a].state == ROYALE_RULES_ELIMINATED &&
			rules.placement[squad] == 3 && rules.squads_alive == 2, "a wiped squad's watcher brought back");
	}
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "squads"))
		case_squads();
	else if (!strcmp(name, "revive"))
		case_revive();
	else if (!strcmp(name, "bleed-out"))
		case_bleed_out();
	else if (!strcmp(name, "gulag"))
		case_gulag();
	else if (!strcmp(name, "results"))
		case_results();
	else if (!strcmp(name, "downed-rule"))
		case_downed_rule();
	else if (!strcmp(name, "lane-states"))
		case_lane_states();
	else if (!strcmp(name, "clock"))
		case_clock();
	else if (!strcmp(name, "network"))
		case_network();
	else if (!strcmp(name, "take"))
		case_take();
	else if (!strcmp(name, "no-downs"))
		case_no_downs();
	else if (!strcmp(name, "solos"))
		case_solos();
	else if (!strcmp(name, "solos-limit"))
		case_solos_limit();
	else if (!strcmp(name, "leave-watching"))
		case_leave_watching();
	else if (!strcmp(name, "new-player"))
		case_new_player();
	else if (!strcmp(name, "new-player-in-fight"))
		case_new_player_in_fight();
	else if (!strcmp(name, "draw-two"))
		case_draw_two();
	else if (!strcmp(name, "draw-three"))
		case_draw_three();
	else if (!strcmp(name, "draw-leave"))
		case_draw_leave();
	else if (!strcmp(name, "draw-gulag"))
		case_draw_gulag();
	else if (!strcmp(name, "draw-set-state"))
		case_draw_set_state();
	else if (!strcmp(name, "draw-endgame"))
		case_draw_endgame();
	else if (!strcmp(name, "lone-squad"))
		case_lone_squad();
	else if (!strcmp(name, "none-left"))
		case_none_left();
	else if (!strcmp(name, "bring-back"))
		case_bring_back();
	else
		return 2;
	return 0;
}
