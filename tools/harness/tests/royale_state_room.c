/*
ROYALE_STATE_ROOM.C (test)

The host's state of a Glassed game at its largest, summed from the real
writers: Slayer's (game_engine_slayer.c), Royale's (royale.c's
royale_write_network_state), the rules', the GULAG's line and waits, the
beacons' and the AI's. 128 players, 126 of them in the GULAG's line and two
fighting, two of the line with nobody to fight, every beacon call held.
test_royale_state_room.py takes the code (rules.inc, generated.inc) and
compiles it with the 64-bit longs the game's largest state has.
*/

#include "harness.h"

#define csmemset memset
#define csmemcpy memcpy
typedef unsigned short word;
#define VALID_INDEX(index, count) ((index) >= 0 && (index) < (count))
#define PIN(n, low, high) ((n) < (low) ? (low) : ((n) > (high) ? (high) : (n)))

struct data_iterator { long datum_index; };
struct player_datum { long multiplayer_special; real speed_multiplier; };
struct data_array;

#include "rules.inc"

static struct data_array *player_data;
static void data_iterator_new(struct data_iterator *iterator, struct data_array *data) { iterator->datum_index = 0; }
static void *data_iterator_next(struct data_iterator *iterator) { return NULL; }
static byte distributed_player_to_byte(long player_index) { return 0; }
static boolean royale_glassed(void) { return TRUE; }
static long royale_match_time(void) { return 100000; }

#include "generated.inc"

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";

	CASE("worst")
	{
		static byte buffer[2 * MAXIMUM_GAME_STATE_SIZE];
		long slot, index, size;

		CHECK(sizeof(long) == 8, "longs of %d bytes", (int)sizeof(long));
		for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
		{
			royale.rules.slots[slot].state = ROYALE_RULES_GULAG;
			royale.rules.slots[slot].squad = (byte)(slot / 2);
		}
		royale.rules.squad_count = ROYALE_RULES_MAXIMUM_SQUADS;
		royale_gulag.queue.waiting_count = ROYALE_MAXIMUM_PLAYERS - 2;
		for (index = 0; index < royale_gulag.queue.waiting_count; index++)
			royale_gulag.queue.waiting[index] = index;
		royale_gulag.queue.fighter[0] = ROYALE_MAXIMUM_PLAYERS - 2;
		royale_gulag.queue.fighter[1] = ROYALE_MAXIMUM_PLAYERS - 1;
		royale_gulag.waits.count = ROYALE_GULAG_MAXIMUM_WAITS;
		for (index = 0; index < ROYALE_BEACON_MAXIMUM_CALLS; index++)
			royale.calls[index].slot = index;
		size = royale_write_network_state(buffer, (long)sizeof(buffer));
		/* (and the game's own word before it, whether it is over) */
		size += (long)sizeof(long);
		printf("the state at its largest: %ld of %d bytes\n", size, (int)MAXIMUM_GAME_STATE_SIZE);
		CHECK(size < MAXIMUM_GAME_STATE_SIZE, "%ld bytes do not fit in %d", size, (int)MAXIMUM_GAME_STATE_SIZE);
		CHECK(size == 3673, "%ld bytes, not the 3673 worked out", size);
		return 0;
	}
	fprintf(stderr, "no case '%s'\n", case_name);
	return 2;
}
