/*
ROYALE_CINEMA.C (test)

Royale's results on the screen (port/linux/game/royale_cinema.c): the victory
screen, its orbit about the winner, then the carnage report. In Glassed the
winner may have no unit (they wait in the gulag's line, or were killed since):
the orbit is about where they last stood, on every machine. In Royale the
report comes at once then, as it was. test_royale_cinema.py takes the code
(rules.inc, generated.inc).
*/

#include "harness.h"
#include <math.h>

#define NUMBEROF(array) (sizeof(array) / sizeof((array)[0]))
#define TICKS_PER_SECOND 30

enum { _object_mask_unit = 3, _object_dead_bit = 2, MAXIMUM_LOCAL_PLAYERS = 4 };
struct player_datum { long unit_index; };
struct object_datum { struct { unsigned long damage_flags; real_point3d bounding_sphere_center; } object; };
struct data_iterator { long datum_index, next; };
struct royale_map_config { struct { real_point3d minimum, maximum; } bounds; };

#include "rules.inc"

/* ---------- the match: four squads of two, a squad's players in slots
2 * squad and the next; a player's unit is their slot, while they have one */
#define PLAYERS 8
static struct player_datum fake_players[PLAYERS];
static struct object_datum fake_units[PLAYERS];
static boolean fake_glassed, fake_none_left, fake_over;
static enum royale_phase fake_phase;
static long fake_time, fake_phase_time, fake_logged;
static short fake_winners, fake_drawn;

static boolean royale_active(void) { return TRUE; }
static boolean royale_glassed(void) { return fake_glassed; }
static boolean royale_game_over(void) { return fake_over; }
static enum royale_phase royale_phase(void) { return fake_phase; }
static long royale_phase_time(void) { return fake_phase_time; }
static long royale_match_time(void) { return fake_time; }
static short royale_winning_squad(void) { return fake_winners; }
static short royale_squad_count(void) { return fake_none_left ? 1 : PLAYERS / ROYALE_SQUAD_SIZE; }
static short royale_round_drawn(void) { return fake_drawn; }
/* (a draw's are the last ones) */
static boolean royale_squad_drew(short squad) { return squad >= PLAYERS / ROYALE_SQUAD_SIZE - fake_drawn; }
static boolean royale_round_none_left(void) { return fake_none_left; }
static long player(long slot) { return (long)((0x101 + slot) << 16 | slot); }
static long royale_squad_member(short squad, short seat) { return player(squad * ROYALE_SQUAD_SIZE + seat); }
static enum royale_player_state royale_player_state(long player_index) { return ROYALE_PLAYER_ALIVE; }
static long local_player_get_player_index(short local_player_index) { return player(local_player_index); }
static boolean cinematic_in_progress(void) { return FALSE; }
static void platform_log(char const *format, ...) { fake_logged++; }
static struct player_datum *player_try_and_get(long player_index)
{
	return &fake_players[DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index)];
}
static struct object_datum *object_get(long object_index) { return &fake_units[object_index]; }
static struct object_datum *object_try_and_get_and_verify_type(long object_index, long mask) { return object_get(object_index); }
static real distance_squared3d(real_point3d const *a, real_point3d const *b)
{
	return (a->x - b->x) * (a->x - b->x) + (a->y - b->y) * (a->y - b->y) + (a->z - b->z) * (a->z - b->z);
}
static struct data_array *player_data;
static void data_iterator_new(struct data_iterator *iterator, struct data_array *data) { iterator->next = 0; }
static void *data_iterator_next(struct data_iterator *iterator)
{
	if (iterator->next >= PLAYERS)
		return NULL;
	iterator->datum_index = player(iterator->next);
	return &fake_players[iterator->next++];
}

#include "generated.inc"

/* a player stands at a point, or has no unit */
static void stands(long slot, real x, real y, real z)
{
	real_point3d point = { x, y, z };

	fake_players[slot].unit_index = slot;
	fake_units[slot].object.bounding_sphere_center = point;
}
static void gone(long slot) { fake_players[slot].unit_index = NONE; }

static void ticks(long count)
{
	for (; count > 0; count--)
	{
		fake_time++;
		fake_phase_time++;
		royale_cinema_tick();
	}
}

/* a round in play, no one with a unit yet */
static void match(boolean glassed)
{
	long slot;

	memset(&cinema, 0, sizeof(cinema));
	memset(fake_units, 0, sizeof(fake_units));
	for (slot = 0; slot < PLAYERS; slot++)
		gone(slot);
	fake_glassed = glassed;
	fake_none_left = fake_over = FALSE;
	fake_winners = NONE;
	fake_drawn = 0;
	fake_phase = ROYALE_PHASE_PLAY;
	fake_time = 1000;
	fake_phase_time = fake_logged = 0;
}

/* the round decided */
static void results(short winners)
{
	fake_phase = ROYALE_PHASE_RESULTS;
	fake_phase_time = 0;
	fake_winners = winners;
}

/* the orbit is up, on every view, about a point */
static void orbit(char const *what, real x, real y, real z)
{
	real_point3d focus = { 0 };
	short view;

	for (view = 0; view < MAXIMUM_LOCAL_PLAYERS; view++)
		CHECK(cinema_mode_of(view) == CINEMA_ORBIT, "%s: no victory screen (mode %d)", what, cinema_mode_of(view));
	CHECK(cinema_victory_focus(&focus) && focus.x == x && focus.y == y && focus.z == z,
		"%s: the orbit is about (%.0f, %.0f, %.0f)", what, focus.x, focus.y, focus.z);
}

/* then the report, and one line of the victory screen in the log */
static void report(char const *what, long logged)
{
	fake_phase_time = (long)(CINEMA_ORBIT_SECONDS * TICKS_PER_SECOND);
	CHECK(cinema_mode_of(0) == CINEMA_REPORT, "%s: no report after the orbit", what);
	CHECK(fake_logged == logged, "%s: the victory screen's line written %ld times", what, fake_logged);
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("winner-in-line")
	{
		/* squad 1's last player dies and waits in the gulag's line; then
		squad 0's dies for good */
		match(TRUE);
		stands(0, 50.0f, 0.0f, 0.0f);
		stands(2, 10.0f, 20.0f, 3.0f);
		ticks(5);
		gone(2);
		ticks(5);
		gone(0);
		results(1);
		orbit("the winner in the gulag's line", 10.0f, 20.0f, 3.0f);
		ticks(60);
		orbit("the winner still in the line", 10.0f, 20.0f, 3.0f);
		report("the winner in the gulag's line", 1);
		return 0;
	}
	CASE("winner-living")
	{
		/* (where they stand now, not where they stood) */
		match(TRUE);
		stands(2, 10.0f, 20.0f, 3.0f);
		ticks(5);
		results(1);
		stands(2, 11.0f, 21.0f, 4.0f);
		ticks(1);
		orbit("a living winner", 11.0f, 21.0f, 4.0f);
		report("a living winner", 1);
		return 0;
	}
	CASE("winner-killed")
	{
		match(TRUE);
		stands(2, 10.0f, 20.0f, 3.0f);
		ticks(5);
		results(1);
		ticks(60);
		gone(2);
		ticks(1);
		orbit("the winner killed in the results", 10.0f, 20.0f, 3.0f);
		report("the winner killed in the results", 1);
		return 0;
	}
	CASE("other-squad")
	{
		/* (another squad's player outlived them, and is no one's winner) */
		match(TRUE);
		stands(2, 10.0f, 20.0f, 3.0f);
		ticks(5);
		gone(2);
		stands(0, 50.0f, 0.0f, 0.0f);
		stands(4, 70.0f, 0.0f, 0.0f);
		ticks(5);
		gone(0);
		gone(4);
		results(1);
		orbit("other squads seen since", 10.0f, 20.0f, 3.0f);
		return 0;
	}
	CASE("draw")
	{
		/* squads 2 and 3 fall together: about the last of squad 2's */
		match(TRUE);
		stands(4, 1.0f, 1.0f, 1.0f);
		ticks(1);
		stands(5, 2.0f, 2.0f, 2.0f);
		stands(6, 3.0f, 3.0f, 3.0f);
		gone(4);
		ticks(1);
		gone(5);
		gone(6);
		fake_drawn = 2;
		results(NONE);
		ticks(1);
		orbit("a draw", 2.0f, 2.0f, 2.0f);
		report("a draw", 1);
		return 0;
	}
	CASE("none-left")
	{
		match(TRUE);
		stands(1, 5.0f, 6.0f, 7.0f);
		ticks(1);
		gone(1);
		fake_none_left = TRUE;
		results(NONE);
		ticks(1);
		orbit("a lone squad the fire took", 5.0f, 6.0f, 7.0f);
		report("a lone squad the fire took", 1);
		return 0;
	}
	CASE("never-seen")
	{
		/* (a machine that came too late to see them) */
		match(TRUE);
		stands(0, 50.0f, 0.0f, 0.0f);
		ticks(5);
		results(1);
		ticks(1);
		CHECK(cinema_mode_of(0) == CINEMA_REPORT, "a winner never seen: mode %d", cinema_mode_of(0));
		CHECK(!fake_logged, "a winner never seen: the victory screen's line written");
		return 0;
	}
	CASE("royale")
	{
		match(FALSE);
		stands(2, 10.0f, 20.0f, 3.0f);
		ticks(5);
		results(1);
		orbit("Royale's living winner", 10.0f, 20.0f, 3.0f);
		gone(2);
		ticks(1);
		CHECK(cinema_mode_of(0) == CINEMA_REPORT, "Royale's winner with no unit: mode %d", cinema_mode_of(0));
		CHECK(!fake_logged, "Glassed's line written in Royale");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
